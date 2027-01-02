"""Run after a build for this processor. A program that puts the pointer back for every picture, on the path of programs on the screen,
with a pretended pointer: the real one is neither read nor moved. argv: another 32silicon to try."""
import os
from pathlib import Path
import platform
import subprocess
import sys
import tempfile

import build_guest

ROOT = Path(build_guest.ROOT)
SOURCES = ROOT / 'tests/pointer_hand'
ARCH = platform.machine()
RUNTIME = sys.argv[1] if len(sys.argv) > 1 else ROOT / 'build' / ARCH / '32silicon'


def main():
    wrong = 0
    with tempfile.TemporaryDirectory() as work:
        hand, game = Path(work) / 'hand.dylib', Path(work) / 'game'
        subprocess.run(['clang', '-arch', ARCH, '-mmacosx-version-min=10.15', '-fno-objc-arc', '-Wall', '-Werror', '-dynamiclib', '-framework', 'AppKit',
                        '-framework', 'QuartzCore', '-o', hand, SOURCES / 'hand.m'], check=True)
        build_guest.link(build_guest.compile_sources([str(SOURCES / 'game.m')], work + '/objects', []), str(game), 'classic', ())
        env = dict(os.environ, HOME=work, CFFIXED_USER_HOME=work, TMPDIR=work + '/', S32_HEADLESS='0', S32_MUTE='1', S32_NO_NETWORK='1', S32_NO_LOG_FILE='1',
                   DYLD_INSERT_LIBRARIES=str(hand))
        for how in ('global', 'hi', 'event'):
            for where in ('main', 'thread'):
                for pause in ('old', 'new', 'private', 'none'):
                    done = subprocess.run([RUNTIME, game, how, where, pause], env=env, capture_output=True, text=True, timeout=60)
                    assert done.returncode == 0, (done.returncode, done.stderr)
                    seen = int(done.stdout)
                    steps = int([line for line in done.stderr.splitlines() if line.startswith('hand ')][0].split()[2])
                    good = steps * 0.6 < seen <= steps if pause in ('old', 'new') else seen == 0
                    wrong += not good
                    print('%-6s %-6s %-7s %s' % (how, where, pause, 'passed' if good else 'FAIL: the program saw %d of %d' % (seen, steps)))
    return 1 if wrong else 0


if __name__ == '__main__':
    sys.exit(main())
