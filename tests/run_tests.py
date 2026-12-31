#!/usr/bin/env python3
"""Run every built guest program and compare its output with the expected file.

By default only the native arm64 build runs, so no Rosetta is needed, with every
variant of every program; --quick takes one variant of each. --both adds the
x86_64 build as an Intel Mac uses it (compat32), one variant of each program: the
processor runs their code itself there, and macOS spends more on noting that
something needs Rosetta than on the test. --all-backends runs everything: every
variant, and the x86_64 build's interpreter too.

Programs come from build/guest (tests/build_guest.py). A program NAME.* is
checked against tests/guest/NAME.expected; the -nopic variants share the
expected output of their PIC twin. Programs always run with S32_MUTE=1, and
each run gets its own S32_AUDIO_CAPTURE file. A program whose
tests/guest/NAME.requires lists bridges the runtime does not have yet is
skipped, not failed. Where a backend or host cannot give the same answer by
design, tests/guest/NAME.VARIANT.expected holds its output and is used instead,
VARIANT being the whole backend label with '-' for '/' (x86_64-compat32), its
architecture (x86_64) or its CPU backend (compat32, interp), in that order.
NAME.rosetta.expected comes before those when the x86_64 build runs on Apple
silicon: it is for what Rosetta cannot do and an Intel Mac can.
NAME.rosetta-compat32.expected and NAME.rosetta-interp.expected hold what one
backend answers there: a record to notice changes by, not a right answer.
tests/guest/NAME.env lists KEY=VALUE lines added to that program's environment,
NAME.rosetta.env those added only under Rosetta.

Most programs wait far more than they compute, so many run at once: as many as
their share of the processor allows, which build/tests/times.json remembers.
What fails runs once more with nothing beside it, at the end; a program that
passes then is counted and named, because it depends on the machine being quiet.
One variant of each program uses the window server; the others run without a
connection to it (S32_NO_WINDOW_SERVER=1), because macOS 27 never gives back the
port that each connection takes and ends the login session when it runs out.
Programs that need it are found by trying (build/tests/connected.json).
tests/programs.txt names the programs that always need that, and other limits.

A program that passed is not run again while the runtime, the program, its
expected output and this Mac's system are the same, byte for byte; --again runs
everything. --against DIR (a build folder of another version) runs what still
fails there too and names what is new.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
GUEST = os.path.join(ROOT, 'build', 'guest')
EXPECTED = os.path.join(ROOT, 'tests', 'guest')

STATE = os.path.join(ROOT, 'build', 'tests')

ROSETTA = subprocess.run(['sysctl', '-n', 'hw.optional.arm64'], capture_output=True, text=True).stdout.strip() == '1'

BACKENDS = [
    ('x86_64/compat32', [os.path.join(ROOT, 'build', 'x86_64', '32silicon'), '--cpu=compat32']),
    ('x86_64/interp', [os.path.join(ROOT, 'build', 'x86_64', '32silicon'), '--cpu=interp']),
    ('arm64/interp', [os.path.join(ROOT, 'build', 'arm64', '32silicon'), '--cpu=interp']),
]


def programs():
    found = []
    for directory, _, files in os.walk(GUEST):
        if os.path.basename(directory) == 'obj':
            continue
        for name in sorted(files):
            path = os.path.join(directory, name)
            if name.endswith('.dylib') or not os.access(path, os.X_OK):
                continue
            base = name.split('.')[0]
            if base.endswith('-nopic'):
                base = base[:-6]
            expected = os.path.join(EXPECTED, base + '.expected')
            if os.path.exists(expected):
                found.append((os.path.relpath(path, GUEST), path, expected))
    return sorted(found)


def one_of_each(found):
    """another variant for each program, so that all kinds of them stay in use"""
    variants = {}
    for program in found:
        variants.setdefault(program[2], []).append(program)
    return [v[zlib.crc32(os.path.basename(expected).encode()) % len(v)] for expected, v in variants.items()]


def requirements(name):
    base = os.path.basename(name).split('.')[0]
    if base.endswith('-nopic'):
        base = base[:-6]
    path = os.path.join(EXPECTED, base + '.requires')
    if not os.path.exists(path):
        return []
    with open(path) as handle:
        return handle.read().split()


MOST_PORTS = 280000


def notes():
    """the programs of tests/programs.txt and their kinds"""
    kinds = {}
    with open(os.path.join(ROOT, 'tests', 'programs.txt')) as handle:
        for line in handle:
            words = line.split()
            if words and not line.startswith('#'):
                kinds[words[0]] = words[1]
    return kinds


def read_json(name):
    try:
        with open(os.path.join(STATE, name)) as handle:
            return json.load(handle)
    except (OSError, ValueError):
        return {}


def write_json(name, value):
    os.makedirs(STATE, exist_ok=True)
    path = os.path.join(STATE, name)
    with open(path + '.new', 'w') as handle:
        json.dump(value, handle)
    os.replace(path + '.new', path)


def digest(paths, *more):
    h = hashlib.sha256()
    for path in paths:
        h.update(os.path.relpath(path, ROOT).encode() + b'\0')
        try:
            with open(path, 'rb') as handle:
                h.update(hashlib.sha256(handle.read()).digest())
        except OSError:
            h.update(b'none')
    for text in more:
        h.update(text.encode() + b'\0')
    return h.hexdigest()


def surroundings(runtime):
    """what every program of a backend depends on: the runtime, the libraries and resources beside the programs, the system"""
    folder = os.path.dirname(runtime)
    files = [runtime, os.path.join(folder, 'libs32host.dylib')]
    for top in (os.path.join(ROOT, 'build', 'runtime', 'i386'), GUEST):
        for directory, folders, names in os.walk(top):
            folders[:] = sorted(f for f in folders if f != 'obj')
            for name in sorted(names):
                path = os.path.join(directory, name)
                if top != GUEST or name.endswith('.dylib') or '.app/' in path or not os.access(path, os.X_OK):
                    files.append(path)
    system = subprocess.run(['sw_vers', '-buildVersion'], capture_output=True, text=True).stdout
    return digest(files, system)


class Test:
    def __init__(self, label, command, name, path, expected_path):
        self.label, self.command, self.name, self.path = label, command, name, path
        self.stem = expected_path[:-len('.expected')]
        self.program = os.path.basename(self.stem)
        rosetta = label.startswith('x86_64') and ROSETTA
        names = [label.replace('/', '-'), label.split('/')[0], label.split('/')[-1]]
        variants = [self.stem + '.' + v + '.expected' for v in ['rosetta-' + names[-1], 'rosetta'] * rosetta + names]
        self.expected_path = next((v for v in variants if os.path.exists(v)), expected_path)
        self.settings = [self.stem + '.env'] + [self.stem + '.rosetta.env'] * rosetta
        self.key = label + ' ' + name
        self.refused = False

    def run(self, env, home, command=None):
        """returns the exit code, the output and the errors; notes how long it took"""
        folder = tempfile.mkdtemp(prefix='run-', dir=home)
        env = dict(env, HOME=folder, TMPDIR=folder + '/', S32_AUDIO_CAPTURE=folder + '.wav')
        for lines in self.settings:
            if os.path.exists(lines):
                with open(lines) as handle:
                    env.update(line.rstrip('\n').split('=', 1) for line in handle if '=' in line)
        if self.refused and not command:
            env['S32_NO_WINDOW_SERVER'] = '1'
        began, late = time.time(), []
        with open(folder + '.out', 'w+b') as out, open(folder + '.err', 'w+b') as err:
            process = subprocess.Popen((command or self.command) + [self.path], stdout=out, stderr=err,
                                       cwd=os.path.dirname(self.path), env=env)
            limit = threading.Timer(20 if self.refused and not command else 60, lambda: (late.append(1), process.kill()))
            limit.start()
            _, status, usage = os.wait4(process.pid, 0)
            process.returncode = os.waitstatus_to_exitcode(status)
            limit.cancel()
            out.seek(0)
            err.seek(0)
            output, errors = (f.read().decode(errors='replace').replace('\r\n', '\n').replace('\r', '\n') for f in (out, err))
        self.took = [round(time.time() - began, 3), round(usage.ru_utime + usage.ru_stime, 3)]
        shutil.rmtree(folder, ignore_errors=True)
        for suffix in ('.out', '.err', '.wav'):
            if os.path.exists(folder + suffix):
                os.unlink(folder + suffix)
        return (-1, '', 'timed out') if late else (process.returncode, output, errors)

    def check(self, env, home, options):
        """returns whether it passed and what to print"""
        code, output, errors = self.run(env, home)
        with open(self.expected_path) as handle:
            expected = handle.read()
        if options.accept and code == 0 and output != expected and self.name == self.program + '.classic':
            with open(self.stem + '.expected', 'w') as handle:
                handle.write(output)
            return True, ['accepted %s' % self.name]
        if code == 0 and output == expected:
            return True, ['ok   %-16s %s' % (self.label, self.name)] if options.verbose else []
        self.failure = (code, output)
        lines = ['FAIL %-16s %s (exit %s)' % (self.label, self.name, code)]
        lines += ['    ' + line for line in errors.strip().splitlines()[:12]]
        e_lines, o_lines = expected.splitlines(), output.splitlines()
        for index in range(max(len(e_lines), len(o_lines))):
            e = e_lines[index] if index < len(e_lines) else '<missing>'
            o = o_lines[index] if index < len(o_lines) else '<missing>'
            if e != o:
                lines += ['    line %d: expected %r' % (index + 1, e), '    line %d:   actual %r' % (index + 1, o)]
                if not options.all_lines:
                    break
        return False, lines


def run_together(tests, times, singles, most, each):
    """Calls each(test) for all of them, the longest first, while the processor has room for what a test computes."""
    def share(test):
        wall, cpu = times.get(test.key) or times.get('arm64/interp ' + test.name) or (0.3, 0.1)
        return wall, min(1.0, max(0.05, 2 * cpu / max(wall, 0.01))) # the system's services do as much again for it
    waiting = sorted(((*share(t), t) for t in tests), key=lambda x: -x[0])
    room, busy, changed = [float(os.cpu_count() or 4)], set(), threading.Condition()

    def pick():
        for index, (_, load, test) in enumerate(waiting[:400]):
            if load <= room[0] and test.program not in busy:
                del waiting[index]
                return load, test
        return None

    def work():
        while True:
            with changed:
                while True:
                    if not waiting:
                        return
                    found = pick()
                    if found:
                        break
                    changed.wait()
                load, test = found
                room[0] -= load
                if test.program in singles:
                    busy.add(test.program)
            try:
                each(test)
            finally:
                with changed:
                    room[0] += load
                    busy.discard(test.program)
                    changed.notify_all()

    threads = [threading.Thread(target=work) for _ in range(min(most, len(tests)))]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()


def same_elsewhere(test, folder, env, home):
    """whether another build gives one of the wrong answers this one gives; some answers vary by themselves"""
    if notes().get(test.program) == 'here':
        return False
    other = [os.path.join(folder, *test.command[0].split(os.sep)[-2:])] + test.command[1:]
    answers, others = {test.failure}, set()
    for _ in range(3):
        others.add(test.run(env, home, other)[:2])
        if answers & others:
            return True
        answers.add(test.run(env, home)[:2])
    return bool(answers & others)


def window_server_ports():
    """macOS 27 keeps a port for every program that ever used the window server, and ends the login session at 305,834"""
    server = subprocess.run(['pgrep', '-x', 'WindowServer'], capture_output=True, text=True).stdout.split()
    if not server:
        return 0
    lines = subprocess.run(['top', '-l', '1', '-pid', server[0], '-stats', 'ports'], capture_output=True, text=True).stdout.split('\n')
    return int(re.sub(r'\D', '', lines[-2]) or 0) if len(lines) > 1 else 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('filter', nargs='*')
    parser.add_argument('--backend', action='append')
    parser.add_argument('--quick', action='store_true', help='one variant of each program')
    parser.add_argument('--both', action='store_true', help='also one variant of each program on the x86_64 build (needs an Intel Mac or Rosetta)')
    parser.add_argument('--all-backends', action='store_true', help='every variant on the arm64 build and both backends of the x86_64 build')
    parser.add_argument('-v', '--verbose', action='store_true')
    parser.add_argument('-j', type=int, default=6 * (os.cpu_count() or 4), help='the most programs to run at once')
    parser.add_argument('--all-lines', action='store_true', help='print every differing line, not only the first')
    parser.add_argument('--accept', action='store_true', help='make what NAME.classic prints the expected output')
    parser.add_argument('--again', action='store_true', help='also run what passed before with exactly these files')
    parser.add_argument('--against', metavar='DIR', help='another build folder: tell which failures it has too')
    options = parser.parse_args()
    began = time.time()
    ports = window_server_ports()
    if ports > MOST_PORTS:
        sys.exit('the window server has %d ports in use, and macOS ends the session at 305,834: log out and in again before testing' % ports)
    os.nice(5)
    home = tempfile.mkdtemp(prefix='s32-test-home-')
    env = dict(os.environ, HOME=home, S32_HEADLESS='1', S32_MUTE='1', S32_NO_NETWORK='1', S32_CAPTURE_TEST_DEVICES='1',
               TMPDIR=home + '/')
    kinds, times, passed, connected = notes(), read_json('times.json'), read_json('passed.json'), read_json('connected.json')
    selected = options.backend or ([label for label, _ in BACKENDS] if options.all_backends else ['arm64/interp'] + ['x86_64/compat32'] * options.both)
    unknown = [label for label in selected if label not in dict(BACKENDS)]
    if unknown:
        parser.error('no such backend: %s (%s)' % (' '.join(unknown), ' '.join(label for label, _ in BACKENDS)))
    tests, listed, good, bad, skipped, unchanged, elsewhere = [], set(), 0, 0, 0, 0, 0
    for label, command in BACKENDS:
        if label not in selected:
            continue
        result = subprocess.run(command[:-1] + ['--list-bridges'], capture_output=True, text=True, env=env)
        bridged = set(result.stdout.split())
        if command[0] not in listed and not options.filter:
            listed.add(command[0])
            if result.returncode != 0 or '_malloc' not in bridged:
                bad += 1
                print('FAIL %-16s --list-bridges (exit %s)' % (label, result.returncode))
            else:
                good += 1
        around = surroundings(command[0])
        found = programs()
        real = {name for name, _, _ in one_of_each(found)} if label == 'arm64/interp' or options.all_backends else set()
        if options.quick or options.both and label != 'arm64/interp':
            found = one_of_each(found)
        for name, path, expected_path in found:
            if options.filter and not any(f in name for f in options.filter):
                continue
            kind = kinds.get(os.path.basename(expected_path)[:-len('.expected')])
            if label.startswith('x86_64') and (kind == 'arm64' or kind == 'varies' and ROSETTA):
                elsewhere += 1
                continue
            missing = [symbol for symbol in requirements(name) if symbol not in bridged]
            if missing:
                skipped += 1
                print('skip %-16s %s (needs %s)' % (label, name, ' '.join(missing)))
                continue
            test = Test(label, command, name, path, expected_path)
            test.refused = name not in real and test.program not in connected
            test.digest = digest([path, test.expected_path] + test.settings, around, str(test.refused))
            if passed.get(test.key) == test.digest and not options.again and not options.accept:
                unchanged += 1
            else:
                tests.append(test)
    failed, lock = [], threading.Lock()

    def each(test, last=False):
        nonlocal good
        ok, lines = test.check(env, home, options)
        if not ok and test.refused:
            test.refused = False
            ok, lines = test.check(env, home, options)
            if ok:
                connected[test.program] = 1
        with lock:
            if ok:
                good += 1
                passed[test.key] = test.digest
                times[test.key] = [min(pair) for pair in zip(test.took, times.get(test.key, test.took))]
            else:
                passed.pop(test.key, None)
                test.lines = lines
                failed.append(test)
            if lines and (ok or last):
                print('\n'.join(lines), flush=True)

    quiet = [t for t in tests if kinds.get(t.program) == 'quiet']
    singles = {name for name, kind in kinds.items() if kind == 'single'}
    run_together([t for t in tests if t not in quiet], times, singles, options.j, each)
    first, failed = failed, []
    busy_time = time.time() - began
    if len(first) > 200:
        failed = first
        print('\n'.join(line for t in failed for line in t.lines))
        first = []
    for test in quiet:
        each(test, True)
    for test in first:
        each(test, True)
    shaky = sorted({t.program for t in first} - {t.program for t in failed})
    if shaky:
        print('passed only with nothing beside them: ' + ' '.join(shaky))
    if options.against and failed:
        old = []
        run_together(failed, times, singles, options.j,
                     lambda t: same_elsewhere(t, options.against, env, home) and old.append(t))
        new = [t for t in failed if t not in old]
        print('fail in %s too: %s' % (options.against, ' '.join(sorted({t.program for t in old})) or 'none'))
        print('NEW: ' + ' '.join(t.key.replace(' ', ':') for t in new) if new else 'nothing new fails')
        bad += len(new)
        known = len(old)
    else:
        bad += len(failed)
        known = 0
    shutil.rmtree(home, ignore_errors=True)
    used = window_server_ports()
    if used > MOST_PORTS // 2:
        print('window server ports: %d (%d more); log out and in before they reach %d' % (used, used - ports, MOST_PORTS))
    write_json('times.json', times)
    write_json('passed.json', passed)
    write_json('connected.json', connected)
    print('%d/%d passed%s%s%s in %.0f s (%.0f together, %.0f alone)' % (
        good + unchanged, good + unchanged + bad + known, ', %d unchanged since they passed' % unchanged if unchanged else '',
        ', %d fail as before' % known if known else '', (', %d skipped' % skipped if skipped else '') +
        (', %d not for this processor' % elsewhere if elsewhere else ''),
        time.time() - began, busy_time, time.time() - began - busy_time))
    return 1 if bad else 0


SILENT = """(version 1) (allow default)
(deny mach-lookup (global-name "com.apple.audio.SystemSoundServer-OSX"))
(allow process-exec (with no-sandbox) (literal "/bin/ps") (literal "/usr/bin/top"))"""

if __name__ == '__main__':
    if not os.environ.get('S32_TESTS_SILENT'):  # AppKit beeps by itself, for example at a key that no window takes
        os.environ['S32_TESTS_SILENT'] = '1'
        os.execv('/usr/bin/sandbox-exec', ['sandbox-exec', '-p', SILENT, sys.executable] + sys.argv)
    sys.exit(main())
