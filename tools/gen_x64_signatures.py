#!/usr/bin/env python3
"""Generate src/x64/signatures_generated.h, signatures_methods.h and signatures_numbers.h: how the system's functions and methods take their
arguments, for those where moving the registers from Intel's places to Arm's is not enough.

  gen_x64_signatures.py [--sdk PATH ...] [--only HEADER ...] [--jobs N]

The headers are read by clang (libclang.dylib of the installed tools) for x86_64. A function gets a description when it
has more than eight arguments of a kind, a structure or long double by value, a function or a block as an argument, a
structure with functions behind a pointer, a va_list or variable arguments. src/x64/signatures.c explains the language.
The first SDK that declares a function decides; older ones add what newer headers do not have any more. The third table
has the methods with an enumeration whose values the headers give other numbers for arm64 than for Intel.
The tables here were made with three SDKs, in this order: Xcode's for macOS 27, 13.3 (JavaNativeFoundation) and 10.6.
"""
import argparse
import ctypes
import glob
import multiprocessing
import os
import re
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'src', 'x64')
HOST_OWNED = {'__sFILE', '_malloc_zone_t', '_opaque_pthread_t'}
INTEGERS = {3: 'B', 4: 'C', 5: 'C', 6: 'S', 7: 'S', 8: 'S', 9: 'I', 10: 'Q', 11: 'Q', 12: 'T', 13: 'c', 14: 'c', 15: 'i', 16: 's',
            17: 'i', 18: 'q', 19: 'q', 20: 't'}
FLOATS = {21: 'f', 22: 'd', 23: 'D'}
VOID, OBJC_ID, OBJC_CLASS, OBJC_SEL, COMPLEX, POINTER, BLOCK, LVALUE, RECORD, ENUM = 2, 27, 28, 29, 100, 101, 102, 103, 105, 106
OBJECT_POINTER, FUNCTION, ARRAY, VECTOR, INCOMPLETE_ARRAY, EXT_VECTOR = 109, 111, 112, 113, 114, 176
FUNCTION_DECL, INTERFACE, CATEGORY, PROTOCOL, INSTANCE_METHOD, CLASS_METHOD, CLASS_REFERENCE = 8, 11, 12, 13, 16, 17, 42
OTHER_NUMBERS = {'NSTextAlignment': 'X', 'NSImageResizingMode': 'Y'}
LINKAGE_SPEC = 23


class String(ctypes.Structure):
    _fields_ = [('data', ctypes.c_void_p), ('flags', ctypes.c_uint)]


class Cursor(ctypes.Structure):
    _fields_ = [('kind', ctypes.c_int), ('xdata', ctypes.c_int), ('data', ctypes.c_void_p * 3)]


class Type(ctypes.Structure):
    _fields_ = [('kind', ctypes.c_int), ('data', ctypes.c_void_p * 2)]


VISITOR = ctypes.CFUNCTYPE(ctypes.c_int, Cursor, Cursor, ctypes.c_void_p)
FIELDS = ctypes.CFUNCTYPE(ctypes.c_int, Cursor, ctypes.c_void_p)


class Clang:
    def __init__(self):
        tools = subprocess.run(['xcrun', '--find', 'clang'], capture_output=True, text=True, check=True).stdout.strip()
        self.lib = ctypes.CDLL(os.path.join(os.path.dirname(os.path.dirname(tools)), 'lib', 'libclang.dylib'))
        i, p, ll = ctypes.c_int, ctypes.c_void_p, ctypes.c_longlong
        for name, result, arguments in [
                ('createIndex', p, [i, i]), ('parseTranslationUnit', p, [p, ctypes.c_char_p, ctypes.POINTER(ctypes.c_char_p), i, p, i, i]),
                ('getTranslationUnitCursor', Cursor, [p]), ('visitChildren', i, [Cursor, VISITOR, p]), ('disposeTranslationUnit', None, [p]),
                ('getCursorSpelling', String, [Cursor]), ('getCursorType', Type, [Cursor]), ('getCanonicalType', Type, [Type]),
                ('getResultType', Type, [Type]), ('getNumArgTypes', i, [Type]), ('getArgType', Type, [Type, i]),
                ('isFunctionTypeVariadic', i, [Type]), ('getPointeeType', Type, [Type]), ('Type_getSizeOf', ll, [Type]),
                ('Type_getAlignOf', ll, [Type]), ('Type_visitFields', i, [Type, FIELDS, p]), ('getTypeDeclaration', Cursor, [Type]),
                ('Cursor_getOffsetOfField', ll, [Cursor]), ('Cursor_isBitField', i, [Cursor]), ('getFieldDeclBitWidth', i, [Cursor]),
                ('getArrayElementType', Type, [Type]), ('getArraySize', ll, [Type]), ('getElementType', Type, [Type]),
                ('getNumElements', ll, [Type]), ('getEnumDeclIntegerType', Type, [Cursor]), ('Cursor_getMangling', String, [Cursor]),
                ('getCursorPrettyPrinted', String, [Cursor, p]), ('Cursor_getStorageClass', i, [Cursor]), ('Cursor_getNumArguments', i, [Cursor]),
                ('Cursor_getArgument', Cursor, [Cursor, i]), ('getCursorResultType', Type, [Cursor]), ('Cursor_isVariadic', i, [Cursor]),
                ('Cursor_isFunctionInlined', i, [Cursor]), ('getNumDiagnostics', i, [p]), ('getDiagnostic', p, [p, i]),
                ('getDiagnosticSeverity', i, [p]), ('formatDiagnostic', String, [p, i])]:
            function = getattr(self.lib, 'clang_' + name)
            function.restype, function.argtypes = result, arguments
            setattr(self, name, function)
        self.lib.clang_getCString.restype = ctypes.c_char_p
        self.lib.clang_getCString.argtypes = [String]
        self.lib.clang_disposeString.argtypes = [String]

    def text(self, string):
        value = self.lib.clang_getCString(string)
        self.lib.clang_disposeString(string)
        return value.decode('utf-8', 'replace') if value else ''


class Reader:
    def __init__(self):
        self.c = Clang()
        self.records = {}

    def children(self, cursor):
        found = []
        keep = VISITOR(lambda child, parent, data: found.append(Cursor.from_buffer_copy(child)) or 1)
        self.c.visitChildren(cursor, keep, None)
        return found

    def fields(self, t):
        found = []
        keep = FIELDS(lambda child, data: found.append(Cursor.from_buffer_copy(child)) or 1)
        self.c.Type_visitFields(t, keep, None)
        return found

    def leaves(self, t, offset, out):
        """the numbers in a structure as (offset, letter, size)"""
        c = self.c
        t = c.getCanonicalType(t)
        if len(out) > 40:
            return
        if t.kind == RECORD:
            for field in self.fields(t):
                at = c.Cursor_getOffsetOfField(field)
                if c.Cursor_isBitField(field):
                    width = c.getFieldDeclBitWidth(field)
                    for byte in range(at // 8, (at + width + 7) // 8):
                        out.append((offset + byte, 'C', 1))
                elif at >= 0:
                    self.leaves(c.getCursorType(field), offset + at // 8, out)
        elif t.kind == ARRAY:
            element, count = c.getArrayElementType(t), c.getArraySize(t)
            size = c.Type_getSizeOf(element)
            for k in range(min(count, 41)):
                self.leaves(element, offset + k * size, out)
        elif t.kind == COMPLEX:
            element = c.getElementType(t)
            self.leaves(element, offset, out)
            self.leaves(element, offset + c.Type_getSizeOf(element), out)
        elif t.kind not in (INCOMPLETE_ARRAY, VOID):
            letter = self.describe(t, 9)
            out.append((offset, letter, c.Type_getSizeOf(t)))

    def structure(self, t):
        name = self.c.text(self.c.getCursorSpelling(self.c.getTypeDeclaration(t))) if t.kind == RECORD else ''
        size, align = self.c.Type_getSizeOf(t), self.c.Type_getAlignOf(t)
        out = []
        self.leaves(t, 0, out)
        kinds = {letter for _, letter, _ in out}
        floats = len(kinds) == 1 and next(iter(kinds))[0] in 'fdW' and size <= 4 * out[0][2]
        if size > 16 and not floats:
            out = []
        return '{#%d,%d%s}' % (size, align, ''.join(',%s%s%d' % (letter, '.' if letter[0] == 'W' else '', offset) for offset, letter, _ in out)), name

    def callbacks(self, t):
        """the functions in a structure, as (offset, description)"""
        found = []
        for field in self.fields(t):
            at = self.c.Cursor_getOffsetOfField(field)
            kind = self.c.getCanonicalType(self.c.getCursorType(field))
            if at < 0 or self.c.Cursor_isBitField(field):
                continue
            if kind.kind == RECORD:
                found += [(at // 8 + offset, how) for offset, how in self.callbacks(kind)]
            elif kind.kind == POINTER and self.c.getCanonicalType(self.c.getPointeeType(kind)).kind in (FUNCTION, 110):
                found.append((at // 8, self.describe(kind, 1)))
        return found

    def describe(self, t, depth):
        c = self.c
        t = c.getCanonicalType(t)
        if t.kind in INTEGERS:
            return INTEGERS[t.kind]
        if t.kind in FLOATS:
            return FLOATS[t.kind]
        if t.kind == VOID:
            return 'v'
        if t.kind == ENUM:
            other = OTHER_NUMBERS.get(c.text(c.getCursorSpelling(c.getTypeDeclaration(t))))
            if other and depth == 0:
                return other
            return self.describe(c.getEnumDeclIntegerType(c.getTypeDeclaration(t)), depth)
        if t.kind in (VECTOR, EXT_VECTOR):
            return 'W%d' % c.Type_getSizeOf(t)
        if t.kind == COMPLEX and c.getElementType(t).kind == 23:
            return 'jD'
        if t.kind in (RECORD, COMPLEX):
            return self.structure(t)[0]
        if t.kind == POINTER:
            to = c.getCanonicalType(c.getPointeeType(t))
            if to.kind in (FUNCTION, 110):
                return 'F(%s)' % self.function(to, depth + 1) if depth < 3 else '^?'
            if to.kind == RECORD:
                name = c.text(c.getCursorSpelling(c.getTypeDeclaration(to)))
                if name == '__va_list_tag':
                    return '&'
                if depth == 0 and name not in HOST_OWNED and c.Type_getSizeOf(to) > 0:
                    if name not in self.records:
                        self.records[name] = ()
                        self.records[name] = self.callbacks(to)
                    if self.records[name] and len(self.records[name]) <= 32:
                        return 'G(%s)' % ''.join('%d:%s' % pair for pair in self.records[name])
            return '*'
        if t.kind == BLOCK:
            to = c.getCanonicalType(c.getPointeeType(t))
            how = self.function(to, depth + 1) if depth < 3 else ''
            kinds = split(how) if how else []
            return '@?<%s>' % (kinds[0] + '@?' + ''.join(kinds[1:])) if kinds else '@?'
        if t.kind in (ARRAY, INCOMPLETE_ARRAY):
            element = c.getCanonicalType(c.getArrayElementType(t))
            if element.kind == RECORD and c.text(c.getCursorSpelling(c.getTypeDeclaration(element))) == '__va_list_tag':
                return '&'
            return '*'
        return '*'

    def function(self, t, depth):
        c = self.c
        how = self.describe(c.getResultType(t), depth)
        for k in range(max(c.getNumArgTypes(t), 0)):
            how += self.describe(c.getArgType(t, k), depth)
        return how + ('~' if t.kind == FUNCTION and c.isFunctionTypeVariadic(t) else '')

    def varies(self, cursor, first):
        """the part of a description that tells about variable arguments; first: the arguments before those that are written down"""
        text = self.c.text(self.c.getCursorPrettyPrinted(cursor, None))
        found = re.search(r'format\s*\(\s*(\w+)\s*,\s*(\d+)\s*,\s*(\d+)\s*\)', text)
        if found:
            kind = {'NSString': 'a', 'CFString': 'a', 'os_log': 'p', '__NSString__': 'a', '__CFString__': 'a', 'scanf': 's', '__scanf__': 's'}
            return '~%s%d' % (kind.get(found.group(1), 'p'), int(found.group(2)) - 1 + first)
        return '~z' if 'sentinel' in text or 'nil_terminated' in text.lower() else '~'

    def read(self, sdk, source, target):
        c = self.c
        self.records = {} # two headers can have different structures of one name
        flags = ['-target', target, '-isysroot', sdk, '-x', 'objective-c', '-w', '-ferror-limit=0', '-fblocks', '-D_FORTIFY_SOURCE=0',
                 '-iframework', sdk + '/System/Library/Frameworks/Carbon.framework/Frameworks']
        path = os.path.join(os.environ.get('TMPDIR', '/tmp'), 'x64_signatures_%d.m' % os.getpid())
        with open(path, 'w') as f:
            f.write(source)
        array = (ctypes.c_char_p * len(flags))(*[f.encode() for f in flags])
        index = c.createIndex(0, 0)
        unit = c.parseTranslationUnit(index, path.encode(), array, len(flags), None, 0, 0)
        os.unlink(path)
        functions, methods, numbers, errors = {}, {}, {}, []
        if not unit:
            return functions, methods, numbers, ['not read']
        for k in range(c.getNumDiagnostics(unit)):
            d = c.getDiagnostic(unit, k)
            if c.getDiagnosticSeverity(d) >= 3:
                errors.append(c.text(c.formatDiagnostic(d, 1)))
        todo = self.children(c.getTranslationUnitCursor(unit))
        for cursor in todo:
            if cursor.kind == FUNCTION_DECL and c.Cursor_getStorageClass(cursor) != 3 and not c.Cursor_isFunctionInlined(cursor):
                name = c.text(c.Cursor_getMangling(cursor)).lstrip('\x01')
                if name in functions and not functions[name].endswith('~'):
                    continue
                t = c.getCanonicalType(c.getCursorType(cursor))
                how = self.function(t, 0)
                if how.endswith('~') or '&' in how:
                    how = how.rstrip('~') + self.varies(cursor, 0)
                if how.endswith('~') and name[1:] in KNOWN:
                    how += KNOWN[name[1:]]
                functions[name] = how
            elif cursor.kind in (INTERFACE, CATEGORY, PROTOCOL):
                name = c.text(c.getCursorSpelling(cursor))
                for m in self.children(cursor):
                    if cursor.kind == CATEGORY and m.kind == CLASS_REFERENCE:
                        name = c.text(c.getCursorSpelling(m))
                    if m.kind not in (INSTANCE_METHOD, CLASS_METHOD):
                        continue
                    how = self.describe(c.getCursorResultType(m), 0) + '**'
                    for k in range(c.Cursor_getNumArguments(m)):
                        how += self.describe(c.getCursorType(c.Cursor_getArgument(m, k)), 0)
                    if c.Cursor_isVariadic(m) or '&' in how:
                        how += self.varies(m, 2)
                    selector = c.text(c.getCursorSpelling(m))
                    if '~' in how and selector in KNOWN:
                        how = how[:how.index('~') + 1] + KNOWN[selector]
                    if 'X' in how or 'Y' in how:
                        numbers[name, selector] = how
                    else:
                        methods.setdefault(selector, how)
        c.disposeTranslationUnit(unit)
        return functions, methods, numbers, errors


# What the headers do not say: how the variable arguments are found
KNOWN = {}
for how, names in {
        'w1': 'open openat fcntl ioctl open_dprotected_np openat_dprotected_np curl_easy_setopt curl_easy_getinfo curl_multi_setopt curl_share_setopt '
              'semctl ulimit guarded_open_np openx_np shm_open sqlite3_vtab_config',
        'w2': 'sem_open', 'w3': 'sqlite3_config sqlite3_db_config sqlite3_test_control', 'w6': 'syscall makecontext',
        'z': 'execl execlp', 'z1': 'execle', 'c': 'initWithColorsAndLocations:', 'd': 'strfmon strfmon_l',
        'a1': 'NSRunAlertPanelRelativeToWindow NSRunCriticalAlertPanelRelativeToWindow NSRunInformationalAlertPanelRelativeToWindow',
        'p0': 'sqlite3_mprintf sqlite3_vmprintf printw setproctitle panic Tcl_Panic Tcl_PanicVA Tcl_ObjPrintf',
        'p1': 'syslog sqlite3_log sqlite3_str_appendf sqlite3_str_vappendf gzprintf gzvprintf wprintw vwprintw vw_printw Tcl_AppendPrintfToObj',
        'p2': 'sqlite3_snprintf sqlite3_vsnprintf mvprintw com_err com_err_va', 'p3': 'mvwprintw',
        's0': 'scanw', 's1': 'wscanw vwscanw vw_scanw', 's2': 'mvscanw', 's3': 'mvwscanw',
        'l0': 'wprintf vwprintf', 'l1': 'fwprintf vfwprintf wprintf_l vwprintf_l', 'l2': 'swprintf vswprintf fwprintf_l vfwprintf_l', 'l3': 'swprintf_l vswprintf_l',
        't0': 'wscanf vwscanf', 't1': 'fwscanf vfwscanf swscanf vswscanf wscanf_l vwscanf_l', 't2': 'fwscanf_l vfwscanf_l swscanf_l vswscanf_l',
        'a2': 'appendLocalizedFormat: expressionWithFormat: expressionWithFormat:arguments: predicateWithFormat: predicateWithFormat:arguments: '
              'initWithFormat:options:locale: initWithFormat:options:locale:arguments: initWithFormat:options:locale:context: '
              'initWithFormat:options:locale:context:arguments: localizedAttributedStringWithFormat: localizedAttributedStringWithFormat:context: '
              'localizedAttributedStringWithFormat:options: localizedAttributedStringWithFormat:options:context:',
        'z ': 'initWithImage:keysAndValues:'}.items():
    KNOWN.update(dict.fromkeys(names.split(), how.strip()))

# exported without a declaration
UNDECLARED = {'__cxa_atexit': 'iF(v*)**', '__divsc3': '{#8,4,f0,f4}ffff', '__mulsc3': '{#8,4,f0,f4}ffff', '__sincosf_stret': '{#8,4,f0,f4}f',
              '__sincospif_stret': '{#8,4,f0,f4}f', '__sprintf_chk': 'i*iQ*~p3', '__snprintf_chk': 'i*QiQ*~p4',
              '__vsprintf_chk': 'i*iQ*&~p3', '__vsnprintf_chk': 'i*QiQ*&~p4'}


def split(how):
    """the types of a description one by one"""
    out, k = [], 0
    while k < len(how):
        start = k
        k += how[k] == 'j'
        if how[k] == '~':
            out.append(how[k:])
            break
        if how.startswith('@?', k):
            k += 2
            if how[k:k + 1] == '<':
                k = close(how, k)
        elif how[k] in 'FG' or how[k] == '{':
            k = close(how, k + (how[k] != '{'))
        elif how.startswith('^?', k):
            k += 2
        elif how[k] == 'W':
            k += 1
            while how[k:k + 1].isdigit():
                k += 1
        else:
            k += 1
        out.append(how[start:k])
    return out


def close(text, k):
    depth = 0
    while True:
        depth += text[k] in '({<'
        depth -= text[k] in ')}>'
        k += 1
        if not depth:
            return k


def needed(how):
    kinds = split(how)
    if '~' in how or kinds[0][0] in '{DFj':
        return True
    integers = floats = 0
    for kind in kinds[1:]:
        if kind[0] in '{DFG&TtWj' and kind not in ('W8', 'W16') or kind.startswith('@?'):
            return True
        if kind[0] in 'fdW':
            floats += 1
        else:
            integers += 1
    return integers > 8 or floats > 8


def said_by_types(how):
    """whether a method's type encoding says as much"""
    return '~' not in how and 'F' not in how and 'G' not in how and '&' not in how and 'W' not in how


def units(sdk):
    include = os.path.join(sdk, 'usr', 'include')
    skip = re.compile(r'/(tgmath|ncurses_dll|asl|standards|__.*|curses|cursesw|unctrl|eti|etip|menu|panel|form|term|termcap|nc_tparm|cxx.*|objcxx.*|kxld.*|'
                      r'libkern/OSAtomic.*|varargs|ptrcheck|ptrauth.*|sysctl|stab|nlist|setjmpex|.*_test.*)\.h$')
    names = sorted(glob.glob(include + '/*.h') + glob.glob(include + '/*/*.h'))
    folders = ('sys', 'mach', 'mach-o', 'net', 'netinet', 'arpa', 'objc', 'os', 'dispatch', 'pthread', 'malloc', 'xpc', 'libxml', 'libxslt', 'curl', 'CommonCrypto',
               'Compression', 'uuid', 'xlocale', 'unicode', 'libproc', 'sandbox', 'servers', 'simd', 'architecture', 'i386', 'editline', 'bsm', 'security', 'ffi',
               'cups', 'krb5', 'gssapi', 'net-snmp', 'libkern', 'libexslt', 'pcap')
    plain = [n for n in names if not skip.search(n) and (os.path.dirname(n) == include or os.path.basename(os.path.dirname(n)) in folders)]
    first = ''.join('#include <%s>\n' % h for h in ('sys/types.h', 'stdio.h', 'stdlib.h', 'stdint.h', 'stdarg.h', 'stdbool.h'))
    result = [first + '#import <Cocoa/Cocoa.h>\n#include <Carbon/Carbon.h>\n']
    several = ''.join('#include <%s>\n' % h for h in (
        'string.h', 'unistd.h', 'fcntl.h', 'math.h', 'complex.h', 'wchar.h', 'time.h', 'pthread.h', 'signal.h', 'dirent.h', 'syslog.h', 'err.h', 'dlfcn.h',
        'sys/stat.h', 'sys/socket.h', 'sys/mman.h', 'sys/ioctl.h', 'semaphore.h', 'spawn.h', 'fts.h', 'ftw.h', 'glob.h', 'regex.h', 'search.h', 'locale.h', 'zlib.h',
        'dispatch/dispatch.h', 'asl.h', 'monetary.h', 'printf.h'))
    result.append(first + several)
    for name in plain:
        relative = os.path.relpath(name, include)
        if '#include <%s>' % relative not in several:
            result.append(first + '#include <%s>\n' % relative)
    for path in sorted(glob.glob(sdk + '/System/Library/Frameworks/*.framework')):
        name = os.path.basename(path)[:-10]
        for header in [path + '/Headers/%s.h' % name] + (sorted(glob.glob(path + '/Headers/*.h')) if name in ('OpenGL', 'GLUT', 'IOKit', 'OpenAL', 'Kerberos', 'Tcl') else []):
            if os.path.exists(header) and name not in ('Kernel', 'DriverKit', 'Cocoa', 'Carbon', 'System'):
                result.append(first + '#import <%s/%s>\n' % (name, os.path.basename(header)))
    if os.path.isdir(sdk + '/System/Library/Frameworks/IOKit.framework/Headers'):
        for header in ('hid/IOHIDLib.h', 'hidsystem/IOHIDLib.h', 'pwr_mgt/IOPMLib.h', 'graphics/IOGraphicsLib.h', 'ps/IOPowerSources.h', 'usb/IOUSBLib.h', 'serial/ioss.h'):
            if os.path.exists(sdk + '/System/Library/Frameworks/IOKit.framework/Headers/' + header):
                result.append(first + '#include <IOKit/%s>\n' % header)
    return result


reader = None


def one(job):
    global reader
    if reader is None:
        reader = Reader()
    sdk, source, target = job
    functions, methods, numbers, errors = reader.read(sdk, source, target)
    return ({n: h for n, h in functions.items() if needed(h)}, set(functions),
            {n: h for n, h in methods.items() if needed(h) and not said_by_types(h)}, numbers, source.strip().split('\n')[-1], errors)


def table(path, entries):
    with open(path, 'w') as f:
        f.write('/* made by tools/gen_x64_signatures.py */\n')
        for name in sorted(entries, key=lambda n: n.encode()):
            f.write('{"%s", "%s"},\n' % (name, entries[name]))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--sdk', action='append')
    parser.add_argument('--only', action='append', help='a line of source instead of all headers, with the result on the screen')
    parser.add_argument('--jobs', type=int, default=3)
    options = parser.parse_args()
    sdks = options.sdk or [subprocess.run(['xcrun', '--show-sdk-path'], capture_output=True, text=True, check=True).stdout.strip()]
    functions, seen, methods, numbers = {}, set(), {}, {}
    with multiprocessing.Pool(options.jobs) as pool:
        for sdk in sdks:
            old = '10.6' in os.path.basename(sdk)
            target = 'x86_64-apple-macosx10.6' if old else 'x86_64-apple-macosx11.0'
            sources = ['\n'.join(options.only)] if options.only else units(sdk)
            here = set()
            for some, all_names, some_methods, some_numbers, last, errors in pool.imap(one, [(sdk, s, target) for s in sources], chunksize=1):
                for name, how in some.items():
                    if name not in seen and (name not in functions or functions[name].endswith('~')):
                        functions[name] = how
                here |= all_names
                numbers.update(some_numbers)
                for name, how in some_methods.items():
                    methods.setdefault(name, how)
                if errors:
                    print('%s: %d errors, first: %s' % (last, len(errors), errors[0][:200]), file=sys.stderr)
            seen |= here
            print('%s: %d functions so far, %d described, %d methods' % (os.path.basename(sdk), len(seen), len(functions), len(methods)), file=sys.stderr)
    if options.only:
        for name in sorted(functions):
            print(name, functions[name])
        for name in sorted(methods):
            print(name, methods[name])
        for name in sorted(numbers):
            print(*name, numbers[name])
        return 0
    functions = dict(UNDECLARED, **{name[1:]: how for name, how in functions.items() if name.startswith('_')})
    table(os.path.join(OUT, 'signatures_generated.h'), functions)
    table(os.path.join(OUT, 'signatures_methods.h'), methods)
    table(os.path.join(OUT, 'signatures_numbers.h'), {'%s", "%s' % name: how for name, how in numbers.items()})
    return 0


if __name__ == '__main__':
    sys.exit(main())
