#!/usr/bin/env python3
"""Build the i386 guest test programs into build/guest/.

Sources in tests/guest/:
  NAME.c          a one-file program
  NAME.m          a one-file Objective-C program (legacy i386 runtime ABI)
  NAME/           a multi-file program built from every NAME/*.c
  libNAME/        a dylib built from every libNAME/*.c
  uses_*          programs (file or directory) linked against libdemo; they
                  get -Itests/guest/libdemo
  NAME.xib        an interface file compiled to build/guest/NAME.nib with ibtool
  app_NAME/       a program run from build/guest/app_NAME.app; its resources.txt
                  becomes Contents/Resources/app_NAME.rsrc, its localized.txt
                  English.lproj/Localized.rsrc, one resource per line:
                  TYPE ID [name]: hex bytes. Each app_NAME/FW.framework/ (sources and a
                  Resources folder) becomes Contents/Frameworks/FW.framework, linked by the app
                  A main.applescript is compiled to Contents/Resources/Scripts/main.scpt
  host_NAME/      a host dylib (arm64 and x86_64) built from every host_NAME/*.c into
                  build/guest/NAME/NAME.dylib, for programs that load a host library
                  through a bridge
  plug_NAME/      i386 dylibs, build/guest/plug_NAME/X.dylib from each plug_NAME/X.c or X.m, for programs that load
                  them; a first line `// needs: Y` links X to Y.dylib, and `// program` makes it the classic program X
  NAME.expected   expected stdout of NAME (every variant prints the same)

A source whose first line is `// sdk: 10.6` compiles against the Mac OS X 10.6 SDK's
headers, which still declare QuickDraw, QuickTime and the rest of the 32-bit-only API with
their 32-bit constant values. The SDK is $S32_SDK_10_6, or else
../32Silicon-corpus/sdks/MacOSX10.6.sdk next to this repository; without it those programs
are skipped.

A C++ program (NAME.cc) uses libstdc++, or libc++ if its first line is `// stdlib: libc++`.

A line `// link: FLAGS` among a one-file program's first three passes FLAGS on to the linker, for
example `-libsystem_version 125.2.11`, the version a program linked with the 10.6 SDK carries.
$SDK in it is that SDK and $RUNTIME the folder of the guest libraries, build/runtime/i386.

Every program is compiled with `clang -target i386-apple-macos10.6 -O1`, once
as PIC (clang's default) and once with -mdynamic-no-pic, and linked by
tools/i386ld.py in both output formats:

  build/guest/NAME.classic          build/guest/NAME.compressed
  build/guest/NAME-nopic.classic    build/guest/NAME-nopic.compressed

Only what changed is built again: build/tests/guests.json remembers the command and the files behind every output.

uses_* programs load @executable_path/libdemo.dylib. build/guest/libdemo.dylib
is the classic dylib, so the top-level uses_*.compressed binaries also
exercise a compressed program loading a classic dylib. For same-format pairs
there is one directory per format:

  build/guest/classic/     libdemo.dylib, NAME, NAME-nopic
  build/guest/compressed/  libdemo.dylib, NAME, NAME-nopic
  build/guest/rpath/classic/, build/guest/rpath/compressed/
                           the same, with libdemo installed as
                           @rpath/libdemo.dylib and the programs linked
                           with -rpath @executable_path

usage: python3 tests/build_guest.py [-v] [--clean] [NAME...]    (only the named programs)
"""

import glob
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'tools'))
from changed import Record, state, together  # noqa: E402

GUEST = os.path.join(ROOT, 'tests', 'guest')
OUT = os.path.join(ROOT, 'build', 'guest')
LINKER = os.path.join(ROOT, 'tools', 'i386ld.py')
CFLAGS = ['-target', 'i386-apple-macos10.6', '-O1', '-Wall', '-D_FORTIFY_SOURCE=0', '-fblocks']
OBJCFLAGS = ['-x', 'objective-c', '-fobjc-runtime=macosx-fragile', '-fobjc-exceptions',
             '-Wno-deprecated-declarations', '-Wno-objc-root-class']
FORMATS = ('classic', 'compressed')
VARIANTS = (('', []), ('-nopic', ['-mdynamic-no-pic']))
SDK_10_6 = os.environ.get('S32_SDK_10_6') or os.path.join(os.path.dirname(ROOT), '32Silicon-corpus', 'sdks',
                                                          'MacOSX10.6.sdk')
DYLIB = 'libdemo'

only = set()
record = Record(os.path.join(ROOT, 'build', 'tests', 'guests.json'))
run = record.run
make = record.make


def wants_sdk(src):
    with open(src, errors='replace') as f:
        return f.readline().strip() == '// sdk: 10.6'


def sdk_flags(src):
    with open(src, errors='replace') as f:
        first = f.readline().strip()
    if first.startswith('// target: '):
        return ['-target', 'i386-apple-macos' + first[len('// target: '):]]
    return ['-isysroot', SDK_10_6] if first == '// sdk: 10.6' else []


def link_flags(src):
    with open(src, errors='replace') as f:
        lines = [f.readline() for _ in range(3)]
    return [flag.replace('$SDK', SDK_10_6).replace('$RUNTIME', RUNTIME).replace('$OUT', OUT) for line in lines if line.startswith('// link: ')
            for flag in line[len('// link: '):].split()]


def unbuildable(sources, label):
    if any(wants_sdk(s) for s in sources) and not os.path.isdir(SDK_10_6):
        print('build_guest: skipping %s (needs the 10.6 SDK, see S32_SDK_10_6)' % label)
        return True
    return False


def compile_sources(sources, objdir, extra):
    os.makedirs(objdir, exist_ok=True)
    objects = []
    for src in sources:
        obj = os.path.join(objdir, os.path.splitext(os.path.basename(src))[0] + '.o')
        language = OBJCFLAGS if src.endswith('.m') else []
        make(['clang'] + CFLAGS + sdk_flags(src) + language + extra + ['-MMD', '-MF', obj + '.d', '-c', src, '-o', obj],
             obj, [src], obj + '.d')
        objects.append(obj)
    return objects


def link(objects, output, fmt, extra=()):
    cmd = [sys.executable, LINKER, '--format', fmt] + list(extra) + objects + ['-o', output]
    make(cmd, output, [LINKER] + [f for f in (w.split('=', 1)[-1] for w in cmd[4:-2]) if os.path.isfile(f)])


RUNTIME = os.path.join(ROOT, 'build', 'runtime', 'i386')
STDCXX = os.path.join(ROOT, 'vendor', 'libstdcxx', 'include', 'c++', '4.2.1')
CXXFLAGS = ['-x', 'c++', '-nostdinc++', '-I' + STDCXX, '-I' + os.path.join(STDCXX, 'backward'),
            '-idirafter', os.path.join(ROOT, 'vendor', 'llvm', 'libcxxabi', 'include'),
            '-fexceptions', '-femit-dwarf-unwind=always']
LIBCXXFLAGS = ['-target', 'i386-apple-macos10.7', '-x', 'c++', '-std=c++14', '-nostdinc++', '-Wno-everything',
               '-I' + os.path.join(ROOT, 'vendor', 'llvm', 'libcxx', 'include'), '-fexceptions',
               '-femit-dwarf-unwind=always', '-fvisibility-inlines-hidden']
RUNTIME_LIBS = ('libstdc++.6.dylib', 'libgcc_s.1.dylib')
LIBCXX_LIBS = ('libc++.1.dylib', 'libc++abi.dylib', 'libgcc_s.1.dylib')


def wants_libcxx(src):
    with open(src, errors='replace') as f:
        return f.readline().strip() == '// stdlib: libc++'


def runtime_link_flags(libraries):
    flags = []
    for name in libraries:
        flags += ['-dylib_file', '/usr/lib/%s=%s' % (name, os.path.join(RUNTIME, name))]
    return flags


def build_cxx(count):
    sources = sorted(glob.glob(os.path.join(GUEST, '*.cc')))
    if not sources:
        return count
    if not all(os.path.exists(os.path.join(RUNTIME, n)) for n in RUNTIME_LIBS + LIBCXX_LIBS) or not os.path.isdir(STDCXX):
        print('build_guest: skipping C++ programs (run tools/build_runtime.py first)')
        return count
    def one(src):
        name = os.path.basename(src)[:-3]
        if only and name not in only or unbuildable([src], name):
            return 0
        obj = os.path.join(OUT, 'obj', name, name + '.o')
        make(['clang'] + CFLAGS + sdk_flags(src) + (LIBCXXFLAGS if wants_libcxx(src) else CXXFLAGS) +
             ['-MMD', '-MF', obj + '.d', '-c', src, '-o', obj], obj, [src], obj + '.d')
        for fmt in FORMATS:
            link([obj], os.path.join(OUT, '%s.%s' % (name, fmt)), fmt,
                 runtime_link_flags(LIBCXX_LIBS if wants_libcxx(src) else RUNTIME_LIBS))
        return len(FORMATS)

    return count + sum(together(one, sources))


def find_programs():
    programs = []
    for path in sorted(glob.glob(os.path.join(GUEST, '*'))):
        name = os.path.basename(path)
        if path.endswith('.c') or path.endswith('.m'):
            programs.append((name[:-2], [path]))
        elif os.path.isdir(path) and not name.startswith(('lib', 'app_', 'host_', 'plug_')):
            sources = sorted(glob.glob(os.path.join(path, '*.c')))
            if sources:
                programs.append((name, sources))
    return [p for p in programs if not only or p[0] in only]


def resource_file(spec):
    entries = []
    for line in open(spec):
        if not line.strip():
            continue
        head, data = line.split(':', 1)
        parts = head.split(None, 2)
        entries.append((parts[0].encode('mac_roman').ljust(4), int(parts[1]),
                        parts[2].encode('mac_roman') if len(parts) > 2 else None, bytes.fromhex(data.replace(' ', ''))))
    data, names, offsets = b'', b'', []
    for _, _, name, body in entries:
        offsets.append((len(data), len(names) if name else -1))
        data += len(body).to_bytes(4, 'big') + body
        if name:
            names += bytes([len(name)]) + name
    types = sorted({e[0] for e in entries})
    type_list = (len(types) - 1).to_bytes(2, 'big', signed=True)
    references = b''
    reference_base = 2 + 8 * len(types)
    for kind in types:
        members = [k for k, e in enumerate(entries) if e[0] == kind]
        type_list += kind + (len(members) - 1).to_bytes(2, 'big', signed=True) + \
            (reference_base + len(references)).to_bytes(2, 'big')
        for k in members:
            data_offset, name_offset = offsets[k]
            references += entries[k][1].to_bytes(2, 'big', signed=True) + name_offset.to_bytes(2, 'big', signed=True) + \
                data_offset.to_bytes(4, 'big') + bytes(4)
    body = type_list + references
    map_size = 28 + len(body) + len(names)
    header = (256).to_bytes(4, 'big') + (256 + len(data)).to_bytes(4, 'big') + len(data).to_bytes(4, 'big') + \
        map_size.to_bytes(4, 'big')
    resource_map = header + bytes(8) + (28).to_bytes(2, 'big') + (28 + len(body)).to_bytes(2, 'big') + body + names
    return header + bytes(240) + data + resource_map


def build_apps(count):
    def one(path):
        path = path.rstrip('/')
        name = os.path.basename(path)
        if only and name not in only:
            return 0
        bundle = os.path.join(OUT, name + '.app', 'Contents')
        sources = sorted(glob.glob(os.path.join(path, '*.c')) + glob.glob(os.path.join(path, '*.m')))
        if unbuildable(sources, name):
            return 0
        objects = compile_sources(sources, os.path.join(OUT, 'obj', name), [])
        frameworks = [build_framework(f, bundle, name) for f in sorted(glob.glob(os.path.join(path, '*.framework')))]
        link(objects + frameworks, os.path.join(bundle, 'MacOS', name), 'classic')
        os.makedirs(os.path.join(bundle, 'Resources'), exist_ok=True)
        extra = os.path.join(path, 'info.txt')
        more = open(extra).read().strip() if os.path.exists(extra) else ''
        with open(os.path.join(bundle, 'Info.plist'), 'w') as f:
            f.write('<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict>'
                    '<key>CFBundleExecutable</key><string>%s</string>'
                    '<key>CFBundleIdentifier</key><string>com.example.s32.%s</string>%s</dict></plist>\n' % (name, name, more))
        for spec, made in (('resources.txt', name + '.rsrc'), ('localized.txt', 'English.lproj/Localized.rsrc')):
            spec, made = os.path.join(path, spec), os.path.join(bundle, 'Resources', made)
            if os.path.exists(spec):
                os.makedirs(os.path.dirname(made), exist_ok=True)
                with open(made, 'wb') as f:
                    f.write(resource_file(spec))
        if os.path.exists(os.path.join(path, 'main.applescript')):
            os.makedirs(os.path.join(bundle, 'Resources', 'Scripts'), exist_ok=True)
            script, source = os.path.join(bundle, 'Resources', 'Scripts', 'main.scpt'), os.path.join(path, 'main.applescript')
            make(['osacompile', '-o', script, source], script, [source])
        for nib in glob.glob(os.path.join(path, '*.nib')):
            shutil.copytree(nib, os.path.join(bundle, 'Resources', os.path.basename(nib)), dirs_exist_ok=True)
        return 1

    return count + sum(together(one, sorted(glob.glob(os.path.join(GUEST, 'app_*', '')))))


def build_framework(source, bundle, app):
    name = os.path.basename(source)[:-len('.framework')]
    root = os.path.join(bundle, 'Frameworks', name + '.framework')
    version = os.path.join(root, 'Versions', 'A')
    sources = sorted(glob.glob(os.path.join(source, '*.c')) + glob.glob(os.path.join(source, '*.m')))
    objects = compile_sources(sources, os.path.join(OUT, 'obj', app, name), [])
    install = '@executable_path/../Frameworks/%s.framework/Versions/A/%s' % (name, name)
    link(objects, os.path.join(version, name), 'classic', ['-dylib', '-install_name', install])
    resources = os.path.join(version, 'Resources')
    if os.path.isdir(os.path.join(source, 'Resources')):
        shutil.copytree(os.path.join(source, 'Resources'), resources, dirs_exist_ok=True)
    os.makedirs(resources, exist_ok=True)
    with open(os.path.join(resources, 'Info.plist'), 'w') as f:
        f.write('<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict>'
                '<key>CFBundleExecutable</key><string>%s</string>'
                '<key>CFBundleIdentifier</key><string>com.example.s32.%s</string>'
                '<key>CFBundlePackageType</key><string>FMWK</string></dict></plist>\n' % (name, name))
    for link_path, target in ((os.path.join(root, 'Versions', 'Current'), 'A'),
                              (os.path.join(root, name), 'Versions/Current/' + name),
                              (os.path.join(root, 'Resources'), 'Versions/Current/Resources')):
        if os.path.islink(link_path):
            os.unlink(link_path)
        os.symlink(target, link_path)
    return os.path.join(version, name)


def build_host_libraries():
    count = 0
    for path in sorted(glob.glob(os.path.join(GUEST, 'host_*', ''))):
        name = os.path.basename(path.rstrip('/'))[len('host_'):]
        output = os.path.join(OUT, name, name + '.dylib')
        sources = sorted(glob.glob(os.path.join(path, '*.c')))
        make(['clang', '-arch', 'arm64', '-arch', 'x86_64', '-dynamiclib', '-O1', '-Wall', '-Wno-unused-parameter',
              '-lobjc', '-o', output] + sources, output, sources + glob.glob(os.path.join(path, '*.h')))
        count += 1
    return count


def build_plugs():
    count = 0
    for folder in sorted(glob.glob(os.path.join(GUEST, 'plug_*', ''))):
        name = os.path.basename(folder.rstrip('/')).replace('plug_bin', 'bin')
        for src in sorted(glob.glob(os.path.join(folder, '*.c')) + glob.glob(os.path.join(folder, '*.m'))):
            plug = os.path.splitext(os.path.basename(src))[0]
            objects = compile_sources([src], os.path.join(OUT, 'obj', name), [])
            first = open(src).readline().split()
            if first == ['//', 'program']:
                link(objects, os.path.join(OUT, name, plug), 'classic', link_flags(src))
                count += 1
                continue
            needs = [os.path.join(OUT, name, first[2] + '.dylib')] if first[:2] == ['//', 'needs:'] else []
            place = first[2] if first[:2] == ['//', 'install:'] else '@loader_path'
            link(objects + needs, os.path.join(OUT, name, plug + '.dylib'), 'compressed',
                 ['-dylib', '-install_name', '%s/%s.dylib' % (place, plug)] + link_flags(src))
            count += 1
    return count


def build_dylib():
    sources = sorted(glob.glob(os.path.join(GUEST, DYLIB, '*.c')))
    objects = compile_sources(sources, os.path.join(OUT, 'obj', DYLIB), [])
    built = {}
    for fmt in FORMATS:
        for install, outdir in (('@executable_path', os.path.join(OUT, fmt)),
                                ('@rpath', os.path.join(OUT, 'rpath', fmt))):
            path = os.path.join(outdir, DYLIB + '.dylib')
            link(objects, path, fmt, ['-dylib', '-install_name', '%s/%s.dylib' % (install, DYLIB)])
            built[(fmt, install)] = path
    first, copy = built[('classic', '@executable_path')], os.path.join(OUT, DYLIB + '.dylib')
    if not os.path.exists(copy) or open(first, 'rb').read() != open(copy, 'rb').read():
        shutil.copyfile(first, copy)
    return built


def main(argv):
    record.verbose = '-v' in argv
    only.update(a for a in argv if not a.startswith('-'))
    if '--clean' in argv and os.path.isdir(OUT):
        shutil.rmtree(OUT)
    os.makedirs(OUT, exist_ok=True)
    dylibs = build_dylib()
    hosts = build_host_libraries()
    build_plugs()

    def one(program):
        name, sources = program
        if unbuildable(sources, name):
            return 0
        uses_dylib = name.startswith('uses_')
        includes = ['-I' + os.path.join(GUEST, DYLIB)] if uses_dylib else []
        for suffix, flags in VARIANTS:
            objects = compile_sources(sources, os.path.join(OUT, 'obj', name + suffix), includes + flags)
            for fmt in FORMATS:
                if not uses_dylib:
                    link(objects, os.path.join(OUT, '%s%s.%s' % (name, suffix, fmt)), fmt, link_flags(sources[0]))
                    continue
                link(objects + [os.path.join(OUT, DYLIB + '.dylib')],
                     os.path.join(OUT, '%s%s.%s' % (name, suffix, fmt)), fmt)
                link(objects + [dylibs[(fmt, '@executable_path')]],
                     os.path.join(OUT, fmt, name + suffix), fmt)
                link(objects + [dylibs[(fmt, '@rpath')]],
                     os.path.join(OUT, 'rpath', fmt, name + suffix), fmt, ['-rpath', '@executable_path'])
        return len(VARIANTS) * len(FORMATS) * (3 if uses_dylib else 1)

    def nib(xib):
        output = os.path.join(OUT, os.path.basename(xib)[:-4] + '.nib')
        if record.fresh(output, 'nib'):
            return
        before = state([xib])
        with tempfile.TemporaryDirectory() as folder:
            run(['xcrun', 'ibtool', '--minimum-deployment-target', '10.6', '--compile', folder + '/a.nib', xib])
            shutil.copyfile(folder + '/a.nib/keyedobjects.nib', output)
        record.note(output, 'nib', before)

    try:
        count = sum(together(one, find_programs()))
        together(nib, sorted(glob.glob(os.path.join(GUEST, '*.xib'))))
        count = build_cxx(count)
        count = build_apps(count)
    finally:
        record.save()
    print('build_guest: linked %d programs, %d dylibs and %d host dylibs into %s' % (count, len(dylibs), hosts, OUT))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
