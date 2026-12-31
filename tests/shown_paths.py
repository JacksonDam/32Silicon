"""Run after tests/build_guest.py and tools/build_app.py. The place and the length of the path that an exported app sees, and that every function agrees on it."""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile

import build_guest

ROOT = Path(build_guest.ROOT)
SOURCES = ROOT / 'tests/shown_paths'
TOOL = os.environ.get('S32_APP_TOOL') or ROOT / 'build/32Silicon.app/Contents/MacOS/32Silicon'


def make_game(root):
    app = root / 'Game.app/Contents'
    helper, plugin = app / 'Resources/Helper.app/Contents', app / 'PlugIns/Part.bundle/Contents'
    for folder in (app / 'MacOS', app / 'Frameworks', helper / 'MacOS', plugin / 'MacOS'):
        folder.mkdir(parents=True)

    def build(name, target, *options, libraries=()):
        objects = build_guest.compile_sources([str(SOURCES / name)], str(root / 'objects'), [])
        build_guest.link(objects + [str(library) for library in libraries], str(target), 'compressed', options)

    library = app / 'Frameworks/liblibrary.dylib'
    build('library.m', library, '-dylib', '-install_name', '@executable_path/../Frameworks/liblibrary.dylib')
    build('plugin.m', plugin / 'MacOS/Part', '-dylib')
    build('game.m', app / 'MacOS/Game', libraries=[library])
    build('helper.m', app / 'MacOS/tool')
    shutil.copy2(app / 'MacOS/tool', helper / 'MacOS/Helper')
    (app / 'Resources/data.txt').write_text('data')
    for folder, name, kind, more in ((app, 'Game', 'APPL', {}), (helper, 'Helper', 'APPL', {}), (plugin, 'Part', 'BNDL', {'NSPrincipalClass': 'InPlugIn'})):
        (folder / 'Info.plist').write_bytes(plistlib.dumps(dict(
            CFBundlePackageType=kind, CFBundleExecutable=name, CFBundleName=name, LSBackgroundOnly=True,
            CFBundleIdentifier='example.s32.paths.' + name.lower(), **more)))
    return app.parent


def check_in(folder):
    with tempfile.TemporaryDirectory(prefix='shown paths ', dir=folder) as work:
        root = Path(work).resolve()
        home, shared = root / 'home', root / 'shared'
        clean = dict(HOME=str(home), CFFIXED_USER_HOME=str(home), TMPDIR=str(root) + '/', S32_HEADLESS='1', S32_NO_NETWORK='1',
                     S32_NO_IPC='1', S32_MUTE='1', S32_NO_LOG_FILE='1')

        def run(*command, status=0, **more):
            done = subprocess.run(command, cwd=work, env={**os.environ, **clean, **more}, timeout=90,
                                  stdout=subprocess.PIPE, text=True)
            assert done.returncode == status, (command, done.returncode, done.stdout)
            return done.stdout

        home.mkdir()
        exported = root / 'Exported.app'
        run(TOOL, '--export', make_game(root), exported)
        guest = exported / 'Contents/SharedSupport/32Silicon/Guest'
        real = guest / 'Game.app'
        old = home / 'Library/Application Support/32Silicon/Apps/0123abcd'
        old.parent.mkdir(parents=True, exist_ok=True)
        old.symlink_to(guest)

        def links(place):
            return sorted(p for p in place.iterdir()) if place.is_dir() else []

        def check(title, place, others=0, **more):
            before = links(place)
            # the first start makes the link; the name of the link is only known after it
            run(exported / 'Contents/MacOS/Exported', status=1, **more)
            made = [link for link in links(place) if link.resolve() == guest]
            assert len(made) == 1 and len(links(place)) == 1 + others, (title, before, links(place))
            shown = made[0] / 'Game.app'
            assert len(made[0].name) == 5, made
            text = run(exported / 'Contents/MacOS/Exported', shown, real, old / 'Game.app', **more)
            text += run(real / 'Contents/Resources/Helper.app/Contents/MacOS/Helper', shown, 'a helper app', **more)
            expected = [f'{how}: 0 wrong' for how in ('NSTask', 'a relative path', 'an empty environment', 'system')]
            lines = text.splitlines()
            assert lines[:4] == expected and lines[4].startswith('0 of ') and lines[5:] == ['a helper app: 0 wrong'], f'{title}\n{text}'
            assert links(place) == sorted([*made, *(p for p in before if p not in made)]), title
            print(f'{title} passed: {lines[4]}, {len(str(made[0])) - len(str(place.parent))} characters')
            return made[0]

        library = home / 'Library/32Silicon'
        first = check('Home folder', library)
        first.unlink()
        first.symlink_to(root / 'another app')
        second = check('Name in use', library, 1)
        assert second != first and os.readlink(first) == str(root / 'another app')
        shutil.rmtree(library)

        shared.mkdir()
        place = shared / f'32Silicon-{os.geteuid()}'
        check('Shared folder', place, S32_SHARED_FOLDER=str(shared))
        assert place.stat().st_mode & 0o777 == 0o700
        place.chmod(0o777)
        check('Shared folder that others can change', library, S32_SHARED_FOLDER=str(shared))
        shutil.rmtree(place)
        shutil.rmtree(library)
        place.symlink_to(root)
        check('Shared folder that is a link', library, S32_SHARED_FOLDER=str(shared))

        dotted = root / 'home.with.dots'
        dotted.mkdir()
        place = Path(os.path.realpath(subprocess.check_output(('getconf', 'DARWIN_USER_DIR'), text=True).strip())) / '32Silicon'
        made = check('Home folder with a dot', place, len(links(place)), HOME=str(dotted), CFFIXED_USER_HOME=str(dotted))
        made.unlink()
        if not links(place):
            place.rmdir()


if __name__ == '__main__':
    # Foundation leaves /private out of the paths in the second
    places = tempfile.gettempdir(), subprocess.check_output(('getconf', 'DARWIN_USER_TEMP_DIR'), text=True).strip()
    for folder in sorted({os.path.realpath(place) for place in places}):
        print(f'In {folder}')
        check_in(folder)
