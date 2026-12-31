"""Run after tests/build_guest.py and tools/build_app.py. Scans, patches, runs and restores made-up Steam games in a
temporary folder: loose programs beside libraries, damaged frameworks, and helpers that a shell starts."""
import concurrent.futures
import json
import os
from pathlib import Path
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile

import build_guest

ROOT = Path(build_guest.ROOT)
TOOL = os.environ.get('S32_APP_TOOL') or ROOT / 'build/32Silicon.app/Contents/MacOS/32Silicon'
RUNTIME = ROOT / 'build/arm64/32silicon'

HELLO = r'''#include <stdio.h>
extern int answer(void);
int main(void) { printf("answer %d\n", answer()); return 0; }
'''

ANSWER = 'int answer(void) { return 42; }\n'

SHELL = r'''#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
static void go(const char *folder, const char *program)
{
    char command[4096], line[256] = "";
    snprintf(command, sizeof(command), "cd '%s' && '%s' 'two words'", folder, program);
    FILE *f = popen(command, "r");
    if (f && fgets(line, sizeof(line), f)) line[strcspn(line, "\n")] = 0;
    int status = f ? pclose(f) : -1;
    printf("popen %s: %s, %d\n", program, line, WEXITSTATUS(status));
    fflush(stdout);
    strcat(command, " > /dev/null");
    status = system(command);
    printf("system %s: %d\n", program, WEXITSTATUS(status));
    fflush(stdout);
    pid_t child = fork();
    if (!child) {
        chdir(folder);
        execl(program, "own name", "two words", NULL);
        _exit(99);
    }
    waitpid(child, &status, 0);
    printf("exec %s: %d\n", program, WEXITSTATUS(status));
    fflush(stdout);
}
int main(int argc, char **argv)
{
    char folder[2048], other[2048];
    snprintf(folder, sizeof(folder), "%s", dirname(argv[0]));
    go(folder, "./Second");
    snprintf(other, sizeof(other), "%s/../Resources/bin", folder);
    go(other, "./third");
    snprintf(other, sizeof(other), "%s/../Resources/Inner.app/Contents/MacOS", folder);
    go(other, "./Inner");
    return 0;
}
'''

HELPER = r'''#include <mach-o/dyld.h>
#include <stdio.h>
#include <string.h>
int main(int argc, char **argv)
{
    char path[2048];
    unsigned size = sizeof(path);
    _NSGetExecutablePath(path, &size);
    printf("%s, %d bits, in %s\n", argv[0], (int)sizeof(void *) * 8, strrchr(path, '/') + 1);
    return argc == 2 && !strcmp(argv[1], "two words") ? 40 + argc : 1;
}
'''

SHELL_EXPECTED = ''.join('popen %s: %s, 32 bits, in %s, 42\nsystem %s: 42\nown name, 32 bits, in %s\nexec %s: 42\n' %
                         (p, p, p[2:], p, p[2:], p) for p in ('./Second', './third', './Inner'))


def plist(path, **info):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(plistlib.dumps(info))


class Workshop:
    def __init__(self, work):
        self.root = Path(work)
        self.common = self.root / 'steam/steamapps/common'
        self.common.mkdir(parents=True)
        self.env = dict(os.environ, HOME=work, CFFIXED_USER_HOME=work, TMPDIR=work + '/', S32_HEADLESS='1',
                        S32_NO_NETWORK='1', S32_NO_IPC='1', S32_MUTE='1', S32_NO_LOG_FILE='1',
                        S32_STEAM_ROOT=str(self.root / 'steam'))

    def run(self, *cmd):
        result = subprocess.run(cmd, cwd=self.root, env=self.env, timeout=45, capture_output=True, text=True)
        if result.returncode:
            raise SystemExit(f'{cmd[-1]}: status {result.returncode}\n{result.stdout}{result.stderr}')
        return result.stdout

    def build(self, name, text, library=None, install_name=None, room='40'):
        source = self.root / (name + '.c')
        source.write_text(text)
        objects = build_guest.compile_sources([str(source)], str(self.root / ('obj-' + name)), [])
        target = self.root / name
        build_guest.link(objects + ([str(library)] if library else []), str(target), 'compressed',
                         ['-headerpad', room] + (['-dylib', '-install_name', install_name] if install_name else []))
        return target

    def app(self, name, program):
        contents = self.common / name / (name + '.app') / 'Contents'
        (contents / 'MacOS').mkdir(parents=True)
        shutil.copy2(program, contents / 'MacOS/Game')
        plist(contents / 'Info.plist', CFBundleIdentifier='example.s32.' + name, CFBundleExecutable='Game',
              CFBundlePackageType='APPL', CFBundleName=name)
        return contents


def framework(library, folder, shape):
    def version(at):
        (at / 'Resources').mkdir(parents=True)
        shutil.copy2(library, at / 'Framework')
        plist(at / 'Resources/Info.plist', CFBundleIdentifier='example.s32.framework', CFBundleExecutable='Framework',
              CFBundlePackageType='FMWK')

    def top(link=None):
        for item in ('Framework', 'Resources'):
            inside = folder / 'Versions/A' / item
            if link:
                link(folder / item, 'Versions/Current/' + item)
            elif inside.is_dir():
                shutil.copytree(inside, folder / item)
            else:
                shutil.copy2(inside, folder / item)

    def current(name='A'):
        (folder / 'Versions/Current').symlink_to(name)

    links = lambda at, to: at.symlink_to(to)
    if shape == 'flat':
        folder.mkdir(parents=True)
        shutil.copy2(library, folder / 'Framework')
        return
    version(folder / 'Versions' / ('Current' if shape == 'only Current' else 'A'))
    if shape in ('whole', 'loose file', 'no Info.plist'):
        current()
        top(links)
        if shape == 'loose file':
            (folder / 'readme.txt').write_text('hello')
        if shape == 'no Info.plist':
            (folder / 'Versions/A/Resources/Info.plist').unlink()
    elif shape == 'Qt 4':
        (folder / 'Versions/A').rename(folder / 'Versions/4')
        (folder / 'Contents').mkdir()
        (folder / 'Versions/4/Resources/Info.plist').rename(folder / 'Contents/Info.plist')
        (folder / 'Framework.prl').write_text('QMAKE_PRL_TARGET = Framework')
        current('4')
        top(links)
    elif shape == 'copies for links':
        shutil.copytree(folder / 'Versions/A', folder / 'Versions/Current')
        top()
    elif shape == 'different copies':
        shutil.copytree(folder / 'Versions/A', folder / 'Versions/Current')
        (folder / 'Versions/Current/Resources/more.txt').write_text('more')
        top()
    elif shape == 'copies on top':
        current()
        top()
    elif shape == 'no Current':
        top()
    elif shape == 'text for links':
        (folder / 'Versions/Current').write_text('A')
        top(lambda at, to: at.write_text(to))
    elif shape == 'broken Current':
        current('B')
        top(links)


SHAPES = ['whole', 'flat', 'only A', 'only Current', 'copies for links', 'different copies', 'copies on top', 'no Current',
          'text for links', 'broken Current', 'loose file', 'no Info.plist', 'Qt 4']


def check_frameworks(shop):
    def one(shape):
        name = shape.replace(' ', '').replace('.', '')
        inside = {'flat': 'Framework', 'only Current': 'Versions/Current/Framework', 'Qt 4': 'Versions/4/Framework'}.get(shape, 'Versions/A/Framework')
        path = '@executable_path/../Frameworks/Framework.framework/' + inside
        library = shop.build('library-' + name, ANSWER, install_name=path)
        contents = shop.app(name, shop.build('hello-' + name, HELLO, library))
        framework(library, contents / 'Frameworks/Framework.framework', shape)
        shop.run(TOOL, '--patch', contents.parent)
        actual = shop.run(contents / 'MacOS/Game')
        return None if actual == 'answer 42\n' else f'framework {shape}: {actual!r}'

    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        wrong = [w for w in pool.map(one, SHAPES) if w]
    if wrong:
        raise SystemExit('\n'.join(wrong))
    print(f'{len(SHAPES)} framework shapes passed')


def check_full_header(shop):
    """codesign writes over the code of a library whose header has no room for a signature's load command"""
    library = shop.build('libfull.dylib', ANSWER, install_name='@executable_path/libfull.dylib', room='0')
    contents = shop.app('Full', shop.build('hello-full', HELLO, library))
    shutil.copy2(library, contents / 'MacOS/libfull.dylib')
    shop.run(TOOL, '--patch', contents.parent)
    if (contents / 'MacOS/libfull.dylib').read_bytes() != library.read_bytes():
        raise SystemExit('a library without room for a signature was changed')
    if shop.run(contents / 'MacOS/Game') != 'answer 42\n':
        raise SystemExit('the app beside a library without room for a signature does not run')
    print('library without room for a signature passed')


def check_loose(shop):
    folder = shop.common / 'Loose'
    folder.mkdir()
    library = shop.build('libloose.dylib', ANSWER, install_name='@executable_path/libloose.dylib')
    shutil.copy2(shop.build('hello-loose', HELLO, library), folder / 'game_osx')
    shutil.copy2(library, folder / 'libloose.dylib')
    for f in folder.iterdir():
        f.chmod(0o755)
    before = {f.name: f.read_bytes() for f in folder.iterdir()}

    def listed():
        return [Path(line.split('\t')[2]).name for line in shop.run(TOOL, '--scan').splitlines() if '/Loose/' in line]

    (folder / 'bin/tool.app/Contents').mkdir(parents=True)
    if listed() != ['game_osx']:
        raise SystemExit(f'the scan lists {listed()}')
    shutil.rmtree(folder / 'bin')
    tool = shop.app('tool', shop.build('tool', 'int main(void) { return 0; }\n')).parent
    (folder / 'bin').mkdir()
    shutil.move(tool, folder / 'bin/tool.app')
    if listed() != ['game_osx']:
        raise SystemExit(f'with a working helper app the scan lists {listed()}')
    shutil.rmtree(folder / 'bin')
    shop.run(TOOL, '--patch', folder / 'game_osx')
    if shop.run(folder / 'game_osx') != 'answer 42\n' or listed() != ['game_osx']:
        raise SystemExit('the loose program does not run')
    if shop.run(folder / 'game_osx', folder / 'libloose.dylib') != 'answer 42\n':
        raise SystemExit('the loose program does not run when its argument is a file')
    shutil.move(folder / 'libloose.dylib', folder / '32Silicon/libloose.dylib')
    shutil.copy2(folder / 'game_osx', folder / 'libloose.dylib')
    if listed() != ['game_osx']:
        raise SystemExit(f'with a library replaced the scan lists {listed()}')
    shop.run(TOOL, '--restore', folder / 'game_osx')
    if {f.name: f.read_bytes() for f in folder.iterdir()} != before:
        raise SystemExit('restoring did not put everything back')
    original = (folder / 'game_osx').read_bytes()
    shop.run(TOOL, '--patch', folder / 'game_osx')
    (folder / 'game_osx').write_bytes(original)
    if listed() != ['game_osx']:
        raise SystemExit(f'after Steam updated the game the scan lists {listed()}')
    shop.run(TOOL, '--patch', folder / 'game_osx')
    if shop.run(folder / 'game_osx') != 'answer 42\n':
        raise SystemExit('the loose program does not run after an update')
    shop.run(TOOL, '--restore', folder / 'game_osx')
    print('loose program passed')


SCRIPT = """#!/bin/bash
GAMEROOT=$(cd "${0%/*}" && echo $PWD)
export DYLD_LIBRARY_PATH="${GAMEROOT}"/bin:$DYLD_LIBRARY_PATH
if [ -z $GAMEEXE ]; then
	GAMEEXE=hl2_osx
fi
cd "$GAMEROOT"
STATUS=42
while [ $STATUS -eq 42 ]; do
	if [ "${NAME}" == "gdb" ]; then
		${NAME} "${GAMEROOT}"/${GAMEEXE} -x "$ARGSFILE"
	else
		${NAME} "${GAMEROOT}"/${GAMEEXE} "$@"
	fi
	STATUS=$?
done
exit $STATUS
"""

PLAYER = r"""#include <mach-o/dyld.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    char own[1024], folder[1024];
    uint32_t size = sizeof(own);
    _NSGetExecutablePath(own, &size);
    getcwd(folder, sizeof(folder));
    int again = access("started", F_OK) == 0;
    fclose(fopen("started", "w"));
    if (again) unlink("started");
    const char *libraries = getenv("DYLD_LIBRARY_PATH");
    printf("%s|%s|%s|%d", own, argv[0], folder, libraries && !strncmp(libraries, folder, strlen(folder)));
    for (int k = 1; k < argc; ++k) printf("|%s", argv[k]);
    printf("\n");
    return again ? 7 : 42;
}
"""


def check_script(shop):
    """Valve's games start through a script, and patching it leaves the program and its libraries alone"""
    program = shop.build('player', PLAYER)
    for name, variable in (('Half Script', 'GAME_DEBUGGER'), ('Other Script', 'DEBUGGER')):
        folder = shop.common / name
        folder.mkdir()
        game, script = folder / 'hl2_osx', folder / 'hl2.sh'
        shutil.copy2(program, game)
        script.write_text(SCRIPT.replace('NAME', variable))
        script.chmod(0o755)

        def files():
            return {str(f.relative_to(folder)): (f.read_bytes(), f.stat().st_mode) for f in folder.rglob('*') if f.is_file()}

        def state():
            return [line.split('\t')[1] for line in shop.run(TOOL, '--scan').splitlines() if f'/{name}/' in line]

        def play():
            result = subprocess.run([script, '-steam', '-game', 'two words'], capture_output=True, text=True, cwd='/', timeout=60, env=shop.env)
            root = folder.resolve()
            line = f'{root}/hl2_osx|{root}/hl2_osx|{root}|1|-steam|-game|two words'
            if result.returncode != 7 or [l.replace(str(folder), str(root)) for l in result.stdout.splitlines()] != [line, line]:
                raise SystemExit(f'{name} ended with {result.returncode} and printed {result.stdout!r} {result.stderr!r}, not {line!r} twice')

        before = files()
        for time in range(2):
            shop.run(TOOL, '--patch', game)
            changed = {k for k, v in files().items() if not k.startswith('32Silicon/') and v != before.get(k)}
            if state() != ['patched'] or changed != {'hl2.sh'} or files()['hl2.sh'][1] != before['hl2.sh'][1]:
                raise SystemExit(f'patching {name} left it {state()} and changed {changed}')
            play()
            if time == 0:
                script.write_bytes(before['hl2.sh'][0])
                if state() == ['patched']:
                    raise SystemExit(f'the scan misses that Steam put back the script of {name}')
                shop.run(TOOL, '--patch', game)
                play()
            shop.run(TOOL, '--restore', game)
            if files() != before:
                raise SystemExit(f'restoring {name} left {sorted(k for k, v in files().items() if v != before.get(k))}')

    folder = shop.common / 'Unused Script'
    folder.mkdir()
    shutil.copy2(program, folder / 'hl2_osx')
    script = SCRIPT.replace('NAME', 'DEBUGGER').replace('"$@"', '$@')
    (folder / 'hl2.sh').write_text(script)
    shop.run(TOOL, '--patch', folder / 'hl2_osx')
    if (folder / 'hl2.sh').read_text() != script or not (folder / '32Silicon/hl2_osx').exists():
        raise SystemExit('a script that Steam does not use was patched')
    shop.run(TOOL, '--restore', folder / 'hl2_osx')
    if (folder / 'hl2_osx').read_bytes() != Path(program).read_bytes() or (folder / '32Silicon').exists():
        raise SystemExit('restoring the program with an unused script went wrong')
    print('start scripts passed')


def check_older_build(shop):
    """Four of Valve's games only work in the older build that Steam offers as a beta"""
    for app, name, branch in (('240', 'Counter-Strike Source', 'previous_build'), ('320', 'Half-Life 2 Deathmatch', 'steam_legacy')):
        folder = shop.common / name
        (folder / 'bin').mkdir(parents=True)
        shutil.copy2(shop.build('older', 'int main(void) { return 0; }\n'), folder / 'bin/vrad_osx')
        (shop.common.parent / f'appmanifest_{app}.acf').write_text(
            f'"AppState"\n{{\n\t"appid"\t\t"{app}"\n\t"name"\t\t"{name}"\n\t"installdir"\t\t"{name}"\n}}\n')
        def lines():
            return [line for line in shop.run(TOOL, '--scan').splitlines() if f'/{name}' in line]
        if len(lines()) != 1 or branch not in lines()[0]:
            raise SystemExit(f'the scan does not ask for the older build of {name}: {lines()}')
        shutil.copy2(folder / 'bin/vrad_osx', folder / 'hl2_osx')
        if len(lines()) != 1 or 'hl2_osx' not in lines()[0] or '\tready' not in lines()[0]:
            raise SystemExit(f'the scan is wrong about the older build of {name}: {lines()}')
    print("older builds of Valve's games passed")


LAUNCHER = r'''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
int LauncherMain(int argc, char **argv)
{
    char folder[1024];
    getcwd(folder, sizeof(folder));
    const char *libraries = getenv("DYLD_LIBRARY_PATH");
    int right = libraries && !strncmp(libraries, folder, strlen(folder)) && !strncmp(libraries + strlen(folder), "/bin", 4);
    printf("%s in %s: %s, %s\n", argv[argc - 1], strrchr(folder, '/') + 1, right ? "right" : "wrong", strchr(libraries, ':') ? "more" : "only");
    return 0;
}
'''


def check_starter(shop):
    """Valve's Mac files of Team Fortress 2 lack the program that Steam starts"""
    folder = shop.common / 'No Starter'
    (folder / 'bin').mkdir(parents=True)
    shutil.copy2(shop.build('launcher.dylib', LAUNCHER, install_name='@loader_path/launcher.dylib'), folder / 'bin/launcher.dylib')

    def state():
        return [(line.split('\t')[1], Path(line.split('\t')[2]).name) for line in shop.run(TOOL, '--scan').splitlines() if '/No Starter' in line]

    for time in range(2):
        if state() != [('ready (no-starter)', 'hl2_osx')]:
            raise SystemExit(f'the scan does not offer to add the start program: {state()}')
        shop.run(TOOL, '--patch', folder / 'hl2_osx')
        if state() != [('patched', 'hl2_osx')]:
            raise SystemExit(f'the scan is wrong about the added start program: {state()}')
        for more in ({}, {'DYLD_LIBRARY_PATH': '/tmp'}):
            result = subprocess.run([folder / 'hl2_osx', '-game', 'tf'], capture_output=True, text=True, cwd='/', timeout=60,
                                    env={**shop.env, **more})
            if result.stdout != f'tf in No Starter: right, {"more" if more else "only"}\n':
                raise SystemExit(f'the added start program printed {result.stdout!r} {result.stderr!r}')
        shop.run(TOOL, '--restore', folder / 'hl2_osx')
        if (folder / 'hl2_osx').exists():
            raise SystemExit('restoring left the start program behind')
    print('added start program passed')


def check_shell(shop):
    helper = shop.build('helper', HELPER)

    def fill(contents):
        shutil.copy2(helper, contents / 'MacOS/Second')
        (contents / 'Resources/bin').mkdir(parents=True)
        shutil.copy2(helper, contents / 'Resources/bin/third')
        inner = contents / 'Resources/Inner.app/Contents'
        (inner / 'MacOS').mkdir(parents=True)
        shutil.copy2(helper, inner / 'MacOS/Inner')
        plist(inner / 'Info.plist', CFBundleIdentifier='example.s32.inner', CFBundleExecutable='Inner',
              CFBundlePackageType='APPL', CFBundleName='Inner')

    program = shop.build('shell', SHELL)
    contents = shop.app('Shell', program)
    fill(contents)
    exported = shop.root / 'Exported.app'
    shop.run(TOOL, '--export', contents.parent, exported)
    shop.run(TOOL, '--patch', contents.parent)
    for name, path in (('patched', contents / 'MacOS/Game'), ('exported', exported / 'Contents/MacOS/Exported')):
        actual = shop.run(path)
        if actual != SHELL_EXPECTED:
            raise SystemExit(f'{name} app with helpers printed\n{actual}instead of\n{SHELL_EXPECTED}')
        del shop.env['S32_NO_LOG_FILE']
        shop.run(path)
        shop.env['S32_NO_LOG_FILE'] = '1'
        logs = list((shop.root / 'Library/Logs/32Silicon').glob('*.log'))
        logged = ''.join(log.read_text() for log in logs)
        if not set(SHELL_EXPECTED.splitlines()) <= set(logged.splitlines()):
            raise SystemExit(f'{name} app with helpers logged\n{logged}')
        if ': started ' not in logged or '32silicon: ended (exit 0) after ' not in logged:
            raise SystemExit(f'{name} app logged no start or end\n{logged}')
        for log in logs:
            log.unlink()
        print(f'{name} app with helpers passed')


PROJECTOR = r'''// sdk: 10.6
#include <Carbon/Carbon.h>
#include <copyfile.h>
#include <mach-o/dyld.h>
#include <objc/objc-runtime.h>
#include <stdio.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
/* the last eight bytes are a mark and where the film begins */
static void film(const char *how, FILE *f, long size)
{
    unsigned char end[8];
    char text[16] = "";
    if (f && !fseek(f, -8, SEEK_END) && fread(end, 1, 8, f) == 8 && !memcmp(end, "FILM", 4)) {
        fseek(f, end[4] << 24 | end[5] << 16 | end[6] << 8 | end[7], SEEK_SET);
        fread(text, 1, 7, f);
    }
    if (f && !size) fseek(f, 0, SEEK_END), size = ftell(f);
    printf("%s: \"%s\" of %ld\n", how, text, size);
    if (f) fclose(f);
}
int main(int argc, char **argv)
{
    char path[2048];
    uint32_t size = sizeof(path);
    struct stat st;
    _NSGetExecutablePath(path, &size);
    film("stdio", fopen(path, "rb"), !stat(path, &st) ? (long)st.st_size : -1);
    FSRef ref;
    HFSUniStr255 data;
    SInt16 fork = 0;
    FSCatalogInfo info;
    unsigned char end[8] = "";
    FSGetDataForkName(&data);
    int err = FSPathMakeRef((UInt8 *)path, &ref, NULL);
    if (!err) err = FSGetCatalogInfo(&ref, kFSCatInfoDataSizes, &info, NULL, NULL, NULL);
    if (!err) err = FSOpenFork(&ref, data.length, data.unicode, fsRdPerm, &fork);
    if (!err) err = FSReadFork(fork, fsFromLEOF, -8, 8, end, NULL);
    printf("file manager: %d, the mark %d, of %d\n", err, !memcmp(end, "FILM", 4), (int)info.dataLogicalSize);
    film("freopen", freopen(path, "rb", fopen("/dev/null", "rb")), 0);
    char copy[2048];
    snprintf(copy, sizeof(copy), "%s/film copy", getenv("TMPDIR"));
    err = copyfile(path, copy, NULL, COPYFILE_DATA);
    film("copyfile", fopen(copy, "rb"), err);
    remove(copy);
    struct attrlist list = {ATTR_BIT_MAP_COUNT, 0, ATTR_CMN_NAME, 0, 0, ATTR_FILE_DATALENGTH, 0};
    struct { unsigned length; attrreference_t name; off_t size; char text[1024]; } __attribute__((packed)) reply;
    err = getattrlist(path, &list, &reply, sizeof(reply), 0);
    printf("getattrlist: %d, its name %d, of %d\n", err,
           !strcmp((char *)&reply.name + reply.name.attr_dataoffset, strrchr(path, '/') + 1), (int)reply.size);
    id files = ((id (*)(id, SEL))objc_msgSend)((id)objc_getClass("NSFileManager"), sel_registerName("defaultManager"));
    CFStringRef name = CFStringCreateWithFileSystemRepresentation(NULL, path);
    CFDictionaryRef about = ((void *(*)(id, SEL, CFStringRef, void *))objc_msgSend)(files, sel_registerName("attributesOfItemAtPath:error:"), name, NULL);
    long long length = -1;
    CFNumberGetValue(CFDictionaryGetValue(about, CFSTR("NSFileSize")), kCFNumberLongLongType, &length);
    printf("NSFileManager: of %d\n", (int)length);
    if (argc > 1) printf("%s\n", argv[1]);
    return 0;
}
'''


def check_projector(shop):
    """a program that reads what follows it in its file finds it there, wherever the program is and however it was built"""
    thin = shop.build('projector', PROJECTOR).read_bytes()
    header = struct.pack('>7I', 0xcafebabe, 1, 7, 3, 4096, len(thin), 12)
    fat = header.ljust(4096, b'\0') + thin
    script = '#include <stdio.h>\n#include <stdlib.h>\n#include <libgen.h>\n#include <string.h>\n' \
             'int main(int argc, char **argv) { char s[4096]; snprintf(s, 4096, "cd \'%s\' && ./Second && ../Resources/bin/third ' \
             '&& ../Resources/Inner.app/Contents/MacOS/Inner", dirname(argv[0])); return system(s); }\n'
    starter = shop.build('starter', script)
    for name, program in (('Thin', thin), ('Fat', fat), ('Padded', fat + b'\0' * 500)):
        whole = program + b'the film' + b'FILM' + struct.pack('>I', len(program))
        film = shop.root / 'film'
        film.write_bytes(whole)
        film.chmod(0o755)
        expected = f'stdio: "the fil" of {len(whole)}\nfile manager: 0, the mark 1, of {len(whole)}\n' \
                   f'freopen: "the fil" of {len(whole)}\ncopyfile: "the fil" of {len(whole)}\n' \
                   f'getattrlist: 0, its name 1, of {len(whole)}\nNSFileManager: of {len(whole)}\n'
        contents, helpers = shop.app('Film' + name, film), shop.app('Films' + name, starter)
        shutil.copy2(film, helpers / 'MacOS/Second')
        (helpers / 'Resources/bin').mkdir(parents=True)
        shutil.copy2(film, helpers / 'Resources/bin/third')
        inner = helpers / 'Resources/Inner.app/Contents'
        (inner / 'MacOS').mkdir(parents=True)
        shutil.copy2(film, inner / 'MacOS/Inner')
        plist(inner / 'Info.plist', CFBundleIdentifier='example.s32.film', CFBundleExecutable='Inner', CFBundlePackageType='APPL')
        loose = shop.common / ('Loose' + name)
        loose.mkdir()
        shutil.copy2(film, loose / 'film_osx')
        for what, app, count in (('app', contents, 1), ('app with helpers', helpers, 3)):
            exported = shop.root / f'{app.parent.stem} exported.app'
            shop.run(TOOL, '--export', app.parent, exported)
            shop.run(TOOL, '--patch', app.parent)
            for how, path in (('patched', app / 'MacOS/Game'), ('exported', exported / f'Contents/MacOS/{exported.stem}')):
                actual = shop.run(path)
                if actual != expected * count:
                    raise SystemExit(f'{name}, {how} {what} printed\n{actual}instead of\n{expected * count}')
        shop.run(TOOL, '--patch', loose / 'film_osx')
        if shop.run(loose / 'film_osx') != expected:
            raise SystemExit(f'{name}, the loose program does not find its film')
        shop.run(TOOL, '--restore', loose / 'film_osx')
        shop.run(TOOL, '--restore', contents.parent)
        shop.run(TOOL, '--restore', helpers.parent)
        for path in (loose / 'film_osx', contents / 'MacOS/Game', helpers / 'MacOS/Second', helpers / 'Resources/bin/third', inner / 'MacOS/Inner'):
            if path.read_bytes() != whole:
                raise SystemExit(f'{name}: {path} is not whole after a restore')
    print('programs with a film at their end passed')


CLOSES = r'''#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(void)
{
    char path[2048];
    close(2);
    snprintf(path, sizeof(path), "%s/saved", getenv("HOME"));
    int fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    snprintf(path, sizeof(path), "%s/shut/first", getenv("HOME"));
    int refused = open(path, O_CREAT | O_WRONLY, 0644);
    snprintf(path, sizeof(path), "%s/shut/second", getenv("HOME"));
    printf("%d %d %d %d\n", fd, refused, creat(path, 0644), (int)write(fd, "SAVE", 4));
    exit(0);
}
'''


RUNS_ANOTHER = '''#include <unistd.h>
int main(int argc, char **argv) { return argc < 2 ? 1 : execv(argv[1], argv + 1); }
'''


def check_settings(shop):
    """a patched game follows the app's settings from its next start"""
    points = ROOT / 'build/guest/nswindow_switched_mode_points.classic'
    game = shop.app('Settings', points) / 'MacOS/Game'
    shop.run(TOOL, '--patch', game.parents[2])
    shop.env['S32_HEADLESS_SCREEN'] = '2560x1440'

    def expect(settings, changes, name, picture='stretch=off\ncamera=off\ncorners=round\n', frames='limit=off\nvsync=game\n'):
        said = shop.run(TOOL, '--settings', *changes)
        if said != settings + picture + frames:
            raise SystemExit(f'the settings after {changes} are {said}')
        command = game if isinstance(game, tuple) else (game,)
        if (seen := shop.run(*command)) != (ROOT / f'tests/guest/{name}.expected').read_text():
            raise SystemExit(f'with {settings} after {changes} {command} sees {seen}')

    expect('enlarge=on\nscaling=smooth\nsteady=off\n', [], 'nswindow_switched_mode_points')
    expect('enlarge=off\nscaling=smooth\nsteady=off\n', ['enlarge=off'], 'nswindow_natural_points')
    expect('enlarge=off\nscaling=sharp\nsteady=off\n', ['scaling=sharp'], 'nswindow_natural_points')
    expect('enlarge=on\nscaling=smooth\nsteady=off\n', ['enlarge=on', 'scaling=smooth'], 'nswindow_switched_mode_points')
    # one game's settings count instead of those for all, until it follows them again
    one = f'game={game.parents[2]}'
    expect('enlarge=off\nscaling=smooth\nsteady=off\n', [one, 'enlarge=off'], 'nswindow_natural_points')
    expect('enlarge=on\nscaling=smooth\nsteady=off\n', [], 'nswindow_natural_points')
    expect('enlarge=off\nscaling=smooth\nsteady=off\n', ['enlarge=off'], 'nswindow_natural_points')
    expect('enlarge=on\nscaling=smooth\nsteady=off\n', [one, 'enlarge=on', 'camera=on', 'corners=square'],
           'nswindow_switched_mode_points', 'stretch=off\ncamera=on\ncorners=square\n')
    expect('enlarge=off\nscaling=smooth\nsteady=off\n', [one, 'reset'], 'nswindow_natural_points')
    expect('enlarge=on\nscaling=smooth\nsteady=off\n', ['enlarge=on'], 'nswindow_switched_mode_points')
    # an exported copy shares them; programs that are no apps have theirs by their folder in Steam's library
    usual, natural, folder = 'enlarge=on\nscaling=smooth\nsteady=off\n', 'enlarge=off\nscaling=smooth\nsteady=off\n', shop.common / 'Settings'
    copy = shop.root / 'A copy.app'
    shop.run(TOOL, '--export', shop.app('Settings again', points).parent, copy)
    info = plistlib.loads((copy / 'Contents/Info.plist').read_bytes())
    if info['CFBundleIdentifier'] != '32silicon.example.s32.Settings again':
        raise SystemExit(f'the copy is {info["CFBundleIdentifier"]}')
    loose = shop.common / 'Loose settings'
    loose.mkdir()
    shutil.copy2(points, loose / 'game_osx')
    (loose / 'game_osx').chmod(0o755)
    shop.run(TOOL, '--patch', loose / 'game_osx')
    game = copy / 'Contents/MacOS/A copy'
    expect(natural, [f'game={shop.common}/Settings again/Settings again.app', 'enlarge=off'], 'nswindow_natural_points')
    expect(usual, [f'game={copy}', 'reset'], 'nswindow_switched_mode_points')
    game = loose / 'game_osx'
    expect(usual, [], 'nswindow_switched_mode_points')
    expect(natural, [f'game={game}', 'enlarge=off'], 'nswindow_natural_points')
    expect(usual, [f'game={game}', 'reset'], 'nswindow_switched_mode_points')
    # apps in the same folder each have theirs, also one without an identifier and one that another starts; what is inside an app,
    # or is no app and started by one, follows that app
    contents = shop.app('Launcher', shop.build('runs another', RUNS_ANOTHER))
    inner = contents / 'Resources/Inner.app/Contents'
    (inner / 'MacOS').mkdir(parents=True)
    shutil.copy2(points, inner / 'MacOS/Inner')
    plist(inner / 'Info.plist', CFBundleIdentifier='example.s32.inner', CFBundleExecutable='Inner', CFBundlePackageType='APPL')
    second, nameless = shop.app('Second', points), shop.app('Nameless', points)
    plist(nameless / 'Info.plist', CFBundleExecutable='Game', CFBundlePackageType='APPL', CFBundleName='Nameless')
    apps = [app.parent.rename(folder / app.parent.name) for app in (contents, second, nameless)]
    launcher, second, nameless = [app / 'Contents/MacOS/Game' for app in apps]
    for app in apps:
        shop.run(TOOL, '--patch', app)
    shop.run(TOOL, '--settings', f'game={apps[0]}', 'enlarge=off')
    for game in ((second,), (launcher, second), (nameless,)):
        expect(usual, [f'game={game[-1].parents[2]}'], 'nswindow_switched_mode_points')
    inner = apps[0] / 'Contents/Resources/Inner.app'
    game = launcher, inner / 'Contents/MacOS/Inner'
    expect(natural, [f'game={inner}'], 'nswindow_natural_points')
    shutil.copy2(points, folder / 'outside')
    game = launcher, folder / 'outside'
    expect(natural, [f'game={apps[0]}'], 'nswindow_natural_points')
    game = nameless,
    expect(natural, [f'game={apps[2]}', 'enlarge=off'], 'nswindow_natural_points')
    game = second,
    expect(usual, [f'game={apps[1]}'], 'nswindow_switched_mode_points')
    for app in (apps[0], apps[2]):
        shop.run(TOOL, '--settings', f'game={app}', 'reset')
    del shop.env['S32_HEADLESS_SCREEN']
    game = shop.app('Limit', ROOT / 'build/guest/frame_limit.classic') / 'MacOS/Game'
    shop.run(TOOL, '--patch', game.parents[2])
    one = f'game={game.parents[2]}'

    def notes():
        log = shop.root / 'Library/Logs/32Silicon/Limit.log'
        del shop.env['S32_NO_LOG_FILE']
        shop.run(game)
        shop.env['S32_NO_LOG_FILE'] = '1'
        found = sorted(line for line in log.read_text().splitlines() if 'as the settings say' in line)
        log.unlink()
        return found

    expect(usual, [one, 'limit=100', 'vsync=off'], 'frame_limit', frames='limit=100\nvsync=off\n')
    said = [notes()]
    expect(usual, [], 'frame_limit')
    expect(usual, [one, 'reset'], 'frame_limit_off')
    said.append(notes())
    expect(usual, ['limit=100', 'vsync=on'], 'frame_limit', frames='limit=100\nvsync=on\n')
    said.append(notes())
    expect(usual, ['reset'], 'frame_limit_off')
    limit, sync = '32silicon: at most 100 frames a second, as the settings say', '32silicon: V-Sync is always %s, as the settings say'
    if said != [[sync % 'off', limit], [], [sync % 'on', limit]]:
        raise SystemExit(f'the logs say {said}')
    game = shop.app('Steady', ROOT / 'build/guest/steady_frames.classic') / 'MacOS/Game'
    shop.run(TOOL, '--patch', game.parents[2])
    expect('enlarge=on\nscaling=smooth\nsteady=on\n', ['steady=on'], 'steady_frames')
    expect('enlarge=on\nscaling=smooth\nsteady=off\n', ['steady=off'], 'steady_frames_off')
    print('settings passed')


TYPED = r'''import Foundation
let model = SettingsModel()
func say(_ what: String) {
    print(what, model.limitText.wrappedValue, Settings.games().limit, model.limitHint?.components(separatedBy: ". ").last ?? "-", separator: "|")
}
func type(_ texts: String...) {
    for text in texts {
        model.limitText.wrappedValue = text
        say("typed")
    }
}
model.limitChoice.wrappedValue = -1
say("other")
type("1", "14", "144", "14", "1", "", "2", "24", "240", "2400", "240")
model.endTyping()
say("left")
type("24", "2", "")
model.endTyping()
say("left")
type("75")
model.limitChoice.wrappedValue = 60
say("60")
model.limitChoice.wrappedValue = -1
type("", "9", "90")
model.reset()
say("reset")
'''

TYPED_EXPECTED = '''other||0|Until then there is no limit.
typed|1|0|Until then there is no limit.
typed|14|14|-
typed|144|144|-
typed|14|14|-
typed|1|0|Until then there is no limit.
typed||0|Until then there is no limit.
typed|2|0|Until then there is no limit.
typed|24|24|-
typed|240|240|-
typed|2400|0|Until then there is no limit.
typed|240|240|-
left|240|240|-
typed|24|24|-
typed|2|240|Until then the limit is 240.
typed||240|Until then the limit is 240.
left|240|240|-
typed|75|75|-
60|60|60|-
typed||60|Until then the limit is 60.
typed|9|60|Until then the limit is 60.
typed|90|90|-
reset||0|-
'''


def check_typed_limit(shop):
    """What is typed on the way to a frame limit, or away from one, never stays in force."""
    folder = shop.root / 'typed'
    folder.mkdir()
    (folder / 'main.swift').write_text(TYPED)
    sources = [path for path in sorted((ROOT / 'app/Sources').glob('*.swift')) if path.name != 'main.swift']
    sdk = subprocess.run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], check=True, capture_output=True, text=True).stdout.strip()
    subprocess.run(['xcrun', 'swiftc', '-sdk', sdk, *sources, folder / 'main.swift', '-o', folder / 'typed'], check=True, capture_output=True)
    if (said := shop.run(folder / 'typed')) != TYPED_EXPECTED:
        raise SystemExit(f'a typed limit\n{said}')
    print('typed limit passed')


def check_log(shop):
    """The log's descriptor may become a file of the program's."""
    app = shop.app('Closes', shop.build('closes', CLOSES)).parent
    shop.run(TOOL, '--patch', app)
    shut = shop.root / 'shut'
    shut.mkdir(mode=0o555)
    del shop.env['S32_NO_LOG_FILE']
    shop.run(app / 'Contents/MacOS/Game')
    shop.env['S32_NO_LOG_FILE'] = '1'
    saved, log = (shop.root / 'saved').read_text(), shop.root / 'Library/Logs/32Silicon/Closes.log'
    logged = log.read_text()
    if saved != 'SAVE':
        raise SystemExit(f'the program saved\n{saved}')
    if any(text not in logged for text in (': started ', '2 -1 -1 4\n', ': exit\n', '_main+', f'change {shut}/first: ', f'change {shut}/second: ', ': ended (exit 0) after ')):
        raise SystemExit(f'the log of a program that closes its descriptor\n{logged}')
    log.unlink()
    print('log of a program that closes its descriptor passed')


def check_nameless(shop):
    """Without CFBundleExecutable the program has the app's name, as in Wolfenstein: Enemy Territory."""
    contents = shop.app('Name Less', shop.build('nameless', 'int main(void) { return 0; }\n'))
    (contents / 'MacOS/Game').rename(contents / 'MacOS/Name Less')
    info = plistlib.loads((contents / 'Info.plist').read_bytes())
    del info['CFBundleExecutable']
    (contents / 'Info.plist').write_bytes(plistlib.dumps(info))
    shop.run(TOOL, '--patch', contents.parent)
    shop.run(contents / 'MacOS/Name Less')
    print('app without a program name passed')


def check_capitals(shop):
    """Info.plist says Enigma and the file is called enigma, or nothing names it and the app is Pingus.app"""
    program = shop.build('capitals', 'int puts(const char *);\nint main(void) { return puts("started") < 0; }\n')
    for name, named in (('Enigma', True), ('Pingus', False)):
        contents = shop.app(name, program)
        (contents / 'MacOS/Game').rename(contents / 'MacOS' / name.lower())
        plist(contents / 'Info.plist', CFBundleIdentifier='example.s32.' + name, CFBundlePackageType='APPL', CFBundleName=name,
              **({'CFBundleExecutable': name} if named else {}))
        exported = shop.root / f'Exported {name}.app'
        shop.run(TOOL, '--export', contents.parent, exported)
        shop.run(TOOL, '--patch', contents.parent)
        for path in (exported / 'Contents/MacOS' / exported.stem, contents / 'MacOS' / name):
            if (said := shop.run(path)) != 'started\n':
                raise SystemExit(f'{path} said {said!r}')
        shutil.rmtree(exported)
    print('program names in other capitals passed')


def check_colon_paths(shop):
    """a game of the Mac OS 9 days names the folder beside it as :Old Files:level"""
    program = shop.build('colons', 'int puts(const char *);\nint main(void) { return puts(":Old Files:level") < 0; }\n')
    shelf = shop.app('Old Game', program).parent.parent.rename(shop.common / 'Shelf')
    for name in ('Old Files', 'Other Files'):
        (shelf / name).mkdir()
        (shelf / name / 'level').write_text('1')
    exported = shop.root / 'Exported Old Game.app'
    shop.run(TOOL, '--export', shelf / 'Old Game.app', exported)
    beside = sorted(path.name for path in (exported / 'Contents/SharedSupport/32Silicon/Guest').iterdir())
    if beside != ['Old Files', 'Old Game.app']:
        raise SystemExit(f'in the exported app: {beside}')
    shutil.rmtree(exported)
    print('folders named with colons passed')


def check_plain_addresses(shop):
    """macOS refuses http:// to a program built today unless its Info.plist asks for it"""
    program = shop.build('plain', 'int main(void) { return 0; }\n')
    for name, rules in (('Old', None), ('Newer', {'NSAllowsLocalNetworking': True})):
        contents = shop.app(name, program)
        if rules:
            info = plistlib.loads((contents / 'Info.plist').read_bytes())
            plist(contents / 'Info.plist', **info, NSAppTransportSecurity=rules)
        exported = shop.root / f'Exported {name}.app'
        shop.run(TOOL, '--export', contents.parent, exported)
        shop.run(TOOL, '--patch', contents.parent)
        for path in (exported / 'Contents', contents):
            said = plistlib.loads((path / 'Info.plist').read_bytes()).get('NSAppTransportSecurity')
            if said != (rules or {'NSAllowsArbitraryLoads': True}):
                raise SystemExit(f'{path} has {said}')
        shutil.rmtree(exported)
    print('plain addresses passed')


ENDS = r'''#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
static volatile int ticks;
static void tick(int number) { ++ticks; }
__attribute__((noinline, optnone)) static void give_up(const char *how)
{
    if (!strcmp(how, "exit")) exit(3);
    if (!strcmp(how, "_exit")) _exit(0);
    if (!strcmp(how, "syscall")) syscall(SYS_exit, 0);
    if (!strcmp(how, "kill")) kill(getpid(), SIGKILL);
    if (!strcmp(how, "raise")) raise(SIGUSR1);
    if (!strcmp(how, "task")) task_terminate(mach_task_self());
    if (!strcmp(how, "abort")) abort();
    if (!strcmp(how, "exec")) execl("/usr/bin/true", "true", NULL);
    if (!strcmp(how, "alarm")) alarm(1), sleep(20);
    if (!strcmp(how, "timer")) {
        signal(SIGALRM, tick);
        signal(SIGUSR1, tick);
        alarm(1);
        while (!ticks) usleep(1000);
        raise(SIGUSR1);
        _exit(4);
    }
    if (!strcmp(how, "wait")) sleep(20);
    if (!strcmp(how, "fault")) CFTreeGetChildCount((CFTreeRef)CFSTR("no tree"));
    if (!strcmp(how, "pipe")) {
        int ends[2];
        pipe(ends);
        close(ends[0]);
        write(ends[1], "x", 1);
    }
}
int main(int argc, char **argv)
{
    signal(SIGTERM, SIG_IGN);
    raise(SIGTERM);
    give_up(argv[1]);
    puts("went on");
    return 0;
}
'''


def check_ends(shop):
    """A program that ends before it shows a window says in its log who ended it."""
    app = shop.app('Ends', shop.build('ends', ENDS)).parent
    shop.run(TOOL, '--patch', app)
    log = shop.root / 'Library/Logs/32Silicon/Ends.log'
    env = dict(shop.env)
    del env['S32_NO_LOG_FILE']
    killed = 'the run before this one stopped without a word'
    for how, status, *said in (('exit', 3, ': exit\n', '_give_up+', ': ended (exit 3) after '), ('_exit', 0, '_give_up+', ': ended (_exit 0) after '),
                               ('syscall', 0, '_give_up+', ': ended (syscall exit 0) after '), ('kill', -9, '_give_up+', ': ended (signal from itself 9) after '),
                               ('raise', -30, '_give_up+', ': ended (signal from itself 30) after '), ('task', -9, '_give_up+', ': ended (task_terminate 0) after '),
                               ('abort', -6, 'guest called abort() from ', '_give_up+'), ('exec', 0, 'the program turns into /usr/bin/true'),
                               ('alarm', -14, ': ended (signal 14) after '), ('timer', 4, '_give_up+', ': ended (_exit 4) after '), ('pipe', -13, ': ended (signal 13) after '), ('wait', -9), ('exit', 3, killed),
                               ('fault', (-4, -5, -10, -11), ': host fault ', ': ended (fault ', ': host fault\n', '_give_up+')):
        run = subprocess.Popen([app / 'Contents/MacOS/Game', how], cwd=shop.root, env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            run.wait(2 if how == 'wait' else 45)
        except subprocess.TimeoutExpired:
            run.kill()
        run.communicate()
        logged = log.read_text()
        wrong = [text for text in (': started ', *said) if text not in logged]
        if run.returncode not in (status if isinstance(status, tuple) else (status,)) or wrong or 'went on' in logged or (killed in logged) != (killed in said):
            raise SystemExit(f'{how}: status {run.returncode}, not in the log: {wrong}\n{logged}')
        log.unlink()
    print('reasons for an end passed')


def check_diagnostics(shop):
    """A program's crash reports are saved with its record, whatever bytes its texts hold."""
    app = shop.app('Bytes', shop.build('bytes', '#include <stdio.h>\nint main(void) { return fopen("no folder/L\\xf6we.dat", "r") != NULL; }\n')).parent
    shop.run(TOOL, '--patch', app)
    del shop.env['S32_NO_LOG_FILE']
    shop.run(app / 'Contents/MacOS/Game')
    shop.env['S32_NO_LOG_FILE'] = '1'
    logs, reports = shop.root / 'Library/Logs/32Silicon', shop.root / 'Library/Logs/DiagnosticReports'
    record = logs / 'Bytes.record.json'
    notes = json.loads(record.read_text())['notes']
    if notes != ['looked for no folder/L\\xf6we.dat, which is not there']:
        raise SystemExit(f'the record of a program with a Latin-1 text has the notes {notes}')
    reports.mkdir()
    (reports / 'Bytes.ips').write_text('{"bundleID": "example.s32.Bytes"}\n{}\n')
    for data in (record.read_bytes(), record.read_bytes().replace(b'\\\\xf6', b'\xf6')):
        record.write_bytes(data)
        listed = shop.run(TOOL, '--diagnostics')
        if 'Crash Reports/Bytes.ips' not in listed or 'Launch Records/Bytes.record.json' not in listed:
            raise SystemExit(f'the diagnostics with the record {data} are\n{listed}')
    for path in (reports / 'Bytes.ips', record, logs / 'Bytes.log'):
        path.unlink()
    reports.rmdir()
    print('diagnostics passed')


def check_broken(shop):
    """An app that lost a part of the patch says so in its log: it would seem to do nothing otherwise."""
    program = shop.build('broken', 'int main(void) { return 0; }\n')
    del shop.env['S32_NO_LOG_FILE']
    for name, reason in (('No image', 'Game: No such file or directory'), ('Old list', 'does not say any more which program'),
                         ('No library', 'libs32host.dylib is missing beside the runtime'), ('PowerPC image', 'has only PowerPC code')):
        contents = shop.app(name, program)
        original = (contents / 'Info.plist').read_bytes()
        shop.run(TOOL, '--patch', contents.parent)
        support, log = contents / 'SharedSupport/32Silicon', shop.root / f'Library/Logs/32Silicon/{name}.log'
        image = contents / plistlib.loads((contents / 'Info.plist').read_bytes())['S32GuestImage']
        if name == 'No image':
            image.unlink()
        elif name == 'Old list':
            (contents / 'Info.plist').write_bytes(original)
        elif name == 'PowerPC image':
            image.write_bytes(struct.pack('>7I', 0xfeedface, 18, 0, 2, 0, 0, 0).ljust(4096, b'\0'))
        elif not (support / 'Runtime/libs32host.dylib').exists():
            continue
        else:
            (support / 'Runtime/libs32host.dylib').unlink()
        result = subprocess.run([contents / 'MacOS/Game'], env=shop.env, capture_output=True, text=True, timeout=45)
        logged = log.read_text() if log.exists() else ''
        if not result.returncode or reason not in logged:
            raise SystemExit(f'{name}: status {result.returncode}, log\n{logged}')
        if 'image' in name:
            record = json.loads(log.with_suffix('.record.json').read_text())
            if record['exit'] != 'not loaded' or reason not in record['fatal']:
                raise SystemExit(f'{name}: record {record["exit"]}, {record["fatal"]}')
        shutil.rmtree(shop.common / name)
        shutil.rmtree(log.parent)
    shop.env['S32_NO_LOG_FILE'] = '1'
    print('apps that lost a part of the patch passed')


STARTER = r'''#include <libgen.h>
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
int main(int argc, char **argv)
{
    char program[2048];
    snprintf(program, sizeof(program), "%s/../../../../Started/Started.app/Contents/MacOS/Game", dirname(argv[0]));
    char *names[] = {"-profile", "Game", "Other", program};
    for (int k = 0; k < 8; ++k) {
        char *args[] = {names[k / 2], "\"GUEST\"", "-offline", NULL};
        pid_t child;
        int status;
        if (k % 2) {
            if (posix_spawn(&child, program, NULL, NULL, args, environ)) return 1;
        } else if (!(child = fork())) {
            execv(program, args);
            _exit(99);
        }
        if (waitpid(child, &status, 0) != child || status) return 2;
    }
    return 0;
}
'''

STARTED = r'''#include <stdio.h>
#include <string.h>
int main(int argc, char **argv)
{
    printf("%s", strstr(argv[0], "/Started.app/Contents/MacOS/Game") ? "path" : argv[0]);
    for (int k = 1; k < argc; ++k) printf("|%s", argv[k]);
    printf("\n");
    return 0;
}
'''


SIGNED = r'''#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
extern int SecCodeCopySelf(uint32_t, CFTypeRef *);
extern int SecCodeCheckValidity(CFTypeRef, uint32_t, CFTypeRef);
extern int SecRequirementCreateWithString(CFStringRef, uint32_t, CFTypeRef *);
extern int SecStaticCodeCreateWithPath(CFURLRef, uint32_t, CFTypeRef *);
extern int SecStaticCodeCheckValidity(CFTypeRef, uint32_t, CFTypeRef);
extern int SecCodeCopyGuestWithAttributes(CFTypeRef, CFDictionaryRef, uint32_t, CFTypeRef *);
extern const CFStringRef kSecGuestAttributePid;
#include <unistd.h>
int main(void)
{
    CFTypeRef code = NULL, mine = NULL, other = NULL, bundle = NULL, process = NULL;
    SecCodeCopySelf(0, &code);
    SecRequirementCreateWithString(CFSTR("identifier example.s32.Signed"), 0, &mine);
    SecRequirementCreateWithString(CFSTR("identifier example.s32.other"), 0, &other);
    printf("%d %d %d\n", SecCodeCheckValidity(code, 0, NULL), SecCodeCheckValidity(code, 0, mine), SecCodeCheckValidity(code, 0, other));
    int pid = getpid();
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberIntType, &pid);
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, (const void **)&kSecGuestAttributePid, (const void **)&number, 1,
                                                    &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    SecStaticCodeCreateWithPath(CFBundleCopyBundleURL(CFBundleGetMainBundle()), 0, &bundle);
    SecCodeCopyGuestWithAttributes(NULL, attributes, 0, &process);
    printf("%d %d\n", SecCodeCheckValidity(process, 0, mine), SecCodeCheckValidity(process, 0, other));
    enum { WITHOUT_RESOURCES = 1 << 2, NESTED = 1 << 3, STRICT = 1 << 4 };
    printf("bundle %d %d, strict %d, nested %d, without resources %d\n", SecStaticCodeCheckValidity(bundle, 0, mine),
           SecStaticCodeCheckValidity(bundle, 0, other), SecStaticCodeCheckValidity(bundle, STRICT, mine),
           SecStaticCodeCheckValidity(bundle, NESTED, NULL), SecStaticCodeCheckValidity(bundle, WITHOUT_RESOURCES, mine));
    return 0;
}
'''


def check_signed(shop):
    """a program that asks for its own signature hears about the original one, and only as long as nobody changed that"""
    program = shop.build('signed', SIGNED, room='400')
    process = '0 0 -67050\n0 -67050\n'
    right = process + 'bundle 0 -67050, strict 0, nested 0, without resources 0\n'
    changed = process + 'bundle -67054 -67050, strict -67054, nested -67054, without resources 0\n'
    helper = shop.build('helper', 'int main(void) { return 0; }\n')

    def sign(code):
        subprocess.run(['codesign', '--force', '--sign', '-', code], check=True, capture_output=True)

    def ask(what, game, files):
        for text, expected in (('one', right), ('two', changed), ('one', right)):
            (files / 'Resources/level.txt').write_text(text)
            if (said := shop.run(game)) != expected:
                raise SystemExit(f'{what} says {said} with level {text}')

    def signed_app():
        contents = shop.app('Signed', program)
        (contents / 'Resources').mkdir()
        (contents / 'Resources/level.txt').write_text('one')
        return contents

    for more in ('nothing', 'a program', 'an app', 'an app among its resources'):
        contents = shop.common / more / 'Signed.app/Contents'
        signed_app().parent.parent.rename(shop.common / more)
        inner = None
        if more == 'a program':
            shutil.copy2(helper, contents / 'MacOS/Helper')
            sign(contents / 'MacOS/Helper')
        if more.startswith('an app'):
            inner = 'Helpers' if more == 'an app' else 'Resources'
            (contents / inner).mkdir(exist_ok=True)
            inner += '/Inner.app/Contents'
            signed_app().parent.rename((contents / inner).parent)
            sign((contents / inner).parent)
        sign(contents.parent)
        exported = shop.root / f'Exported signed with {more}.app'
        shop.run(TOOL, '--export', contents.parent, exported)
        shop.run(TOOL, '--patch', contents.parent)
        guest = exported / 'Contents/SharedSupport/32Silicon/Guest/Signed.app/Contents'
        ask(f'the exported signed app with {more}', exported / 'Contents/MacOS' / exported.stem, guest)
        ask(f'the patched signed app with {more}', contents / 'MacOS/Game', contents)
        for files in (guest, contents) if inner else ():
            ask(f'{inner} in {files}', files / inner / 'MacOS/Game', files / inner)
    image = contents / 'SharedSupport/32Silicon/Game'
    code = bytearray(image.read_bytes())
    at = code.index(b'identifier example.s32.other')
    code[at + 23:at + 28] = b'OTHER'
    image.write_bytes(code)
    if not (said := shop.run(contents / 'MacOS/Game')).startswith('-67061 -67061'):
        raise SystemExit(f'the patched signed app says {said} after its program was changed')
    print('signed app passed')


RELEASE = r'''#include <stdio.h>
#include <sys/sysctl.h>
int main(void)
{
    char text[64] = "";
    size_t size = sizeof(text);
    sysctlbyname("kern.osrelease", text, &size, NULL, 0);
    printf("Darwin %s\n", text);
    return 0;
}
'''


def check_release(shop):
    """a program still runs on the system its Info.plist asked for before it was patched"""
    program = shop.build('release', RELEASE)
    for signed in (False, True):
        contents = shop.app('Release' + ' signed' * signed, program)
        info = plistlib.loads((contents / 'Info.plist').read_bytes())
        plist(contents / 'Info.plist', **info, LSMinimumSystemVersion='10.7.5')
        if signed:
            subprocess.run(['codesign', '--force', '--sign', '-', contents.parent], check=True, capture_output=True)
        exported = shop.root / 'Exported release.app'
        shop.run(TOOL, '--export', contents.parent, exported)
        shop.run(TOOL, '--patch', contents.parent)
        for path in (exported / 'Contents/MacOS/Exported release', contents / 'MacOS/Game'):
            if (said := shop.run(path)) != 'Darwin 11.4.2\n':
                raise SystemExit(f'{path} runs on {said}')
        shutil.rmtree(exported)
    print('system release passed')


def check_started_by_another(shop):
    """Age of Wonders III's launcher puts its first option where the name of the program belongs"""
    started = shop.app('Started', shop.build('started', STARTED)).parent
    starter = shop.app('Starter', shop.build('starter', STARTER)).parent
    shop.run(TOOL, '--patch', started)
    shop.run(TOOL, '--patch', starter)
    actual = shop.run(starter / 'Contents/MacOS/Game')
    expected = ''.join(f'{name}|"GUEST"|-offline\n' * 2 for name in ('-profile', 'path', 'Other', 'path'))
    if actual != expected:
        raise SystemExit(f'a patched app that another one starts got\n{actual}instead of\n{expected}')
    print('patched app started by another passed')


def check_python(shop):
    program = ROOT / 'build/guest/python_2_3.classic'
    if not program.exists():
        print('Python skipped: it needs the 10.6 SDK')
        return
    expected = (ROOT / 'tests/guest/python_2_3.expected').read_text()
    folder = shop.common / 'Loose Python'
    folder.mkdir()
    shutil.copy2(program, folder / 'game_osx')
    shop.run(TOOL, '--patch', folder / 'game_osx')
    exported = shop.root / 'Exported.app'
    app = shop.app('Python', program).parent
    shop.run(TOOL, '--export', app, exported)
    shop.run(TOOL, '--patch', app)
    for path in (folder / 'game_osx', exported / 'Contents/MacOS/Exported', app / 'Contents/MacOS/Game'):
        if shop.run(path) != expected:
            raise SystemExit(f'{path} does not run its scripts')
    for bundle in (exported, app):
        shop.run('codesign', '--verify', '--strict', bundle)
    print('Python passed')


CONSTANTS = r'''#include <CoreServices/CoreServices.h>
#include <mach-o/dyld.h>
#include <stdio.h>
int main(void)
{
    printf("%.0f %d %d\n", kCFAbsoluteTimeIntervalSince1904, _dyld_present(), kCFStreamSSLLevel != NULL);
    return 0;
}
'''


def check_missing_names(shop):
    """--check must not call constants missing that a program finds when it runs"""
    program = shop.build('constants', CONSTANTS)
    report = json.loads(shop.run(RUNTIME, '--check', program))
    if report['missing'] or shop.run(RUNTIME, program) != '3061152000 1 1\n':
        raise SystemExit(f'the check calls {[m["name"] for m in report["missing"]]} missing')
    print('names that the check calls missing passed')


def check_other_processors(shop):
    """An app without code for 32-bit Intel Macs is refused with the reason, and PowerPC parts of one that has some are named."""
    def thin(cpu, kind, order='>', magic=0xfeedface):
        return struct.pack(order + '7I', magic, cpu, 0, kind, 0, 0, 0).ljust(4096, b'\0')

    def fat(*slices):
        head = struct.pack('>2I', 0xcafebabe, len(slices))
        for k, (cpu, data) in enumerate(slices):
            head += struct.pack('>5I', cpu, 0, 4096 * (k + 1), len(data), 12)
        return head.ljust(4096, b'\0') + b''.join(data for _, data in slices)

    power, power64, intel64 = 18, 0x01000012, 0x01000007
    fragment = b'Joy!peffpwpc' + struct.pack('>7I', 1, 0, 0, 0, 0, 0, 0)
    powerpc = 'This is a PowerPC app. 32Silicon runs 32-bit Intel apps only.'
    rosetta = 'This is a 64-bit Intel app, which Rosetta runs. 32Silicon runs 32-bit Intel apps only.'
    programs = {
        'Panther': (thin(power, 2), 'powerpc', powerpc),
        'Tiger': (fat((power, thin(power, 2)), (power64, thin(power64, 2, magic=0xfeedfacf))), 'powerpc', powerpc),
        'Classic': (fragment, 'powerpc', powerpc),
        'Leopard': (fat((power, thin(power, 2)), (intel64, thin(intel64, 2, '<', 0xfeedfacf))), 'unreadable: ' + rosetta, rosetta),
        'Text': (b'nothing that runs, only some words', "unreadable: Its program file is missing or isn't a Mac program.",
                 "Its program file is missing or isn't a Mac program."),
    }
    if os.uname().machine != 'arm64':
        del programs['Leopard']
    wrong = []

    def expect(what, got, wanted):
        if got != wanted:
            wrong.append(f'{what}: {got!r} instead of {wanted!r}')

    for name, (data, verdict, text) in programs.items():
        program = shop.root / ('program ' + name)
        program.write_bytes(data)
        program.chmod(0o755)
        bundle = shop.app(name, program).parent
        expect(name, shop.run(TOOL, '--check-app', bundle).strip(), f'{name}.app: not checked ({verdict})')
        result = subprocess.run([TOOL, '--export', bundle, shop.root / 'Exported.app'], env=shop.env, capture_output=True, text=True)
        expect(name + ' exported', (result.returncode, result.stderr.strip()), (1, f"{name} can't be exported. {text}"))
        shutil.rmtree(shop.common / name)
    loose = shop.root / 'program Classic'
    result = subprocess.run([TOOL, '--open-archive', loose], env=shop.env, capture_output=True, text=True)
    expect('loose', (result.returncode, result.stderr.strip()),
           (1, 'program Classic is a PowerPC program. 32Silicon runs 32-bit Intel apps only.'))
    expect('loose program', shop.run(TOOL, '--check-app', loose).strip(), 'program Classic: not checked (powerpc)')

    library = shop.build('libmixed.dylib', ANSWER, install_name='@executable_path/../Frameworks/libmixed.dylib')
    contents = shop.app('Mixed', shop.build('mixed', HELLO, library))
    for path, data in (('Frameworks/libmixed.dylib', thin(power, 6)), ('Resources/Setup.app/Contents/MacOS/Setup', fragment),
                       ('Resources/both', fat((power, thin(power, 2)), (7, thin(7, 2, '<'))))):
        (contents / path).parent.mkdir(parents=True, exist_ok=True)
        (contents / path).write_bytes(data)
        (contents / path).chmod(0o755)
    lines = shop.run(TOOL, '--check-app', contents.parent).splitlines()
    expect('missing library', [line for line in lines if line.startswith('Needs')],
           ["Needs a library that isn't there: @executable_path/../Frameworks/libmixed.dylib"])
    expect('PowerPC parts', lines[-1], "PowerPC only, so the app can't use them: "
           'Contents/Frameworks/libmixed.dylib, Contents/Resources/Setup.app/Contents/MacOS/Setup')
    shutil.rmtree(shop.common / 'Mixed')

    contents = shop.app('Both Kinds', shop.build('folders', 'int main(void) { return 0; }\n'))
    for path, data in (('libs-intel/libsound.0.5.dylib', thin(7, 6, '<')), ('libs-intel/libpicture-1.2.0.11.2.dylib', thin(7, 6, '<')),
                       ('libs-ppc/libsound.0.5.dylib', thin(power, 6)), ('libs-ppc/libpicture-1.2.0.11.1.dylib', thin(power, 6)),
                       ('libs-ppc/libmovie.dylib', thin(power, 6))):
        (contents / path).parent.mkdir(parents=True, exist_ok=True)
        (contents / path).write_bytes(data)
    lines = shop.run(TOOL, '--check-app', contents.parent).splitlines()
    expect('PowerPC folder', lines[-1], "PowerPC only, so the app can't use it: Contents/libs-ppc/libmovie.dylib")
    (contents / 'libs-ppc/libmovie.dylib').unlink()
    lines = shop.run(TOOL, '--check-app', contents.parent).splitlines()
    expect('a folder for each processor', [line for line in lines if 'PowerPC' in line], [])
    shutil.rmtree(shop.common / 'Both Kinds')
    if wrong:
        raise SystemExit('\n'.join(wrong))
    print('apps for other processors passed')


def check_restore(shop):
    """what a game saves in its patched app, or Steam downloads into it, is in the original after a restore"""
    program = shop.build('restore', 'int main(void) { return 0; }\n', room='400')
    library = shop.build('libadded.dylib', ANSWER, install_name='@executable_path/libadded.dylib')

    def tree(app):
        return {str(f.relative_to(app)): f'-> {os.readlink(f)}' if f.is_symlink() else f.read_bytes()
                for f in app.rglob('*') if f.is_symlink() or f.is_file()}

    def write(contents, files):
        for name, text in files.items():
            (contents / name).parent.mkdir(parents=True, exist_ok=True)
            (contents / name).write_text(text)

    def restore(app):
        lines = shop.run(TOOL, '--restore', app).splitlines()
        trashed = Path(next(line for line in lines if line.startswith('in the Trash: '))[len('in the Trash: '):])
        if '.Trash' not in str(trashed) or not trashed.name.startswith(app.stem):
            raise SystemExit(f'the patched app went to {trashed}')
        found = tree(trashed)
        shutil.rmtree(trashed)
        return found

    def compare(what, app, expected):
        found = tree(app)
        wrong = sorted(name for name in found.keys() | expected.keys() if found.get(name) != expected.get(name))
        if wrong:
            raise SystemExit(f'{what}: {wrong}')

    contents = shop.app('Saver', program)
    app = contents.parent
    write(contents, {'Resources/level.txt': 'level', 'Resources/config.txt': 'music=1', 'Resources/old.txt': 'old',
                     'Saves/first.sav': 'one', 'Other.framework/Versions/A/Other': 'framework'})
    shutil.copy2(program, contents / 'Resources/helper')
    shutil.copy2(library, contents / 'MacOS/libgame.dylib')
    (contents / 'Frameworks').mkdir()
    shutil.move(contents / 'Other.framework', contents / 'Frameworks/Other.framework')
    (contents / 'Resources/link.txt').symlink_to('level.txt')
    (app / 'read me.txt').write_text('read me')
    before = tree(app)
    shop.run(TOOL, '--patch', app)
    restore(app)
    compare('a restore without a change', app, before)

    saved = {'Saves/first.sav': 'one and more', 'Saves/second/slot 2.sav': 'two', 'Resources/config.txt': 'music=0',
             'MacOS/scores.txt': '100', 'GameData/DLC/a/b.pak': 'downloaded', 'Resources/.hidden': 'hidden'}
    for turn in ('first', 'second'):
        shop.run(TOOL, '--patch', app)
        write(contents, saved)
        write(contents, {'Saves/turn.sav': turn})
        shutil.copy2(library, contents / 'GameData/DLC/libadded.dylib')
        (contents / 'Resources/old.txt').unlink(missing_ok=True)
        (contents / 'Resources/link.txt').unlink()
        (contents / 'Resources/link.txt').symlink_to('config.txt')
        expected = dict(before, **{f'Contents/{name}': text.encode() for name, text in saved.items()})
        expected['Contents/Saves/turn.sav'] = turn.encode()
        expected['Contents/GameData/DLC/libadded.dylib'] = library.read_bytes()
        expected['Contents/Resources/link.txt'] = '-> config.txt'
        gone = restore(app)
        compare(f'the {turn} restore', app, expected)
        if gone.get('Contents/Saves/turn.sav') != turn.encode() or 'Contents/SharedSupport/32Silicon/Game' not in gone:
            raise SystemExit('the app in the Trash is not complete')
        if app.with_name('Saver.app.bak').exists():
            raise SystemExit('the saved original is still there')

    shop.run(TOOL, '--patch', app)
    compare('patching again', contents / 'Saves', {'first.sav': b'one and more', 'second/slot 2.sav': b'two', 'turn.sav': b'second'})
    backup = app.with_name('Saver.app.bak')
    write(contents, {'Saves/new/last.sav': 'last'})
    patched = tree(app)
    (backup / 'Contents/Saves').chmod(0o500)
    refused = subprocess.run([TOOL, '--restore', app], cwd=shop.root, env=shop.env, capture_output=True, text=True)
    (backup / 'Contents/Saves').chmod(0o755)
    if not refused.returncode or 'Nothing was restored' not in refused.stderr + refused.stdout:
        raise SystemExit(f'a restore that could not copy says {refused.stdout}{refused.stderr}')
    compare('after a restore that could not copy', app, patched)

    older = shutil.copytree(backup, app.with_name('Saver.app.popsilicon'), symlinks=True)
    write(older / 'Contents', {'Resources/config.txt': 'PopSilicon', 'Resources/popsilicon.txt': 'PopSilicon'})
    expected = dict(tree(older), **{'Contents/Saves/new/last.sav': b'last'})
    restore(app)
    compare('back to PopSilicon', app, expected)
    print('restore passed')


def app_info(apps):
    """a file as in Steam's appcache/appinfo"""
    names, entries, settings = [], b'', b''

    def group(values):
        data = b''
        for key, value in values.items():
            if key not in names:
                names.append(key)
            number = struct.pack('<I', names.index(key))
            if isinstance(value, dict):
                data += b'\0' + number + group(value)
            elif isinstance(value, int):
                data += b'\2' + number + struct.pack('<i', value)
            else:
                data += b'\1' + number + value.encode() + b'\0'
        return data + b'\x08'

    for id, info in apps.items():
        data = bytes(20) + group({'appinfo': dict(appid=id, **info)})
        entries += struct.pack('<3I', id, len(settings), len(data)) + bytes(68)
        settings += data
    text = b''.join(name.encode() + b'\0' for name in names)
    header = struct.pack('<9I', 0x0756442a, 1, 0, 256, len(apps), len(entries), len(names), len(text), len(settings))
    return header + bytes(8) + entries + text + settings


def check_launch_folder(shop):
    """the folder Steam starts a game in is there after patching"""
    program = shop.build('launch', 'int main(void) { return 0; }\n', room='400')
    store = shop.root / 'steam/appcache/appinfo'
    store.mkdir(parents=True)

    def launch(program, folder, system='macos'):
        return dict(executable=program, workingdir=folder, config=dict(oslist=system))

    def patch(name, id, launches, whole=True):
        app = shop.app(name, program).parent
        (app.parents[2] / f'appmanifest_{id}.acf').write_text(
            f'"AppState"\n{{\n\t"appid"\t\t"{id}"\n\t"name"\t\t"{name}"\n\t"installdir"\t\t"{name}"\n}}\n')
        config = dict(launch={str(n): entry for n, entry in enumerate(launches)})
        data = app_info({id + 1: dict(common=dict(name='Another')), id: dict(common=dict(name=name), config=config)})
        (store / f'appinfo_{id % 256:02x}.vdf').write_bytes(data if whole else data[:-40])
        (app.parent / 'Kept').mkdir()
        (app.parent / 'Kept/file.txt').write_text('kept')
        shop.run(TOOL, '--patch', app)
        if (app.parent / 'Kept/file.txt').read_text() != 'kept':
            raise SystemExit('a folder that was there changed')
        return sorted(str(f.relative_to(app.parent)) for f in app.parent.rglob('*')
                      if f.is_dir() and '.app' not in str(f.relative_to(app.parent)) and f.name != 'Kept')

    game = 'Contents/MacOS/Game'
    found = patch('Folders', 700, [
        launch('Game\\Game.exe', 'Windows', 'windows'), launch('/Folders.app/' + game, 'Start'),
        launch('./Folders.app', 'Deep\\Inside/'), launch('Folders.app/' + game, 'Kept'), launch('Folders.app', './'),
        launch('Other.app/' + game, 'Elsewhere'), launch('Folders.app', '../Outside'),
        launch('Folders.app', 'Missing.app/Contents/MacOS'), dict(executable='Folders.app', config=dict(oslist='macos'))])
    if found != ['Deep', 'Deep/Inside', 'Start'] or (shop.common / 'Outside').exists() or (shop.common / 'Folders/Missing.app').exists():
        raise SystemExit(f'folders after patching: {found}')
    found = patch('Damaged', 900, [launch('Damaged.app/' + game, 'Start')], whole=False)
    if found:
        raise SystemExit(f'folders from a damaged file: {found}')
    print('launch folder passed')


STEAM = r'''#!/bin/sh
here=$(dirname "$0")
[ "$1" = +download_depot ] || while :; do sleep 1; done
echo "$2 $3" >> "$here/asked"
log="$here/../../../../logs/console_log.txt"
folder="$here/steamapps/content/app_$2/depot_$3"
case $(cat "$here/answer") in
refuse) echo "[today] Depot download failed : missing license for depot (No subscription) " >> "$log" ;;
send)
    mkdir -p "$folder/pc/$(cat "$here/folder")/deep"
    echo words > "$folder/pc/$(cat "$here/folder")/deep/file.sds"
    touch "$here/steamapps/content/app_$2/state_$2_$3.patch"
    printf '%s\n' "[today] Depot download complete : \"$here\\steamapps\\content\\app_$2\\depot_$3\" (manifest 1) " >> "$log" ;;
esac
'''


def check_language_files(shop):
    """language files that Steam leaves out are asked for when the game is patched"""
    program = shop.build('languages', 'int main(void) { return 0; }\n', room='400')
    app = shop.app('Mafia II', program).parent
    files = app.parent / 'Mafia2Data/pc'
    (files / 'sds').mkdir(parents=True)
    steam = shop.root / 'steam/Steam.AppBundle/Steam/Contents/MacOS'
    steam.mkdir(parents=True)
    (steam / 'steam_osx').write_text(STEAM)
    (steam / 'steam_osx').chmod(0o755)
    (shop.root / 'steam/logs').mkdir()
    old = '[before] Depot download complete : "depot_50153" (manifest 1)\n[before] Depot download failed : earlier\n'
    (shop.root / 'steam/logs/console_log.txt').write_text(old)
    content = steam / 'steamapps/content/app_50130'

    def patch(language, folder, answer):
        (app.parents[2] / 'appmanifest_50130.acf').write_text(
            '"AppState"\n{\n\t"appid"\t\t"50130"\n\t"name"\t\t"Mafia II (Classic)"\n\t"installdir"\t\t"Mafia II"\n'
            f'\t"UserConfig"\n\t{{\n\t\t"language"\t\t"{language}"\n\t}}\n}}\n')
        (steam / 'folder').write_text(folder)
        (steam / 'answer').write_text(answer)
        (steam / 'asked').write_text('')
        result = subprocess.run([TOOL, '--patch', app], env=dict(shop.env, S32_STEAM_PATIENCE='2'), capture_output=True, text=True, timeout=45)
        patched = app.with_name('Mafia II.app.bak').exists()
        if patched != (result.returncode == 0):
            raise SystemExit(f'{language}, {answer}: status {result.returncode}, patched {patched}\n{result.stdout}{result.stderr}')
        if patched:
            shop.run(TOOL, '--restore', app)
        there = sorted(f.name for f in files.iterdir())
        for name in there[1:]:
            if (files / name / 'deep/file.sds').read_text() != 'words\n':
                raise SystemExit(f'{name} is not whole')
        return (steam / 'asked').read_text().strip(), there, sorted(f.name for f in content.glob('*')), result.stderr.strip()

    def expect(what, found, asked, there, left=(), says=''):
        if found[:3] != (asked, ['sds', *there], list(left)) or (says not in found[3] if says else found[3]):
            raise SystemExit(f'{what}: {found}')

    expect('without Steam', patch('spanish', 'sds_spa', 'send'), '', [], says='Open Steam and sign in')
    running = subprocess.Popen([steam / 'steam_osx'])
    try:
        expect('refused', patch('spanish', 'sds_spa', 'refuse'), '50130 50153', [], says='missing license for depot (No subscription)')
        expect('no answer', patch('spanish', 'sds_spa', 'wait'), '50130 50153', [], says='signed in and online')
        expect('spanish', patch('spanish', 'sds_spa', 'send'), '50130 50153', ['sds_spa'])
        expect('there already', patch('spanish', 'sds_spa', 'refuse'), '', ['sds_spa'])
        (content / 'depot_50154').mkdir(parents=True)
        expect('a language the game lacks', patch('japanese', 'sds_en', 'send'), '50130 50154', ['sds_en', 'sds_spa'],
               ['depot_50154', 'state_50130_50154.patch'])
    finally:
        running.kill()
        running.wait()
    print('language files passed')


INSTALLER = r'''#include <libgen.h>
#include <stdio.h>
#include <string.h>
#include <mach-o/dyld.h>
int main(void)
{
    char path[2048], file[2300], line[100] = "nothing";
    unsigned size = sizeof(path);
    _NSGetExecutablePath(path, &size);
    snprintf(file, sizeof(file), "%s/../../../%s/%s", dirname(path), PLACE, "core.pimx");
    FILE *f = fopen(file, "r");
    if (f) fgets(line, sizeof(line), f), fclose(f);
    printf("%s\n", line);
    return 0;
}
'''


def check_installer(shop):
    """an installer brings its packages along, another app the folders its program or libraries name"""
    program = shop.build('install', 'static const char *place(void);\n#define PLACE place()\n' + INSTALLER +
                         'static const char *place(void) { static char s[] = "qbdl"; if (*s == 113) for (int k = 0; k < 4; ++k) --s[k]; return s; }\n', room='400')
    naming = shop.build('naming', 'const char *folder(void) { return "../Common/Data"; }\n', install_name='@executable_path/../Frameworks/naming.dylib')

    def app(folder, name, id, library=None):
        contents = shop.root / folder / (name + '.app') / 'Contents'
        (contents / 'MacOS').mkdir(parents=True)
        shutil.copy2(program, contents / 'MacOS' / name)
        if library:
            (contents / 'Frameworks').mkdir()
            shutil.copy2(library, contents / 'Frameworks/naming.dylib')
        plist(contents / 'Info.plist', CFBundleIdentifier=id, CFBundleExecutable=name, CFBundlePackageType='APPL')
        for kept in ('pack', 'en', 'Common', 'Other.app'):
            (shop.root / folder / kept).mkdir(exist_ok=True)
            (shop.root / folder / kept / 'core.pimx').write_text('the core package of ' + folder)
        return contents.parent

    def export(source, name):
        out = shop.root / 'out' / (name + '.app')
        out.parent.mkdir(exist_ok=True)
        shop.run(TOOL, '--export', source, out)
        guest = out / 'Contents/SharedSupport/32Silicon/Guest'
        return shop.run(out / 'Contents/MacOS' / name).strip(), sorted(f.name for f in guest.iterdir())

    results = [export(app('Disc', 'Install', 'example.s32.Install'), 'First'),
               export(app('Set', 'Start', 'example.s32.CoreSetup'), 'Second'),
               export(app('Place', 'Uninstaller', 'example.s32.Uninstall'), 'Third'),
               export(app('Suite', 'Draw', 'example.s32.draw', naming), 'Fourth'),
               export(app('Sketch', 'Sketch', 'example.s32.sketch'), 'Fifth')]
    expected = [('the core package of Disc', ['Common', 'Install.app', 'en', 'pack']),
                ('the core package of Set', ['Common', 'Start.app', 'en', 'pack']),
                ('nothing', ['Uninstaller.app']), ('nothing', ['Common', 'Draw.app']),
                ('the core package of Sketch', ['Common', 'Sketch.app', 'en', 'pack'])]
    if results != expected:
        raise SystemExit(f'exported installers: {results}')

    help = app('Help', 'Install', 'example.s32.Install').parent / 'payloads/AdobeHelp/InstallAdobeHelp'
    help.parent.mkdir(parents=True)
    help.write_text('not the program whose certificate was revoked')
    shop.run(TOOL, '--export', shop.root / 'Help/Install.app', shop.root / 'out/Help.app')
    if not (shop.root / 'out/Help.app/Contents/SharedSupport/32Silicon/Guest/payloads/AdobeHelp/InstallAdobeHelp').is_file():
        raise SystemExit('the export left out a file it does not know')

    disc = app('Again', 'Install', 'example.s32.Install').parent
    (disc / 'pack/core.pimx').write_text('x' * 3000000)
    grown = []
    for folder, name in (('ready', 'First'), ('ready', 'Second'), ('ready/more', 'Third'), ('later', 'Fourth')):
        (disc / folder).mkdir(parents=True, exist_ok=True)
        out = disc / folder / (name + '.app')
        said = shop.run(TOOL, '--export', disc / 'Install.app', out)
        if 'Copying pack (3 MB)' not in said:
            raise SystemExit(f'the export did not say how much it copies: {said}')
        grown.append(sorted(f.name for f in (out / 'Contents/SharedSupport/32Silicon/Guest').iterdir()))
    if grown != [['Common', 'Install.app', 'en', 'pack']] * 4:
        raise SystemExit(f'exported beside the installer: {grown}')
    print('installers passed')


def main():
    checks = [check_installer, check_launch_folder, check_language_files, check_restore, check_loose, check_script, check_older_build, check_starter, check_shell, check_projector, check_settings, check_typed_limit, check_log, check_ends, check_nameless, check_capitals, check_colon_paths, check_plain_addresses, check_signed, check_release, check_started_by_another, check_full_header, check_frameworks, check_python, check_missing_names, check_other_processors, check_broken, check_diagnostics]
    names = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix='patch apps ') as work:
        shop = Workshop(os.path.realpath(work))
        for check in checks:
            if not names or check.__name__[6:] in names:
                check(shop)


if __name__ == '__main__':
    main()
