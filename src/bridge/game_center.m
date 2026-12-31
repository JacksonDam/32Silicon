#import <Foundation/Foundation.h>
#import <objc/runtime.h>

#include "game_center.h"

/* Game Center only answers programs with a signature from the App Store, and a patched program has another one. Newer systems
   then may not call back at all, and games wait for that before their first picture. So they get the error at once. */

enum { GAME_UNRECOGNIZED = 15 };
static char handler_key;

static NSError *unrecognized(void)
{
    NSString *text = @"The requested operation could not be completed because this application is not recognized by Game Center.";
    return [NSError errorWithDomain:@"GKErrorDomain" code:GAME_UNRECOGNIZED userInfo:@{NSLocalizedDescriptionKey : text}];
}

static void later(void (^answer)(void))
{
    CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, answer);
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

static void authenticate(id self, SEL _cmd, void (^handler)(NSError *))
{
    if (!handler) return;
    handler = [[handler copy] autorelease];
    later(^{ handler(unrecognized()); });
}

static void set_handler(id self, SEL _cmd, void (^handler)(id, NSError *))
{
    handler = [[handler copy] autorelease];
    objc_setAssociatedObject(self, &handler_key, handler, OBJC_ASSOCIATION_COPY);
    if (handler) later(^{ handler(nil, unrecognized()); });
}

static id get_handler(id self, SEL _cmd) { return objc_getAssociatedObject(self, &handler_key); }

void s32_game_center_install(void)
{
    static int done;
    Class player = done ? Nil : objc_lookUpClass("GKLocalPlayer");
    if (!player) return;
    done = 1;
    class_replaceMethod(player, sel_registerName("authenticateWithCompletionHandler:"), (IMP)authenticate, "v@:@?");
    class_replaceMethod(player, sel_registerName("setAuthenticateHandler:"), (IMP)set_handler, "v@:@?");
    class_replaceMethod(player, sel_registerName("authenticateHandler"), (IMP)get_handler, "@?@:");
}
