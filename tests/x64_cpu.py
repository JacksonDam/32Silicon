#!/usr/bin/env python3
"""The 64-bit engine (src/x64) against real x86_64 execution, one random case at a time.

tests/x64/cpu/cases.c makes the cases from a seed, the same ones on both sides. By default the results of ours are
compared with the recording in tests/reference (4 bytes for each case, no Rosetta needed).

  --live    compare with the processor now (needs an Intel Mac or Rosetta)
  --record  write the recording anew (same requirement)
"""
import argparse
import json
import lzma
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RECORDING = os.path.join(ROOT, 'tests', 'reference', 'x64')
SOURCE = os.path.join(ROOT, 'tests', 'x64', 'cpu', 'cases.c')
RUNS = [('int', 1, 200000), ('intseq', 2, 200000), ('sse', 3, 150000), ('later', 4, 100000), ('strings', 5, 40000),
        ('sseseq', 6, 150000), ('mxcsr', 7, 150000), ('mmx', 8, 60000), ('x87', 9, 200000), ('functions', 10, 20000),
        ('rare', 11, 60000)]
TRANSLATOR = {'X64_JIT_AFTER': '1', 'X64_ALL_FLAGS': '1'}
FRACTIONS = ['sse', 'later', 'sseseq', 'mxcsr']
# light: the code for blocks between which FPCR would change all the time. Without FEAT_AFP (M1, M2) there is no other
# code, and one bit of FPCR stands for both of MXCSR's: where only one of them is set, some results are others.
MODES = [('interpreter', {'X64_JIT': '0'}, None), ('translator', TRANSLATOR, None),
         ('light', dict(TRANSLATOR, X64_LIGHT='1'), FRACTIONS), ('no AFP', dict(TRANSLATOR, X64_AFP='0'), FRACTIONS[:3])]


def build(folder, reference):
    clang = subprocess.run(['xcrun', '--find', 'clang'], capture_output=True, text=True, check=True).stdout.strip()
    sdk = subprocess.run(['xcrun', '--show-sdk-path'], capture_output=True, text=True, check=True).stdout.strip()
    common = [clang, '-isysroot', sdk, '-O2', '-std=gnu11', '-Wall', '-Wno-unused-parameter']
    engine = os.path.join(ROOT, 'src', 'x64')
    parts = [os.path.join(engine, name) for name in sorted(os.listdir(engine)) if re.fullmatch(r'(cpu|jit)\w*\.[cS]', name)]
    ours = os.path.join(folder, 'cases-arm64')
    subprocess.run(common + ['-arch', 'arm64', '-mmacosx-version-min=11.0', SOURCE] + parts + ['-lobjc', '-o', ours], check=True)
    if not reference:
        return ours, None
    theirs = os.path.join(folder, 'cases-x86_64')
    subprocess.run(common + ['-arch', 'x86_64', SOURCE, '-o', theirs], check=True)
    return ours, theirs


def run(program, action, family, seed, first, count, extra=None):
    result = subprocess.run([program, action, family, str(seed), str(first), str(count)], capture_output=True,
                            env=dict(os.environ, **(extra or {})), timeout=1800)
    if result.returncode:
        raise SystemExit('%s %s %d: exit %d\n%s' % (os.path.basename(program), family, seed, result.returncode,
                                                    result.stderr.decode()[-2000:]))
    return result.stdout


def disassemble(code):
    tool = shutil.which('cstool')
    if not tool:
        return code
    out = subprocess.run([tool, 'x64', code], capture_output=True, text=True).stdout
    return '; '.join(' '.join(line.split()[1:]) for line in out.splitlines() if line.strip())


def describe(ours, theirs, family, seed, index, extra):
    mine = run(ours, 'show', family, seed, index, 1, extra).decode().split()
    print('%s %d case %d  [%s]' % (family, seed, index, re.sub(r'\b0x', '', disassemble(mine[1][5:]))))
    print('    code %s' % mine[1][5:])
    if not theirs:
        print('    got  %s' % ' '.join(mine[2:]))
        return
    real = run(theirs, 'show', family, seed, index, 1).decode().split()
    a = dict(f.split('=', 1) for f in mine[1:])
    b = dict(f.split('=', 1) for f in real[1:])
    for key in list(b) + [k for k in a if k not in b]:
        if key in ('hash', 'code') or a.get(key) == b.get(key):
            continue
        print('    %-6s in %s, expected %s, got %s' % (key, (a.get(key) or b.get(key)).split('>')[0],
                                                       b.get(key, 'the same>the same').split('>')[1],
                                                       a.get(key, 'the same>the same').split('>')[1]))


def functions_agree(ours, theirs, seed, count, extra):
    """fsin and the like: the last bit may differ"""
    worst = bad = 0
    mine = run(ours, 'show', 'functions', seed, 0, count, extra).decode().splitlines()
    real = theirs if isinstance(theirs, list) else values(run(theirs, 'show', 'functions', seed, 0, count).decode().splitlines())
    for index, (x, y) in enumerate(zip(values(mine), real)):
        if x == y:
            continue
        far = max(abs(p - q) for p, q in zip(x, y))
        worst = max(worst, far)
        bad += far > 1
        if far > 1 and bad <= 5:
            print('functions %d case %d: %s, expected %s' % (seed, index, ' '.join('%x' % v for v in x), ' '.join('%x' % v for v in y)))
    return bad


def values(lines):
    out = []
    for line in lines:
        f = dict(p.split('=', 1) for p in line.split()[1:])
        out.append([int(f['st0'].split('>')[1], 16), int(f['st1'].split('>')[1], 16),
                    int(f['tags'].split('>')[1], 16) << 80, (int(f['sw'].split('>')[1], 16) & 0x7ddd) << 80])
    return out


def pack(rows):
    return b''.join(v.to_bytes(12, 'little') for row in rows for v in row)


def unpack(data):
    numbers = [int.from_bytes(data[k:k + 12], 'little') for k in range(0, len(data), 12)]
    return [numbers[k:k + 4] for k in range(0, len(numbers), 4)]


def record(theirs, only):
    os.makedirs(RECORDING, exist_ok=True)
    for family, seed, count in RUNS:
        if only and family not in only:
            continue
        if family == 'functions':
            data = pack(values(run(theirs, 'show', family, seed, 0, count).decode().splitlines()))
        else:
            data = run(theirs, 'hash', family, seed, 0, count)
        with open(os.path.join(RECORDING, '%s.xz' % family), 'wb') as handle:
            handle.write(lzma.compress(data, preset=9))
        print('recorded %s: %d cases' % (family, count))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--live', action='store_true')
    parser.add_argument('--record', action='store_true')
    parser.add_argument('--family', action='append')
    parser.add_argument('--seed', type=int, help='another seed, with --live')
    parser.add_argument('--count', type=int)
    parser.add_argument('--show', type=int, default=5)
    options = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        ours, theirs = build(folder, options.live or options.record)
        if options.record:
            record(theirs, options.family)
            return 0
        known = {}
        path = os.path.join(RECORDING, 'known.json')
        if os.path.exists(path):
            with open(path) as handle:
                known = {(k['family'], k['case']): k['why'] for k in json.load(handle)}
        status = 0
        for label, extra, families in MODES:
            for family, seed, count in RUNS:
                if (options.family and family not in options.family) or (families and family not in families):
                    continue
                seed = options.seed or seed
                count = options.count or count
                if family == 'functions':
                    if options.live:
                        want = theirs
                    else:
                        with open(os.path.join(RECORDING, 'functions.xz'), 'rb') as handle:
                            want = unpack(lzma.decompress(handle.read()))[:count]
                    bad = functions_agree(ours, want, seed, count, extra)
                    print('%s %s: %d of %d differ by more than the last bit' % (label, family, bad, count))
                    status |= bad > 0
                    continue
                if options.live:
                    want = run(theirs, 'hash', family, seed, 0, count)
                else:
                    with open(os.path.join(RECORDING, '%s.xz' % family), 'rb') as handle:
                        want = lzma.decompress(handle.read())[:4 * count]
                got = run(ours, 'hash', family, seed, 0, count, extra)
                n = len(want) // 4
                pairs = zip(struct.unpack('<%dI' % n, want), struct.unpack('<%dI' % (len(got) // 4), got))
                bad = [k for k, (x, y) in enumerate(pairs) if x != y and (options.seed or (family, k) not in known)]
                for index in bad[:options.show]:
                    describe(ours, theirs, family, seed, index, extra)
                print('%s %s: %d of %d cases differ' % (label, family, len(bad), n))
                status |= bool(bad) or len(got) != len(want)
        return status


if __name__ == '__main__':
    sys.exit(main())
