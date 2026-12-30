#!/usr/bin/env python3
"""Generate src/mgl/api.h and src/mgl/bridges_generated.h.

api.h declares every mgl_gl* entry point defined in src/mgl. bridges_generated.h
copies each bridge of src/bridge/gl_generated.h whose GL function src/mgl
implements, calling mgl_glX instead of Apple's glX and resolving buffer-offset
pointers against mgl's own bindings. Functions with hand-written bridges in
src/mgl/bridges.m are skipped.

usage: python3 tools/gen_mgl_bridges.py [--check]
"""

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
MGL = ROOT / 'src' / 'mgl'
GENERATED = ROOT / 'src' / 'bridge' / 'gl_generated.h'

DEFINITION = re.compile(r'^(?!static)([A-Za-z_][\w \*]*?\**)\s*\b(mgl_gl\w+)\(([^)]*)\)\s*\n?\{', re.M)
UNIFORM_V = re.compile(r'^UNIFORM_V\((\w+), (\w+), \d+, \d+\)', re.M)
UNIFORM_M = re.compile(r'^UNIFORM_M\((\w+), \d+, \d+\)', re.M)
PROGRAM_UNIFORM_M = re.compile(r'^PROGRAM_UNIFORM_M\((\w+), \d+, \d+\)', re.M)
BRIDGE = re.compile(r'^BRIDGE\(g_(gl\w+)\) \{(.*)\}$', re.M)
HANDWRITTEN = re.compile(r'^BRIDGE\(h_(gl\w+)\)', re.M)
NO_SYNC = re.compile(r'^gl(Begin|End|Vertex[234]|Color[34]|SecondaryColor3|Normal3|TexCoord[1-4]|MultiTexCoord[1-4]|'
                     r'FogCoord|EdgeFlag|Index[sifd]|ArrayElement|VertexAttrib[1-4]|GetError)(?![A-Z][a-z])|'
                     r'^gl(BindTexture|Enable|Disable|BlendFunc|ActiveTexture(ARB)?|TexEnv[fi]v?)$')
JOINS = ('glDrawArrays', 'glDrawElements', 'glDrawRangeElements', 'glMultiDrawArrays')
HELPERS = {'gl_array_ptr(': 'mgl_array_ptr(', 'gl_element_ptr(': 'mgl_element_ptr(',
           'gl_pack_ptr(': 'mgl_pack_ptr(', 'gl_unpack_ptr(': 'mgl_unpack_ptr('}
NEVER_DEFER = {'glFlush', 'glFinish', 'glFlushRenderAPPLE', 'glFinishRenderAPPLE', 'glFinishFenceAPPLE',
               'glFinishObjectAPPLE', 'glPopClientAttrib'}
BIND_HOOKS = {'glBindBuffer': 'mgl_w_note_buffer(A(c, 0), A(c, 1));', 'glBindBufferARB': 'mgl_w_note_buffer(A(c, 0), A(c, 1));',
              'glBindVertexArray': 'mgl_w_note_vao(A(c, 0));', 'glBindVertexArrayAPPLE': 'mgl_w_note_vao(A(c, 0));',
              'glEnableVertexAttribArray': 'mgl_w_note_enable(A(c, 0), 1);',
              'glEnableVertexAttribArrayARB': 'mgl_w_note_enable(A(c, 0), 1);',
              'glDisableVertexAttribArray': 'mgl_w_note_enable(A(c, 0), 0);',
              'glDisableVertexAttribArrayARB': 'mgl_w_note_enable(A(c, 0), 0);'}
for _f in ('glEnableClientState', 'glDisableClientState'):
    BIND_HOOKS[_f] = 'mgl_w_note_client_state(A(c, 0), %d);' % (_f == 'glEnableClientState')
for _f in ('glBindBufferBase', 'glBindBufferBaseEXT', 'glBindBufferRange'):
    BIND_HOOKS[_f] = 'mgl_w_note_indexed(A(c, 0), A(c, 1), A(c, 2));'
BIND_HOOKS['glBufferParameteriAPPLE'] = 'mgl_w_note_serial(A(c, 0), A(c, 1), A(c, 2));'
BIND_HOOKS['glPixelStorei'] = 'mgl_w_note_store(A(c, 0), (int32_t)A(c, 1));'
BIND_HOOKS['glPixelStoref'] = 'mgl_w_note_store(A(c, 0), (int32_t)AF(c, 1));'
BIND_HOOKS['glClientActiveTexture'] = 'mgl_w_note_client_unit(A(c, 0));'
BIND_HOOKS['glClientActiveTextureARB'] = 'mgl_w_note_client_unit(A(c, 0));'
# calls that use a texture's picture, which another context of the group may have updated just now
USES = re.compile(r'^gl(Tex(Image|SubImage|Parameter|Storage|Buffer)|CompressedTex|GetTexImage|GetCompressedTexImage|GenerateMipmap|'
                  r'TextureBarrier|BindTexture|BindFramebuffer|FramebufferTexture|BlitFramebuffer|Copy(?!BufferSubData)|ReadPixels|'
                  r'Begin$|End$|Draw(Arrays|Elements|RangeElements|Pixels)|MultiDraw|Rect[dfis]|Bitmap|EvalMesh|CallList|Accum$|'
                  r'Clear($|Buffer)|(Push|Pop)Attrib$)')
# calls whose pixels the queue can take along, with the arguments for mgl_w_texels: width, height, format, type, pixels
TEXELS = {'glTexSubImage2D': (4, 5, 6, 7, 8)}
POINTER_INDEX = {'glVertexAttribPointer': 'A(c, 0)', 'glVertexAttribPointerARB': 'A(c, 0)', 'glVertexAttribIPointer': 'A(c, 0)',
                 'glVertexPointer': 'MGL_W_FIXED', 'glNormalPointer': 'MGL_W_FIXED + 2', 'glColorPointer': 'MGL_W_FIXED + 3',
                 'glSecondaryColorPointer': 'MGL_W_FIXED + 4', 'glSecondaryColorPointerEXT': 'MGL_W_FIXED + 4',
                 'glFogCoordPointer': 'MGL_W_FIXED + 5', 'glFogCoordPointerEXT': 'MGL_W_FIXED + 5',
                 'glTexCoordPointer': 'mgl_w_texcoord_index()'}


def pointer_sizes():
    sizes = {}
    for n in '1234':
        for t, b in (('f', 4), ('i', 4), ('ui', 4)):
            sizes['glUniform%s%sv' % (n, t)] = 'A(c, 1) * %d' % (int(n) * b)
            sizes['glUniform%s%svARB' % (n, t)] = 'A(c, 1) * %d' % (int(n) * b)
            sizes['glProgramUniform%s%sv' % (n, t)] = 'A(c, 2) * %d' % (int(n) * b)
            sizes['glProgramUniform%s%svEXT' % (n, t)] = 'A(c, 2) * %d' % (int(n) * b)
    for m in ('2', '3', '4', '2x3', '3x2', '2x4', '4x2', '3x4', '4x3'):
        r, c = (m.split('x') + [m])[:2] if 'x' in m else (m, m)
        k = int(r) * int(c) * 4
        sizes['glUniformMatrix%sfv' % m] = 'A(c, 1) * %d' % k
        sizes['glUniformMatrix%sfvARB' % m] = 'A(c, 1) * %d' % k
        sizes['glProgramUniformMatrix%sfv' % m] = 'A(c, 2) * %d' % k
        sizes['glProgramUniformMatrix%sfvEXT' % m] = 'A(c, 2) * %d' % k
    for f in ('glProgramLocalParameters4fvEXT', 'glProgramEnvParameters4fvEXT'):
        sizes[f] = 'A(c, 2) * 16'
    for f in ('glProgramLocalParameter4fvARB', 'glProgramEnvParameter4fvARB', 'glProgramNamedParameter4fvNV'):
        sizes[f] = '16'
    for f in ('glProgramLocalParameter4dvARB', 'glProgramEnvParameter4dvARB'):
        sizes[f] = '32'
    for n in '1234':
        sizes['glVertexAttrib%sfv' % n] = str(int(n) * 4)
        sizes['glVertexAttrib%sfvARB' % n] = str(int(n) * 4)
        sizes['glVertexAttrib%sdv' % n] = str(int(n) * 8)
        sizes['glTexCoord%sfv' % n] = str(int(n) * 4)
        sizes['glMultiTexCoord%sfv' % n] = str(int(n) * 4)
        sizes['glMultiTexCoord%sfvARB' % n] = str(int(n) * 4)
    for f, k in (('glVertex2fv', 8), ('glVertex3fv', 12), ('glVertex4fv', 16), ('glColor3fv', 12), ('glColor4fv', 16),
                 ('glColor4ubv', 4), ('glColor3ubv', 3), ('glNormal3fv', 12), ('glSecondaryColor3fv', 12),
                 ('glFogCoordfv', 4), ('glLoadMatrixf', 64), ('glMultMatrixf', 64), ('glLoadMatrixd', 128),
                 ('glMultMatrixd', 128), ('glLoadTransposeMatrixf', 64), ('glMultTransposeMatrixf', 64),
                 ('glMaterialfv', 16), ('glMaterialiv', 16), ('glLightfv', 16), ('glLightiv', 16), ('glLightModelfv', 16),
                 ('glLightModeliv', 16), ('glFogfv', 16), ('glFogiv', 16), ('glTexEnvfv', 16), ('glTexEnviv', 16),
                 ('glTexParameterfv', 16), ('glTexParameteriv', 16), ('glSamplerParameterfv', 16),
                 ('glSamplerParameteriv', 16), ('glClipPlane', 32), ('glTexGenfv', 16), ('glTexGeniv', 16),
                 ('glTexGendv', 32), ('glPointParameterfv', 12), ('glPointParameteriv', 12)):
        sizes[f] = str(k)
    sizes['glBufferSubData'] = sizes['glBufferSubDataARB'] = 'A(c, 2)'
    for t in ('fv', 'iv', 'uiv'):
        sizes['glClearBuffer' + t] = 'A(c, 0) == 0x1800 ? 16 : 4'
    sizes['glDrawBuffers'] = 'A(c, 0) * 4'
    sizes['glDrawBuffersARB'] = 'A(c, 0) * 4'
    return sizes


POINTER_SIZES = pointer_sizes()
ARG = re.compile(r'\bA(F|D)?\(c, (\d+)\)')


def deferral(name, call):
    if name in NEVER_DEFER or 'R(' in call or 'R32(' in call or 'R64(' in call or 'RF(' in call or 'RD(' in call:
        return None
    nargs = 0
    for kind, index in ARG.findall(call):
        nargs = max(nargs, int(index) + (2 if kind == 'D' else 1))
    pointers = re.findall(r'gp\(A\(c, (\d+)\)\)', call)
    replay = call
    data, size, cond = 'NULL', '0', ''
    if pointers:
        if len(pointers) != 1 or name not in POINTER_SIZES:
            return None
        replay = call.replace('gp(A(c, %s))' % pointers[0], '(void *)data')
        data, size = 'gp(A(c, %s))' % pointers[0], POINTER_SIZES[name]
        cond = ' && A(c, %s)' % pointers[0]
    if name.startswith(('glDraw', 'glMultiDraw')):
        cond += ' && mgl_w_draw_ok()'
    unpack = re.findall(r'mgl_unpack_ptr\(A\(c, (\d+)\)\)', call)
    if unpack:
        cond += ' && mgl_w_unpack_ok(%s)' % ' | '.join('A(c, %s)' % k for k in unpack)
    if 'mgl_pack_ptr(' in call:
        cond += ' && mgl_w_pack_ok()'
    if 'mgl_element_ptr(' in call:
        cond += ' && mgl_w_elements_ok()'
    arrays = re.findall(r'mgl_array_ptr\(A\(c, (\d+)\)\)', call)
    if arrays:
        index = POINTER_INDEX.get(name, '~0u')
        cond += ' && mgl_w_array_ok(%s, A(c, %s))' % (index, arrays[0])
    return nargs, replay, data, size, cond


def definitions():
    found = {}
    for path in sorted(MGL.glob('*.m')) + sorted(MGL.glob('*.c')):
        text = path.read_text()
        for ret, name, params in DEFINITION.findall(text):
            found[name] = '%s %s(%s);' % (' '.join(ret.split()), name, ' '.join(params.split()))
        for suffix, ctype in UNIFORM_V.findall(text):
            found['mgl_glUniform%sv' % suffix] = 'void mgl_glUniform%sv(GLint location, GLsizei count, const %s *v);' % (suffix, ctype)
            found['mgl_glProgramUniform%sv' % suffix] = (
                'void mgl_glProgramUniform%sv(GLuint program, GLint location, GLsizei count, const %s *v);' % (suffix, ctype))
        for suffix in UNIFORM_M.findall(text):
            found['mgl_glUniformMatrix%sfv' % suffix] = (
                'void mgl_glUniformMatrix%sfv(GLint location, GLsizei count, GLboolean transpose, const GLfloat *v);' % suffix)
        for suffix in PROGRAM_UNIFORM_M.findall(text):
            found['mgl_glProgramUniformMatrix%sfv' % suffix] = (
                'void mgl_glProgramUniformMatrix%sfv(GLuint program, GLint location, GLsizei count, GLboolean transpose, '
                'const GLfloat *v);' % suffix)
    return found


def main():
    check = '--check' in sys.argv[1:]
    defs = definitions()
    handwritten = set(HANDWRITTEN.findall((MGL / 'bridges.m').read_text()))
    api = ['/* Generated by tools/gen_mgl_bridges.py; do not edit. */', '#ifndef S32_MGL_API_H', '#define S32_MGL_API_H', '']
    api += [defs[name] for name in sorted(defs)]
    api += ['', '#endif', '']
    bridges = ['/* Generated by tools/gen_mgl_bridges.py from src/bridge/gl_generated.h; do not edit. */', '']
    table = []
    for name, body in BRIDGE.findall(GENERATED.read_text()):
        if 'mgl_' + name not in defs or name in handwritten:
            continue
        call = re.sub(r'\b%s\(' % re.escape(name), 'mgl_%s(' % name, body, count=1)
        for old, new in HELPERS.items():
            call = call.replace(old, new)
        if not NO_SYNC.match(name):
            call = (' mgl_draw_sync();' if name in JOINS else ' mgl_imm_sync();') + call
        plan = deferral(name, call)
        if plan:
            nargs, replay, data, size, cond = plan
            hook = BIND_HOOKS.get(name, '')
            others = 'mgl_w_others(mgl_current); ' if USES.match(name) else ''
            bridges.append('static void d_%s(struct gcall *c, const void *data) {%s}' % (name, replay))
            on, with_ctx = 'mgl_w_on()' + cond, 'ctx' + cond
            carry = carry_leaf = ''
            if name in TEXELS:
                source = TEXELS[name][-1]
                bridges.append('static void t_%s(struct gcall *c, const void *data) {%s}' % (name, replay.replace('mgl_unpack_ptr(A(c, %d))' % source, 'data')))
                put = '{ size_t size = mgl_w_texels(%s, ' + ', '.join('A(c, %d)' % k for k in TEXELS[name]) + '); if (size) { %s; mgl_w_updated(%s); return%s; } } '
                carry = 'if (mgl_w_on()) ' + put % ('mgl_current', 'mgl_w_put(t_%s, c, %d, gp(A(c, %d)), size)' % (name, nargs, source), 'mgl_current', '')
                carry_leaf = 'if (ctx) ' + put % ('ctx', 'mgl_w_put_in(ctx, t_%s, c, %d, gp(A(c, %d)), size)' % (name, nargs, source), 'ctx', ' 0')
            bridges.append('BRIDGE(m_%s) { %s%sif (%s) { %smgl_w_put(d_%s, c, %d, %s, (size_t)(%s)); return; }%s}' %
                           (name, others, carry, on, hook, name, nargs, data, size, call))
            bridges.append('static uint32_t l_%s(const uint32_t *a) { LEAF_CALL %s%sif (%s) { %smgl_w_put_in(ctx, d_%s, c, %d, %s, (size_t)(%s)); '
                           'return 0; } LEAF_ELSE("_%s") }' % (name, others.replace('mgl_current', 'ctx'), carry_leaf, with_ctx, hook, name, nargs, data, size, name))
        else:
            bridges.append('BRIDGE(m_%s) {%s}' % (name, call))
        table.append('    {"_%s", m_%s, %d, %s},' % (name, name, 1 if plan else 0, 'l_' + name if plan else 'NULL'))
    bridges += ['', 'static const struct mgl_bridge mgl_generated[] = {'] + table + ['};', '']
    outputs = {MGL / 'api.h': '\n'.join(api), MGL / 'bridges_generated.h': '\n'.join(bridges)}
    stale = False
    for path, text in outputs.items():
        if path.exists() and path.read_text() == text:
            continue
        stale = True
        if not check:
            path.write_text(text)
    if check and stale:
        print('src/mgl bridges are out of date; run python3 tools/gen_mgl_bridges.py', file=sys.stderr)
        return 1
    print('%d entry points, %d generated bridges' % (len(defs), len(table)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
