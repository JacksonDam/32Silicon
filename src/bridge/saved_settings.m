#import <Foundation/Foundation.h>

#include <limits.h>
#include <mach-o/dyld.h>
#include <stdlib.h>

#include "saved_settings.h"
#include "../loader/loader.h"

/* An exported copy has its app's identifier behind a prefix; both have the same settings. */
static NSString *identifier(NSString *app)
{
    NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:[app stringByAppendingPathComponent:@"Contents/Info.plist"]];
    NSString *name = [info objectForKey:(NSString *)kCFBundleIdentifierKey];
    if (![name isKindOfClass:[NSString class]]) return nil;
    if ([name hasPrefix:@"32silicon."]) name = [name substringFromIndex:10];
    return [name length] ? name : nil;
}

static NSString *app_around(const char *path)
{
    char real[PATH_MAX];
    NSString *name = nil, *folder = path ? [NSString stringWithUTF8String:realpath(path, real) ? real : path] : nil;
    for (; [folder length] > 1; folder = [folder stringByDeletingLastPathComponent])
        if ([[folder pathExtension] isEqualToString:@"app"]) name = identifier(folder) ?: name;
    return name;
}

static NSString *steam_folder(const char *path)
{
    NSArray *parts = path ? [[NSString stringWithUTF8String:path] pathComponents] : nil;
    for (NSUInteger k = [parts count]; k-- > 2;)
        if (![[parts objectAtIndex:k - 1] caseInsensitiveCompare:@"common"] && ![[parts objectAtIndex:k - 2] caseInsensitiveCompare:@"steamapps"])
            return [@"steamapps/common/" stringByAppendingString:[parts objectAtIndex:k]];
    return nil;
}

/* What the app keeps this program's settings under: the identifier of the outermost app it is in, or that runs it, or else, as
   many of Valve's games are no apps, its folder in Steam's library. Settings.game in app/Sources/Settings.swift has to find the
   same name, or the app shows other settings than those that count. */
static NSString *name_of_this_program(void)
{
    const char *program = loader_process.executable_path ? loader_process.executable_path : loader_main ? loader_main->path : NULL;
    char path[PATH_MAX];
    uint32_t size = sizeof(path);
    const char *runtime = _NSGetExecutablePath(path, &size) ? NULL : path;
    return app_around(program) ?: app_around(runtime) ?: steam_folder(program) ?: steam_folder(runtime);
}

static NSDictionary *settings_of_this_program(NSDictionary *games)
{
    if (![games isKindOfClass:[NSDictionary class]] || ![games count]) return nil;
    NSDictionary *entry = [games objectForKey:name_of_this_program() ?: @""];
    return [entry isKindOfClass:[NSDictionary class]] ? entry : nil;
}

int s32_saved_setting(const char *name, int otherwise)
{
    const char *home = getenv("HOME");
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSDictionary *saved = home ? [NSDictionary dictionaryWithContentsOfFile:[NSString stringWithFormat:
        @"%s/Library/Application Support/32Silicon/Settings.plist", home]] : nil;
    NSString *key = [NSString stringWithUTF8String:name];
    id value = [settings_of_this_program([saved objectForKey:@"Games"]) objectForKey:key];
    if (![value isKindOfClass:[NSNumber class]]) value = [saved objectForKey:key];
    int number = [value isKindOfClass:[NSNumber class]] ? [value intValue] : otherwise;
    [pool release];
    return number;
}
