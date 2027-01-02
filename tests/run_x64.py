#!/usr/bin/env python3
"""Run the 64-bit Intel tests: tests/x64/NAME.c, .m or .cc is built for x86_64 and run twice, under Rosetta and with
build/arm64/x64silicon; what they print and their exit status must be the same.

  run_x64.py [NAME...] [--runtime PATH] [--time] [--keep-going]

Lines at the top of a test: "// link: -framework CoreGraphics" adds to the command, "// library: part.c" builds
tests/x64/part.c as libpart.dylib beside the program, "// expected: file" compares with tests/x64/NAME.expected
instead of Rosetta's answer (for what Rosetta itself does in another way), "// arguments: a b", "// environment: NAME=value" for x64silicon alone,
"// inserted: stand.c" builds that for this Mac and puts it into x64silicon.
"// contents: folder" makes a bundle NAME.app with what lies in tests/x64/folder, "// framework: kit.m" and "// plugin: more.m" go into it, "// also: flags" builds
and compares it once more with these flags (SDK10.6 among them: with that SDK, from $S32_SDK_10_6, if there is one).
"""
import argparse
import ctypes
import glob
import os
import plistlib
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, 'tests', 'x64')
OUT = os.path.join(ROOT, 'build', 'x64')


def settings(path):
    found = {}
    with open(path) as f:
        for line in f:
            m = re.match(r'//\s*(\w+):\s*(.*)', line)
            if not m:
                break
            found.setdefault(m.group(1), []).append(m.group(2).strip())
    return found


def newer(output, inputs):
    return not os.path.exists(output) or any(os.path.getmtime(p) > os.path.getmtime(output) for p in inputs)


def build(path, output, more):
    command = ['clang++' if path.endswith(('.cc', '.mm')) else 'clang', '-arch', 'x86_64', '-mmacosx-version-min=11.0', '-O2', '-w',
               '-fobjc-arc' if path.endswith(('.m', '.mm')) and '-fno-objc-arc' not in more else '-O2', path, '-o', output] + more
    done = subprocess.run(command, capture_output=True, text=True)
    if done.returncode:
        sys.exit('%s\n%s' % (' '.join(command), done.stderr))


def part_of_bundle(source, contents, flags, framework):
    """a framework or a plug-in with an Info.plist, whose key Note is made here"""
    name = os.path.splitext(os.path.basename(source))[0]
    if framework:
        folder = os.path.join(contents, 'Frameworks', name + '.framework')
        inside = os.path.join(folder, 'Versions', 'A')
        program, info = os.path.join(inside, name), os.path.join(inside, 'Resources')
    else:
        inside = os.path.join(contents, 'PlugIns', name + '.bundle', 'Contents')
        program, info = os.path.join(inside, 'MacOS', name), inside
    for where in (os.path.dirname(program), info):
        os.makedirs(where, exist_ok=True)
    with open(os.path.join(info, 'Info.plist'), 'wb') as f:
        plistlib.dump({'CFBundleExecutable': name, 'CFBundleIdentifier': 'org.example.' + name, 'Note': 'note of ' + name,
                       'CFBundlePackageType': 'FMWK' if framework else 'BNDL', 'NSPrincipalClass': '' if framework else name.capitalize()}, f)
    if not framework:
        build(source, program, ['-bundle', '-undefined', 'dynamic_lookup', '-framework', 'Foundation'] + flags)
        return None
    build(source, program, ['-dynamiclib', '-install_name', '@rpath/%s.framework/Versions/A/%s' % (name, name), '-framework', 'Foundation'] + flags)
    for link, target in (('Versions/Current', 'A'), (name, 'Versions/Current/' + name), ('Resources', 'Versions/Current/Resources')):
        if not os.path.islink(os.path.join(folder, link)):
            os.symlink(target, os.path.join(folder, link))
    return program


def prepare(path, number, also):
    name = os.path.splitext(os.path.basename(path))[0]
    folder = os.path.join(OUT, name + (str(number) if number else ''))
    program = os.path.join(folder, name)
    how = settings(path)
    contents = os.path.join(folder, name + '.app', 'Contents') if 'contents' in how else None
    if contents:
        program = os.path.join(contents, 'MacOS', name)
    os.makedirs(os.path.dirname(program), exist_ok=True)
    more = ' '.join(how.get('link', [])).split() + also
    parts, frameworks, plugins = ([os.path.join(SOURCE, p) for p in ' '.join(how.get(k, [])).split()] for k in ('library', 'framework', 'plugin'))
    if newer(program, [path] + parts + frameworks + plugins):
        flags = [f for f in more if f == '-fno-objc-arc']
        if contents:
            shutil.copytree(os.path.join(SOURCE, how['contents'][0]), contents, dirs_exist_ok=True)
            more += ['-Wl,-rpath,@executable_path/../Frameworks']
        more += [part_of_bundle(p, contents, flags, True) for p in frameworks]
        for p in plugins:
            part_of_bundle(p, contents, flags, False)
        for part in parts:
            leaf = 'lib%s.dylib' % os.path.splitext(os.path.basename(part))[0]
            library = os.path.join(folder, leaf)
            build(part, library, ['-dynamiclib', '-install_name', '@rpath/' + leaf] + also + flags)
            more += [library]
        build(path, program, more + ['-Wl,-rpath,@executable_path'])
    return name, folder, program, how


def run(command, folder, limit, more=None):
    environment = dict(os.environ, S32_NO_LOG_FILE='1', **(more or {}))
    start = time.time()
    try:
        done = subprocess.run(command, cwd=folder, capture_output=True, timeout=limit, env=environment, stdin=subprocess.DEVNULL)
        return done.stdout, done.returncode, done.stderr, time.time() - start
    except subprocess.TimeoutExpired as late:
        return late.stdout or b'', 'took more than %d s' % limit, late.stderr or b'', limit


def without_crash_reports():
    """for this process and its children: tests that end with a signal leave no report and no window (EXC_MASK_CRASH alone
    is not enough, the reporter then gets the notice of the corpse)"""
    lib = ctypes.CDLL(None)
    lib.task_set_exception_ports.argtypes = [ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_int, ctypes.c_int]
    lib.task_set_exception_ports(ctypes.c_uint.in_dll(lib, 'mach_task_self_').value, 1 << 10 | 1 << 13, 0, 1, 0)


def main():
    without_crash_reports()
    parser = argparse.ArgumentParser()
    parser.add_argument('names', nargs='*')
    parser.add_argument('--runtime', default=os.path.join(ROOT, 'build', 'arm64', 'x64silicon'))
    parser.add_argument('--time', action='store_true')
    parser.add_argument('--limit', type=int, default=60)
    options = parser.parse_args()
    paths = sorted(p for p in glob.glob(SOURCE + '/*') if p.endswith(('.c', '.m', '.cc', '.mm')))
    libraries = {os.path.join(SOURCE, l) for p in paths for k in ('library', 'framework', 'plugin', 'inserted') for l in ' '.join(settings(p).get(k, [])).split()}
    paths = [p for p in paths if p not in libraries and (not options.names or any(n in os.path.basename(p) for n in options.names))]
    failed = []
    old = os.environ.get('S32_SDK_10_6', '')
    runs = []
    for path in paths:
        runs.append((path, 0, []))
        for number, also in enumerate(settings(path).get('also', []), 2):
            if 'SDK10.6' not in also or os.path.isdir(old):
                runs.append((path, number, [w for f in also.split() for w in (['-isysroot', old] if f == 'SDK10.6' else [f])]))
    for path, number, also in runs:
        name, folder, program, how = prepare(path, number, also)
        arguments = ' '.join(how.get('arguments', [])).split()
        expected = os.path.join(SOURCE, name + '.expected')
        if os.path.exists(expected):
            with open(expected, 'rb') as f:
                want = (f.read(), int(how.get('status', ['0'])[0]))
        else:
            want = run([program] + arguments, folder, options.limit)
        environment = dict(p.split('=', 1) for p in ' '.join(how.get('environment', [])).split())
        for stand in how.get('inserted', []):
            library = os.path.join(folder, 'inserted.dylib')
            flags = ['-dynamiclib', '-arch', 'arm64', '-framework', 'ApplicationServices']
            subprocess.run(['clang'] + flags + [os.path.join(SOURCE, stand), '-o', library], check=True)
            environment['DYLD_INSERT_LIBRARIES'] = library
        got = run([options.runtime, program] + arguments, folder, options.limit, environment)
        same = got[:2] == want[:2]
        print('%-20s %s%s' % (name + (' %d' % number if number else ''), 'ok' if same else 'FAILED', '  %.2f s, Rosetta %.2f s' % (got[3], want[3]) if options.time and len(want) > 3 else ''))
        if same:
            continue
        failed.append((name, number))
        if got[1] != want[1]:
            print('  status %s, not %s' % (got[1], want[1]))
        a, b = want[0].decode('utf-8', 'replace').split('\n'), got[0].decode('utf-8', 'replace').split('\n')
        shown = 0
        for k in range(max(len(a), len(b))):
            x, y = a[k] if k < len(a) else '(nothing)', b[k] if k < len(b) else '(nothing)'
            if x != y and shown < 12:
                print('  line %d: %s\n    not: %s' % (k + 1, y[:300], x[:300]))
                shown += 1
        if got[2]:
            print('  ' + got[2].decode('utf-8', 'replace')[:3000].replace('\n', '\n  '))
    print('%d of %d' % (len(runs) - len(failed), len(runs)))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
