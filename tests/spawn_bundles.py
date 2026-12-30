"""Run after tests/build_guest.py and tools/build_app.py. Only temporary apps are exported."""
import os
from pathlib import Path
import plistlib
import shutil
import subprocess
import tempfile

import build_guest

ROOT = Path(build_guest.ROOT)
TOOL = os.environ.get('S32_APP_TOOL') or ROOT / 'build/32Silicon.app/Contents/MacOS/32Silicon'

DRIVER = r'''// sdk: 10.6
#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
int main(int argc, char **argv)
{
    if (argc != 1) return 1;
    char *args[] = {"--helper name", "two words", NULL}, *env[] = {NULL};
    posix_spawnattr_t attr;
    cpu_type_t pref[] = {CPU_TYPE_I386, CPU_TYPE_ANY};
    size_t count;
    if (posix_spawnattr_init(&attr) || posix_spawnattr_setbinpref_np(&attr, 2, pref, &count) || count != 2) return 2;
    for (int i = 0; i < 4; ++i) {
        pid_t pid;
        int status;
        if (posix_spawn(&pid, "./Universal Helper", NULL, i % 2 ? &attr : NULL, args, env)) return 3;
        if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return 4;
        printf("%d\n", WEXITSTATUS(status));
    }
    return posix_spawnattr_destroy(&attr);
}
'''

HELPER = r'''#include <string.h>
int main(int argc, char **argv)
{
    if (argc != 2 || strcmp(argv[0], "--helper name") || strcmp(argv[1], "two words")) return 90;
    return sizeof(void *) * 8;
}
'''

DATA = r'''#include <stdio.h>
#include <string.h>
#include <unistd.h>
extern int which_library(void);
int main(int argc, char **argv)
{
    char folder[2048], word[32] = "", other[] = "?otes.txt", maps[] = "?aps Data/two.txt";
    snprintf(folder, sizeof(folder), "%s", argv[0]);
    char *app = strstr(folder, ".app/");
    while (app && app > folder && *app != '/') --app;
    if (!app) return 1;
    *app = 0;
    printf("process number %d, library %d\n", argc == 2 && !strncmp(argv[1], "-psn_0_", 7), which_library());
    if (chdir(folder)) return 2;
    FILE *level = fopen("levels/one.txt", "r");
    if (level) fgets(word, sizeof(word), level);
    other[0] = (char)('m' + (argc > 0));
    maps[0] = (char)('L' + (argc > 0));
    printf("level %s, unrelated file %d, maps %d\n", word, access(other, F_OK) == 0, access(maps, F_OK) == 0);
    return 0;
}
'''

FOLDERS = r'''// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void judge(const char *how, const char *name, int *bad)
{
    if (!strpbrk(name, "./\\:")) return;
    ++*bad;
    printf("%s: \"%s\" is not allowed\n", how, name);
}

/* the way Qt 4 looks for links and aliases above its program */
static void walk(const char *how, const char *path)
{
    char part[PATH_MAX], target[PATH_MAX];
    int links = 0, aliases = 0, missing = 0;
    for (const char *end = path; end; ) {
        end = strchr(end + 1, '/');
        snprintf(part, sizeof(part), "%.*s", end ? (int)(end - path) : (int)strlen(path), path);
        struct stat st;
        FSRef ref;
        Boolean alias = 0, folder;
        if (lstat(part, &st) || FSPathMakeRef((const UInt8 *)part, &ref, NULL) || FSIsAliasFile(&ref, &alias, &folder)) ++missing;
        else if (S_ISLNK(st.st_mode) || readlink(part, target, sizeof(target)) >= 0) ++links;
        LSItemInfoRecord info = {0};
        LSCopyItemInfoForRef(&ref, kLSRequestBasicFlagsOnly, &info);
        aliases += alias || (info.flags & kLSItemInfoIsAliasFile);
    }
    printf("%s: links %d, aliases %d, missing %d\n", how, links, aliases, missing);
}

int main(int argc, char **argv)
{
    ProcessSerialNumber self = {0, kCurrentProcess};
    FSRef at, up;
    HFSUniStr255 wide;
    FSCatalogInfo info;
    FSSpec spec, inside;
    int bad = 0, levels = 0, steps = 0;
    char name[1024], path[PATH_MAX], real[PATH_MAX], folder[PATH_MAX];

    if (GetProcessBundleLocation(&self, &at)) return 1;
    while (!FSGetCatalogInfo(&at, kFSCatInfoNodeID, &info, &wide, NULL, &up) && info.nodeID != fsRtDirID) {
        CFStringRef s = CFStringCreateWithCharacters(NULL, wide.unicode, wide.length);
        CFStringGetCString(s, name, sizeof(name), kCFStringEncodingUTF8);
        CFRelease(s);
        if (levels++) judge("FSRef", name, &bad);
        else printf("%s\n", name);
        at = up;
    }

    GetProcessBundleLocation(&self, &at);
    FSGetCatalogInfo(&at, kFSCatInfoNone, NULL, NULL, &spec, NULL);
    long directory = spec.parID;
    while (directory != fsRtDirID) {
        Str255 text = {0};
        CInfoPBRec pb;
        memset(&pb, 0, sizeof(pb));
        pb.dirInfo.ioNamePtr = text;
        pb.dirInfo.ioVRefNum = spec.vRefNum;
        pb.dirInfo.ioDrDirID = directory;
        pb.dirInfo.ioFDirIndex = -1;
        if (PBGetCatInfoSync(&pb) || ++steps > 40) return 2;
        snprintf(name, sizeof(name), "%.*s", text[0], text + 1);
        judge("FSSpec", name, &bad);
        directory = pb.dirInfo.ioDrParID;
    }
    printf("same depth %d, bad names %d\n", steps == levels - 1, bad);
    printf("found inside %d\n", FSMakeFSSpec(spec.vRefNum, spec.parID, (ConstStr255Param)"\x1e:Guest.app:Contents:Info.plist", &inside));

    if (FSRefMakePath(&at, (UInt8 *)path, sizeof(path)) || !realpath(path, real)) return 3;
    if (chdir(path) || !getcwd(folder, sizeof(folder))) return 4;
    printf("one path %d %d, no other app %d\n", !strcmp(path, real), !strcmp(path, folder), strstr(path, ".app/") == NULL);
    FSRef again;
    printf("same again %d\n", !FSPathMakeRef((const UInt8 *)argv[0], &up, NULL) && !FSPathMakeRef((const UInt8 *)path, &again, NULL) &&
                               !FSCompareFSRefs(&at, &again) && !strncmp(argv[0], path, strlen(path)));
    walk("shown path", argv[0]);
    walk("real path", argv[1]);
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix='spawn bundles ') as work:
        root = Path(work)
        env = dict(os.environ, HOME=work, CFFIXED_USER_HOME=work, TMPDIR=work + '/', S32_HEADLESS='1',
                   S32_NO_NETWORK='1', S32_NO_IPC='1', S32_MUTE='1', S32_NO_LOG_FILE='1')

        def run(*cmd):
            return subprocess.run(cmd, cwd=work, env=env, timeout=45, check=True, stdout=subprocess.PIPE,
                                  text=True).stdout

        def compile_guest(name, text, target, *extra):
            source = root / (name + '.c')
            source.write_text(text)
            objects = build_guest.compile_sources([str(source)], str(root / 'obj'), [])
            build_guest.link(objects + [str(e) for e in extra if not str(e).startswith('-')], str(target), 'compressed',
                             [str(e) for e in extra if str(e).startswith('-')])

        bundle = root / 'Guest.app'
        mac = bundle / 'Contents/MacOS'
        mac.mkdir(parents=True)

        def check_export(name, executable, expected, *args):
            info = dict(CFBundlePackageType='APPL', CFBundleIdentifier='example.s32.helper', CFBundleName='Guest',
                        LSBackgroundOnly=True)
            if executable:
                info['CFBundleExecutable'] = executable
            (mac.parent / 'Info.plist').write_bytes(plistlib.dumps(info))
            output = root / (name + '.app')
            source = bundle
            if (root / 'Game').exists():
                source = Path(shutil.move(bundle, root / 'Game'))
            run(TOOL, '--export', source, output)
            actual = run(output / 'Contents/MacOS' / name, *args)
            if actual != expected:
                raise SystemExit(f'{name} expected {expected!r}, got {actual!r}')
            print(f'{name} passed')

        shutil.copy2(ROOT / 'build/guest/spawn.classic', mac / 'Driver')
        check_export('Plain export', 'Driver', (ROOT / 'tests/guest/spawn.expected').read_text())

        compile_guest('folders', FOLDERS, mac / 'Driver')
        check_export('Halo export', 'Driver', 'Guest.app\nsame depth 1, bad names 0\nfound inside 0\n'
                     'one path 1 1, no other app 1\nsame again 1\n'
                     'shown path: links 0, aliases 0, missing 0\nreal path: links 0, aliases 0, missing 0\n',
                     root.resolve() / 'Halo export.app/Contents/SharedSupport/32Silicon/Guest/Guest.app')

        compile_guest('driver', DRIVER, mac / 'Driver')
        compile_guest('helper', HELPER, root / 'i386')
        run('clang', 'helper.c', '-o', 'native')
        run('lipo', '-create', 'i386', 'native', '-output', mac / 'Universal Helper')
        (mac / 'Start').write_text('#!/bin/sh\ncd "$(dirname "$0")" || exit 1\nexec ./Driver\n')
        (mac / 'Start').chmod(0o755)
        library = mac / 'libstdc++.6.dylib'

        def own_library(answer, version):
            source = root / f'library{answer}.c'
            source.write_text(f'int which_library(void) {{ return {answer}; }}\n')
            objects = build_guest.compile_sources([str(source)], str(root / 'obj'), [])
            build_guest.link(objects, str(library), 'compressed', ['-dylib', '-install_name',
                             '@executable_path/libstdc++.6.dylib', '-current_version', version])

        own_library(1, '7.13')
        check_export('Script export', 'Start', '64\n32\n64\n32\n')

        compile_guest('data', DATA, mac / 'Guest', library)
        game = root / 'Game'
        (game / 'levels').mkdir(parents=True)
        (game / 'levels/one.txt').write_text('first')
        (game / 'notes.txt').write_text('unrelated')
        (game / 'Maps Data').mkdir()
        (game / 'Maps Data/two.txt').write_text('second')
        resources = mac.parent / 'Resources'
        resources.mkdir(exist_ok=True)
        (resources / 'Game.strings').write_text('"data-folder-name" = "MAPS Data";\n"credits" = "notes.txt";\n', 'utf-16')
        env['S32_OPENED_FROM_FINDER'] = '1'
        check_export('Data export', None, 'process number 1, library 1\nlevel first, unrelated file 0, maps 1\n')


if __name__ == '__main__':
    main()
