#!/usr/bin/env python3
"""Minimal static linker for i386 Mach-O objects (stdlib only, Python 3.8+).

Links clang `-target i386-apple-macos10.x -c` objects into an MH_EXECUTE or
an MH_DYLIB, in one of two layouts:

  classic     10.4/10.5 style: __IMPORT,__jump_table self-modifying stubs,
              __IMPORT,__pointers, external and local relocations, indirect
              symbols, LC_UNIXTHREAD entering a synthesized `start`, or
              that of a crt1.o among the inputs.
  compressed  10.6+ style: LC_DYLD_INFO_ONLY rebase/bind opcodes and export
              trie, __TEXT,__symbol_stub -> __DATA,__la_symbol_ptr (bound
              eagerly, no __stub_helper), LC_MAIN.

usage: i386ld.py [--format classic|compressed] [--entry thread|main]
                 [-dylib -install_name NAME [-current_version V]
                  [-compatibility_version V]]
                 [-dylib_file INSTALL_NAME=PATH]... [-rpath PATH]...
                 [-libsystem_version V] [-headerpad HEX] [-image_base HEX]
                 [-pagezero_name NAME] [-pagezero_prot PROT]
                 [-o OUTPUT] INPUT...

INPUTs are i386 (thin or fat) MH_OBJECT files, plus MH_DYLIB files (or an SDK's
stubs of them) that become dependencies. -dylib_file PATH may also be a text file with one
exported symbol name per line, for libraries this tool did not build.
Undefined symbols that no dependency claims bind to libSystem (ordinal 1).
"""

import os
import struct
import sys

MH_MAGIC = 0xfeedface
FAT_MAGIC = 0xcafebabe
CPU_TYPE_I386 = 7
CPU_SUBTYPE_I386_ALL = 3

MH_OBJECT = 0x1
MH_EXECUTE = 0x2
MH_DYLIB = 0x6
MH_DYLIB_STUB = 0x9

MH_NOUNDEFS = 0x1
MH_DYLDLINK = 0x4
MH_TWOLEVEL = 0x80
MH_WEAK_DEFINES = 0x8000
MH_BINDS_TO_WEAK = 0x10000
EXPORT_SYMBOL_FLAGS_WEAK_DEFINITION = 0x04
MH_NO_REEXPORTED_DYLIBS = 0x100000
MH_HAS_TLV_DESCRIPTORS = 0x800000

LC_SEGMENT = 0x1
LC_SYMTAB = 0x2
LC_UNIXTHREAD = 0x5
LC_DYSYMTAB = 0xb
LC_LOAD_DYLIB = 0xc
LC_ID_DYLIB = 0xd
LC_LOAD_DYLINKER = 0xe
LC_RPATH = 0x8000001c
LC_DYLD_INFO = 0x22
LC_DYLD_INFO_ONLY = 0x80000022
LC_VERSION_MIN_MACOSX = 0x24
LC_MAIN = 0x80000028

SECTION_TYPE = 0xff
S_REGULAR = 0x0
S_ZEROFILL = 0x1
S_NON_LAZY_SYMBOL_POINTERS = 0x6
S_LAZY_SYMBOL_POINTERS = 0x7
S_SYMBOL_STUBS = 0x8
S_GB_ZEROFILL = 0xc
S_LAZY_DYLIB_SYMBOL_POINTERS = 0x10
S_THREAD_LOCAL_REGULAR = 0x11
S_THREAD_LOCAL_ZEROFILL = 0x12
S_THREAD_LOCAL_VARIABLES = 0x13
S_THREAD_LOCAL_INIT_FUNCTION_POINTERS = 0x15

S_ATTR_PURE_INSTRUCTIONS = 0x80000000
S_ATTR_SELF_MODIFYING_CODE = 0x04000000
S_ATTR_DEBUG = 0x02000000
S_ATTR_SOME_INSTRUCTIONS = 0x400
S_ATTR_EXT_RELOC = 0x200
S_ATTR_LOC_RELOC = 0x100

N_STAB = 0xe0
N_PEXT = 0x10
N_TYPE = 0x0e
N_EXT = 0x01
N_UNDF = 0x0
N_ABS = 0x2
N_SECT = 0xe
N_WEAK_REF = 0x40
N_WEAK_DEF = 0x80
REFERENCED_DYNAMICALLY = 0x10

INDIRECT_SYMBOL_LOCAL = 0x80000000
INDIRECT_SYMBOL_ABS = 0x40000000

GENERIC_RELOC_VANILLA = 0
GENERIC_RELOC_PAIR = 1
GENERIC_RELOC_SECTDIFF = 2
GENERIC_RELOC_LOCAL_SECTDIFF = 4
GENERIC_RELOC_TLV = 5
R_SCATTERED = 0x80000000

REBASE_TYPE_POINTER = 1
REBASE_TYPE_TEXT_ABSOLUTE32 = 2
REBASE_OPCODE_DONE = 0x00
REBASE_OPCODE_SET_TYPE_IMM = 0x10
REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB = 0x20
REBASE_OPCODE_DO_REBASE_IMM_TIMES = 0x50
REBASE_OPCODE_DO_REBASE_ULEB_TIMES = 0x60

BIND_TYPE_POINTER = 1
BIND_TYPE_TEXT_ABSOLUTE32 = 2
BIND_SYMBOL_FLAGS_WEAK_IMPORT = 0x1
BIND_OPCODE_DONE = 0x00
BIND_OPCODE_SET_DYLIB_ORDINAL_IMM = 0x10
BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB = 0x20
BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM = 0x40
BIND_OPCODE_SET_TYPE_IMM = 0x50
BIND_OPCODE_SET_ADDEND_SLEB = 0x60
BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB = 0x70
BIND_OPCODE_DO_BIND = 0x90

EXPORT_SYMBOL_FLAGS_KIND_REGULAR = 0x0
EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE = 0x2

x86_THREAD_STATE32 = 1
x86_THREAD_STATE32_COUNT = 16

PAGE = 0x1000
LIBSYSTEM = '/usr/lib/libSystem.B.dylib'
DYLD = '/usr/lib/dyld'

# Kernel entry: esp -> argc, argv[], 0, envp[], 0. Same as crt1.o's start.
# The two call displacements are in object form (-(field offset + 4)).
START_CODE = bytes.fromhex(
    '6a00'          # pushl $0
    '89e5'          # movl %esp, %ebp
    '83e4f0'        # andl $-16, %esp
    '83ec10'        # subl $16, %esp
    '8b5d04'        # movl 4(%ebp), %ebx
    '891c24'        # movl %ebx, (%esp)
    '8d4d08'        # leal 8(%ebp), %ecx
    '894c2404'      # movl %ecx, 4(%esp)
    '83c301'        # addl $1, %ebx
    'c1e302'        # shll $2, %ebx
    '01cb'          # addl %ecx, %ebx
    '895c2408'      # movl %ebx, 8(%esp)
    'e8d8ffffff'    # calll _main
    '890424'        # movl %eax, (%esp)
    'e8d0ffffff'    # calll _exit
    'f4')           # hlt
START_CALL_MAIN = 0x24
START_CALL_EXIT = 0x2c

TEXT_ORDER = ['__text', '__StaticInit', '__symbol_stub', '__const', '__cstring',
              '__literal4', '__literal8', '__literal16', '__ustring']
DATA_ORDER = ['__dyld', '__nl_symbol_ptr', '__la_symbol_ptr', '__mod_init_func',
              '__mod_term_func', '__const', '__data', '__cfstring', '__thread_vars', '__thread_data']
IMPORT_ORDER = ['__pointers', '__jump_table']
ZEROFILL_ORDER = ['__thread_bss', '__bss', '__common']


class LinkError(Exception):
    pass


def fail(message):
    raise LinkError(message)


def warn(message):
    sys.stderr.write('i386ld: warning: %s\n' % message)


def align(value, alignment):
    return (value + alignment - 1) & ~(alignment - 1)


def uleb(value):
    out = bytearray()
    while True:
        byte = value & 0x7f
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def sleb(value):
    out = bytearray()
    while True:
        byte = value & 0x7f
        value >>= 7
        if (value == 0 and not byte & 0x40) or (value == -1 and byte & 0x40):
            out.append(byte)
            return bytes(out)
        out.append(byte | 0x80)


def read_uleb(buf, pos):
    result = shift = 0
    while True:
        byte = buf[pos]
        pos += 1
        result |= (byte & 0x7f) << shift
        shift += 7
        if not byte & 0x80:
            return result, pos


def cstr(raw):
    return raw.split(b'\0', 1)[0].decode('latin-1')


def cstr_at(buf, pos):
    end = buf.find(b'\0', pos)
    return buf[pos:end if end >= 0 else len(buf)].decode('latin-1')


def name16(name):
    return name.encode('latin-1').ljust(16, b'\0')[:16]


def padded_string(text):
    raw = text.encode('latin-1') + b'\0'
    return raw + b'\0' * (align(len(raw), 4) - len(raw))


def parse_version(text):
    try:
        parts = [int(p) for p in text.split('.')] + [0, 0]
    except ValueError:
        fail('bad version %r' % text)
    if parts[0] > 0xffff or parts[1] > 0xff or parts[2] > 0xff:
        fail('bad version %r' % text)
    return (parts[0] << 16) | (parts[1] << 8) | parts[2]


def read_int(buf, pos, size):
    return struct.unpack_from({1: '<b', 2: '<h', 4: '<i'}[size], buf, pos)[0]


def write_int(buf, pos, size, value, what):
    if size < 4 and not -(1 << (8 * size - 1)) <= value < (1 << (8 * size)):
        fail('%s: value 0x%x does not fit in %d bytes' % (what, value, size))
    struct.pack_into({1: '<B', 2: '<H', 4: '<I'}[size], buf, pos, value & ((1 << (8 * size)) - 1))


def i386_slice(data, path):
    if len(data) >= 8 and struct.unpack_from('>I', data, 0)[0] == FAT_MAGIC:
        count = struct.unpack_from('>I', data, 4)[0]
        for i in range(count):
            cputype, _, offset, size, _ = struct.unpack_from('>iiIII', data, 8 + 20 * i)
            if cputype == CPU_TYPE_I386:
                return data[offset:offset + size]
        fail('%s: fat file has no i386 slice' % path)
    return data


def is_macho(data):
    return len(data) >= 4 and (struct.unpack_from('<I', data, 0)[0] == MH_MAGIC or
                               struct.unpack_from('>I', data, 0)[0] == FAT_MAGIC)


def parse_header(data, path):
    if len(data) < 28:
        fail('%s: truncated Mach-O header' % path)
    magic, cputype, _, filetype, ncmds, _, flags = struct.unpack_from('<7I', data, 0)
    if magic != MH_MAGIC or cputype != CPU_TYPE_I386:
        fail('%s: not an i386 Mach-O file' % path)
    commands = []
    offset = 28
    for _ in range(ncmds):
        cmd, size = struct.unpack_from('<II', data, offset)
        commands.append((cmd, offset, size))
        offset += size
    return filetype, flags, commands


class Reloc(object):
    __slots__ = ('address', 'scattered', 'type', 'length', 'pcrel', 'extern', 'symnum', 'value')


def parse_reloc(data, offset):
    w0, w1 = struct.unpack_from('<II', data, offset)
    r = Reloc()
    if w0 & R_SCATTERED:
        r.scattered = True
        r.address = w0 & 0xffffff
        r.type = (w0 >> 24) & 0xf
        r.length = (w0 >> 28) & 3
        r.pcrel = (w0 >> 30) & 1
        r.extern = 0
        r.symnum = 0
        r.value = w1
    else:
        r.scattered = False
        r.address = w0
        r.symnum = w1 & 0xffffff
        r.pcrel = (w1 >> 24) & 1
        r.length = (w1 >> 25) & 3
        r.extern = (w1 >> 27) & 1
        r.type = (w1 >> 28) & 0xf
        r.value = 0
    return r


def make_reloc(address, symnum, pcrel, extern):
    r = Reloc()
    r.address, r.symnum, r.pcrel, r.extern = address, symnum, pcrel, extern
    r.scattered, r.type, r.length, r.value = False, GENERIC_RELOC_VANILLA, 2, 0
    return r


class Symbol(object):
    __slots__ = ('name', 'type', 'sect', 'desc', 'value')

    def __init__(self, name, ntype, sect, desc, value):
        self.name, self.type, self.sect, self.desc, self.value = name, ntype, sect, desc, value


class Chunk(object):
    """A piece of an output section: an input section or synthesized content."""

    def __init__(self, segname, sectname, flags, align_log2, size, data=None):
        self.segname = segname
        self.sectname = sectname
        self.flags = flags
        self.type = flags & SECTION_TYPE
        self.align = align_log2
        self.size = size
        self.data = data
        self.obj = None
        self.addr = 0
        self.relocs = []
        self.dropped = False
        self.slots = None
        self.out = None
        self.out_off = 0


class InputSection(Chunk):
    def __init__(self, obj, index, fields, data):
        sectname, segname, addr, size, offset, align_log2, reloff, nreloc, flags, r1, r2 = fields
        zerofill = (flags & SECTION_TYPE) in (S_ZEROFILL, S_GB_ZEROFILL, S_THREAD_LOCAL_ZEROFILL)
        content = None if zerofill else bytearray(data[offset:offset + size])
        Chunk.__init__(self, cstr(segname), cstr(sectname), flags, align_log2, size, content)
        self.obj = obj
        self.index = index
        self.addr = addr
        self.reserved1 = r1
        self.reserved2 = r2
        self.relocs = [parse_reloc(data, reloff + 8 * i) for i in range(nreloc)]

    def describe(self):
        return '%s(%s,%s)' % (self.obj.path, self.segname, self.sectname)


class ObjectFile(object):
    def __init__(self, path, data):
        self.path = path
        self.sections = [None]
        self.symbols = []
        self.indirect = []
        self.min_version = None
        filetype, _, commands = parse_header(data, path)
        if filetype != MH_OBJECT:
            fail('%s: not an object file' % path)
        for cmd, offset, _ in commands:
            if cmd == LC_SEGMENT:
                nsects = struct.unpack_from('<I', data, offset + 48)[0]
                for i in range(nsects):
                    fields = struct.unpack_from('<16s16sIIIIIIIII', data, offset + 56 + 68 * i)
                    self.sections.append(InputSection(self, len(self.sections), fields, data))
            elif cmd == LC_SYMTAB:
                symoff, nsyms, stroff, strsize = struct.unpack_from('<4I', data, offset + 8)
                strtab = data[stroff:stroff + strsize]
                for i in range(nsyms):
                    strx, ntype, sect, desc, value = struct.unpack_from('<IBBHI', data, symoff + 12 * i)
                    self.symbols.append(Symbol(cstr_at(strtab, strx), ntype, sect, desc, value))
            elif cmd == LC_DYSYMTAB:
                fields = struct.unpack_from('<18I', data, offset + 8)
                self.indirect = list(struct.unpack_from('<%dI' % fields[13], data, fields[12]))
            elif cmd == LC_VERSION_MIN_MACOSX:
                self.min_version = struct.unpack_from('<II', data, offset + 8)

    def section_for(self, addr):
        edge = None
        for sec in self.sections[1:]:
            if sec.addr <= addr < sec.addr + sec.size:
                return sec
            if addr == sec.addr + sec.size and edge is None:
                edge = sec
        if edge is None:
            fail('%s: address 0x%x is not inside any section' % (self.path, addr))
        return edge


def start_object():
    obj = ObjectFile.__new__(ObjectFile)
    obj.path = '<start>'
    obj.indirect = []
    obj.min_version = None
    sec = Chunk('__TEXT', '__text', S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS, 4,
                len(START_CODE), bytearray(START_CODE))
    sec.obj = obj
    sec.index = 1
    sec.relocs = [make_reloc(START_CALL_MAIN, 1, 1, 1), make_reloc(START_CALL_EXIT, 2, 1, 1)]
    sec.describe = lambda: '<start>'
    obj.sections = [None, sec]
    obj.symbols = [Symbol('start', N_SECT | N_EXT, 1, 0, 0),
                   Symbol('_main', N_UNDF | N_EXT, 0, 0, 0),
                   Symbol('_exit', N_UNDF | N_EXT, 0, 0, 0)]
    return obj


def trie_names(buf):
    names = []
    seen = set()
    stack = [(0, b'')]
    while stack:
        pos, prefix = stack.pop()
        if pos in seen or pos >= len(buf):
            continue
        seen.add(pos)
        info_size, p = read_uleb(buf, pos)
        if info_size:
            names.append(prefix.decode('latin-1'))
        p += info_size
        children = buf[p]
        p += 1
        for _ in range(children):
            end = buf.index(b'\0', p)
            edge = buf[p:end]
            child, p = read_uleb(buf, end + 1)
            stack.append((child, prefix + edge))
    return names


class Dylib(object):
    def __init__(self, install_name, current=0x10000, compat=0x10000, exports=None):
        self.install_name = install_name
        self.current = current
        self.compat = compat
        self.exports = exports
        self.ordinal = 0


def load_dylib(path, install_name=None):
    with open(path, 'rb') as f:
        data = f.read()
    if not is_macho(data):
        if install_name is None:
            fail('%s: symbol list needs -dylib_file INSTALL_NAME=%s' % (path, path))
        names = set()
        for line in data.decode('latin-1').splitlines():
            line = line.strip()
            if line and not line.startswith('#'):
                names.add(line)
        return Dylib(install_name, exports=names)
    data = i386_slice(data, path)
    filetype, _, commands = parse_header(data, path)
    if filetype not in (MH_DYLIB, MH_DYLIB_STUB):
        fail('%s: not a dylib' % path)
    dylib = Dylib(None, exports=set())
    symtab = dysymtab = None
    for cmd, offset, size in commands:
        if cmd == LC_ID_DYLIB:
            name_off, _, dylib.current, dylib.compat = struct.unpack_from('<4I', data, offset + 8)
            dylib.install_name = cstr(data[offset + name_off:offset + size])
        elif cmd == LC_SYMTAB:
            symtab = struct.unpack_from('<4I', data, offset + 8)
        elif cmd == LC_DYSYMTAB:
            dysymtab = struct.unpack_from('<18I', data, offset + 8)
        elif cmd in (LC_DYLD_INFO, LC_DYLD_INFO_ONLY):
            export_off, export_size = struct.unpack_from('<II', data, offset + 40)
            if export_size:
                dylib.exports.update(trie_names(data[export_off:export_off + export_size]))
    if symtab:
        symoff, nsyms, stroff, strsize = symtab
        first, count = (dysymtab[2], dysymtab[3]) if dysymtab else (0, nsyms)
        for i in range(first, first + count):
            strx, ntype, _, _, _ = struct.unpack_from('<IBBHI', data, symoff + 12 * i)
            if ntype & N_EXT and not ntype & (N_STAB | N_PEXT) and ntype & N_TYPE != N_UNDF:
                dylib.exports.add(cstr_at(data, stroff + strx))
    if install_name:
        dylib.install_name = install_name
    if not dylib.install_name:
        fail('%s: dylib has no LC_ID_DYLIB' % path)
    return dylib


class Global(object):
    def __init__(self, name):
        self.name = name
        self.kind = 'undef'
        self.obj = None
        self.sym = None
        self.weak_def = False
        self.private = False
        self.common_size = 0
        self.common_align = 0
        self.strong_ref = False
        self.used = False
        self.needs_stub = False
        self.stub_index = None
        self.ordinal = 0
        self.addr = 0
        self.chunk = None
        self.symindex = None

    @property
    def imported(self):
        return self.kind == 'undef'

    @property
    def image_rel(self):
        return self.kind != 'abs'


class LocalTarget(object):
    imported = False

    def __init__(self, addr, image_rel):
        self.addr = addr
        self.image_rel = image_rel


class OutSection(object):
    def __init__(self, segname, sectname, flags, align_log2, seen):
        self.segname = segname
        self.sectname = sectname
        self.flags = flags
        self.align = align_log2
        self.seen = seen
        self.chunks = []
        self.size = 0
        self.addr = 0
        self.offset = 0
        self.reserved1 = 0
        self.reserved2 = 0
        self.index = 0
        self.data = None

    @property
    def zerofill(self):
        return (self.flags & SECTION_TYPE) in (S_ZEROFILL, S_GB_ZEROFILL, S_THREAD_LOCAL_ZEROFILL)

    def add(self, chunk):
        self.size = align(self.size, 1 << chunk.align)
        chunk.out = self
        chunk.out_off = self.size
        self.size += chunk.size
        self.align = max(self.align, chunk.align)
        self.chunks.append(chunk)


class Segment(object):
    def __init__(self, name, initprot, maxprot):
        self.name = name
        self.initprot = initprot
        self.maxprot = maxprot
        self.sections = []
        self.vmaddr = self.vmsize = self.fileoff = self.filesize = 0


class Options(object):
    def __init__(self):
        self.output = 'a.out'
        self.format = 'classic'
        self.entry = None
        self.dylib = False
        self.install_name = None
        self.current_version = 0x10000
        self.compat_version = 0x10000
        self.libsystem_version = 0x10000
        self.headerpad = 0
        self.image_base = None
        self.pagezero_name = '__PAGEZERO'
        self.pagezero_prot = 0
        self.dylib_files = []
        self.rpaths = []
        self.inputs = []


def build_export_trie(entries):
    class Node(object):
        __slots__ = ('edges', 'terminal', 'offset')

        def __init__(self):
            self.edges = []
            self.terminal = None
            self.offset = 0

    root = Node()
    for name, flags, value in entries:
        node, rest = root, name
        while rest:
            for i, (edge, child) in enumerate(node.edges):
                common = 0
                while common < min(len(edge), len(rest)) and edge[common] == rest[common]:
                    common += 1
                if not common:
                    continue
                if common < len(edge):
                    middle = Node()
                    middle.edges = [(edge[common:], child)]
                    node.edges[i] = (edge[:common], middle)
                    child = middle
                node, rest = child, rest[common:]
                break
            else:
                leaf = Node()
                node.edges.append((rest, leaf))
                node, rest = leaf, b''
        node.terminal = (flags, value)

    nodes = []
    stack = [root]
    while stack:
        node = stack.pop()
        nodes.append(node)
        stack.extend(child for _, child in reversed(node.edges))

    def encode(node):
        out = bytearray()
        if node.terminal:
            info = uleb(node.terminal[0]) + uleb(node.terminal[1])
            out += uleb(len(info)) + info
        else:
            out.append(0)
        out.append(len(node.edges))
        for edge, child in node.edges:
            out += edge + b'\0' + uleb(child.offset)
        return out

    while True:
        offset, changed = 0, False
        for node in nodes:
            if node.offset != offset:
                node.offset, changed = offset, True
            offset += len(encode(node))
        if not changed:
            break
    out = bytearray()
    for node in nodes:
        out += encode(node)
    return bytes(out)


def encode_rebases(entries):
    out = bytearray()
    entries = sorted(set(entries))
    current_type = None
    i = 0
    while i < len(entries):
        seg, offset, kind = entries[i]
        if kind != current_type:
            out.append(REBASE_OPCODE_SET_TYPE_IMM | kind)
            current_type = kind
        count = 1
        while i + count < len(entries) and entries[i + count] == (seg, offset + 4 * count, kind):
            count += 1
        out.append(REBASE_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB | seg)
        out += uleb(offset)
        if count < 16:
            out.append(REBASE_OPCODE_DO_REBASE_IMM_TIMES | count)
        else:
            out.append(REBASE_OPCODE_DO_REBASE_ULEB_TIMES)
            out += uleb(count)
        i += count
    if entries:
        out.append(REBASE_OPCODE_DONE)
    return bytes(out + b'\0' * (align(len(out), 4) - len(out)))


def encode_binds(entries):
    out = bytearray()
    ordinal = name = kind = None
    addend = 0
    for e_ordinal, e_name, e_weak, e_kind, e_addend, seg, offset in sorted(entries):
        if e_ordinal != ordinal:
            if e_ordinal < 16:
                out.append(BIND_OPCODE_SET_DYLIB_ORDINAL_IMM | e_ordinal)
            else:
                out.append(BIND_OPCODE_SET_DYLIB_ORDINAL_ULEB)
                out += uleb(e_ordinal)
            ordinal = e_ordinal
            name = None
        if e_name != name:
            out.append(BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM |
                       (BIND_SYMBOL_FLAGS_WEAK_IMPORT if e_weak else 0))
            out += e_name.encode('latin-1') + b'\0'
            name = e_name
        if e_kind != kind:
            out.append(BIND_OPCODE_SET_TYPE_IMM | e_kind)
            kind = e_kind
        if e_addend != addend:
            out.append(BIND_OPCODE_SET_ADDEND_SLEB)
            out += sleb(e_addend)
            addend = e_addend
        out.append(BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB | seg)
        out += uleb(offset)
        out.append(BIND_OPCODE_DO_BIND)
    if entries:
        out.append(BIND_OPCODE_DONE)
    return bytes(out + b'\0' * (align(len(out), 4) - len(out)))


def encode_weak_binds(entries):
    out = bytearray()
    name = kind = None
    addend = 0
    for e_name, e_kind, e_addend, seg, offset in sorted(entries):
        if e_name != name:
            out.append(BIND_OPCODE_SET_SYMBOL_TRAILING_FLAGS_IMM)
            out += e_name.encode('latin-1') + b'\0'
            name = e_name
        if e_kind != kind:
            out.append(BIND_OPCODE_SET_TYPE_IMM | e_kind)
            kind = e_kind
        if e_addend != addend:
            out.append(BIND_OPCODE_SET_ADDEND_SLEB)
            out += sleb(e_addend)
            addend = e_addend
        out.append(BIND_OPCODE_SET_SEGMENT_AND_OFFSET_ULEB | seg)
        out += uleb(offset)
        out.append(BIND_OPCODE_DO_BIND)
    if entries:
        out.append(BIND_OPCODE_DONE)
    return bytes(out + b'\0' * (align(len(out), 4) - len(out)))


def section_rank(segname, sec):
    if sec.zerofill:
        order = ZEROFILL_ORDER
        base = 1000
    else:
        order = {'__TEXT': TEXT_ORDER, '__DATA': DATA_ORDER, '__IMPORT': IMPORT_ORDER}.get(segname, [])
        base = 0
    if sec.sectname in order:
        return (base + order.index(sec.sectname), 0)
    return (base + 100, sec.seen)


class Linker(object):
    def __init__(self, opts):
        self.opts = opts
        self.classic = opts.format == 'classic'
        self.is_dylib = opts.dylib
        self.entry = opts.entry or ('thread' if self.classic else 'main')
        self.base = opts.image_base if opts.image_base is not None else 0 if self.is_dylib else 0x1000
        self.objects = []
        self.globals = {}
        self.dylibs = [Dylib(LIBSYSTEM, current=opts.libsystem_version)]
        self.rebases = []
        self.import_refs = []
        self.weak_refs = []
        self.weak_slot_sites = set()
        self.warned_text = set()


    def add_dylib(self, dylib):
        for existing in self.dylibs:
            if existing.install_name == dylib.install_name:
                if dylib.exports is not None:
                    existing.exports = (existing.exports or set()) | dylib.exports
                return
        self.dylibs.append(dylib)

    def load_inputs(self):
        for spec in self.opts.dylib_files:
            if '=' in spec:
                name, path = spec.split('=', 1)
            elif ':' in spec:
                name, path = spec.split(':', 1)
            else:
                fail('-dylib_file expects INSTALL_NAME=PATH, got %r' % spec)
            self.add_dylib(load_dylib(path, name))
        for path in self.opts.inputs:
            with open(path, 'rb') as f:
                data = f.read()
            if data.startswith(b'!<arch>\n'):
                fail('%s: static archives are not supported' % path)
            data = i386_slice(data, path)
            filetype = parse_header(data, path)[0]
            if filetype in (MH_DYLIB, MH_DYLIB_STUB):
                self.add_dylib(load_dylib(path))
            elif filetype == MH_OBJECT:
                self.objects.append(ObjectFile(path, data))
            else:
                fail('%s: unsupported file type %d' % (path, filetype))
        starts = any(s.name == 'start' and s.type & N_TYPE == N_SECT for o in self.objects for s in o.symbols)
        if not self.is_dylib and self.entry == 'thread' and not starts:
            self.objects.insert(0, start_object())
        for i, dylib in enumerate(self.dylibs):
            dylib.ordinal = i + 1
        if not [o for o in self.objects if o.path != '<start>']:
            fail('no input object files')


    def glob(self, name):
        g = self.globals.get(name)
        if g is None:
            g = self.globals[name] = Global(name)
        return g

    def resolve_symbols(self):
        for obj in self.objects:
            for sec in obj.sections[1:]:
                sec.dropped = self.is_dropped(sec)
            for sym in obj.symbols:
                if sym.type & N_STAB or not sym.type & N_EXT:
                    continue
                kind = sym.type & N_TYPE
                g = self.glob(sym.name)
                if kind in (N_SECT, N_ABS):
                    if kind == N_SECT and obj.sections[sym.sect].dropped:
                        continue
                    self.define(g, obj, sym, 'def' if kind == N_SECT else 'abs')
                elif kind == N_UNDF and sym.value:
                    if g.kind in ('undef', 'common'):
                        g.kind = 'common'
                        g.common_size = max(g.common_size, sym.value)
                        g.common_align = max(g.common_align, (sym.desc >> 8) & 0xf)
                elif kind == N_UNDF:
                    if not sym.desc & N_WEAK_REF:
                        g.strong_ref = True
                else:
                    fail('%s: unsupported symbol type 0x%x for %s' % (obj.path, sym.type, sym.name))
        specials = ['___dso_handle', '__mh_dylib_header' if self.is_dylib else '__mh_execute_header']
        for name in specials:
            g = self.glob(name)
            if g.kind == 'undef':
                g.kind = 'header'
        if not self.is_dylib:
            main = self.globals.get('_main')
            if main is None or main.kind not in ('def', 'abs'):
                fail('undefined symbol _main')

    def define(self, g, obj, sym, kind):
        weak = bool(sym.desc & N_WEAK_DEF)
        if g.kind in ('def', 'abs'):
            if g.weak_def and not weak:
                pass
            elif weak:
                return
            else:
                fail('duplicate symbol %s in %s and %s' % (g.name, g.obj.path, obj.path))
        g.kind, g.obj, g.sym = kind, obj, sym
        g.weak_def = weak
        g.private = bool(sym.type & N_PEXT)

    def is_dropped(self, sec):
        if sec.segname in ('__LD', '__DWARF') or sec.flags & S_ATTR_DEBUG:
            return True
        if S_THREAD_LOCAL_VARIABLES < sec.type <= S_THREAD_LOCAL_INIT_FUNCTION_POINTERS:
            fail('%s: thread-local sections are not supported' % sec.describe())
        if sec.type in (S_SYMBOL_STUBS, S_LAZY_SYMBOL_POINTERS, S_LAZY_DYLIB_SYMBOL_POINTERS):
            fail('%s: input symbol stubs / lazy pointers are not supported' % sec.describe())
        return False

    def kept_sections(self):
        for obj in self.objects:
            for sec in obj.sections[1:]:
                if not sec.dropped:
                    yield sec

    def scan_references(self):
        self.nl_keys = []
        index = {}
        for sec in self.kept_sections():
            if sec.type == S_NON_LAZY_SYMBOL_POINTERS:
                sec.slots = []
                for j in range(sec.size // 4):
                    if sec.reserved1 + j >= len(sec.obj.indirect):
                        fail('%s: indirect symbol table too short' % sec.describe())
                    ind = sec.obj.indirect[sec.reserved1 + j]
                    if ind & (INDIRECT_SYMBOL_LOCAL | INDIRECT_SYMBOL_ABS):
                        key = ('local', sec, j)
                    else:
                        sym = sec.obj.symbols[ind]
                        if sym.type & N_EXT:
                            key = ('sym', sym.name)
                            self.globals[sym.name].used = True
                        else:
                            key = ('local', sec, j)
                    if key not in index:
                        index[key] = len(self.nl_keys)
                        self.nl_keys.append(key)
                    sec.slots.append(index[key])
                continue
            for r in sec.relocs:
                if r.scattered or not r.extern:
                    continue
                if r.symnum >= len(sec.obj.symbols):
                    fail('%s: bad relocation symbol index %d' % (sec.describe(), r.symnum))
                sym = sec.obj.symbols[r.symnum]
                if not sym.type & N_EXT:
                    continue
                g = self.globals[sym.name]
                g.used = True
                if g.imported and r.pcrel:
                    g.needs_stub = True

    def assign_imports(self):
        self.imports = sorted((g for g in self.globals.values() if g.imported and g.used),
                              key=lambda g: g.name.encode('latin-1'))
        libsystem = self.dylibs[0]
        for g in self.imports:
            for dylib in self.dylibs[1:]:
                if dylib.exports and g.name in dylib.exports:
                    g.ordinal = dylib.ordinal
                    break
            else:
                if libsystem.exports is not None and g.name not in libsystem.exports:
                    fail('undefined symbol %s' % g.name)
                g.ordinal = libsystem.ordinal
        self.stubbed = [g for g in self.imports if g.needs_stub]
        for i, g in enumerate(self.stubbed):
            g.stub_index = i


    def build_sections(self):
        self.outs = {}
        self.out_order = []

        def out_for(segname, sectname, flags, align_log2):
            key = (segname, sectname)
            sec = self.outs.get(key)
            if sec is None:
                sec = self.outs[key] = OutSection(segname, sectname, flags, align_log2, len(self.out_order))
                self.out_order.append(sec)
            return sec

        if self.classic and not any(sec.segname == '__DATA' and sec.sectname == '__dyld' for sec in self.kept_sections()):
            out_for('__DATA', '__dyld', S_REGULAR, 2).add(Chunk('__DATA', '__dyld', S_REGULAR, 2, 8, bytearray(8)))
        for sec in self.kept_sections():
            if sec.type == S_NON_LAZY_SYMBOL_POINTERS:
                continue
            out_for(sec.segname, sec.sectname, sec.flags, sec.align).add(sec)
        for g in sorted(self.globals.values(), key=lambda g: g.name):
            if g.kind == 'common':
                chunk = Chunk('__DATA', '__common', S_ZEROFILL, g.common_align, g.common_size)
                out_for('__DATA', '__common', S_ZEROFILL, g.common_align).add(chunk)
                g.chunk = chunk

        self.nl = self.stubs = self.la = None
        if self.nl_keys:
            seg, name = ('__IMPORT', '__pointers') if self.classic else ('__DATA', '__nl_symbol_ptr')
            self.nl = out_for(seg, name, S_NON_LAZY_SYMBOL_POINTERS, 2)
            self.nl.size = 4 * len(self.nl_keys)
        if self.stubbed:
            if self.classic:
                self.stubs = out_for('__IMPORT', '__jump_table',
                                     S_SYMBOL_STUBS | S_ATTR_SELF_MODIFYING_CODE |
                                     S_ATTR_SOME_INSTRUCTIONS | S_ATTR_PURE_INSTRUCTIONS, 6)
                self.stub_size = 5
            else:
                self.stubs = out_for('__TEXT', '__symbol_stub',
                                     S_SYMBOL_STUBS | S_ATTR_SOME_INSTRUCTIONS | S_ATTR_PURE_INSTRUCTIONS, 1)
                self.stub_size = 6
                self.la = out_for('__DATA', '__la_symbol_ptr', S_LAZY_SYMBOL_POINTERS, 2)
                self.la.size = 4 * len(self.stubbed)
            self.stubs.size = self.stub_size * len(self.stubbed)
            self.stubs.reserved2 = self.stub_size

        segs = {}
        for sec in self.out_order:
            segs.setdefault(sec.segname, []).append(sec)
        names = ['__TEXT', '__DATA'] + [n for n in segs if n not in ('__TEXT', '__DATA', '__IMPORT')] + ['__IMPORT']
        self.segments = []
        if not self.is_dylib:
            if self.base:
                self.segments.append(Segment('__PAGEZERO', self.opts.pagezero_prot, self.opts.pagezero_prot))
        for name in names:
            if name not in segs and name != '__TEXT':
                continue
            seg = Segment(name, {'__TEXT': 5, '__IMPORT': 7}.get(name, 3), 7)
            seg.sections = sorted(segs.get(name, []), key=lambda s: section_rank(name, s))
            self.segments.append(seg)
        self.linkedit = Segment('__LINKEDIT', 1, 7)
        self.segments.append(self.linkedit)
        index = 1
        for seg in self.segments:
            for sec in seg.sections:
                sec.index = index
                index += 1

    def load_command_sizes(self):
        size = 0
        count = 0
        for seg in self.segments:
            size += 56 + 68 * len(seg.sections)
            count += 1
        fixed = [24, 80]
        if not self.classic:
            fixed.append(48)
            fixed.append(16)
        if self.is_dylib:
            fixed.append(24 + len(padded_string(self.opts.install_name)))
        else:
            fixed.append(12 + len(padded_string(DYLD)))
            fixed.append(80 if self.entry == 'thread' else 24)
        for dylib in self.dylibs:
            fixed.append(24 + len(padded_string(dylib.install_name)))
        for path in self.opts.rpaths:
            fixed.append(12 + len(padded_string(path)))
        return count + len(fixed), size + sum(fixed)

    def layout(self):
        self.ncmds, self.sizeofcmds = self.load_command_sizes()
        header_size = 28 + self.sizeofcmds + self.opts.headerpad
        vm = self.base
        fileoff = 0
        for seg in self.segments:
            if seg.name == '__PAGEZERO':
                seg.vmsize = self.base
                continue
            if seg is self.linkedit:
                break
            seg.vmaddr, seg.fileoff = vm, fileoff
            cursor = vm + (header_size if seg.name == '__TEXT' else 0)
            file_end = cursor
            for sec in seg.sections:
                cursor = align(cursor, 1 << sec.align)
                sec.addr = cursor
                cursor += sec.size
                if not sec.zerofill:
                    sec.offset = seg.fileoff + sec.addr - seg.vmaddr
                    file_end = cursor
            seg.vmsize = align(cursor - vm, PAGE)
            seg.filesize = align(file_end - vm, PAGE) if file_end > vm else 0
            vm += seg.vmsize
            fileoff += seg.filesize
        self.linkedit.vmaddr, self.linkedit.fileoff = vm, fileoff
        self.text_seg = [s for s in self.segments if s.name == '__TEXT'][0]

        for g in self.globals.values():
            if g.kind == 'def':
                g.addr = self.map_in(g.obj.sections[g.sym.sect], g.sym.value)
            elif g.kind == 'abs':
                g.addr = g.sym.value
            elif g.kind == 'common':
                g.addr = g.chunk.out.addr + g.chunk.out_off
            elif g.kind == 'header':
                g.addr = self.base

    def segment_of(self, addr):
        for i, seg in enumerate(self.segments):
            if seg.vmaddr <= addr < seg.vmaddr + seg.vmsize:
                return i, seg
        fail('address 0x%x is outside every segment' % addr)


    def map_in(self, sec, addr):
        if sec.dropped:
            fail('%s: reference into a dropped section' % sec.describe())
        if sec.slots is not None:
            j = max(0, min((addr - sec.addr) // 4, len(sec.slots) - 1))
            return self.nl.addr + 4 * sec.slots[j] + (addr - sec.addr - 4 * j)
        return sec.out.addr + sec.out_off + (addr - sec.addr)

    def map_obj(self, obj, addr):
        return self.map_in(obj.section_for(addr), addr)

    def symbol_target(self, obj, symnum):
        if symnum >= len(obj.symbols):
            fail('%s: bad symbol index %d' % (obj.path, symnum))
        sym = obj.symbols[symnum]
        if sym.type & N_EXT:
            return self.globals[sym.name]
        kind = sym.type & N_TYPE
        if kind == N_SECT:
            return LocalTarget(self.map_in(obj.sections[sym.sect], sym.value), True)
        if kind == N_ABS:
            return LocalTarget(sym.value, False)
        fail('%s: relocation against unsupported local symbol %s' % (obj.path, sym.name))

    def stub_addr(self, g):
        if g.stub_index is None:
            fail('internal error: no stub for %s' % g.name)
        return self.stubs.addr + self.stub_size * g.stub_index

    def note_text(self, out, what, quiet=False):
        if out.segname == '__TEXT':
            out.flags |= S_ATTR_LOC_RELOC if what == 'rebase' else S_ATTR_EXT_RELOC
            if not quiet and (out.sectname, what) not in self.warned_text:
                self.warned_text.add((out.sectname, what))
                warn('text relocation (%s) in __TEXT,%s' % (what, out.sectname))
            return True
        return False

    def note_rebase(self, out, site, size, where):
        if not self.is_dylib:
            return
        if size != 4:
            fail('%s: pointer that needs sliding is not 4 bytes' % where)
        self.rebases.append((site, self.note_text(out, 'rebase')))

    def note_import(self, out, site, size, g, addend, where):
        if size != 4:
            fail('%s: reference to imported %s is not 4 bytes' % (where, g.name))
        self.import_refs.append((site, g, addend, self.note_text(out, 'bind')))

    def relocate(self, chunk):
        obj = chunk.obj
        data = chunk.data
        delta = chunk.out.addr + chunk.out_off - chunk.addr
        relocs = chunk.relocs
        i = 0
        while i < len(relocs):
            r = relocs[i]
            i += 1
            where = '%s+0x%x' % (chunk.describe(), r.address)
            if r.length == 3:
                fail('%s: 8-byte relocation' % where)
            size = 1 << r.length
            if data is None or r.address + size > len(data):
                fail('%s: relocation outside section data' % where)
            e = read_int(data, r.address, size)
            site = chunk.addr + r.address + delta
            if chunk.type == S_THREAD_LOCAL_VARIABLES and r.address % 12 == 8 and not r.scattered and not r.pcrel:
                if r.extern:
                    value = e + self.symbol_target(obj, r.symnum).addr
                else:
                    value = self.map_in(obj.sections[r.symnum], e)
                write_int(data, r.address, size, value - self.tlv_start(), where)
                continue
            if r.scattered:
                if r.type in (GENERIC_RELOC_SECTDIFF, GENERIC_RELOC_LOCAL_SECTDIFF):
                    if i >= len(relocs) or relocs[i].type != GENERIC_RELOC_PAIR:
                        fail('%s: SECTDIFF without PAIR' % where)
                    a, b = r.value, relocs[i].value
                    i += 1
                    value = e + (self.map_obj(obj, a) - a) - (self.map_obj(obj, b) - b)
                    if r.pcrel:
                        value -= delta
                elif r.type == GENERIC_RELOC_VANILLA:
                    value = e + self.map_obj(obj, r.value) - r.value
                    if r.pcrel:
                        value -= delta
                    else:
                        self.note_rebase(chunk.out, site, size, where)
                else:
                    fail('%s: unsupported scattered relocation type %d' % (where, r.type))
            elif r.type not in (GENERIC_RELOC_VANILLA, GENERIC_RELOC_TLV):
                fail('%s: unsupported relocation type %d' % (where, r.type))
            elif r.extern:
                target = self.symbol_target(obj, r.symnum)
                if r.type == GENERIC_RELOC_TLV:
                    if target.imported:
                        fail('%s: thread-local variable %s from another image' % (where, target.name))
                    self.tlv_load_to_lea(data, r.address, where)
                    if r.pcrel:
                        value = e + target.addr - (site + size)
                    else:
                        value = e + target.addr
                        self.note_rebase(chunk.out, site, size, where)
                    write_int(data, r.address, size, value, where)
                    continue
                if target.imported:
                    if r.pcrel:
                        value = e + self.stub_addr(target) - delta
                    else:
                        self.note_import(chunk.out, site, size, target, e, where)
                        value = e
                else:
                    value = e + target.addr
                    if r.pcrel:
                        value -= delta
                    elif self.is_weak_target(target) and size == 4:
                        text = self.note_text(chunk.out, 'bind', quiet=True)
                        self.weak_refs.append((site, target, e, text))
                        if self.classic:
                            value = e
                        elif target.image_rel:
                            self.note_rebase(chunk.out, site, size, where)
                    elif target.image_rel:
                        self.note_rebase(chunk.out, site, size, where)
            elif r.symnum == 0:
                value = e - delta if r.pcrel else e
            else:
                if r.symnum >= len(obj.sections):
                    fail('%s: bad section index %d' % (where, r.symnum))
                tsec = obj.sections[r.symnum]
                t = chunk.addr + r.address + size + e if r.pcrel else e
                value = e + self.map_in(tsec, t) - t
                if r.pcrel:
                    value -= delta
                else:
                    self.note_rebase(chunk.out, site, size, where)
            write_int(data, r.address, size, value, where)

    def tlv_load_to_lea(self, data, at, where):
        if at >= 1 and data[at - 1] == 0xa1:
            data[at - 1] = 0xb8
        elif at >= 2 and data[at - 2] == 0x8b and (data[at - 1] & 7) != 4:
            data[at - 2] = 0x8d
        elif at >= 3 and data[at - 3] == 0x8b and (data[at - 2] & 7) == 4:
            data[at - 3] = 0x8d
        else:
            fail('%s: unexpected instruction for a thread-local reference' % where)

    def tlv_start(self):
        starts = [sec.addr for seg in self.segments for sec in seg.sections
                  if (sec.flags & SECTION_TYPE) in (S_THREAD_LOCAL_REGULAR, S_THREAD_LOCAL_ZEROFILL)]
        if not starts:
            fail('thread-local variables without thread-local data')
        return min(starts)

    def is_weak_target(self, target):
        return isinstance(target, Global) and target.weak_def and not target.private and target.kind == 'def'

    def fix_eh_frame(self, chunk):
        """Retarget the pointers inside CIEs and FDEs.

        Object files carry relocations only for some of them: ld64 parses
        __eh_frame itself, so a pc-relative pointer to a local function
        usually has no relocation and must be recomputed from the layout.
        """
        obj = chunk.obj
        data = chunk.data
        delta = chunk.out.addr + chunk.out_off - chunk.addr
        covered = set(r.address for r in chunk.relocs)
        where = chunk.describe()

        def pointer_size(enc):
            fmt = enc & 0x0f
            if fmt in (0x00, 0x03, 0x0b):
                return 4
            if fmt in (0x02, 0x0a):
                return 2
            fail('%s: unsupported eh_frame pointer encoding 0x%x' % (where, enc))

        def fix(offset, enc):
            if enc == 0xff:
                return 0
            size = pointer_size(enc)
            if offset in covered:
                return size
            application = enc & 0x70
            signed = (enc & 0x0f) in (0x0a, 0x0b)
            raw = read_int(data, offset, size)
            if signed and raw >= 1 << (8 * size - 1):
                raw -= 1 << (8 * size)
            field = chunk.addr + offset
            if application == 0x10:
                target = field + raw
                value = self.map_obj(obj, target) - (field + delta)
            elif application == 0x00:
                if raw == 0:
                    return size
                value = self.map_obj(obj, raw)
                self.note_rebase(chunk.out, field + delta, size, where)
            else:
                fail('%s: unsupported eh_frame pointer application 0x%x' % (where, application))
            write_int(data, offset, size, value & ((1 << (8 * size)) - 1), where)
            return size

        cies = {}
        pos = 0
        while pos + 4 <= len(data):
            length = read_int(data, pos, 4)
            if length == 0:
                pos += 4
                continue
            if length == 0xffffffff:
                fail('%s: 64-bit eh_frame records are not supported' % where)
            start = pos + 4
            end = start + length
            ident = read_int(data, start, 4)
            if ident == 0:
                version = data[start + 4]
                p = start + 5
                aug_end = data.index(b'\0', p)
                aug = data[p:aug_end].decode('latin-1')
                p = aug_end + 1
                _, p = read_uleb(data, p)
                while data[p] & 0x80:
                    p += 1
                p += 1
                if version == 1:
                    p += 1
                else:
                    _, p = read_uleb(data, p)
                info = {'fde': 0, 'lsda': 0xff, 'z': aug.startswith('z')}
                if info['z']:
                    _, p = read_uleb(data, p)
                    for ch in aug[1:]:
                        if ch == 'P':
                            enc = data[p]
                            p += 1
                            p += fix(p, enc)
                        elif ch == 'L':
                            info['lsda'] = data[p]
                            p += 1
                        elif ch == 'R':
                            info['fde'] = data[p]
                            p += 1
                cies[pos] = info
            else:
                info = cies.get(start - ident)
                if info is None:
                    fail('%s: FDE at 0x%x refers to an unknown CIE' % (where, pos))
                p = start + 4
                p += fix(p, info['fde'])
                p += pointer_size(info['fde'] & 0x0f)
                if info['z']:
                    aug_length, p = read_uleb(data, p)
                    if aug_length and info['lsda'] != 0xff:
                        fix(p, info['lsda'])
            pos = end

    def pointer_entry(self, sec, j):
        """Value of a local non-lazy pointer: (address, image_relative)."""
        e = struct.unpack_from('<I', sec.data, 4 * j)[0]
        for r in sec.relocs:
            if r.address != 4 * j:
                continue
            if r.scattered:
                return e + self.map_obj(sec.obj, r.value) - r.value, True
            if r.extern:
                target = self.symbol_target(sec.obj, r.symnum)
                if target.imported:
                    fail('%s: local pointer to imported symbol' % sec.describe())
                return e + target.addr, target.image_rel
            if r.symnum:
                return self.map_in(sec.obj.sections[r.symnum], e), True
        return e, False

    def fill_sections(self):
        for seg in self.segments:
            for out in seg.sections:
                if out.zerofill:
                    continue
                fill = b'\x90' if out.flags & S_ATTR_PURE_INSTRUCTIONS else b'\0'
                out.data = bytearray(fill * out.size)
                for chunk in out.chunks:
                    if chunk.obj is not None:
                        self.relocate(chunk)
                        if (chunk.segname, chunk.sectname) == ('__TEXT', '__eh_frame'):
                            self.fix_eh_frame(chunk)
                    out.data[chunk.out_off:chunk.out_off + chunk.size] = chunk.data

        self.nl_indirect = []
        for i, key in enumerate(self.nl_keys):
            site = self.nl.addr + 4 * i
            if key[0] == 'sym':
                g = self.globals[key[1]]
                if g.imported:
                    value = 0
                    self.nl_indirect.append(g)
                    if not self.classic:
                        self.import_refs.append((site, g, 0, False))
                elif self.is_weak_target(g):
                    value = g.addr
                    self.weak_refs.append((site, g, 0, False))
                    self.weak_slot_sites.add(site)
                    if self.classic:
                        self.nl_indirect.append(g)
                    else:
                        self.nl_indirect.append(INDIRECT_SYMBOL_LOCAL)
                        if self.is_dylib:
                            self.rebases.append((site, False))
                else:
                    value = g.addr
                    self.nl_indirect.append(INDIRECT_SYMBOL_LOCAL if g.image_rel else INDIRECT_SYMBOL_ABS)
                    if g.image_rel and self.is_dylib and not self.classic:
                        self.rebases.append((site, False))
            else:
                value, image_rel = self.pointer_entry(key[1], key[2])
                self.nl_indirect.append(INDIRECT_SYMBOL_LOCAL if image_rel else INDIRECT_SYMBOL_ABS)
                if image_rel and self.is_dylib and not self.classic:
                    self.rebases.append((site, False))
            struct.pack_into('<I', self.nl.data, 4 * i, value & 0xffffffff)

        for g in self.stubbed:
            off = self.stub_size * g.stub_index
            if self.classic:
                self.stubs.data[off:off + 5] = b'\xf4' * 5
            else:
                slot = self.la.addr + 4 * g.stub_index
                self.stubs.data[off:off + 6] = b'\xff\x25' + struct.pack('<I', slot)
                if self.is_dylib:
                    self.note_text(self.stubs, 'rebase', quiet=True)
                    self.rebases.append((self.stubs.addr + off + 2, True))
                self.import_refs.append((slot, g, 0, False))


    def build_symtab(self):
        def sect_index(sec):
            return self.nl.index if sec.slots is not None else sec.out.index

        local_syms = []
        for obj in self.objects:
            for sym in obj.symbols:
                if sym.type & N_STAB:
                    continue
                kind = sym.type & N_TYPE
                if kind != N_SECT or obj.sections[sym.sect].dropped:
                    continue
                if sym.type & N_EXT:
                    g = self.globals[sym.name]
                    if not g.private or g.sym is not sym:
                        continue
                    ntype = N_SECT | N_PEXT
                elif not sym.name or sym.name[0] in 'Ll':
                    continue
                else:
                    ntype = N_SECT
                sec = obj.sections[sym.sect]
                local_syms.append((sym.name, ntype, sect_index(sec), 0, self.map_in(sec, sym.value)))

        extdefs = []
        for g in self.globals.values():
            if g.kind == 'def' and not g.private:
                extdefs.append((g.name, N_SECT | N_EXT, sect_index(g.obj.sections[g.sym.sect]),
                                N_WEAK_DEF if g.weak_def else 0, g.addr))
            elif g.kind == 'abs':
                if g.private:
                    local_syms.append((g.name, N_ABS | N_PEXT, 0, 0, g.addr))
                else:
                    extdefs.append((g.name, N_ABS | N_EXT, 0, 0, g.addr))
            elif g.kind == 'common':
                extdefs.append((g.name, N_SECT | N_EXT, g.chunk.out.index, 0, g.addr))
            elif g.kind == 'header' and g.name == '__mh_execute_header':
                extdefs.append((g.name, N_SECT | N_EXT, 1, REFERENCED_DYNAMICALLY, g.addr))
        extdefs.sort(key=lambda s: s[0].encode('latin-1'))

        undefs = []
        for g in self.imports:
            desc = (g.ordinal << 8) | (N_WEAK_REF if not g.strong_ref else 0)
            undefs.append((g.name, N_UNDF | N_EXT, 0, desc, 0))

        self.nlocal, self.nextdef, self.nundef = len(local_syms), len(extdefs), len(undefs)
        all_syms = local_syms + extdefs + undefs
        for i, g in enumerate(self.imports):
            g.symindex = self.nlocal + self.nextdef + i
        for i, entry in enumerate(extdefs):
            self.globals[entry[0]].symindex = self.nlocal + i

        strtab = bytearray(b' \0')
        offsets = {}
        symtab = bytearray()
        for name, ntype, sect, desc, value in all_syms:
            if name not in offsets:
                offsets[name] = len(strtab)
                strtab += name.encode('latin-1') + b'\0'
            symtab += struct.pack('<IBBHI', offsets[name], ntype, sect, desc, value & 0xffffffff)
        strtab += b'\0' * (align(len(strtab), 4) - len(strtab))
        self.symtab, self.strtab, self.nsyms = bytes(symtab), bytes(strtab), len(all_syms)
        self.exports = [(name, ntype, value, bool(desc & N_WEAK_DEF)) for name, ntype, _, desc, value in extdefs]

    def build_indirect(self):
        table = []
        for seg in self.segments:
            for out in seg.sections:
                if out is self.nl:
                    out.reserved1 = len(table)
                    for entry in self.nl_indirect:
                        table.append(entry.symindex if isinstance(entry, Global) else entry)
                elif out is self.stubs or out is self.la:
                    out.reserved1 = len(table)
                    table.extend(g.symindex for g in self.stubbed)
        self.nindirect = len(table)
        self.indirect = struct.pack('<%dI' % len(table), *table)

    def build_linkedit(self):
        self.build_symtab()
        self.build_indirect()
        parts = []
        self.locrel = self.extrel = b''
        self.rebase_info = self.bind_info = self.export_info = self.weak_bind_info = b''
        if self.classic:
            locrel = bytearray()
            for site, _ in sorted(self.rebases):
                value = struct.unpack_from('<I', self.section_data_at(site), 0)[0]
                target = self.section_containing(value) or self.section_containing(site)
                locrel += struct.pack('<II', site, (target.index if target else 0) | (2 << 25))
            extrel = bytearray()
            refs = [(site, g) for site, g, _, _ in self.import_refs]
            refs += [(site, g) for site, g, _, _ in self.weak_refs if site not in self.weak_slot_sites]
            for site, g in sorted(refs, key=lambda x: x[0]):
                extrel += struct.pack('<II', site, g.symindex | (2 << 25) | (1 << 27))
            self.locrel, self.extrel = bytes(locrel), bytes(extrel)
            parts = [('locrel', self.locrel), ('extrel', self.extrel)]
        else:
            rebases = []
            for site, text in self.rebases:
                seg_index, seg = self.segment_of(site)
                rebases.append((seg_index, site - seg.vmaddr,
                                REBASE_TYPE_TEXT_ABSOLUTE32 if text else REBASE_TYPE_POINTER))
            binds = []
            for site, g, addend, text in self.import_refs:
                seg_index, seg = self.segment_of(site)
                binds.append((g.ordinal, g.name, not g.strong_ref,
                              BIND_TYPE_TEXT_ABSOLUTE32 if text else BIND_TYPE_POINTER,
                              addend, seg_index, site - seg.vmaddr))
            exports = []
            for name, ntype, value, weak in sorted(self.exports, key=lambda x: x[0].encode('latin-1')):
                if ntype & N_TYPE == N_ABS:
                    exports.append((name.encode('latin-1'), EXPORT_SYMBOL_FLAGS_KIND_ABSOLUTE, value))
                else:
                    exports.append((name.encode('latin-1'), EXPORT_SYMBOL_FLAGS_KIND_REGULAR |
                                    (EXPORT_SYMBOL_FLAGS_WEAK_DEFINITION if weak else 0),
                                    value - self.text_seg.vmaddr))
            weak_binds = []
            for site, g, addend, text in self.weak_refs:
                seg_index, seg = self.segment_of(site)
                weak_binds.append((g.name, BIND_TYPE_TEXT_ABSOLUTE32 if text else BIND_TYPE_POINTER,
                                   addend, seg_index, site - seg.vmaddr))
            self.rebase_info = encode_rebases(rebases)
            self.bind_info = encode_binds(binds)
            self.weak_bind_info = encode_weak_binds(weak_binds)
            trie = build_export_trie(exports) if exports else b''
            self.export_info = trie + b'\0' * (align(len(trie), 4) - len(trie))
            parts = [('rebase', self.rebase_info), ('bind', self.bind_info), ('weak', self.weak_bind_info),
                     ('export', self.export_info)]
        parts += [('symtab', self.symtab), ('indirect', self.indirect), ('strtab', self.strtab)]
        self.le_offsets = {}
        blob = bytearray()
        for name, content in parts:
            self.le_offsets[name] = self.linkedit.fileoff + len(blob) if content else 0
            blob += content
        self.linkedit_data = bytes(blob)
        self.linkedit.filesize = len(blob)
        self.linkedit.vmsize = align(max(len(blob), 1), PAGE)

    def section_containing(self, addr):
        for seg in self.segments:
            for sec in seg.sections:
                if sec.addr <= addr < sec.addr + sec.size:
                    return sec
        return None

    def section_data_at(self, addr):
        sec = self.section_containing(addr)
        return sec.data[addr - sec.addr:addr - sec.addr + 4]


    def load_commands(self):
        cmds = bytearray()
        for seg in self.segments:
            cmds += struct.pack('<II16sIIIIiiII', LC_SEGMENT, 56 + 68 * len(seg.sections),
                                name16(self.opts.pagezero_name if seg.name == '__PAGEZERO' else seg.name),
                                seg.vmaddr, seg.vmsize, seg.fileoff, seg.filesize,
                                seg.maxprot, seg.initprot, len(seg.sections), 0)
            for sec in seg.sections:
                cmds += struct.pack('<16s16sIIIIIIIII', name16(sec.sectname), name16(sec.segname),
                                    sec.addr, sec.size, 0 if sec.zerofill else sec.offset, sec.align,
                                    0, 0, sec.flags, sec.reserved1, sec.reserved2)

        def dylib_cmd(cmd, name, timestamp, current, compat):
            raw = padded_string(name)
            return struct.pack('<6I', cmd, 24 + len(raw), 24, timestamp, current, compat) + raw

        if self.is_dylib:
            cmds += dylib_cmd(LC_ID_DYLIB, self.opts.install_name, 1,
                              self.opts.current_version, self.opts.compat_version)
        off = self.le_offsets
        if not self.classic:
            cmds += struct.pack('<12I', LC_DYLD_INFO_ONLY, 48,
                                off['rebase'], len(self.rebase_info), off['bind'], len(self.bind_info),
                                off['weak'], len(self.weak_bind_info), 0, 0, off['export'], len(self.export_info))
        cmds += struct.pack('<6I', LC_SYMTAB, 24, off['symtab'], self.nsyms, off['strtab'], len(self.strtab))
        cmds += struct.pack('<20I', LC_DYSYMTAB, 80,
                            0, self.nlocal, self.nlocal, self.nextdef, self.nlocal + self.nextdef, self.nundef,
                            0, 0, 0, 0, 0, 0,
                            off['indirect'], self.nindirect,
                            off.get('extrel', 0), len(self.extrel) // 8,
                            off.get('locrel', 0), len(self.locrel) // 8)
        if not self.classic:
            version = 0x000a0600
            for obj in self.objects:
                if obj.min_version:
                    version = obj.min_version[0]
                    break
            cmds += struct.pack('<4I', LC_VERSION_MIN_MACOSX, 16, version, version)
        if not self.is_dylib:
            raw = padded_string(DYLD)
            cmds += struct.pack('<3I', LC_LOAD_DYLINKER, 12 + len(raw), 12) + raw
            if self.entry == 'thread':
                regs = [0] * x86_THREAD_STATE32_COUNT
                regs[10] = self.globals['start'].addr
                cmds += struct.pack('<4I', LC_UNIXTHREAD, 80, x86_THREAD_STATE32, x86_THREAD_STATE32_COUNT)
                cmds += struct.pack('<16I', *regs)
            else:
                entryoff = self.globals['_main'].addr - self.text_seg.vmaddr
                cmds += struct.pack('<IIQQ', LC_MAIN, 24, entryoff, 0)
        for dylib in self.dylibs:
            cmds += dylib_cmd(LC_LOAD_DYLIB, dylib.install_name, 2, dylib.current, dylib.compat)
        for path in self.opts.rpaths:
            raw = padded_string(path)
            cmds += struct.pack('<3I', LC_RPATH, 12 + len(raw), 12) + raw
        return bytes(cmds)

    def write(self):
        cmds = self.load_commands()
        if len(cmds) != self.sizeofcmds:
            fail('internal error: load command size %d != %d' % (len(cmds), self.sizeofcmds))
        flags = MH_DYLDLINK | MH_TWOLEVEL | MH_NOUNDEFS
        if any(e[3] for e in self.exports):
            flags |= MH_WEAK_DEFINES
        if self.weak_refs:
            flags |= MH_BINDS_TO_WEAK
        if self.is_dylib and not self.classic:
            flags |= MH_NO_REEXPORTED_DYLIBS
        if any((sec.flags & SECTION_TYPE) == S_THREAD_LOCAL_VARIABLES for seg in self.segments for sec in seg.sections):
            flags |= MH_HAS_TLV_DESCRIPTORS
        filetype = MH_DYLIB if self.is_dylib else MH_EXECUTE
        image = bytearray(self.linkedit.fileoff + len(self.linkedit_data))
        image[0:28] = struct.pack('<7I', MH_MAGIC, CPU_TYPE_I386, CPU_SUBTYPE_I386_ALL, filetype,
                                  self.ncmds, len(cmds), flags)
        image[28:28 + len(cmds)] = cmds
        for seg in self.segments:
            for sec in seg.sections:
                if not sec.zerofill:
                    image[sec.offset:sec.offset + sec.size] = sec.data
        image[self.linkedit.fileoff:] = self.linkedit_data
        tmp = self.opts.output + '.tmp%d' % os.getpid()
        with open(tmp, 'wb') as f:
            f.write(image)
        os.chmod(tmp, 0o755)
        os.replace(tmp, self.opts.output)

    def link(self):
        self.load_inputs()
        self.resolve_symbols()
        self.scan_references()
        self.assign_imports()
        self.build_sections()
        self.layout()
        self.fill_sections()
        self.build_linkedit()
        self.write()


def parse_args(argv):
    opts = Options()
    takes_value = {'-o', '--format', '--entry', '-install_name', '-dylib_install_name', '-current_version',
                   '-compatibility_version', '-dylib_file', '-rpath', '-arch', '-libsystem_version', '-headerpad', '-image_base',
                   '-pagezero_name', '-pagezero_prot'}
    i = 0
    while i < len(argv):
        arg = argv[i]
        value = None
        if arg.startswith('--') and '=' in arg:
            arg, value = arg.split('=', 1)
        elif arg in takes_value:
            if i + 1 >= len(argv):
                fail('%s needs an argument' % arg)
            i += 1
            value = argv[i]
        i += 1
        if arg == '-o':
            opts.output = value
        elif arg == '--format':
            if value not in ('classic', 'compressed'):
                fail('--format must be classic or compressed')
            opts.format = value
        elif arg == '--entry':
            if value not in ('thread', 'main'):
                fail('--entry must be thread or main')
            opts.entry = value
        elif arg == '-dylib':
            opts.dylib = True
        elif arg in ('-install_name', '-dylib_install_name'):
            opts.install_name = value
        elif arg == '-current_version':
            opts.current_version = parse_version(value)
        elif arg == '-compatibility_version':
            opts.compat_version = parse_version(value)
        elif arg == '-libsystem_version':
            opts.libsystem_version = parse_version(value)
        elif arg == '-image_base':
            opts.image_base = int(value, 16)
        elif arg == '-pagezero_name':
            opts.pagezero_name = value
        elif arg == '-pagezero_prot':
            opts.pagezero_prot = int(value, 16)
        elif arg == '-headerpad':
            opts.headerpad = int(value, 16)
        elif arg == '-dylib_file':
            opts.dylib_files.append(value)
        elif arg == '-rpath':
            opts.rpaths.append(value)
        elif arg == '-arch':
            if value != 'i386':
                fail('only -arch i386 is supported')
        elif arg in ('-h', '--help'):
            sys.stdout.write(__doc__)
            sys.exit(0)
        elif arg.startswith('-'):
            fail('unknown option %s' % arg)
        else:
            opts.inputs.append(arg)
    if opts.dylib and not opts.install_name:
        opts.install_name = os.path.basename(opts.output)
    if opts.install_name and not opts.dylib:
        fail('-install_name requires -dylib')
    return opts


def main(argv):
    try:
        Linker(parse_args(argv)).link()
    except (LinkError, OSError) as err:
        sys.stderr.write('i386ld: error: %s\n' % err)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
