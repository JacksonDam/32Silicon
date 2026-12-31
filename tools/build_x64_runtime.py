#!/usr/bin/env python3
"""Build what a 64-bit Intel program needs in Intel code: libunwind, libc++abi, libc++, libstdc++, libffi and
libx64system, the functions that only the system for Intel has (src/x64/intel and LLVM's compiler-rt).

macOS has them for Apple silicon only, with other layouts (std::string) and for other registers (the unwinder). The
sources are LLVM's and Apple's open-source releases (tools/fetch_runtime_sources.py); the results go to
build/runtime/x86_64, where x64silicon looks for a library of the system before it asks macOS.
"""
import argparse
import glob
import os
import re
import subprocess
import sys

from changed import Record, together

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VENDOR = os.path.join(ROOT, 'vendor')
LLVM = os.path.join(VENDOR, 'llvm-22')
FFI = os.path.join(VENDOR, 'libffi')
STDCXX = os.path.join(VENDOR, 'libstdcxx')
OUT = os.path.join(ROOT, 'build', 'runtime')
OBJECTS = os.path.join(OUT, 'obj', 'x86_64')
HEADERS = os.path.join(OBJECTS, 'include')
record = Record(os.path.join(OUT, 'made_x86_64.json'))

SITE = {'_LIBCPP_ABI_VERSION': '1', '_LIBCPP_ABI_NAMESPACE': '__1', '_LIBCPP_HAS_THREADS': 1, '_LIBCPP_HAS_MONOTONIC_CLOCK': 1, '_LIBCPP_HAS_TERMINAL': 1,
        '_LIBCPP_HAS_THREAD_API_PTHREAD': 1, '_LIBCPP_HAS_FILESYSTEM': 1, '_LIBCPP_HAS_RANDOM_DEVICE': 1, '_LIBCPP_HAS_LOCALIZATION': 1,
        '_LIBCPP_HAS_UNICODE': 1, '_LIBCPP_HAS_WIDE_CHARACTERS': 1, '_LIBCPP_PSTL_BACKEND_LIBDISPATCH': '',
        '_LIBCPP_HARDENING_MODE_DEFAULT': '2', '_LIBCPP_ASSERTION_SEMANTIC_DEFAULT': '2'}


def write(path, text):
    if not os.path.exists(path) or open(path).read() != text:
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w') as f:
            f.write(text)


def site_headers():
    """What LLVM's own build makes of its settings."""
    with open(os.path.join(LLVM, 'libcxx', 'include', '__config_site.in')) as f:
        text = f.read()
    text = re.sub(r'#cmakedefine01 (\w+)', lambda m: '#define %s %d' % (m.group(1), SITE.get(m.group(1), 0)), text)
    text = re.sub(r'#cmakedefine (\w+).*', lambda m: '#define %s %s' % (m.group(1), SITE[m.group(1)]) if m.group(1) in SITE else '', text)
    write(os.path.join(HEADERS, '__config_site'), re.sub(r'(?m)^@\w+@$', '', text))
    with open(os.path.join(LLVM, 'libcxx', 'vendor', 'llvm', 'default_assertion_handler.in')) as f:
        write(os.path.join(HEADERS, '__assertion_handler'), f.read())


    with open(os.path.join(FFI, 'include', 'ffi.h.in')) as f:
        text = f.read()
    for name, value in {'VERSION': '3', 'TARGET': 'X86_64', 'HAVE_LONG_DOUBLE': '1', 'FFI_VERSION_STRING': '3', 'FFI_VERSION_NUMBER': '30803', 'FFI_EXEC_TRAMPOLINE_TABLE': '0'}.items():
        text = text.replace('@%s@' % name, value)
    write(os.path.join(HEADERS, 'ffi', 'ffi.h'), text)
    write(os.path.join(HEADERS, 'ffi', 'fficonfig.h'), '''#define HAVE_ALLOCA_H 1
#define HAVE_AS_CFI_PSEUDO_OP 1
#define HAVE_AS_X86_PCREL 1
#define HAVE_HIDDEN_VISIBILITY_ATTRIBUTE 1
#define HAVE_LONG_DOUBLE 1
#define HAVE_MEMCPY 1
#define HAVE_MMAP 1
#define HAVE_MMAP_ANON 1
#define HAVE_MKOSTEMP 1
#define HAVE_INTTYPES_H 1
#define HAVE_STDINT_H 1
#define FFI_MMAP_EXEC_WRIT 1
#define EH_FRAME_FLAGS "aw"
#define SIZEOF_DOUBLE 8
#define SIZEOF_LONG_DOUBLE 16
#define SIZEOF_SIZE_T 8
#define STDC_HEADERS 1
#ifdef LIBFFI_ASM
#define FFI_HIDDEN(name) .private_extern name
#else
#define FFI_HIDDEN __attribute__((visibility("hidden")))
#endif
''')


def exceptions(sysroot):
    """macOS looks for catch_exception_raise among its libraries only, so the program needs its exc_server in Intel code."""
    output = os.path.join(HEADERS, 'exc_server.c')
    source = os.path.join(sysroot, 'usr', 'include', 'mach', 'exc.defs')
    os.makedirs(HEADERS, exist_ok=True)
    record.make(['xcrun', 'mig', '-arch', 'x86_64', '-user', os.devnull, '-header', os.devnull, '-server', output, '-sheader', os.path.join(HEADERS, 'exc_server.h'), source], output, [source])


def helpers():
    """LLVM's helpers for the compiler, without those for types that macOS has not"""
    folder = os.path.join(LLVM, 'compiler-rt', 'lib', 'builtins')
    others = r'(tf|tc|bf|hf|hc)\d?(\W|[a-z]{2}\W)|^(apple|atomic|aarch|arm|cpu|crt|emutls|enable|eprintf|gcc|clear|os_|trampoline|fp_mode|udivmodti4|divmod)'
    found = [p for p in sorted(glob.glob(os.path.join(folder, '*.c'))) if not re.search(others, os.path.basename(p))]
    return found + [os.path.join(folder, 'udivmodti4.c')]


def libraries():
    cxx, abi, unwind = (os.path.join(LLVM, n) for n in ('libcxx', 'libcxxabi', 'libunwind'))
    llvm = ['-nostdinc++', '-std=c++26', '-fvisibility-inlines-hidden', '-isystem', HEADERS, '-I' + os.path.join(cxx, 'include'), '-I' + os.path.join(abi, 'include'),
            '-I' + os.path.join(cxx, 'src'), '-D_LIBCPP_BUILDING_LIBRARY', '-D_LIBCPP_DISABLE_DEPRECATION_WARNINGS']
    return [
        {'name': 'libunwind.dylib', 'install': '/usr/lib/libunwind.dylib',
         'sources': [os.path.join(unwind, 'src', n) for n in ('libunwind.cpp', 'Unwind-sjlj.c', 'UnwindLevel1.c', 'UnwindLevel1-gcc-ext.c',
                                                              'UnwindRegistersRestore.S', 'UnwindRegistersSave.S')],
         'flags': ['-I' + os.path.join(unwind, 'include'), '-D_LIBUNWIND_IS_NATIVE_ONLY', '-funwind-tables'],
         'cxxflags': ['-std=c++17', '-fno-exceptions', '-fno-rtti', '-nostdinc++', '-isystem', HEADERS, '-I' + os.path.join(cxx, 'include')], 'link': []},
        {'name': 'libc++abi.dylib', 'install': '/usr/lib/libc++abi.dylib',
         'sources': [p for p in sorted(glob.glob(os.path.join(abi, 'src', '*.cpp'))) if not p.endswith('noexception.cpp')],
         'flags': ['-I' + os.path.join(unwind, 'include')], 'cxxflags': llvm + ['-D_LIBCXXABI_BUILDING_LIBRARY', '-fstrict-aliasing'], 'link': ['libunwind.dylib']},
        {'name': 'libc++.1.dylib', 'install': '/usr/lib/libc++.1.dylib',
         'sources': [p for part in ('*.cpp', 'filesystem/*.cpp', 'ryu/*.cpp', 'pstl/libdispatch.cpp') for p in sorted(glob.glob(os.path.join(cxx, 'src', part)))
                     if os.path.basename(p) != 'new.cpp'],
         'flags': [], 'cxxflags': llvm + ['-DLIBCXX_BUILDING_LIBCXXABI', '-DLIBC_NAMESPACE=__llvm_libc_common_utils', '-I' + os.path.join(LLVM, 'libc')],
         'link': ['libc++abi.dylib', 'libunwind.dylib']},
        {'name': 'libstdc++.6.dylib', 'install': '/usr/lib/libstdc++.6.dylib', 'sources': sorted(glob.glob(os.path.join(STDCXX, 'src', '*.cc'))),
         'flags': ['-I' + os.path.join(STDCXX, 'include', 'c++', '4.2.1'), '-I' + os.path.join(STDCXX, 'include', 'c++', '4.2.1', 'backward'),
                   '-idirafter', os.path.join(abi, 'include'), '-DBUILDING_LIBSTDCXX'],
         'cxxflags': ['-nostdinc++', '-std=gnu++98', '-fno-implicit-templates'], 'link': ['libc++abi.dylib', 'libunwind.dylib']},
        {'name': 'libffi.dylib', 'install': '/usr/lib/libffi.dylib',
         'sources': [os.path.join(FFI, 'src', n) for n in ('prep_cif.c', 'types.c', 'raw_api.c', 'closures.c', 'tramp.c', 'x86/ffi64.c', 'x86/ffiw64.c',
                                                           'x86/unix64.S', 'x86/win64.S')],
         'flags': ['-I' + os.path.join(HEADERS, 'ffi'), '-I' + os.path.join(FFI, 'include'), '-I' + os.path.join(FFI, 'src', 'x86')], 'cxxflags': [], 'link': []},
        {'name': 'libx64system.dylib', 'install': '/usr/lib/libx64system.dylib', 'sources': sorted(glob.glob(os.path.join(ROOT, 'src', 'x64', 'intel', '*.c'))) + helpers(),
         'flags': ['-fno-builtin', '-I' + HEADERS, '-I' + os.path.join(LLVM, 'compiler-rt', 'lib', 'builtins')], 'cxxflags': [], 'link': [], 'missing': ['_closedir$NOCANCEL']},
    ]


def compile_one(job):
    library, source, sysroot = job
    kind = os.path.relpath(source, VENDOR).replace('../', '').replace('/', '_')
    obj = os.path.join(OBJECTS, library['name'], kind + '.o')
    cxx = source.endswith(('.cc', '.cpp'))
    command = (['clang', '-target', 'x86_64-apple-macos11.0', '-isysroot', sysroot, '-O2', '-fexceptions', '-DNDEBUG', '-w', '-ffile-prefix-map=%s/=' % ROOT] +
               library['flags'] + (library['cxxflags'] if cxx else []) + ['-MMD', '-MF', obj + '.d', '-c', source, '-o', obj])
    record.make(command, obj, [source], obj + '.d')
    return obj


def link(library, objects, sysroot):
    folder = os.path.join(OUT, 'x86_64')
    output = os.path.join(folder, library['name'])
    dependencies = [os.path.join(folder, name) for name in library['link']]
    again = [arg for path in dependencies if path.endswith('c++abi.dylib') for arg in ['-Wl,-reexport_library,' + path]]
    plain = [path for path in dependencies if not path.endswith('c++abi.dylib')]
    command = ['clang', '-target', 'x86_64-apple-macos11.0', '-isysroot', sysroot, '-dynamiclib', '-nostdlib++', '-install_name', library['install'],
               '-current_version', '7.9' if 'stdc' in library['name'] else '27.0' if 'ffi' in library['name'] else '1.0', '-Wl,-x'] + [f for name in library.get('missing', []) for f in ('-Wl,-U,' + name, '-Wl,-not_for_dyld_shared_cache')] + objects + plain + again + ['-o', output]
    if record.make(command, output, objects + dependencies):
        print('  %s (%d objects)' % (os.path.relpath(output, ROOT), len(objects)))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('-j', '--jobs', type=int, default=os.cpu_count() or 4)
    parser.add_argument('-v', '--verbose', action='store_true')
    options = parser.parse_args()
    if not all(os.path.isdir(p) for p in (os.path.join(LLVM, 'compiler-rt'), STDCXX, FFI)):
        subprocess.run([sys.executable, os.path.join(ROOT, 'tools', 'fetch_runtime_sources.py')], check=True)
    record.verbose = options.verbose
    sysroot = os.path.realpath(subprocess.run(['xcrun', '--show-sdk-path'], capture_output=True, text=True, check=True).stdout.strip())
    os.makedirs(os.path.join(OUT, 'x86_64'), exist_ok=True)
    site_headers()
    exceptions(sysroot)
    chosen = libraries()
    jobs = [(l, s, sysroot) for l in chosen for s in l['sources']]
    try:
        objects = {}
        for job, obj in zip(jobs, together(compile_one, jobs, options.jobs)):
            objects.setdefault(job[0]['name'], []).append(obj)
        for library in chosen:
            link(library, objects[library['name']], sysroot)
    finally:
        record.save()
    return 0


if __name__ == '__main__':
    sys.exit(main())
