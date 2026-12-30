#!/usr/bin/env python3
"""Generate src/bridge/gl_generated.h from the macOS SDK's OpenGL headers.

Every prototype in OpenGL/gl.h, glext.h and glu.h whose arguments and result
can be converted mechanically becomes a bridge: each i386 argument word is
turned into the host type (GLdouble and 64-bit integers take two words,
pointers go through gp(), pointers the GL may read as buffer-object offsets go
through the gl_*_ptr() helpers in gl.c) and the result is returned in eax or
st0. Functions whose arguments hold pointers to pointers, callbacks, or that
return pointers are left to gl.c, which also overrides some generated ones.
Only names the host's OpenGL.framework exports for both x86_64 and arm64 are
emitted, according to the SDK's .tbd stubs.

The same run maps each slot of a CGL context's GLIFunctionDispatch table to
its gl* entry point, from gliDispatch.h (slot order) and CGLMacro.h (which
member each gl* name calls), for guests built with <OpenGL/CGLMacro.h>.

usage: python3 tools/gen_gl_bridges.py [--sdk PATH] [--check]
"""

import argparse
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
OUTPUT = ROOT / 'src' / 'bridge' / 'gl_generated.h'

WORD_TYPES = {
    'GLenum', 'GLboolean', 'GLbitfield', 'GLbyte', 'GLshort', 'GLint', 'GLsizei', 'GLubyte',
    'GLushort', 'GLuint', 'GLchar', 'GLcharARB', 'GLhalf', 'GLhalfARB', 'GLhalfNV', 'GLfixed',
    'GLclampx', 'GLclampi',
}
POINTER_SIZED = {'GLintptr', 'GLsizeiptr', 'GLintptrARB', 'GLsizeiptrARB'}
FLOAT_TYPES = {'GLfloat', 'GLclampf'}
DOUBLE_TYPES = {'GLdouble', 'GLclampd'}
INT64_TYPES = {'GLint64', 'GLuint64', 'GLint64EXT', 'GLuint64EXT'}
GLU_OPAQUE = {'GLUnurbs', 'GLUquadric', 'GLUtesselator', 'GLUnurbsObj', 'GLUquadricObj',
              'GLUtesselatorObj', 'GLUtriangulatorObj'}
DATA_TYPES = WORD_TYPES | POINTER_SIZED | FLOAT_TYPES | DOUBLE_TYPES | INT64_TYPES | {'GLvoid', 'void', 'char'}

ARRAY_POINTER = re.compile(r'^gl(Vertex|Normal|Color|SecondaryColor|Index|TexCoord|EdgeFlag|FogCoord|'
                           r'VertexAttrib|VertexAttribI|VertexWeight|Weight|MatrixIndex|PointSize)Pointer[A-Z]*$')
UNPACK = re.compile(r'^gl(TexImage[123]D|TexSubImage[123]D|DrawPixels|Bitmap|PolygonStipple|'
                    r'CompressedTex(Sub)?Image[123]D|ColorTable|ColorSubTable|ConvolutionFilter[12]D|'
                    r'SeparableFilter2D|PixelMap(fv|uiv|usv))(EXT|ARB|SGI)?$')
PACK = re.compile(r'^gl(ReadPixels|GetTexImage|GetCompressedTexImage|GetPolygonStipple|GetColorTable|'
                  r'GetConvolutionFilter|GetSeparableFilter|GetHistogram|GetMinmax|GetPixelMap(fv|uiv|usv))'
                  r'(EXT|ARB|SGI)?$')
ELEMENT = re.compile(r'^gl(Draw(Range)?Elements(Instanced)?(BaseVertex)?|ElementPointer)[A-Z]*$')


def sdk_path(explicit):
    if explicit:
        return pathlib.Path(explicit)
    out = subprocess.run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], capture_output=True, text=True,
                         check=True).stdout.strip()
    return pathlib.Path(out)


def tbd_exports(paths):
    """Symbols exported for both x86_64-macos and an arm64 macOS target."""
    have = {'x86': set(), 'arm': set()}
    for path in paths:
        if not path.exists():
            continue
        text = path.read_text()
        section = text.split('exports:', 1)[1] if 'exports:' in text else ''
        section = re.split(r'\n[a-z-]+:', '\n' + section.split('\n...')[0])[0]
        for block in re.split(r'\n\s+- targets:', section):
            targets_match = re.match(r'\s*\[([^\]]*)\]', block)
            if not targets_match:
                continue
            targets = targets_match.group(1)
            names = set()
            for symbols in re.findall(r'symbols:\s*\[([^\]]*)\]', block):
                names.update(s.strip().strip("'") for s in symbols.split(','))
            if 'x86_64-macos' in targets:
                have['x86'] |= names
            if re.search(r'arm64e?-macos', targets):
                have['arm'] |= names
    return have['x86'] & have['arm']


PROTOTYPE = re.compile(r'^extern\s+([^;(]+?)\s*\b(glu?[A-Z]\w*)\s*\(([^;]*?)\)\s*;', re.M)


class Param:
    def __init__(self, text):
        text = text.strip()
        self.text = text
        self.array = '[' in text
        text = re.sub(r'\[[^\]]*\]', '', text)
        self.stars = text.count('*') + (1 if self.array else 0)
        tokens = re.findall(r'\w+', text.replace('*', ' '))
        tokens = [t for t in tokens if t != 'const']
        self.callback = '(' in text
        if len(tokens) >= 2:
            self.name = tokens[-1]
            self.base = tokens[-2]
        else:
            self.name = None
            self.base = tokens[0] if tokens else ''
        if self.base == 'unsigned':
            self.base = 'GLuint'


def strip_attributes(text):
    out = []
    i = 0
    while True:
        j = text.find('__attribute__', i)
        if j < 0:
            out.append(text[i:])
            return ''.join(out)
        out.append(text[i:j])
        k = text.index('(', j)
        depth = 0
        while True:
            if text[k] == '(':
                depth += 1
            elif text[k] == ')':
                depth -= 1
                if depth == 0:
                    break
            k += 1
        i = k + 1


RAW_PROTOTYPE = re.compile(r'^extern\s+([^;(]+?)\s*\b(glu?[A-Z]\w*)\s*\(([^;]*?)\)\s*(OPENGL_\w+\s*\([^;]*\))?\s*;',
                           re.M)


def parse_raw(headers):
    found = {}
    for header in headers:
        for match in RAW_PROTOTYPE.finditer(header.read_text()):
            found.setdefault(match.group(2), (match.group(1).strip(), match.group(3).strip()))
    return found


def parse_headers(sdk, source='#include <OpenGL/gl.h>\n#include <OpenGL/glext.h>\n#include <OpenGL/glu.h>\n'):
    """Prototypes the compiler sees: the headers guard extensions with #if."""
    text = subprocess.run(['xcrun', 'clang', '-isysroot', str(sdk), '-E', '-P', '-DGL_SILENCE_DEPRECATION',
                           '-x', 'c', '-'], input=source, capture_output=True, text=True, check=True).stdout
    text = strip_attributes(text)
    found = {}
    for match in PROTOTYPE.finditer(text):
        result, name, params = match.group(1), match.group(2), match.group(3)
        if name not in found:
            found[name] = (result.strip(), params.strip())
    return found


def classify_pointer(function, param):
    if param.base in ('GLhandleARB', 'GLsync') or param.base in GLU_OPAQUE and param.stars > 1:
        return None
    if param.base not in DATA_TYPES and param.base not in GLU_OPAQUE:
        return None
    if ARRAY_POINTER.match(function) and function != 'glElementPointerAPPLE':
        return 'gl_array_ptr'
    if function == 'glInterleavedArrays':
        return 'gl_array_ptr'
    if ELEMENT.match(function) and param.name in ('indices', 'pointer'):
        return 'gl_element_ptr'
    if UNPACK.match(function):
        return 'gl_unpack_ptr'
    if PACK.match(function):
        return 'gl_pack_ptr'
    return 'gp'


def convert(function, params):
    """Return (argument expressions, words used) or None if not mechanical."""
    exprs = []
    word = 0
    for p in params:
        if p.callback:
            return None
        if p.stars == 0:
            if p.base in WORD_TYPES:
                exprs.append('(%s)A(c, %d)' % (p.base, word))
                word += 1
            elif p.base in POINTER_SIZED:
                exprs.append('(%s)(int32_t)A(c, %d)' % (p.base, word))
                word += 1
            elif p.base in FLOAT_TYPES:
                exprs.append('AF(c, %d)' % word)
                word += 1
            elif p.base in DOUBLE_TYPES:
                exprs.append('AD(c, %d)' % word)
                word += 2
            elif p.base in INT64_TYPES:
                exprs.append('(%s)AQ(c, %d)' % (p.base, word))
                word += 2
            elif p.base == 'GLhandleARB':
                exprs.append('(GLhandleARB)(uintptr_t)A(c, %d)' % word)
                word += 1
            elif p.base == 'GLsync':
                exprs.append('(GLsync)handle_host(A(c, %d))' % word)
                word += 1
            else:
                return None
        elif p.stars == 1 and p.base in GLU_OPAQUE:
            exprs.append('(%s *)handle_host(A(c, %d))' % (p.base, word))
            word += 1
        elif p.stars == 1:
            helper = classify_pointer(function, p)
            if not helper:
                return None
            exprs.append('%s(A(c, %d))' % (helper, word))
            word += 1
        else:
            return None
    return exprs, word


def result_code(result, call):
    plain = result.replace('const', '').strip()
    if plain == 'void':
        return '%s;' % call
    if plain in WORD_TYPES:
        return 'R32(c, (uint32_t)%s);' % call
    if plain in POINTER_SIZED:
        return 'R32(c, (uint32_t)%s);' % call
    if plain in FLOAT_TYPES or plain in DOUBLE_TYPES:
        return 'RD(c, %s);' % call
    if plain in INT64_TYPES:
        return 'R64(c, (uint64_t)%s);' % call
    if plain == 'GLhandleARB':
        return 'R32(c, (uint32_t)(uintptr_t)%s);' % call
    if plain == 'GLsync':
        return 'R32(c, handle_for_opaque(%s));' % call
    base = plain.replace('*', '').strip()
    if base in GLU_OPAQUE and plain.count('*') == 1:
        return 'R32(c, handle_for_opaque(%s));' % call
    return None


def signature(prototype):
    result, params = prototype
    types = [] if params in ('', 'void', 'GLvoid') else [(Param(p).base, Param(p).stars) for p in params.split(',')]
    return result.replace('const', '').split(), types


def dispatch_table(headers_dir, emitted):
    text = (headers_dir / 'gliDispatch.h').read_text()
    body = text[text.index('typedef struct __GLIFunctionDispatchRec'):]
    body = body[:body.index('} GLIFunctionDispatch')]
    members = re.findall(r'\(\*\s*(\w+)\s*\)\s*\(', body)
    macros = (headers_dir / 'CGLMacro.h').read_text().replace('\\\n', ' ')
    candidates = {}
    for match in re.finditer(r'#define\s+(gl\w+)\s*\([^)]*\)\s*\(\*\([^)]*\)->disp\.(\w+)\)', macros):
        candidates.setdefault(match.group(2), []).append(match.group(1))
    names = []
    for member in members:
        options = candidates.get(member, [])
        chosen = next((n for n in options if n in emitted), options[0] if options else None)
        names.append(chosen)
    return names


def generate(sdk):
    framework = sdk / 'System/Library/Frameworks/OpenGL.framework'
    headers_dir = framework / 'Headers'
    exports = tbd_exports([framework / 'Versions/A/OpenGL.tbd',
                           framework / 'Versions/A/Libraries/libGL.tbd',
                           framework / 'Versions/A/Libraries/libGLU.tbd'])
    prototypes = parse_headers(sdk)
    core_only = {name: proto for name, proto in
                 parse_headers(sdk, '#include <OpenGL/gl3.h>\n#include <OpenGL/gl3ext.h>\n').items()
                 if name not in prototypes}
    prototypes.update(core_only)
    emitted = []
    skipped = []
    unexported = []
    for name in sorted(prototypes):
        result, param_text = prototypes[name]
        if '_' + name not in exports:
            unexported.append(name)
            continue
        params = [] if param_text in ('', 'void', 'GLvoid') else [Param(p) for p in param_text.split(',')]
        converted = convert(name, params)
        code = None
        if converted:
            exprs, _ = converted
            call = '%s(%s)' % (name, ', '.join(exprs))
            code = result_code(result, call)
        if not code:
            skipped.append(name)
            continue
        if name.startswith('gluDelete') and params and params[0].base in GLU_OPAQUE:
            code = 'handle_detach(A(c, 0)); ' + code + ' handle_drop(A(c, 0));'
        if name == 'glDeleteSync':
            code = 'handle_detach(A(c, 0)); ' + code + ' handle_drop(A(c, 0));'
        emitted.append((name, code))
    emitted_names = {n for n, _ in emitted}
    aliases = []
    raw = parse_raw([headers_dir / 'gl.h', headers_dir / 'glext.h'])
    for name in sorted(set(raw) - set(prototypes)):
        prototypes[name] = raw[name]
        unexported.append(name)
    for name in unexported:
        core = re.sub(r'(EXT|ARB|SGI)$', '', name)
        if core != name and core in emitted_names and signature(prototypes[name]) == signature(prototypes[core]):
            aliases.append((name, core))
    dispatch = dispatch_table(headers_dir, emitted_names | set(prototypes))

    lines = [
        '/* Generated by tools/gen_gl_bridges.py from the SDK\'s OpenGL headers; do not edit. */',
        '',
    ]
    for name, _ in emitted:
        if name in core_only:
            lines.append('extern %s %s(%s);' % (core_only[name][0], name, core_only[name][1]))
    lines.append('')
    for name, code in emitted:
        lines.append('BRIDGE(g_%s) { %s }' % (name, code))
    lines.append('')
    lines.append('static const struct bridge_def gl_generated_defs[] = {')
    for name, _ in emitted:
        lines.append('    BFN("_%s", g_%s),' % (name, name))
    for name, core in aliases:
        lines.append('    BFN("_%s", g_%s),' % (name, core))
    lines.append('};')
    lines.append('')
    lines.append('/* Not mechanical (pointer results, pointers to pointers, callbacks); see gl.c:')
    for chunk in range(0, len(skipped), 6):
        lines.append(' *   ' + ' '.join(skipped[chunk:chunk + 6]))
    lines.append(' */')
    lines.append('')
    lines.append('enum { GL_DISPATCH_SLOTS = %d };' % len(dispatch))
    lines.append('')
    lines.append('static const char *const gl_dispatch_names[GL_DISPATCH_SLOTS] = {')
    for index, name in enumerate(dispatch):
        if name:
            lines.append('    [%d] = "_%s",' % (index, name))
    lines.append('};')
    lines.append('')
    return '\n'.join(lines), len(emitted), skipped, unexported, dispatch


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--sdk')
    parser.add_argument('--check', action='store_true', help='fail if the checked-in file is stale')
    options = parser.parse_args()
    text, count, skipped, unexported, dispatch = generate(sdk_path(options.sdk))
    if options.check:
        if not OUTPUT.exists() or OUTPUT.read_text() != text:
            sys.exit('%s is stale; rerun tools/gen_gl_bridges.py' % OUTPUT)
        return 0
    OUTPUT.write_text(text)
    print('%s: %d bridges, %d left to gl.c, %d not exported by the host, %d dispatch slots (%d named)' %
          (OUTPUT.relative_to(ROOT), count, len(skipped), len(unexported), len(dispatch),
           sum(1 for n in dispatch if n)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
