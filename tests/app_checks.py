"""Run after tests/build_guest.py and tools/build_app.py. Checks what the app itself does: looking for new versions and
updating everything at once. With a folder, it also draws the window's views there, without showing a window."""
import http.server
import json
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import sys
import tempfile
import threading
import time

import patch_apps
import patch_apps_64

ROOT = patch_apps.ROOT
PROGRAM = ROOT / 'build/app' / f'checks-{os.uname().machine}'


def build():
    sources = [f for f in sorted((ROOT / 'app/Sources').glob('*.swift')) if f.name != 'main.swift'] + [ROOT / 'tests/app/main.swift']
    if PROGRAM.exists() and all(PROGRAM.stat().st_mtime > f.stat().st_mtime for f in sources):
        return
    sdk = subprocess.run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], check=True, capture_output=True, text=True).stdout.strip()
    target = 'arm64-apple-macos12.0' if os.uname().machine == 'arm64' else 'x86_64-apple-macos12.0'
    PROGRAM.parent.mkdir(parents=True, exist_ok=True)
    info = PROGRAM.with_suffix('.plist')
    info.write_bytes(plistlib.dumps({'CFBundleIdentifier': 'example.s32.checks', 'CFBundleShortVersionString': '0.5.0'}))
    embed = [part for word in ('-sectcreate', '__TEXT', '__info_plist', info) for part in ('-Xlinker', word)]
    result = subprocess.run(['xcrun', 'swiftc', '-target', target, '-sdk', sdk, *sources, *embed, '-o', PROGRAM], capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(result.stdout + result.stderr)


class GitHub(http.server.BaseHTTPRequestHandler):
    asked, answer = [], (200, b'{}')

    def do_GET(self):
        self.asked.append((self.path, dict(self.headers)))
        status, body = self.answer
        self.send_response(status)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_):
        pass


def expect(what, found, expected):
    if found != expected:
        raise SystemExit(f'{what}: {found!r} instead of {expected!r}')


def check_versions(shop):
    expect('the order of versions', shop.run(PROGRAM, 'order', '0.4', '0.4.0.0', '0.4.0.1', '0.5.0', 'v0.10.0', '1', '0.99').splitlines(),
           ['0.4 0.4.0.0 0.4.0.1 0.5.0 0.10.0 1 0.99', '= < < < < >'])
    expect('what is no version', shop.run(PROGRAM, 'order', '', 'v', '1..2', '1.x', '-1', '0.5.0-beta', '99999999999999999999').splitlines()[0],
           ' '.join(['none'] * 7))
    print('versions passed')


def check_releases(shop, server):
    address = f'http://127.0.0.1:{server.server_port}/releases/latest'
    settings = shop.root / 'Library/Application Support/32Silicon/Settings.plist'
    day, start = 86400, 1800000000

    def release(tag, status=200):
        GitHub.answer = status, json.dumps({'tag_name': tag, 'html_url': 'https://example.invalid', 'body': 'x' * 5000}).encode()

    def look(what, now, newer, asks, address=address, **more):
        before = len(GitHub.asked)
        result = subprocess.run([PROGRAM, 'look', address, '0.5.0', str(start + now)], env={**shop.env, **more}, capture_output=True, text=True, timeout=60)
        expect(what, (result.stdout.strip(), len(GitHub.asked) - before), (newer, asks))

    for command in ('--scan', '--scan-apps', '--settings'):
        shop.run(patch_apps.TOOL, command)
    if settings.exists():
        raise SystemExit('a command looked for a new version')
    environment = {name: value for name, value in shop.env.items() if name != 'S32_NO_NETWORK'}
    release('v0.10.0')
    look('without the network', 0, 'none', 0)
    if settings.exists():
        raise SystemExit('the app noted that it looked for a new version without the network')
    shop.env = environment
    look('the first look', 0, '0.10.0', 1)
    path, headers = GitHub.asked[-1]
    expect('what the app asks for', path, '/releases/latest')
    expect('what the app says', {name: value for name, value in headers.items() if name not in ('Host', 'Connection', 'Accept-Encoding')},
           {'User-Agent': '32Silicon', 'Accept': 'application/vnd.github+json', 'Accept-Language': 'en'})
    look('the same day', day - 60, '0.10.0', 0)
    release('v0.5.0')
    look('the next day', day + 60, 'none', 1)
    release('v0.4.0.1')
    look('an older one', 3 * day, 'none', 1)
    release('v0.5.0.1', 500)
    look('an error', 5 * day, 'none', 1)
    release('not a version')
    look('an answer without a version', 7 * day, 'none', 1)
    GitHub.answer = 200, b'<html>'
    look('another answer', 9 * day, 'none', 1)
    look('no connection', 11 * day, 'none', 0, address='http://127.0.0.1:1/')
    release('v0.5.0.1')
    look('the same day as no connection', 11 * day + 60, 'none', 0)
    look('after the clock was set back', 2 * day, '0.5.0.1', 1)
    expect('switched off', shop.run(PROGRAM, 'want', 'off'), 'false true\n')
    look('a day later, switched off', 20 * day, '0.5.0.1', 0)
    expect('switched on', shop.run(PROGRAM, 'want', 'on'), 'true true\n')
    look('a day later, switched on', 20 * day, '0.5.0.1', 1)
    kept = plistlib.loads(settings.read_bytes())
    expect('the settings', sorted(kept), ['EnlargeFullScreen', 'FrameLimit', 'LastLookForReleases', 'LookForReleases', 'NewestRelease', 'SharpPixels',
                                             'SquareCorners', 'SteadyFramesDoom3Prey', 'StretchFullScreen', 'UseCameraStrip', 'VSync'])
    settings.unlink()
    print('looking for a new version passed')


def library(shop, mark=''):
    """a Steam library and an Applications folder that an older version worked on"""
    old, samples = patch_apps.Old(shop), patch_apps.Samples(shop)
    shop.env['S32_APPLICATIONS'] = str(shop.root / 'Applications folder')
    original = samples.drm(shop.root)
    for name in ('Braid', 'Mini Ninjas', 'Victoria 2', 'Machinarium', 'Zuma Deluxe'):
        app = shop.common / name / (name + mark + '.app')
        app.parent.mkdir()
        shutil.copytree(original, app)
        if name in ('Braid', 'Victoria 2'):
            old.run('--patch', app)
        elif name == 'Machinarium':
            shop.run(patch_apps.TOOL, '--patch', app)
    half = shop.common / 'Half-Life 2'
    half.mkdir()
    old.run('--patch', samples.scripted(half))
    (shop.root / 'Applications folder').mkdir()
    for name, run in (('Firefox', old.run), ('Pingus', lambda *a: shop.run(patch_apps.TOOL, *a)), ('Adium', old.run)):
        run('--export', original, shop.root / 'Applications folder' / (name + mark + '.app'))
    (shop.root / 'Applications folder/Victoria 2.app').symlink_to(shop.common / 'Victoria 2' / f'Victoria 2{mark}.app')


def take_from_trash(shop, name, identifier='example.s32.Locked'):
    """The Trash can't be listed, so the name has to be one that nothing else there has."""
    volume = next(p for p in (shop.root, *shop.root.parents) if p.is_mount())
    places = [Path.home() / '.Trash' / name, volume / '.Trashes' / str(os.getuid()) / name]
    for app in places:
        info = app / 'Contents/Info.plist'
        if info.exists() and plistlib.loads(info.read_bytes())['CFBundleIdentifier'].endswith(identifier):
            return shutil.rmtree(app)
    raise SystemExit(f'{name} is not in the Trash')


def check_update_all(shop):
    mark = f' {os.getpid()} {time.time_ns()}'
    library(shop, mark)
    busy = shop.common / 'Braid'
    busy.chmod(0o555)
    said = shop.run(PROGRAM, 'update all').splitlines()
    busy.chmod(0o755)
    for name in ('Victoria 2', 'Firefox', 'Adium'):
        take_from_trash(shop, name + mark + '.app')
    expect('the first update of all', said[:3], ['3 games and 2 apps use an older version of 32Silicon.', '1 game uses an older version of 32Silicon. 1',
                                                 '2 games and 2 apps now use this version of 32Silicon.'])
    if len(said) != 4 or not said[3].startswith(f'Braid{mark}.app Nothing was changed'):
        raise SystemExit(f'the reason is {said[3:]}')
    print('updating everything at once passed')


def check_dropped(shop):
    """an app that is dropped on the window is also in its list, and only one part of the window updates it"""
    folder = shop.root / 'Dropped'
    folder.mkdir()
    shop.env['S32_APPLICATIONS'] = str(folder)
    mark = f' {os.getpid()} {time.time_ns()}'
    original = patch_apps.Samples(shop).helpers(folder.with_name('steam'))
    names = [name + mark + '.app' for name in ('Adium', 'Firefox')]
    whole = []
    for name in names:
        shop.run(patch_apps.TOOL, '--export', original, folder / name)
        whole.append(patch_apps.tree(folder / name))
    for form, expected in (('both', ['true', ' use an older version of 32Silicon. 1 0 | true false Exported with 32Silicon. There is nothing to update.']),
                           ('one by one', ['true', '1 app uses an older version of 32Silicon. 0 0 | true false Exported with 32Silicon. There is nothing to update.',
                                           '1 app uses an older version of 32Silicon. 0 0 | false false Exported with 32Silicon 0.4.',
                                           ' use an older version of 32Silicon. 1 0 | false false Exported with 32Silicon. There is nothing to update.'])):
        for name in names:
            patch_apps.age(folder / name)
        said = shop.run(PROGRAM, 'drop', form).splitlines()
        for name in names:
            take_from_trash(shop, name, 'example.s32.Helpers')
        expect(f'dropping an app, {form}', said, expected)
        for name, right in zip(names, whole):
            patch_apps.same(f'{name}, {form}', patch_apps.tree(folder / name), right)
    patch_apps.age(folder / names[0])
    subprocess.run(['ditto', '-c', '-k', '--keepParent', folder / names[0], folder / 'old.zip'], check=True)
    expect('an app in an archive', shop.run(PROGRAM, 'archive', folder / 'old.zip').splitlines(),
           ['false false Exported with 32Silicon 0.4. To update it, copy it out of old.zip and drop the copy here.', 'false'])
    print('dropping an app passed')


def check_intel64(shop):
    """what the window says about an app for 64-bit Intel Macs, which has no settings and which nobody has to patch"""
    if not patch_apps_64.here():
        return
    original, app = patch_apps.Samples(shop).drm(shop.root / 'Wide'), shop.make(shop.root / 'Wide', 'Probe')
    shop.run(patch_apps.TOOL, '--export', app, app.with_name('Out.app'))
    expect('a 64-bit app', shop.run(PROGRAM, 'show', app, app.with_name('Out.app'), original).splitlines(),
           ['true no settings 64-bit Intel app No missing functions', 'false no settings Exported with 32Silicon. There is nothing to update. not checked',
            f"true {original.stem} Uses Steam's DRM; Steam must be running and signed in No missing functions"])
    shutil.rmtree(shop.common)
    for name, source in (('Probe', app), ('Older', original)):
        shutil.copytree(source, shop.common / name / (name + '.app'))
    expect('Patch All', shop.run(PROGRAM, 'games').splitlines(),
           ["Older true true Uses Steam's DRM; Steam must be running and signed in", 'Probe true false 64-bit Intel app', 'Older Patched with 32Silicon', 'Probe 64-bit Intel app'])
    print('64-bit apps passed')


def main():
    build()
    server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), GitHub)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    with tempfile.TemporaryDirectory(prefix='app checks ') as work:
        shop = patch_apps_64.Workshop(os.path.realpath(work))
        shop.env['S32_APP_RUNTIME'] = str(Path(patch_apps.TOOL).parents[1] / 'Resources/Runtime')
        if len(sys.argv) == 1:
            check_versions(shop)
            check_releases(shop, server)
            check_update_all(shop)
            check_dropped(shop)
            check_intel64(shop)
            return
        library(shop)
        more = [shop.make(shop.root / 'Wide', 'Text Editor')] if patch_apps_64.here() else []
        del shop.env['S32_NO_NETWORK']
        GitHub.answer = 200, b'{"tag_name": "v0.6.0"}'
        print(shop.run(PROGRAM, 'draw', sys.argv[1], f'http://127.0.0.1:{server.server_port}/', *more), end='')


if __name__ == '__main__':
    main()
