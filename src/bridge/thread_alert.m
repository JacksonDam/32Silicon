#include "thread_alert.h"
#include "window.h"
#include "../log.h"
#include "../record.h"

/* Alerts from a thread other than the main one. AppKit used to show them; it ends the program now. Handing them to the
   main thread could hang, since that one may be waiting for the thread that has something to say. */

/* An app that ends before its first window looks as if nothing had happened. */
void s32_not_loaded_alert(const char *why)
{
    if (s32_headless() || !s32_log_in_file()) return;
    const char *end = strstr(why, " has only ") ?: strstr(why, ": ");
    if (*why == '/' && end) { /* the name is enough here, the log has the whole path */
        for (const char *at = why; at < end; ++at)
            if (*at == '/') why = at + 1;
    }
    @autoreleasepool {
        NSString *name = [[NSBundle mainBundle] objectForInfoDictionaryKey:@"CFBundleName"] ?: [[NSProcessInfo processInfo] processName];
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp activateIgnoringOtherApps:YES];
        NSAlert *alert = [[[NSAlert alloc] init] autorelease];
        alert.messageText = [NSString stringWithFormat:@"“%@” can’t be opened.", name];
        alert.informativeText = [NSString stringWithFormat:@"%s.\n\nThis message is also in the log in ~/Library/Logs/32Silicon.", why];
        [alert runModal];
    }
}

int s32_thread_alert(NSString *title, NSString *detail, NSArray *buttons, int style)
{
    s32_record_alert(title.UTF8String ?: "", detail.UTF8String ?: "");
    if (s32_headless()) {
        s32_warn("alert (headless, answering the default button): %s: %s", title.UTF8String ?: "", detail.UTF8String ?: "");
        return 0;
    }
    CFStringRef names[3] = {NULL};
    for (NSUInteger k = 0; k < 3 && k < buttons.count; ++k) names[k] = (CFStringRef)buttons[k];
    CFOptionFlags level = style == NSAlertStyleCritical ? kCFUserNotificationStopAlertLevel
                        : style == NSAlertStyleInformational ? kCFUserNotificationNoteAlertLevel : kCFUserNotificationCautionAlertLevel;
    CFOptionFlags answer = 0;
    if (CFUserNotificationDisplayAlert(0, level, NULL, NULL, NULL, title.length ? (CFStringRef)title : CFSTR("Alert"), (CFStringRef)detail,
                                       names[0], names[1], names[2], &answer)) return 0;
    answer &= 3;
    return answer == kCFUserNotificationCancelResponse ? 0 : (int)answer;
}

@interface S32ThreadAlert : NSObject
@property(copy) NSString *messageText, *informativeText, *helpAnchor;
@property(retain) NSImage *icon;
@property(retain) NSView *accessoryView;
@property(assign) id delegate;
@property NSUInteger alertStyle;
@property BOOL showsHelp, showsSuppressionButton;
@end

@implementation S32ThreadAlert {
    NSMutableArray *_buttons;
    int _codes[3];
}

- (id)init
{
    if ((self = [super init])) {
        _buttons = [[NSMutableArray alloc] init];
        for (int k = 0; k < 3; ++k) _codes[k] = (int)NSAlertFirstButtonReturn + k;
    }
    return self;
}

- (void)dealloc
{
    self.messageText = self.informativeText = self.helpAnchor = nil;
    self.icon = nil;
    self.accessoryView = nil;
    [_buttons release];
    [super dealloc];
}

+ (id)alertWithMessageText:(NSString *)message defaultButton:(NSString *)first alternateButton:(NSString *)second
               otherButton:(NSString *)third informativeTextWithFormat:(NSString *)format, ...
{
    S32ThreadAlert *alert = [[[self alloc] init] autorelease];
    alert.messageText = message;
    va_list args;
    va_start(args, format);
    if (format) alert.informativeText = [[[NSString alloc] initWithFormat:format arguments:args] autorelease];
    va_end(args);
    static const int codes[3] = {1, 0, -1}; /* NSAlertDefaultReturn, NSAlertAlternateReturn, NSAlertOtherReturn */
    NSString *names[3] = {first ? first : @"OK", second, third};
    int n = 0;
    for (int k = 0; k < 3; ++k) {
        if (!names[k]) continue;
        [alert addButtonWithTitle:names[k]];
        alert->_codes[n++] = codes[k];
    }
    return alert;
}

+ (id)alertWithError:(NSError *)error
{
    S32ThreadAlert *alert = [[[self alloc] init] autorelease];
    alert.messageText = error.localizedDescription;
    alert.informativeText = error.localizedRecoverySuggestion;
    for (NSString *name in error.localizedRecoveryOptions) [alert addButtonWithTitle:name];
    return alert;
}

- (NSButton *)addButtonWithTitle:(NSString *)title
{
    NSButton *button = [[[NSButton alloc] initWithFrame:NSZeroRect] autorelease];
    button.title = title ? title : @"";
    button.tag = NSAlertFirstButtonReturn + (NSInteger)_buttons.count;
    [_buttons addObject:button];
    return button;
}

- (NSArray *)buttons { return _buttons; }

- (NSInteger)runModal
{
    int answer = s32_thread_alert(self.messageText, self.informativeText, [_buttons valueForKey:@"title"], (int)self.alertStyle);
    return _codes[answer];
}

- (BOOL)isKindOfClass:(Class)class { return class == [NSAlert class] || [super isKindOfClass:class]; }

- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    NSMethodSignature *own = [super methodSignatureForSelector:sel];
    return own ? own : [NSAlert instanceMethodSignatureForSelector:sel];
}

- (void)forwardInvocation:(NSInvocation *)invocation { (void)invocation; }
@end

Class s32_thread_alert_class(SEL sel)
{
    return sel == @selector(alloc) || sel == @selector(allocWithZone:) || sel == @selector(new) ||
           !strncmp(sel_getName(sel), "alertWith", 9) ? [S32ThreadAlert class] : Nil;
}
