"""patch_apps.py for programs that are for 64-bit Intel Macs only. Run on Apple silicon after tools/build_app.py."""
import json
import os
from pathlib import Path
import platform
import plistlib
import shutil
import struct
import subprocess
import sys
import tempfile

import patch_apps
from patch_apps import TOOL, Old, inspect, plist, same, tree, update, uuids

RUNTIME = Path(TOOL).parents[1] / 'Resources/Runtime'
LEOPARD, TIGER, YOSEMITE = 0x000A0500, 0x000A0400, 0x000A0A00

PROBE = r'''#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <spawn.h>
#include <xpc/xpc.h>
extern uint32_t dyld_get_program_sdk_version(void);
extern char **environ;
static NSString *root;
static const char *in(NSString *path)
{
    path = [path stringByStandardizingPath];
    return [path hasPrefix:root] ? [path substringFromIndex:root.length + 1].UTF8String : path.UTF8String;
}
static int finish(const char *how, int status)
{
    printf("%s: %d\n", how, WEXITSTATUS(status));
    fflush(stdout);
    return 0;
}
static void ask(const char *service)
{
    xpc_connection_t c = xpc_connection_create(service, NULL);
    xpc_connection_set_event_handler(c, ^(xpc_object_t event) { });
    xpc_connection_resume(c);
    xpc_object_t message = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(message, "say", "hello");
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block char *said = NULL;
    xpc_connection_send_message_with_reply(c, message, dispatch_get_global_queue(0, 0), ^(xpc_object_t reply) {
        const char *text = xpc_get_type(reply) == XPC_TYPE_DICTIONARY ? xpc_dictionary_get_string(reply, "answer") : "an error";
        said = strdup(text ? text : "nothing");
        dispatch_semaphore_signal(done);
    });
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_SEC))) said = "no answer";
    printf("service: %s\n", said);
}
int main(int argc, char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        char path[2048];
        unsigned size = sizeof(path);
        int translated = -1, bits = (int)sizeof(void *) * 8;
        size_t length = sizeof(translated);
        sysctlbyname("sysctl.proc_translated", &translated, &length, NULL, 0);
        _NSGetExecutablePath(path, &size);
        NSBundle *bundle = [NSBundle mainBundle];
        root = [NSString stringWithUTF8String:getenv("PROBE_ROOT")];
        const char *name = strrchr(argv[0], '/') ? in(@(argv[0])) : argv[0];
        printf("%d bits, translated %d, sdk %x, called %s, file %s, bundle %s, %s\n", bits, translated, dyld_get_program_sdk_version(), name, in(@(path)),
               in(bundle.bundlePath), bundle.bundleIdentifier.UTF8String ?: "no identifier");
        NSString *note = [bundle pathForResource:@"note" ofType:@"txt"];
        if (note) printf("note: %s\n", [NSString stringWithContentsOfFile:note encoding:NSUTF8StringEncoding error:NULL].UTF8String);
        for (int k = 1; k < argc; ++k) {
            if (!strncmp(argv[k], "shell=", 6)) {
                finish("shell", system([NSString stringWithFormat:@"'%s' word", argv[k] + 6].UTF8String));
            } else if (!strncmp(argv[k], "spawn=", 6)) {
                pid_t child;
                int status = 0;
                char *const arguments[] = {"own name", "word", NULL};
                int error = posix_spawn(&child, argv[k] + 6, NULL, NULL, arguments, environ);
                if (error) printf("spawn: %s\n", strerror(error));
                else waitpid(child, &status, 0), finish("spawn", status);
            } else if (!strncmp(argv[k], "task=", 5)) {
                NSTask *task = [[NSTask alloc] init];
                task.launchPath = @(argv[k] + 5);
                task.arguments = @[@"word"];
                [task launch];
                [task waitUntilExit];
                finish("task", task.terminationStatus << 8);
            } else if (!strncmp(argv[k], "service=", 8)) {
                ask(argv[k] + 8);
            } else if (!strcmp(argv[k], "--check")) {
                puts("an option of the program");
            } else if (!strncmp(argv[k], "load=", 5)) {
                int (*part)(void) = dlsym(dlopen(argv[k] + 5, RTLD_NOW) ?: RTLD_NEXT, "s64_part");
                printf("library: %d\n", part ? part() : -1);
            } else if (!strcmp(argv[k], "word")) {
                return 42;
            }
        }
    }
    return 0;
}
'''

SERVICE = r'''#import <Foundation/Foundation.h>
#include <sys/sysctl.h>
#include <xpc/xpc.h>
static void handler(xpc_connection_t peer)
{
    xpc_connection_set_event_handler(peer, ^(xpc_object_t event) {
        if (xpc_get_type(event) != XPC_TYPE_DICTIONARY) return;
        int translated = -1;
        size_t length = sizeof(translated);
        sysctlbyname("sysctl.proc_translated", &translated, &length, NULL, 0);
        xpc_object_t reply = xpc_dictionary_create_reply(event);
        NSString *text = [NSString stringWithFormat:@"%s from %@, translated %d", xpc_dictionary_get_string(event, "say"), [NSBundle mainBundle].bundleIdentifier, translated];
        xpc_dictionary_set_string(reply, "answer", text.UTF8String);
        xpc_connection_send_message(peer, reply);
    });
    xpc_connection_resume(peer);
}
int main(void) { xpc_main(handler); }
'''


def commands(data):
    """number, place and size of the load commands of a thin 64-bit file"""
    at = 32
    for _ in range(struct.unpack_from('<I', data, 16)[0]):
        command, size = struct.unpack_from('<2I', data, at)
        yield command, at, size
        at += size


def slices(file):
    data = file.read_bytes()
    if data[:4] != b'\xca\xfe\xba\xbe':
        return {struct.unpack_from('<I', data, 4)[0]: data}
    fat = [struct.unpack_from('>5I', data, 8 + 20 * k) for k in range(struct.unpack_from('>I', data, 4)[0])]
    return {cpu: data[offset:offset + size] for cpu, _, offset, size, _ in fat}


def sdk(file):
    """the version of the SDK in a program for Apple silicon"""
    found = slices(file)
    if list(found) != [0x0100000c]:
        raise SystemExit(f'{file} has code for {[hex(cpu) for cpu in found]}')
    return next(struct.unpack_from('<I', found[0x0100000c], at + 16)[0] for command, at, _ in commands(found[0x0100000c]) if command == 0x32)


def without_version(file, system):
    """as linkers before 10.8 made it: no version, and the libSystem of that time"""
    data = bytearray(file.read_bytes())
    for command, at, size in commands(data):
        if command in (0x24, 0x32):
            struct.pack_into('<I', data, at, 0x2a if size == 16 else 0x7f)
        if command == 0xc and b'/usr/lib/libSystem.B.dylib' in data[at:at + size]:
            struct.pack_into('<I', data, at + 16, system)
    file.write_bytes(data)


# The files are for Apple silicon alone, so nothing here can run with Rosetta; -1 is the answer of an Intel Mac, which programs get.
class Workshop(patch_apps.Workshop):
    def __init__(self, work):
        super().__init__(work)
        self.env['PROBE_ROOT'] = work

    def compile(self, name, text=PROBE, sdk='10.10', flags=()):
        source, target = self.root / (name + '.m'), self.root / name
        source.write_text(text)
        subprocess.run(['cc', '-arch', 'x86_64', '-mmacosx-version-min=10.9', '-Wl,-platform_version,macos,10.9,' + sdk, '-w', '-framework', 'Foundation',
                        *flags, source, '-o', target], env=self.env, check=True, capture_output=True)
        return target

    def program(self):
        target = self.root / 'probe'
        return target if target.exists() else self.compile('probe')

    def library(self):
        target = self.root / 'libpart.dylib'
        return target if target.exists() else self.compile(target.name, 'int s64_part(void) { return 0; }\n',
                                                           flags=['-dynamiclib', '-install_name', '@executable_path/libpart.dylib'])

    def make(self, folder, name='Probe', program=None, **info):
        contents = folder / (name + '.app') / 'Contents'
        (contents / 'MacOS').mkdir(parents=True)
        shutil.copy2(program or self.program(), contents / 'MacOS/Main')
        (contents / 'Resources').mkdir()
        (contents / 'Resources/note.txt').write_text('found')
        plist(contents / 'Info.plist', **{'CFBundleIdentifier': 'example.s64.' + name, 'CFBundleExecutable': 'Main', 'CFBundlePackageType': 'APPL', 'CFBundleName': name,
                                          'LSMinimumSystemVersion': '10.9', 'LSRequiresNativeExecution': True, 'LSArchitecturePriority': ['x86_64'], **info})
        return contents.parent

    def helpers(self, folder, name='Helpers', **info):
        """an app with every kind of program inside"""
        contents = self.make(folder, name, **info) / 'Contents'
        shutil.copy2(self.program(), contents / 'MacOS/Second')
        (contents / 'Resources/bin').mkdir()
        shutil.copy2(self.program(), contents / 'Resources/bin/third')
        self.make(contents / 'Resources', 'Inner')
        framework = contents / 'Frameworks/Part.framework/Versions/A'
        (framework / 'Resources').mkdir(parents=True)
        shutil.copy2(self.program(), framework / 'Resources/fourth')
        shutil.copy2(self.library(), framework / 'Part')
        plist(framework / 'Resources/Info.plist', CFBundleIdentifier='example.s64.part', CFBundleExecutable='Part', CFBundlePackageType='FMWK')
        for link, target in (('Versions/Current', 'A'), ('Part', 'Versions/Current/Part'), ('Resources', 'Versions/Current/Resources')):
            (framework.parents[1] / link).symlink_to(target)
        service = contents / 'XPCServices/example.s64.echo.xpc/Contents'
        (service / 'MacOS').mkdir(parents=True)
        shutil.copy2(self.root / 'echo' if (self.root / 'echo').exists() else self.compile('echo', SERVICE), service / 'MacOS/echo')
        plist(service / 'Info.plist', CFBundleIdentifier='example.s64.echo', CFBundleExecutable='echo', CFBundlePackageType='XPC!', CFBundleName='echo',
              XPCService={'ServiceType': 'Application'})
        return contents.parent


def line(root, program, bundle, called=None, sdk='a0a00'):
    program, bundle = (str(Path(path).relative_to(root)) for path in (program, bundle))
    names = bundle.rsplit('/', 1)[-1]
    identifier = 'example.s64.' + names[:-4] if names.endswith('.app') else 'no identifier'
    return f'64 bits, translated -1, sdk {sdk}, called {called or program}, file {program}, bundle {bundle}, {identifier}\n'


def info_of(app):
    return plistlib.loads((app / 'Contents/Info.plist').read_bytes())


def expect(what, found, wanted):
    if found != wanted:
        raise SystemExit(f'{what}: {found!r} instead of {wanted!r}')


def verify(app):
    subprocess.run(['/usr/bin/codesign', '--verify', '--strict', app], check=True)


def check_export(shop):
    folder = shop.root / 'Export'
    app = shop.make(folder, 'Probe', LSEnvironment={'A': 'b'}, NSCameraUsageDescription='to see', NSHighResolutionCapable=False)
    before = tree(app)
    expect('inspected', inspect(shop, app), 'ready (x86_64)')
    out = folder / 'Out.app'
    shop.run(TOOL, '--export', app, out)
    support = out / 'Contents/SharedSupport/32Silicon'
    guest = support / 'Guest/Probe.app'
    same('the app that was exported', tree(app), before)
    same('the app inside', tree(guest), before)
    expect('runtime', sorted(f.name for f in (support / 'Runtime').iterdir()), sorted(f.name for f in (RUNTIME / 'x86_64').iterdir()))
    expect('everything inside', sorted(str(f.relative_to(out)) for f in out.rglob('*') if f.is_file() and guest not in f.parents and support / 'Runtime' not in f.parents),
           ['Contents/Info.plist', 'Contents/MacOS/Out', 'Contents/_CodeSignature/CodeResources'])
    expect('SDK', hex(sdk(out / 'Contents/MacOS/Out')), hex(YOSEMITE))
    info = info_of(out)
    wanted = {'CFBundleIdentifier': '32silicon.example.s64.Probe', 'LSMinimumSystemVersion': '13.0', 'S32Treatment': 'x86_64', 'LSEnvironment': {'A': 'b'},
              'S32GuestApp': 'SharedSupport/32Silicon/Guest/Probe.app', 'NSCameraUsageDescription': 'to see', 'NSHighResolutionCapable': False,
              'LSRequiresNativeExecution': None, 'LSArchitecturePriority': None, 'NSAppTransportSecurity': None}
    expect('Info.plist', {key: info.get(key) for key in wanted}, wanted)
    verify(out)
    said = shop.run(out / 'Contents/MacOS/Out', '--check')
    expect('exported', said, line(shop.root, guest / 'Contents/MacOS/Main', guest) + 'note: found\nan option of the program\n')
    expect('inspected', inspect(shop, out), 'exported')
    apps = [text.split('\t')[2] for text in subprocess.run([TOOL, '--scan-apps'], env=dict(shop.env, S32_APPLICATIONS=str(shop.root / 'none')), capture_output=True,
                                                          text=True).stdout.splitlines()]
    expect('found by its link', apps, [str(out)])
    log = subprocess.run([out / 'Contents/MacOS/Out'], env={k: v for k, v in shop.env.items() if k != 'S32_NO_LOG_FILE'}, capture_output=True, text=True).stdout
    expect('without a terminal', (log, (shop.root / 'Library/Logs/32Silicon/Out.log').read_text().count('note: found')), ('', 1))
    shutil.rmtree(folder)
    print('export passed')


def check_patch(shop):
    folder = shop.root / 'Patch'
    app = shop.make(folder, 'Probe')
    before = tree(app)
    shop.run(TOOL, '--patch', app)
    program = app / 'Contents/MacOS/Main'
    wanted = line(shop.root, program, app) + 'note: found\n'
    expect('patched', shop.run(program), wanted)
    expect('inspected', inspect(shop, app), 'patched')
    expect('SDK', hex(sdk(program)), hex(YOSEMITE))
    info = info_of(app)
    expect('Info.plist', [info.get(key) for key in ('LSMinimumSystemVersion', 'S32MinimumSystemVersion', 'S32GuestImage', 'LSRequiresNativeExecution', 'LSArchitecturePriority')],
           ['10.9', None, 'SharedSupport/32Silicon/Main', None, None])
    verify(app)
    expect('the program that was moved', (app / 'Contents/SharedSupport/32Silicon/Main').read_bytes(), shop.program().read_bytes())
    same('the original', tree(app.with_name('Probe.app.bak')), before)
    (app / 'Contents/Resources/saved.txt').write_text('saved')
    patch_apps.restore(shop, app)
    (app / 'Contents/Resources/saved.txt').unlink()
    same('restored', tree(app), before)

    loose = folder / 'loose'
    shutil.copy2(shop.program(), loose)
    expect('loose', inspect(shop, loose), 'ready (x86_64)')
    shop.run(TOOL, '--patch', loose)
    expect('loose, patched', (inspect(shop, loose), shop.run(loose)), ('patched', line(shop.root, loose, folder)))
    other = shop.build('other kind', 'int main(void) { return 0; }\n') if os.environ.get('S32_SDK_10_6') else None
    if other:
        shutil.copy2(other, folder / 'other')
        refused = subprocess.run([TOOL, '--patch', folder / 'other'], env=shop.env, capture_output=True, text=True)
        expect('two kinds in one folder', (refused.returncode, 'only one kind in a folder' in refused.stderr, shop.run(loose)), (1, True, line(shop.root, loose, folder)))
    shop.run(TOOL, '--restore', loose)
    expect('loose, restored', loose.read_bytes(), shop.program().read_bytes())
    shutil.rmtree(folder)
    print('patch passed')


def check_helpers(shop):
    for form in ('exported', 'patched'):
        folder = shop.root / ('Helpers ' + form)
        app = shop.helpers(folder)
        if form == 'exported':
            out = folder / 'Out.app'
            shop.run(TOOL, '--export', app, out)
            launcher, app = out / 'Contents/MacOS/Out', out / 'Contents/SharedSupport/32Silicon/Guest/Helpers.app'
        else:
            shop.run(TOOL, '--patch', app)
            launcher = app / 'Contents/MacOS/Main'
        second, third, fourth = (app / 'Contents' / path for path in ('MacOS/Second', 'Resources/bin/third', 'Frameworks/Part.framework/Versions/A/Resources/fourth'))
        inner = app / 'Contents/Resources/Inner.app'
        programs = [(second, app), (third, third.parent), (inner / 'Contents/MacOS/Main', inner)]
        for program, _ in programs:
            expect(f'{program}, SDK', hex(sdk(program)), hex(YOSEMITE))
        expect('runtimes', sorted(str(f.parent.relative_to(launcher.parents[2])) for f in launcher.parents[2].rglob('Runtime/Version')),
               sorted(str((contents / 'SharedSupport/32Silicon/Runtime').relative_to(launcher.parents[2])) for contents in (launcher.parents[1], inner / 'Contents')))
        expect('a program in a framework', fourth.read_bytes()[-2000:] == shop.program().read_bytes()[-2000:], True)
        note = 'note: found\n'
        wanted = line(shop.root, app / 'Contents/MacOS/Main', app) + note
        arguments = []
        for program, bundle in programs:
            for how in ('shell', 'spawn', 'task'):
                arguments.append(f'{how}={program}')
                wanted += line(shop.root, program, bundle, 'own name' if how == 'spawn' else None) + (note if bundle != third.parent else '') + f'{how}: 42\n'
        for how in ('spawn', 'task'):
            arguments.append(f'{how}={fourth}')
            wanted += line(shop.root, fourth, fourth.parent, 'own name' if how == 'spawn' else None) + f'{how}: 42\n'
        arguments.append('service=example.s64.echo')
        wanted += 'service: hello from example.s64.echo, translated -1\n'
        said = shop.run(launcher, *arguments)
        if said != wanted:
            pairs = [f'{a!r}\n    instead of {b!r}' for a, b in zip(said.splitlines(), wanted.splitlines()) if a != b]
            raise SystemExit(f'helpers, {form}:\n' + '\n'.join(pairs[:6] or [said]))
        verify(launcher.parents[2])
        away = folder / 'Away.app'
        shutil.copytree(inner, away)
        expect('an app that was copied out', shop.run(away / 'Contents/MacOS/Main'), line(shop.root, away / 'Contents/MacOS/Main', away).replace('s64.Away', 's64.Inner') + note)
        shutil.rmtree(folder)
    print('helpers passed')


def check_uuids(shop):
    """No two programs have the same UUID, and each has the same one when it is patched again."""
    places = ('MacOS/Main', 'MacOS/Second', 'Resources/bin/third', 'Resources/Inner.app/Contents/MacOS/Main', 'XPCServices/example.s64.echo.xpc/Contents/MacOS/echo')
    found = []
    for turn in range(2):
        folder, programs = shop.root / 'UUIDs', []
        for name in ('One', 'Two'):
            app, out = shop.helpers(folder, name, CFBundleIdentifier='example.s64.same'), folder / f'out {name}.app'
            shop.run(TOOL, '--export', app, out)
            shop.run(TOOL, '--patch', app)
            guest = out / 'Contents/SharedSupport/32Silicon/Guest' / app.name
            programs += [app / 'Contents' / place for place in places] + [guest / 'Contents' / place for place in places[1:]] + [out / 'Contents/MacOS' / out.stem]
            (folder / ('loose ' + name)).mkdir()
            programs.append(folder / ('loose ' + name) / 'game')
            shutil.copy2(shop.program(), programs[-1])
            shop.run(TOOL, '--patch', programs[-1])
        found.append({str(program.relative_to(folder)): uuids(program) for program in programs})
        shutil.rmtree(folder)
    seen = [uuid for program in (uuids(RUNTIME / 'x64silicon'), *found[0].values()) for uuid in program.values()]
    expect('UUIDs', (len(seen), len(set(seen))), (23, 23))
    expect('UUIDs of the second time', found[1], found[0])
    print('UUIDs passed')


def check_older_inside(shop):
    """A 32-bit app inside a 64-bit one gets the runtime for 32-bit programs."""
    if not os.environ.get('S32_SDK_10_6'):
        return
    older = shop.build('older inside', patch_apps.HELPER)
    for form in ('exported', 'patched'):
        folder = shop.root / ('Older ' + form)
        app = shop.make(folder, 'Probe')
        shop.make(app / 'Contents/Resources', 'Older', older)
        before = tree(app)
        out = folder / 'Out.app'
        shop.run(TOOL, *(('--export', app, out) if form == 'exported' else ('--patch', app)))
        launcher = out / 'Contents/MacOS/Out' if form == 'exported' else app / 'Contents/MacOS/Main'
        inner = (out / 'Contents/SharedSupport/32Silicon/Guest/Probe.app' if form == 'exported' else app) / 'Contents/Resources/Older.app'
        expect('its kind', info_of(inner)['S32Treatment'], 'plain')
        for how in ('shell', 'spawn', 'task'):
            said = shop.run(launcher, f'{how}={inner}/Contents/MacOS/Main')
            expect(f'a 32-bit app, {how}, {form}', ', 32 bits, in Main\n' in said, True)
        if form == 'patched':
            patch_apps.restore(shop, app)
            same('restored', tree(app), before)
        shutil.rmtree(folder)
    print('32-bit app inside passed')


def check_unsealed(shop):
    """codesign refuses some apps as a whole; then only the runtime in them is signed."""
    folder = shop.root / 'Unsealed'
    app = shop.helpers(folder)
    (app / 'Contents/Frameworks/Part.framework/Versions/A/Resources/Info.plist').unlink()
    (app / 'Contents/Frameworks/Part.framework/more.txt').write_text('more')
    shop.run(TOOL, '--patch', app)
    expect('signed files', (app / 'Contents/_CodeSignature').exists(), False)
    for name in ('Main', 'Second'):
        expect(name + ', SDK', hex(sdk(app / 'Contents/MacOS' / name)), hex(YOSEMITE))
        if 'note: found' not in shop.run(app / 'Contents/MacOS' / name):
            raise SystemExit(f'{name} does not run in an app that codesign refuses')
    shutil.rmtree(folder)
    print('app that codesign refuses passed')


def check_script(shop):
    folder = shop.root / 'Script'
    app = shop.make(folder, 'Probe')
    contents = app / 'Contents'
    (contents / 'MacOS/Main').rename(contents / 'MacOS/program')
    (contents / 'MacOS/Main').write_text('#!/bin/sh\ncd "${0%/*}"\nexec ./program "$@"\n')
    (contents / 'MacOS/Main').chmod(0o755)
    expect('inspected', inspect(shop, app), 'ready (x86_64-script)')
    lines = shop.run(TOOL, '--check-app', app).splitlines()
    expect('checked', lines[:2], ['Probe.app: 64-bit Intel app started by a script', 'No missing functions'])
    out = folder / 'Out.app'
    shop.run(TOOL, '--export', app, out)
    guest = out / 'Contents/SharedSupport/32Silicon/Guest/Probe.app'
    wanted = '64 bits, translated -1, sdk a0a00, called'
    for launcher in (out / 'Contents/MacOS/Out',):
        said = shop.run(launcher)
        expect('exported', (said[:len(wanted)], f'file {guest.relative_to(shop.root)}/Contents/MacOS/program, bundle {guest.relative_to(shop.root)}, example.s64.Probe\n' in said), (wanted, True))
    shop.run(TOOL, '--patch', app)
    said = shop.run(contents / 'MacOS/Main')
    expect('patched', (said[:len(wanted)], inspect(shop, app)), (wanted, 'patched'))
    shutil.rmtree(folder)
    print('script passed')


def check_start_script(shop):
    """Steam starts Valve's games with a script beside the program."""
    folder = shop.common / 'Valve'
    (folder / 'bin').mkdir(parents=True)
    shutil.copy2(shop.program(), folder / 'hl2_osx')
    shutil.copy2(shop.library(), folder / 'bin/libpart.dylib')
    (folder / 'hl2.sh').write_text(patch_apps.SCRIPT.replace('NAME', 'GAME_DEBUGGER'))
    (folder / 'hl2.sh').chmod(0o755)
    before = tree(folder)
    shop.run(TOOL, '--patch', folder / 'hl2_osx')
    expect('the program that a script starts', (folder / 'hl2_osx').read_bytes(), shop.program().read_bytes())
    expect('started by the script', shop.run(folder / 'hl2.sh', 'load=libpart.dylib'), line(shop.root, folder / 'hl2_osx', folder) + 'library: 0\n')
    expect('inspected', inspect(shop, folder / 'hl2_osx'), 'patched')
    listed = [text.split('\t')[1:] for text in shop.run(TOOL, '--scan').splitlines()]
    expect('listed', listed, [['patched', str(folder / 'hl2_osx')]])
    patch_apps.age(folder / 'hl2_osx')
    update(shop, folder / 'hl2_osx')
    expect('updated', (inspect(shop, folder / 'hl2_osx'), 'library: 0' in shop.run(folder / 'hl2.sh', 'load=libpart.dylib')), ('patched', True))
    shop.run(TOOL, '--restore', folder / 'hl2_osx')
    same('restored', tree(folder), before)
    shutil.rmtree(folder)
    print('start script of a game passed')


def check_old(shop):
    """Programs from before 10.8 don't say which SDK they were made with."""
    folder = shop.root / 'Old'
    for system, version in ((111 << 16 | 1 << 8, LEOPARD), (88 << 16 | 3 << 8, TIGER), (10 << 16, TIGER), (125 << 16 | 2 << 8, 0x000A0600), (1200 << 16, 0x000A0900)):
        program = shop.root / 'old probe'
        shutil.copy2(shop.program(), program)
        without_version(program, system)
        app = shop.make(folder, 'Old', program)
        out = folder / 'Out.app'
        shop.run(TOOL, '--export', app, out)
        expect(f'SDK for libSystem {system >> 16}', hex(sdk(out / 'Contents/MacOS/Out')), hex(version))
        said = shop.run(out / 'Contents/MacOS/Out')
        if not said.endswith('note: found\n'):
            raise SystemExit(f'the old program says {said}')
        shutil.rmtree(folder)
    print('programs without a version passed')


def check_refused(shop):
    folder = shop.root / 'Refused'
    low = shop.compile('low', 'int main(void) { return 0; }\n', flags=['-Wl,-no_pie', '-Wl,-pagezero_size,0x1000', '-Wl,-image_base,0x1000000'])
    both = shop.root / 'both'
    source = shop.root / 'both.c'
    source.write_text('int main(void) { return 0; }\n')
    subprocess.run(['cc', '-arch', 'x86_64', '-arch', 'arm64', source, '-o', both], check=True, env=shop.env)
    rosetta = 'This is a 64-bit Intel app, which Rosetta runs. '
    for program, verdict, reason in ((low, 'unsupported', rosetta + "32Silicon can't run it, because it needs memory below 4 GB, which macOS keeps free on Apple silicon."),
                                     (both, 'native', "This app already runs on your Mac, so it doesn't need 32Silicon.")):
        app = shop.make(folder, 'Refused', program)
        before = tree(app)
        expect('inspected', inspect(shop, app), verdict + (': ' + reason if verdict == 'unsupported' else ''))
        for command, start in (('--export', "Refused can't be exported. " + reason), ('--patch', "Refused can't be patched.")):
            result = subprocess.run([TOOL, command, app, *([folder / 'Out.app'] if command == '--export' else [])], env=shop.env, capture_output=True, text=True)
            expect(command, (result.returncode, result.stderr.strip()), (1, start))
        same('a refused app', tree(app), before)
        shutil.rmtree(folder)
    print('refused apps passed')


def check_report(shop):
    """The check before an export names what is missing."""
    folder = shop.root / 'Report'
    text = r'''#import <Foundation/Foundation.h>
extern void s64_gone(void);
extern void s64_maybe(void) __attribute__((weak_import));
extern int s64_part(void);
@interface S64Gone : NSObject
@end
int main(void) { if (&s64_maybe) s64_maybe(); s64_gone(); [S64Gone new]; return s64_part(); }
'''
    part = shop.library()
    program = shop.compile('gone', text, flags=['-Wl,-undefined,dynamic_lookup', part])
    app = shop.make(folder, 'Gone', program)
    lines = shop.run(TOOL, '--check-app', app).splitlines()
    expect('first line', lines[0], 'Gone.app: 64-bit Intel app')
    names = [text.split() for text in lines if text.startswith('  ')]
    expect('missing', sorted(text[0] for text in names), ['S64Gone', 's64_gone', 's64_maybe', 's64_part'])
    expect('the library', lines[-1], "Needs a library that isn't there: @executable_path/libpart.dylib")
    shutil.copy2(part, app / 'Contents/MacOS/libpart.dylib')
    result = json.loads(shop.run(RUNTIME / 'x64silicon', '--check', '--json', app / 'Contents/MacOS/Main'))
    expect('missing with the library', sorted((item['name'], item['kind'], item['weak']) for item in result['missing']),
           [('S64Gone', 'class', False), ('s64_gone', 'symbol', False), ('s64_maybe', 'symbol', True)])
    expect('counts', (result['ok'], result['counts']['strong'], result['counts']['weak'], result['libraries_not_found']), (True, 2, 1, []))
    expect('a program', shop.run(TOOL, '--check-app', shop.program()).splitlines()[:2], ['probe: program', 'No missing functions'])
    shutil.rmtree(folder)
    print('report passed')


def older(shop):
    old = Old(shop)
    runtime = Path(old.env['S32_APP_RUNTIME'])
    (runtime / 'x86_64/Version').write_text('0.4\nolder\n')
    (runtime / 'x86_64/gone since.txt').write_text('older')
    return old


def check_update(shop):
    """What another version made becomes, byte for byte, what this one makes of the original."""
    old = older(shop)
    for form in ('exported', 'patched', 'without its original'):
        made = []
        for version in ('fresh', 'older'):
            folder = shop.root / 'Update' / version
            app = shop.helpers(folder)
            run = old.run if version == 'older' else lambda *arguments: shop.run(TOOL, *arguments)
            item = folder / 'Out.app' if form == 'exported' else app
            if form == 'exported':
                run('--export', app, item)
            else:
                run('--patch', app)
                if form == 'without its original':
                    shutil.rmtree(app.with_name(app.name + '.bak'))
            if version == 'older':
                if ', out of date' not in inspect(shop, item):
                    raise SystemExit(f'{form} by another version: {inspect(shop, item)}')
                update(shop, item)
                expect('after the update', 'up to date' in shop.run(TOOL, '--update', item), True)
            made.append(tree(item))
        same(f'updated, {form}', made[1], made[0])
        shutil.rmtree(shop.root / 'Update')
    print('updates passed')


def check_replaced(shop):
    """Steam puts a newer Intel program in place of the runtime."""
    folder = shop.root / 'Replaced'
    app = shop.helpers(folder)
    newer = shop.compile('newer', PROBE.replace('note: %s', 'newer note: %s'))
    shop.run(TOOL, '--patch', app)
    shutil.copy2(newer, app / 'Contents/MacOS/Second')
    patch_apps.restore(shop, app)
    expect('restored with the newer program', (app / 'Contents/MacOS/Second').read_bytes(), newer.read_bytes())
    expect('and the other one', (app / 'Contents/MacOS/Main').read_bytes(), shop.program().read_bytes())
    shutil.rmtree(folder)
    print('replaced program passed')


def check_forks(shop):
    folder = shop.root / 'Forks'
    app = shop.helpers(folder)
    (app / 'Contents/Resources/Old.rsrc').write_text('')
    for name in ('MacOS/Main', 'MacOS/Second', 'Resources/Old.rsrc'):
        (app / 'Contents' / name / '..namedfork/rsrc').write_bytes(name.encode() * 300)
    out = folder / 'Out.app'
    shop.run(TOOL, '--export', app, out)
    inside = out / 'Contents/SharedSupport/32Silicon/Guest/Helpers.app/Contents'
    for name, place in (('MacOS/Main', 'MacOS/Main'), ('MacOS/Second', 'SharedSupport/32Silicon/Images/Second'), ('Resources/Old.rsrc', 'Resources/Old.rsrc')):
        fork = inside / place / '..namedfork/rsrc'
        expect('the resource fork of ' + name, os.path.exists(fork) and fork.read_bytes() == name.encode() * 300, True)
    if 'note: found' not in shop.run(out / 'Contents/MacOS/Out'):
        raise SystemExit('the app with resource forks does not run')
    shutil.rmtree(folder)
    print('resource forks passed')


def check_broken(shop):
    """An app whose program is gone says so in its log."""
    folder = shop.root / 'Broken'
    app = shop.make(folder, 'Probe')
    shop.run(TOOL, '--patch', app)
    env = {k: v for k, v in shop.env.items() if k != 'S32_NO_LOG_FILE'}
    log = shop.root / 'Library/Logs/32Silicon/Probe.log'
    for change, reason in ((lambda: (app / 'Contents/SharedSupport/32Silicon/Main').unlink(), 'No such file or directory'),
                           (lambda: plist(app / 'Contents/Info.plist', CFBundleExecutable='Main', CFBundleName='Probe', CFBundleIdentifier='example.s64.Probe'),
                            'does not say any more which program')):
        change()
        log.unlink(missing_ok=True)
        result = subprocess.run([app / 'Contents/MacOS/Main'], env=env, capture_output=True, text=True)
        expect('a broken app', (result.returncode, reason in log.read_text()), (66, True))
    shutil.rmtree(folder)
    print('broken app passed')


def here():
    return platform.machine() == 'arm64' and int(platform.mac_ver()[0].split('.')[0]) >= 13


def main():
    if not here():
        print('not tested: 64-bit Intel apps need Apple silicon and macOS 13')
        return
    checks = [check_export, check_patch, check_helpers, check_uuids, check_older_inside, check_unsealed, check_script, check_start_script, check_old, check_refused, check_report, check_update, check_replaced, check_forks, check_broken]
    names = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix='patch apps ') as work:
        shop = Workshop(os.path.realpath(work))
        for check in checks:
            if not names or check.__name__[6:] in names:
                check(shop)


if __name__ == '__main__':
    main()
