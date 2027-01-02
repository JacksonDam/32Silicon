"""Run after tests/build_guest.py and tools/build_app.py. Checks what the app itself does: looking for new versions, replacing
itself with one, and updating everything at once. With a folder, it also draws the window's views there, without showing a window."""
import hashlib
import http.server
import json
import os
from pathlib import Path
import plistlib
import random
import shutil
import struct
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
    asked, answer, files, rest = [], (200, b'{}'), {}, 0

    def do_GET(self):
        self.asked.append((self.path, dict(self.headers)))
        status, body = self.files.get(self.path, self.answer)
        if status == 302:
            self.send_response(302)
            self.send_header('Location', body)
            self.send_header('Content-Length', '0')
            return self.end_headers()
        self.send_response(status)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        part = len(body) // 8 + 1
        try:
            for start in range(0, len(body), part):
                self.wfile.write(body[start:start + part])
                self.wfile.flush()
                time.sleep(self.rest)
        except OSError:  # the app wants no more of it
            pass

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
    look('the first look', 0, '0.10.0 shown', 1)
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
    look('after the clock was set back', 2 * day, '0.5.0.1 shown', 1)
    expect('switched off', shop.run(PROGRAM, 'want', 'off'), 'false true\n')
    look('a day later, switched off', 20 * day, '0.5.0.1', 0)
    expect('switched on', shop.run(PROGRAM, 'want', 'on'), 'true true\n')
    look('a day later, switched on', 20 * day, '0.5.0.1', 1)
    kept = plistlib.loads(settings.read_bytes())
    expect('the settings', sorted(kept), ['EnlargeFullScreen', 'FrameLimit', 'LastLookForReleases', 'LookForReleases', 'NewestRelease', 'RetinaMode', 'SharpPixels',
                                             'SquareCorners', 'SteadyFramesDoom3Prey', 'StretchFullScreen', 'UseCameraStrip', 'VSync'])
    settings.unlink()
    print('looking for a new version passed')


NOTES = """**New in 0.6.0**\r
\r
**Changes**
<!-- not this -->

- **Peggle:** `S32_X=1` helps. Thanks to @someone, see [the list](https://example.invalid/a).
  - deeper
- plain https://example.invalid/b.

```
./keep   this
```

**Install**

Download **32Silicon.app.zip** below.

**After it**

The **end** is here, and [this](file:///etc) is no link.
"""


def check_notes(shop):
    (shop.root / 'notes.md').write_bytes(NOTES.encode())
    expect('the release notes', shop.run(PROGRAM, 'notes', shop.root / 'notes.md').splitlines(), [
        'New in 0.6.0', 'Changes', '\u2022\tPeggle: S32_X=1 helps. Thanks to @someone, see the list.', '\u2022\tdeeper',
        '\u2022\tplain https://example.invalid/b.', './keep   this', 'After it', 'The end is here, and [this](file:///etc) is no link.',
        '-> the list https://example.invalid/a', '-> https://example.invalid/b https://example.invalid/b'])
    print('release notes passed')


def program(place, version, identifier='example.s32.renewed', **more):
    """an app that stands in for 32Silicon"""
    (place / 'Contents/MacOS').mkdir(parents=True)
    shutil.copy('/usr/bin/true', place / 'Contents/MacOS/32Silicon')
    (place / 'Contents/Resources').mkdir()
    (place / 'Contents/Resources/number').write_text(version)
    patch_apps.plist(place / 'Contents/Info.plist', CFBundleIdentifier=identifier, CFBundleExecutable='32Silicon', CFBundlePackageType='APPL',
                     CFBundleShortVersionString=version, **more)
    subprocess.run(['codesign', '-f', '-s', '-', place], check=True, capture_output=True)


def check_renewal(shop, server):
    site = f'http://127.0.0.1:{server.server_port}/releases/'
    del shop.env['S32_NO_NETWORK']
    folder = shop.root / 'Renewal'
    name = f'32Silicon {os.getpid()} {time.time_ns()}.app'
    app, new, archive = folder / name, shop.root / 'new/32Silicon.app', shop.root / 'new.zip'

    def offer(version='0.6.0', where='download/v/32Silicon.app.zip', digest=None, size=None, break_it=None, asset='32Silicon.app.zip', weight=0, **more):
        shutil.rmtree(new.parent, ignore_errors=True)
        archive.unlink(missing_ok=True)
        program(new, version, **more)
        if break_it:
            break_it(new)
        if weight:
            (new / 'Contents/Resources/weight').write_bytes(os.urandom(weight))
            subprocess.run(['codesign', '-f', '-s', '-', new], check=True, capture_output=True)
        subprocess.run(['ditto', '-c', '-k', '--keepParent', new, archive], check=True)
        body = archive.read_bytes()
        GitHub.files = {'/releases/download/v/32Silicon.app.zip': (302, '/elsewhere'), '/elsewhere': (200, body), '/other/32Silicon.app.zip': (200, body)}
        sums = 'sha256:' + hashlib.sha256(body).hexdigest() if digest is None else digest
        GitHub.answer = 200, json.dumps({'tag_name': 'v0.6.0', 'body': NOTES, 'assets': [
            {'name': 'sources.tar.xz', 'browser_download_url': site + 'download/v/sources.tar.xz', 'size': 5, 'digest': 'sha256:' + '0' * 64},
            {'name': asset, 'browser_download_url': where if '://' in where else site + where, 'size': size or len(body), 'digest': sums},
        ]}).encode()

    def renew(what, says, *more):
        said = shop.run(PROGRAM, 'renew', site + 'latest', site, app, *more).strip()
        if not said.startswith(says):
            raise SystemExit(f'{what}: {said!r} instead of {says!r}')
        works = [f.name for f in folder.iterdir() if f.name != name]
        number = (app / 'Contents/Resources/number').read_text()
        expect(what + ', what is there', (works, number), ([], '0.6.0' if says.startswith('installed') else '0.5.0'))

    folder.mkdir()
    program(app, '0.5.0')
    unsafe = 'This release has no app that 32Silicon can check.'
    offer(where='https://example.invalid/32Silicon.app.zip')
    renew('an app from somewhere else', unsafe)
    offer(where='../other/32Silicon.app.zip')
    renew('an app from beside the releases', unsafe)
    offer(digest='')
    renew('an app without a checksum', unsafe)
    offer(asset='Other.zip')
    renew('a release without the app', unsafe)
    offer(digest='sha256:' + '1' * 64)
    renew('another file', 'The download is damaged.')
    offer(size=1000)
    renew('a larger file', 'The download is larger than GitHub says.')
    offer(size=1 << 29)
    renew('a smaller file', 'The download is damaged.')
    offer(version='0.6.1')
    renew('another version', "The download isn't 32Silicon 0.6.0.")
    offer(identifier='example.s32.other')
    renew('another app', "The download isn't 32Silicon 0.6.0.")
    offer(break_it=lambda place: (place / 'Contents/Resources/number').write_text('0.6'))
    renew('a broken signature', "The new version's signature is broken.")
    offer(LSMinimumSystemVersion='99.0')
    renew('an app for a newer macOS', '32Silicon 0.6.0 needs macOS 99.0 or newer.')
    offer()
    GitHub.files['/elsewhere'] = 404, b''
    renew('a missing file', 'GitHub answered with error 404.')
    offer()
    folder.chmod(0o555)
    renew('a folder that is closed', "Nothing was changed, because 32Silicon can't write to")
    folder.chmod(0o755)
    offer(weight=4 << 20)
    GitHub.rest = 0.1
    renew('a download that is cancelled', 'idle true -', 'cancel')
    renew('a new version', f'installed true {app}')
    GitHub.rest = 0
    take_from_trash(shop, name, '.renewed')
    shutil.rmtree(app)
    program(app, '0.6.0')
    GitHub.files, shop.env['S32_NO_NETWORK'] = {}, '1'
    renew_off = shop.run(PROGRAM, 'renew', site + 'latest', site, app).strip()
    expect('without the network', renew_off, 'S32_NO_NETWORK keeps 32Silicon off the network.')
    settings = shop.root / 'Library/Application Support/32Silicon/Settings.plist'
    settings.unlink()
    print('replacing 32Silicon passed')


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
    expect('the first update of all', said[:4], ['3 games and 2 apps use an older version of 32Silicon.', 'Update 3 games and 2 apps to this version of 32Silicon?',
                                                 '1 game uses an older version of 32Silicon. 1', '2 games and 2 apps now use this version of 32Silicon.'])
    if len(said) != 5 or not said[4].startswith(f'Braid{mark}.app Nothing was changed'):
        raise SystemExit(f'the reason is {said[4:]}')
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


def check_list(shop):
    """the list of the apps that 32Silicon made, up to date or not, and a new one as soon as it is there"""
    folder = shop.root / 'Listed'
    folder.mkdir()
    shop.env['S32_APPLICATIONS'] = str(folder)
    original = patch_apps.Samples(shop).helpers(folder.with_name('originals'))
    for name in ('Firefox', 'Adium'):
        shop.run(patch_apps.TOOL, '--export', original, folder / (name + '.app'))
    shutil.copytree(original, folder / 'Not ours.app')
    patch_apps.age(folder / 'Firefox.app')
    adium, firefox = 'Adium: Exported with 32Silicon, settings', 'Firefox: Exported with 32Silicon 0.4, update, settings'
    expect('the list of apps', shop.run(PROGRAM, 'apps', folder / 'Pingus.app').splitlines(),
           [adium, firefox, '-', firefox, '-', adium, firefox, adium.replace('Adium', 'Pingus')])
    print('the list of apps passed')


def check_names(shop):
    """a game has the name that Steam shows for it, and an app the one that Finder shows"""
    root = shop.root / 'Named'
    apps = root / 'steamapps'
    original = patch_apps.Samples(shop).drm(shop.root / 'named')
    manifests = {600: ('Ores & Öfen', 'Ores'), 601: ('140', '140'), 602: ('Ärgernis', 'Aergernis'), 603: ('Harbor', 'Harbor'), 604: ('Harbor: Night', 'Harbor'),
                 605: ('Zebra', 'Zebra')}
    for id, (name, folder) in manifests.items():
        if not (apps / 'common' / folder).exists():
            shutil.copytree(original, apps / 'common' / folder / 'It.app')
        (apps / f'appmanifest_{id}.acf').write_text(f'"AppState"\n{{\n\t"appid"\t\t"{id}"\n\t"name"\t\t"{name}"\n\t"installdir"\t\t"{folder}"\n}}\n')
    common = {600: {'name': 'Ores & Ovens', 'name_localized': {'german': 'Erz und Ofen', 'japanese': '鉱石とかまど'}}, 601: {'name': 140},
              603: {'name': 'Harbor', 'name_localized': {'german': 'Hafen'}}, 604: {'name': 'Harbor: Night', 'name_localized': {'german': 'Hafen: Nacht'}},
              605: {'name': '', 'name_localized': {'german': ''}}, 999: {'name': 'Not here'}}
    info = {id: {'common': values, 'config': {'launch': {'0': {'executable': 'It.app'}}}} for id, values in common.items()}

    def registry(language):
        return ('"Registry"\n{\n\t"HKLM"\n\t{\n\t}\n\t"HKCU"\n\t{\n\t\t"Software"\n\t\t{\n\t\t\t"Other"\n\t\t\t{\n\t\t\t\t"language"\t\t"french"\n\t\t\t}\n'
                '\t\t\t"Valve"\n\t\t\t{\n\t\t\t\t"Steam"\n\t\t\t\t{\n\t\t\t\t\t"Path"\t\t"a \\"b\\" {"\n\t\t\t\t\t"Language"\t\t"%s"\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n}\n' % language)

    def steam(name, language=None, folder=None, single=None):
        place = shop.root / 'Steams' / name
        (place / 'appcache').mkdir(parents=True)
        (place / 'steamapps').symlink_to(apps)
        if language:
            (place / 'registry.vdf').write_text(registry(language))
        if folder:
            (place / 'appcache/appinfo').mkdir()
            for number, data in enumerate(folder):
                (place / f'appcache/appinfo/appinfo_{number:02x}.vdf').write_bytes(data)
        if single:
            (place / 'appcache/appinfo.vdf').write_bytes(single)
        return place

    parts = [patch_apps.app_info({id: info[id] for id in ids}) for ids in ((600, 999), (601, 603), (604, 605))]
    plain = '140 | Ärgernis | Harbor and 1 other game, also Harbor, Harbor: Night | Ores & Öfen | Zebra'
    english = ('140 | Ärgernis | Harbor and 1 other game, also Hafen, Hafen: Nacht, Harbor, Harbor: Night | '
               'Ores & Ovens, saved as Ores & Öfen, also Erz und Ofen, 鉱石とかまど | Zebra')
    german = ('140 | Ärgernis | Erz und Ofen, saved as Ores & Öfen, also Ores & Ovens, 鉱石とかまど | '
              'Hafen and 1 other game, saved as Harbor and 1 other game, also Hafen, Hafen: Nacht, Harbor, Harbor: Night | Zebra')
    forms = {f'version {version:x}': dict(single=patch_apps.app_info(info, version)) for version in (0x27, 0x28, 0x29)}
    forms['many files'] = dict(folder=[b'', b'not this', *parts])
    forms['both'] = dict(folder=parts, single=patch_apps.app_info({600: {'common': {'name': 'Old'}}}, 0x28))
    cases = [(f'{form}, {language}', steam(f'{form} {language}', language, **files), german if language == 'German' else english)
             for form, files in forms.items() for language in ('German', 'english', 'klingon', None)]
    cases += [('no file', steam('none', 'german'), plain)]
    for (what, _, wanted), found in zip(cases, shop.run(PROGRAM, 'names', *(place for _, place, _ in cases), '-AppleLocale', 'de_DE').splitlines()):
        expect(f'the names of games, {what}', found, wanted)
    damaged, chance = [], random.Random(6)
    for version in (0x27, 0x28, 0x29, 0x2a):
        whole = patch_apps.app_info(info, version)
        for number in range(60):
            data = bytearray(whole[:chance.randrange(len(whole))] if number % 2 else whole)
            for _ in range(number // 4):
                data[chance.randrange(len(data))] = chance.choice((0, 255, chance.randrange(256)))
            damaged.append(steam(f'damaged {version} {number}', 'german', **(dict(folder=[bytes(data)]) if version == 0x2a else dict(single=bytes(data)))))
    lines = shop.run(PROGRAM, 'names', *damaged).splitlines()
    expect('the names of games, damaged files', [line.count(' | ') for line in lines], [4] * len(damaged))

    folder = shop.root / 'Named apps'
    folder.mkdir()
    shop.env['S32_APPLICATIONS'] = str(folder)
    (original / 'Contents/Resources/en.lproj').mkdir(parents=True)
    (original / 'Contents/Resources/en.lproj/InfoPlist.strings').write_text(f'CFBundleDisplayName = "Shown";\n')
    information = plistlib.loads((original / 'Contents/Info.plist').read_bytes())
    patch_apps.plist(original / 'Contents/Info.plist', **{**information, 'CFBundleDisplayName': original.stem, 'CFBundleName': original.stem})
    for name in (original.stem, 'Renamed'):
        shop.run(patch_apps.TOOL, '--export', original, folder / (name + '.app'))
    expect('the names of apps', sorted(shop.run(PROGRAM, 'app names', original, folder / f'{original.stem}.app').splitlines()),
           sorted(['Renamed, Renamed, Renamed'] + [f'Shown, {original.stem}, {original.stem}'] + [f'Shown, {original.stem}'] * 2))
    print('names passed')


def check_search(shop):
    """the search finds a game by any of its names, however it is written, and the carousel follows each letter without a jump"""
    pairs = [(query, name, 'yes') for query, name in (
        ('arkham city', 'Batman: Arkham City™ GOTY'), ('CITY arkham', 'Batman: Arkham City™ GOTY'), ('half life', 'Half-Life 2'), ('halflife', 'Half-Life 2'),
        ('half-life2', 'Half-Life 2'), ('lego star', 'LEGO® Star Wars™ Saga'), ('star   wars', 'LEGO® Star Wars™ Saga'), ('assassins', 'Assassin’s Creed'),
        ("assassin's", 'Assassins Creed'), ('pokemon', 'Pokémon'), ('pokémon', 'POKEMON'), ('strasse', 'Straße'), ('STRASSE', 'Große Straße'), ('uber', 'Über'),
        ('orsted', 'Ørsted'), ('ae', 'Æon'), ('lodz', 'Łódź'), ('dragon', 'ＤＲＡＧＯＮ'), ('ｄｒａｇｏｎ', 'Dragon'), ('tom and', 'Tom & Huck'), ('tom & huck', 'Tom and Huck'),
        ('stalker', 'S.T.A.L.K.E.R.'), ('ポケット', 'ﾎﾟｹｯﾄ'), ('ぽけっと', 'ポケット'), ('石と', '鉱石とかまど'), ('зима', 'Долгая Зима'), ('', 'Anything'), ('!?', 'Anything'),
        ('vii', 'Quest Ⅶ'), ('erz', 'Ores & Ovens|Erz und Ofen'), ('ovens', 'Ores & Ovens|Erz und Ofen'), ('light', 'Moonlight'))]
    pairs += [(query, name, 'no') for query, name in (
        ('legoset', 'LEGO® Star Wars™ Saga'), ('arkham town', 'Batman: Arkham City™ GOTY'), ('tm', 'LEGO® Star Wars™ Saga'), ('enst', 'Ores & Ovens|Steel'),
        ('half  lives', 'Half-Life 2'), ('x', ''), ('owar', 'LEGO® Star Wars™ Saga'))]
    for (query, name, wanted), found in zip(pairs, shop.run(PROGRAM, 'search', *(part for query, name, _ in pairs for part in (query, name))).splitlines(), strict=True):
        expect(f'the search for {query!r} in {name!r}', found, wanted)
    both = 'Harbor and 1 other game'
    expect('the search in a library', shop.run(PROGRAM, 'found', shop.root / 'Steams/many files english', 'hafen', 'NACHT', 'かまど', 'ofen ores', 'o', 'nothing').splitlines(),
           [f'{found} | to patch: {count}' for found, count in
            ((both, 1), (both, 1), ('Ores & Ovens', 1), ('Ores & Ovens', 1), (f'{both} | Ores & Ovens', 2), ('', 0))])

    names = ['Amber Harbor', 'Copper Lighthouse', 'Half-Light', 'Half-Light 2', 'Harbor', 'Lighthouse', 'Zebra', 'かまど']
    def line(what, left, middle, text, place='field'):
        return f'{what}: {left} left, {middle} in the middle, “{text}” in the field, keys go to the {place}'
    wanted = ['Search games Search games true', line('at first', 8, 'Half-Light', '', 'carousel'), line('typed h', 6, 'Half-Light', 'h'),
              line('typed ha', 4, 'Half-Light', 'ha'), line('typed harbor', 2, 'Amber Harbor', 'harbor'), line('typed harbor x', 0, 'nothing', 'harbor x'),
              line('typed ', 8, 'Half-Light', ''), line('typed half', 2, 'Half-Light', 'half'), line('typed light', 4, 'Half-Light', 'light'),
              line('Return', 4, 'Half-Light', 'light', 'carousel'),
              line('Right, twice', 4, 'Lighthouse', 'light', 'carousel'), line('Esc', 8, 'Lighthouse', ''), line('Esc again', 8, 'Lighthouse', '', 'carousel'),
              line('composing k', 8, 'Lighthouse', 'k'), line('composing か', 1, 'かまど', 'か'),
              line('typed copper', 1, 'Copper Lighthouse', 'copper', 'carousel'), line('typed nothing like this', 0, 'nothing', 'nothing like this', 'carousel'),
              line('Esc in the carousel', 8, 'Lighthouse', '', 'carousel'),
              'said: 4 games match.', 'said: 1 game matches.', 'said: No games match “nothing like this”.']
    for mode in ('usual', 'calm'):
        expect(f'the search field, {mode}', shop.run(PROGRAM, 'field', mode, *names).splitlines(), wanted)
        # how far a box goes in one 144th of a second, how much that changes, the same for a flight, and how much it fades
        words = shop.run(PROGRAM, 'flights', mode).split()
        found = dict(zip(words[::2], map(float, words[1::2])))
        limits = dict(step=0.9, push=0.15, lift=0.012, blink=0.1, popped=0, wrong=0)
        if found.keys() != limits.keys() or any(found[name] > limit for name, limit in limits.items()):
            raise SystemExit(f'the carousel while searching, {mode}: {found}, at most {limits}')
    print('the search passed')


def check_intel64(shop):
    """what the window says about an app for 64-bit Intel Macs, which has no settings"""
    if not patch_apps_64.here():
        return
    original, app = patch_apps.Samples(shop).drm(shop.root / 'Wide'), shop.make(shop.root / 'Wide', 'Probe')
    shop.run(patch_apps.TOOL, '--export', app, app.with_name('Out.app'))
    expect('a 64-bit app', shop.run(PROGRAM, 'show', app, app.with_name('Out.app'), original).splitlines(),
           ['true no settings 64-bit Intel app No missing functions for 64-bit Intel', 'false no settings Exported with 32Silicon. There is nothing to update. not checked for 64-bit Intel',
            f"true {original.stem} Uses Steam's DRM; Steam must be running and signed in No missing functions for 32-bit Intel"])
    shutil.rmtree(shop.common)
    for name, source in (('Probe', app), ('Older', original)):
        shutil.copytree(source, shop.common / name / (name + '.app'))
    expect('Patch Shown', shop.run(PROGRAM, 'games', 'probe').splitlines()[2:],
           ["Older Uses Steam's DRM; Steam must be running and signed in for 32-bit Intel", 'Probe Patched with 32Silicon for 64-bit Intel'])
    shop.run(patch_apps.TOOL, '--restore', shop.common / 'Probe/Probe.app')
    expect('Patch All', shop.run(PROGRAM, 'games').splitlines(),
           ["Older true Uses Steam's DRM; Steam must be running and signed in", 'Probe true 64-bit Intel app', 'Older Patched with 32Silicon for 32-bit Intel',
            'Probe Patched with 32Silicon for 64-bit Intel'])
    print('64-bit apps passed')


def check_kinds(shop):
    """what Info says a program was built for, and whether Settings calls it an app or a game"""
    numbers = {'i386': 7, 'x86_64': 0x1000007, 'ppc': 18, 'ppc64': 0x1000012}

    def program(name, load=''):
        text = load.encode().ljust(64, b'\0')
        order = '>' if name.startswith('ppc') else '<'
        return struct.pack(order + '7I', 0xfeedfacf if '64' in name else 0xfeedface, numbers[name], 0, 2, 1, len(text) + 24, 0) + \
            bytes(4 if '64' in name else 0) + struct.pack(order + '6I', 0xc, len(text) + 24, 24, 0, 0, 0) + text

    def fat(*names):
        parts = [program(name) for name in names]
        head = struct.pack('>2I', 0xcafebabe, len(parts))
        for index, name in enumerate(names):
            head += struct.pack('>5I', numbers[name], 0, 4096 * (index + 1), len(parts[index]), 12)
        return head.ljust(4096, b'\0') + b''.join(part.ljust(4096, b'\0') for part in parts)

    gl, documents = '/System/Library/Frameworks/OpenGL.framework/Versions/A/OpenGL', {'CFBundleDocumentTypes': [{'CFBundleTypeName': 'Film'}]}
    samples = [(program('i386'), {}, '32-bit Intel app'), (program('x86_64'), {}, '64-bit Intel app'), (program('ppc'), {}, '32-bit PowerPC app'),
               (program('ppc64'), {}, '64-bit PowerPC app'), (fat('ppc', 'i386'), {}, '32-bit Intel app'), (fat('ppc', 'ppc64'), {}, '32-bit PowerPC app'),
               (b'Joy!peffpwpc'.ljust(64, b'\0'), {}, '32-bit PowerPC app'), (b'#!/bin/sh\n'.ljust(64), {}, '- app'),
               (program('i386', gl), {}, '32-bit Intel game'), (program('i386', gl), documents, '32-bit Intel app'),
               (program('i386', gl), {'LSApplicationCategoryType': 'public.app-category.video'}, '32-bit Intel app'),
               (program('i386'), {'LSApplicationCategoryType': 'public.app-category.puzzle-games', **documents}, '32-bit Intel game')]
    apps = []
    for index, (data, more, _) in enumerate(samples):
        app = shop.root / 'Kinds' / f'{index}.app'
        (app / 'Contents/MacOS').mkdir(parents=True)
        (app / 'Contents/MacOS/It').write_bytes(data)
        patch_apps.plist(app / 'Contents/Info.plist', CFBundleIdentifier=f'example.s32.kind{index}', CFBundleExecutable='It', **more)
        apps.append(app)
    expect('the kinds of apps', shop.run(PROGRAM, 'kind', *apps).splitlines(), [said for *_, said in samples])
    print('kinds of apps passed')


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
            check_notes(shop)
            check_kinds(shop)
            shop.env['S32_NO_NETWORK'] = '1'
            check_renewal(shop, server)
            check_update_all(shop)
            check_dropped(shop)
            check_list(shop)
            check_names(shop)
            check_search(shop)
            check_intel64(shop)
            return
        library(shop)
        more = [shop.make(shop.root / 'Wide', 'Text Editor')] if patch_apps_64.here() else []
        del shop.env['S32_NO_NETWORK']
        GitHub.answer = 200, b'{"tag_name": "v0.6.0"}'
        print(shop.run(PROGRAM, 'draw', sys.argv[1], f'http://127.0.0.1:{server.server_port}/', *more), end='')


if __name__ == '__main__':
    main()
