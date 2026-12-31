#!/usr/bin/env python3
"""Build build/32Silicon.app for this Mac's processor, or with --universal for both (arm64 for macOS 11+, x86_64 for 10.15+).

The Command Line Tools for Apple silicon have no Swift libraries for x86_64, so --universal needs Xcode there.
"""
import argparse
import hashlib
import os
import plistlib
import shutil
import subprocess
import sys

import changed  # noqa: F401, keeps the search paths of the environment out

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
TARGETS = {'arm64': 'arm64-apple-macos11.0', 'x86_64': 'x86_64-apple-macos10.15'}
LICENCES = {
    'LICENSE.md': '32Silicon.md',
    'THIRD-PARTY.md': 'Other software.md',
    'vendor/glslang/LICENSE.txt': 'glslang.txt',
    'vendor/SPIRV-Cross/LICENSE': 'SPIRV-Cross.txt',
    'vendor/FFmpeg/COPYING.LGPLv2.1': 'FFmpeg.txt',
    'vendor/FFmpeg/COPYING.GPLv2': 'libstdcxx.txt',
    'vendor/llvm/libcxx/LICENSE.TXT': 'libc++ and libc++abi.txt',
    'build/runtime/i386/Python2.3-licence.txt': 'Python.txt',
    'build/runtime/i386/Python2.7-licence.txt': 'Python 2.7.txt',
    'build/runtime/i386/OpenSSL-licence.txt': 'OpenSSL.txt',
    'build/runtime/i386/libxml2-licence.txt': 'libxml2.txt',
}
ONLY_64_BIT = {
    'vendor/llvm-22/LICENSE.TXT': 'LLVM.txt',
    'vendor/libffi/LICENSE': 'libffi.txt',
}


def run(*command, **kwargs):
    subprocess.run(command, check=True, **kwargs)


def stamp(info, folder, program, libraries, sources):
    """The version, and a line that is another one for every other runtime or patcher: with it the app knows what is out of date."""
    digest = hashlib.sha256()
    for path in [*sources, os.path.join(folder, program),
                 *(os.path.join(folder, libraries, name) for name in sorted(os.listdir(os.path.join(folder, libraries))))]:
        with open(path, 'rb') as f:
            digest.update(os.path.basename(path).encode() + b'\0' + hashlib.sha256(f.read()).digest())
    with open(info, 'rb') as f:
        version = plistlib.load(f)['CFBundleShortVersionString']
    with open(os.path.join(folder, libraries, 'Version'), 'w') as f:
        f.write('%s\n%s\n' % (version, digest.hexdigest()[:16]))


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--universal', action='store_true', help='build for Apple silicon and Intel')
    parser.add_argument('--arch', choices=TARGETS, help='build for this processor only')
    options = parser.parse_args()
    apple = subprocess.run(['sysctl', '-n', 'hw.optional.arm64'], capture_output=True, text=True).stdout.strip() == '1'
    archs = list(TARGETS) if options.universal else [options.arch or ('arm64' if apple else 'x86_64')]
    os.chdir(ROOT)
    os.environ['PATH'] = '/usr/bin:/bin:/usr/sbin:/sbin:' + os.environ.get('PATH', '')  # not Homebrew's libtool and others
    run('make', '-j%d' % min(8, os.cpu_count() or 4), *archs, *(['x64'] if 'arm64' in archs else []))
    if not all(os.path.exists(os.path.join(BUILD, 'runtime', 'i386', name)) for name in
               ('libs32.dylib', 'liboldcodecs.dylib', 'Python2.3', 'python23.zip', 'Python2.7', 'python27.zip', 'libssl.0.9.7.dylib',
                'libssl.0.9.8.dylib', 'libxml2.2.dylib', 'source-start')):
        run('make', 'runtime')
    if 'arm64' in archs:
        run(sys.executable, 'tools/build_x64_runtime.py')
    work = os.path.join(BUILD, 'app')
    os.makedirs(work, exist_ok=True)
    runtime = os.path.join(work, '32silicon')
    run('lipo', '-create', *[os.path.join(BUILD, arch, '32silicon') for arch in archs], '-output', runtime)

    sdk = subprocess.run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], check=True, capture_output=True,
                         text=True).stdout.strip()
    sources = sorted(os.path.join('app', 'Sources', name) for name in os.listdir('app/Sources') if name.endswith('.swift'))
    slices = []
    for arch in archs:
        output = os.path.join(work, '32Silicon-' + arch)
        run('xcrun', 'swiftc', '-target', TARGETS[arch], '-sdk', sdk, '-O', *sources, '-o', output)
        slices.append(output)

    bundle = os.path.join(BUILD, '32Silicon.app')
    if os.path.exists(bundle):
        shutil.rmtree(bundle)
    contents = os.path.join(bundle, 'Contents')
    os.makedirs(os.path.join(contents, 'MacOS'))
    resources = os.path.join(contents, 'Resources')
    os.makedirs(os.path.join(resources, 'Runtime'))
    run('lipo', '-create', *slices, '-output', os.path.join(contents, 'MacOS', '32Silicon'))
    shutil.copy2('app/Info.plist', os.path.join(contents, 'Info.plist'))
    shutil.copy2('app/AppIcon.icns', os.path.join(resources, 'AppIcon.icns'))
    shutil.copy2(runtime, os.path.join(resources, 'Runtime', '32silicon'))
    shutil.copytree(os.path.join(BUILD, 'runtime', 'i386'), os.path.join(resources, 'Runtime', 'i386'))
    if 'arm64' in archs:
        shutil.copy2(os.path.join(BUILD, 'arm64', 'libs32host.dylib'), os.path.join(resources, 'Runtime', 'i386'))
        shutil.copy2(os.path.join(BUILD, 'arm64', 'x64silicon'), os.path.join(resources, 'Runtime'))
        shutil.copytree(os.path.join(BUILD, 'runtime', 'x86_64'), os.path.join(resources, 'Runtime', 'x86_64'))
        stamp('app/Info.plist', os.path.join(resources, 'Runtime'), 'x64silicon', 'x86_64', sources)
    stamp('app/Info.plist', os.path.join(resources, 'Runtime'), '32silicon', 'i386', sources)
    os.makedirs(os.path.join(resources, 'Licences'))
    for source, name in {**LICENCES, **(ONLY_64_BIT if 'arm64' in archs else {})}.items():
        shutil.copy2(source, os.path.join(resources, 'Licences', name))
    run('codesign', '--force', '--sign', '-', os.path.join(resources, 'Runtime', '32silicon'))
    run('codesign', '--force', '--deep', '--sign', '-', bundle)
    print(bundle)


if __name__ == '__main__':
    sys.exit(main())
