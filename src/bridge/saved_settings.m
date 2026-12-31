#import <Foundation/Foundation.h>

#include <limits.h>
#include <mach-o/dyld.h>
#include <stdlib.h>

#include "saved_settings.h"
#include "../loader/loader.h"

static void add(NSMutableArray *names, NSString *name)
{
    if ([name length] && ![names containsObject:name]) [names addObject:name];
}

/* An exported copy has its app's identifier behind a prefix; both have the same settings. */
static void add_app(NSMutableArray *names, NSString *folder)
{
    NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:[folder stringByAppendingPathComponent:@"Contents/Info.plist"]];
    NSString *name = [info objectForKey:(NSString *)kCFBundleIdentifierKey];
    if (![name isKindOfClass:[NSString class]]) return;
    add(names, [name hasPrefix:@"32silicon."] ? [name substringFromIndex:10] : name);
}

/* What the app may have kept a program's settings under: the identifier of the app it is in, of the one around that, and the
   game's folder in Steam's library, as many of Valve's games are no apps. app/Sources/Settings.swift names them the same way. */
static void add_names(NSMutableArray *names, const char *path)
{
    char real[PATH_MAX];
    NSString *folder = path ? [NSString stringWithUTF8String:realpath(path, real) ? real : path] : nil;
    for (; [folder length] > 1; folder = [folder stringByDeletingLastPathComponent])
        if ([[folder pathExtension] isEqualToString:@"app"]) add_app(names, folder);
}

static void add_steam_folder(NSMutableArray *names, const char *path)
{
    NSArray *parts = [path ? [NSString stringWithUTF8String:path] : @"" pathComponents];
    for (NSUInteger k = 1; k + 1 < [parts count]; ++k)
        if (![[parts objectAtIndex:k] caseInsensitiveCompare:@"common"] && ![[parts objectAtIndex:k - 1] caseInsensitiveCompare:@"steamapps"])
            add(names, [@"steamapps/common/" stringByAppendingString:[parts objectAtIndex:k + 1]]);
}

static NSArray *names_of_this_program(void)
{
    NSMutableArray *names = [NSMutableArray array];
    const char *program = loader_process.executable_path ? loader_process.executable_path : loader_main ? loader_main->path : NULL;
    char runtime[PATH_MAX];
    uint32_t size = sizeof(runtime);
    if (_NSGetExecutablePath(runtime, &size)) runtime[0] = '\0';
    add_names(names, program);
    add_names(names, runtime);
    add_steam_folder(names, program);
    add_steam_folder(names, runtime);
    return names;
}

/* A game of several apps, such as a launcher and the game itself, has its settings under the one in the list of Steam games. */
static NSDictionary *of_same_folder(NSDictionary *games, NSArray *names)
{
    NSDictionary *found = nil;
    for (NSString *game in games) {
        NSDictionary *entry = [games objectForKey:game];
        if (![entry isKindOfClass:[NSDictionary class]] || ![names containsObject:[entry objectForKey:@"Folder"] ?: @""]) continue;
        if (found) return nil;
        found = entry;
    }
    return found;
}

static NSDictionary *settings_of_this_program(NSDictionary *games)
{
    if (![games isKindOfClass:[NSDictionary class]] || ![games count]) return nil;
    NSArray *names = names_of_this_program();
    for (NSString *game in names) {
        NSDictionary *entry = [games objectForKey:game];
        if ([entry isKindOfClass:[NSDictionary class]]) return entry;
    }
    return of_same_folder(games, names);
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
