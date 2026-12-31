#!/usr/bin/env python3
"""Run the 64-bit Intel tests: tests/x64/NAME.c, .m or .cc is built for x86_64 and run twice, under Rosetta and with
build/arm64/x64silicon; what they print and their exit status must be the same.

  run_x64.py [NAME...] [--runtime PATH] [--time] [--keep-going]

Lines at the top of a test: "// link: -framework CoreGraphics" adds to the command, "// library: part.c" builds
tests/x64/part.c as libpart.dylib beside the program, "// expected: file" compares with tests/x64/NAME.expected
instead of Rosetta's answer (for what Rosetta itself does in another way), "// arguments: a b".
"""
import argparse
import glob
import os
import re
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


def prepare(path):
    name = os.path.splitext(os.path.basename(path))[0]
    folder = os.path.join(OUT, name)
    program = os.path.join(folder, name)
    how = settings(path)
    os.makedirs(folder, exist_ok=True)
    more = ' '.join(how.get('link', [])).split()
    parts = [os.path.join(SOURCE, p) for p in ' '.join(how.get('library', [])).split()]
    if newer(program, [path] + parts):
        for part in parts:
            leaf = 'lib%s.dylib' % os.path.splitext(os.path.basename(part))[0]
            library = os.path.join(folder, leaf)
            build(part, library, ['-dynamiclib', '-install_name', '@rpath/' + leaf])
            more += [library]
        build(path, program, more + ['-Wl,-rpath,@executable_path'])
    return name, folder, program, how


def run(command, folder, limit):
    environment = dict(os.environ, S32_NO_LOG_FILE='1')
    start = time.time()
    try:
        done = subprocess.run(command, cwd=folder, capture_output=True, timeout=limit, env=environment, stdin=subprocess.DEVNULL)
        return done.stdout, done.returncode, done.stderr, time.time() - start
    except subprocess.TimeoutExpired as late:
        return late.stdout or b'', 'took more than %d s' % limit, late.stderr or b'', limit


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('names', nargs='*')
    parser.add_argument('--runtime', default=os.path.join(ROOT, 'build', 'arm64', 'x64silicon'))
    parser.add_argument('--time', action='store_true')
    parser.add_argument('--limit', type=int, default=60)
    options = parser.parse_args()
    paths = sorted(p for p in glob.glob(SOURCE + '/*') if p.endswith(('.c', '.m', '.cc', '.mm')))
    libraries = {os.path.join(SOURCE, l) for p in paths for l in ' '.join(settings(p).get('library', [])).split()}
    paths = [p for p in paths if p not in libraries and (not options.names or any(n in os.path.basename(p) for n in options.names))]
    failed = []
    for path in paths:
        name, folder, program, how = prepare(path)
        arguments = ' '.join(how.get('arguments', [])).split()
        expected = os.path.join(SOURCE, name + '.expected')
        if os.path.exists(expected):
            with open(expected, 'rb') as f:
                want = (f.read(), int(how.get('status', ['0'])[0]))
        else:
            want = run([program] + arguments, folder, options.limit)
        got = run([options.runtime, program] + arguments, folder, options.limit)
        same = got[:2] == want[:2]
        print('%-20s %s%s' % (name, 'ok' if same else 'FAILED', '  %.2f s, Rosetta %.2f s' % (got[3], want[3]) if options.time and len(want) > 3 else ''))
        if same:
            continue
        failed.append(name)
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
    print('%d of %d' % (len(paths) - len(failed), len(paths)))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
