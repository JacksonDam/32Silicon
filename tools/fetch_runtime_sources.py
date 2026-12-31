#!/usr/bin/env python3
"""Fetch the open-source projects that make up the guest runtime: Apple's and LLVM's C++ libraries, OpenSSL 0.9.7 and
0.9.8, SQLite, libxml2, and Python 2.3 and 2.7.

They are built for i386 by tools/build_runtime.py and loaded as guest code in
place of the system's libstdc++, libc++, libc++abi, libgcc_s/libunwind, libcrypto,
libssl, libsqlite3, libxml2 and Python framework. The sources are not part of this repository (each keeps its licence);
they are cloned into vendor/ at fixed tags, or downloaded and checked against a fixed hash.
"""
import hashlib
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VENDOR = os.path.join(ROOT, 'vendor')
APPLE = 'https://github.com/apple-oss-distributions/%s.git'
PROJECTS = [
    ('libstdcxx', APPLE % 'libstdcxx', 'libstdcxx-104.1', None),
    ('libunwind', APPLE % 'libunwind', 'libunwind-35.4', None),
    ('llvm', 'https://github.com/llvm/llvm-project.git', 'llvmorg-8.0.1', ['libcxx', 'libcxxabi']),
    ('llvm-22', 'https://github.com/llvm/llvm-project.git', 'llvmorg-22.1.8',
     ['libcxx/include', 'libcxx/src', 'libcxx/vendor', 'libcxxabi/include', 'libcxxabi/src', 'libunwind/include', 'libunwind/src', 'libc',
      'compiler-rt/lib/builtins']),
    ('libffi', 'https://github.com/libffi/libffi.git', 'v3.8.3', None),
]
OPENSSL = 'https://github.com/openssl/openssl/releases/download/%s/%s.tar.gz'
ARCHIVES = [
    ('OpenSSL-0.9.7', OPENSSL % ('OpenSSL_0_9_7m', 'openssl-0.9.7m'),
     'c98b9703887e2dda6217b91405d0d94883f7c67e205fc4d7a81bb690d2e10572'),
    ('OpenSSL-0.9.8', OPENSSL % ('OpenSSL_0_9_8zh', 'openssl-0.9.8zh'),
     'f1d9f3ed1b85a82ecf80d0e2d389e1fda3fca9a4dba0bf07adbf231e1a5e2fd6'),
    ('Python', 'https://www.python.org/ftp/python/2.3.5/Python-2.3.5.tgz',
     '7c122deff7700f04fb9daa5b5b3a885b19a73da05c2a264403666817c7631977'),
    ('Python-2.7', 'https://www.python.org/ftp/python/2.7.18/Python-2.7.18.tgz',
     'da3080e3b488f648a3d7a4560ddee895284c3380b11d6de75edb986526b9a814'),
    ('SQLite', 'https://sqlite.org/2026/sqlite-amalgamation-3550000.zip',
     'c3408626159420e3096ff78825648787eb92e3e1250ecbae1ea096cfeb1fd782'),
    ('libxml2', 'https://download.gnome.org/sources/libxml2/2.9/libxml2-2.9.14.tar.xz',
     '60d74a257d1ccec0475e749cba2f21559e48139efba6ff28224357c7c798dfee'),
]


def fetch_archive(name, url, sha256):
    target = os.path.join(VENDOR, name)
    if os.path.isdir(target):
        return
    print('fetching %s (%s)' % (name, os.path.basename(url)))
    with tempfile.TemporaryDirectory(dir=VENDOR) as work:
        path = os.path.join(work, os.path.basename(url))
        subprocess.run(['curl', '-fsSL', '--retry', '3', '-o', path, url], check=True)
        with open(path, 'rb') as f:
            found = hashlib.sha256(f.read()).hexdigest()
        if found != sha256:
            sys.exit('%s has the SHA-256 %s, not %s' % (url, found, sha256))
        unpacked = os.path.join(work, 'unpacked')
        if path.endswith('.zip'):
            with zipfile.ZipFile(path) as archive:
                archive.extractall(unpacked)
        else:
            with tarfile.open(path) as archive:
                archive.extractall(unpacked, **({'filter': 'data'} if hasattr(tarfile, 'data_filter') else {}))
        shutil.move(os.path.join(unpacked, *os.listdir(unpacked)), target)


def main():
    os.makedirs(VENDOR, exist_ok=True)
    for name, url, tag, folders in PROJECTS:
        target = os.path.join(VENDOR, name)
        if os.path.isdir(os.path.join(target, '.git')):
            if folders and not all(os.path.isdir(os.path.join(target, f)) for f in folders):
                subprocess.run(['git', '-C', target, 'sparse-checkout', 'set'] + folders, check=True)
            continue
        print('fetching %s (%s)' % (name, tag))
        part = ['--filter=blob:none', '--sparse'] if folders else []
        subprocess.run(['git', 'clone', '-q', '-c', 'advice.detachedHead=false', '--depth', '1'] + part +
                       ['--branch', tag, url, target], check=True)
        if folders:
            subprocess.run(['git', '-C', target, 'sparse-checkout', 'set'] + folders, check=True)
    for archive in ARCHIVES:
        fetch_archive(*archive)
    return 0


if __name__ == '__main__':
    sys.exit(main())
