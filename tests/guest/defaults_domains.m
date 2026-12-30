// sdk: 10.6
// What NSUserDefaults shares between instances, whom it tells about changes, and controls bound to it.
#import <AppKit/AppKit.h>
#include <stdio.h>

@interface NSUserDefaults (Later)
- (id)initWithSuiteName:(NSString *)name;
@end

@interface Watcher : NSObject {
  @public
    int notes, changes;
    id object;
    NSString *last;
}
@end

@implementation Watcher
- (void)note:(NSNotification *)n
{
    ++notes;
    object = [n object];
}
- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)o change:(NSDictionary *)c context:(void *)x
{
    ++changes;
    last = [[NSString alloc] initWithFormat:@"%@ from %@ to %@", path, [c objectForKey:NSKeyValueChangeOldKey], [c objectForKey:NSKeyValueChangeNewKey]];
}
@end

static Watcher *w;

static void told(const char *what)
{
    printf("%s: %d notifications, %d changes %s\n", what, w->notes, w->changes, w->last ? [w->last UTF8String] : "");
    w->notes = w->changes = 0;
    w->last = nil;
}

static const char *text(NSUserDefaults *d, NSString *key) { return [[[d objectForKey:key] description] UTF8String] ?: "none"; }

int main(int argc, char **argv)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    w = [[Watcher alloc] init];
    [[NSNotificationCenter defaultCenter] addObserver:w selector:@selector(note:) name:NSUserDefaultsDidChangeNotification object:nil];
    NSUserDefaults *a = [NSUserDefaults standardUserDefaults], *b = [[NSUserDefaults alloc] init];
    [a registerDefaults:@{@"here": @"registered", @"two": @2}];
    told("registering");
    printf("another instance sees %s and %s\n", text(b, @"here"), text(b, @"two"));
    [a setVolatileDomain:@{@"key": @"value"} forName:@"mine"];
    told("a volatile domain");
    printf("in it %s, listed %d %d\n", [[[a volatileDomainForName:@"mine"] objectForKey:@"key"] UTF8String],
           [[a volatileDomainNames] containsObject:@"mine"], [[b volatileDomainNames] containsObject:@"mine"]);
    [a removeVolatileDomainForName:@"mine"];
    printf("gone %d, unknown ones hold %d\n", [[a volatileDomainForName:@"mine"] count] == 0, (int)[[a volatileDomainForName:@"nothing"] count]);
    [a setVolatileDomain:@{@"arg": @"1"} forName:NSArgumentDomain];
    printf("argument %s\n", text(b, @"arg"));
    [a setVolatileDomain:@{@"here": @"replaced"} forName:NSRegistrationDomain];
    printf("registration %s, %s\n", text(a, @"here"), text(a, @"two"));
    w->notes = 0;

    NSString *name = argc > 1 ? [NSString stringWithUTF8String:argv[1]] : @"s32.defaults.test";
    NSUserDefaults *s = [[NSUserDefaults alloc] initWithSuiteName:name];
    [s addObserver:w forKeyPath:@"x" options:NSKeyValueObservingOptionNew | NSKeyValueObservingOptionOld context:NULL];
    [s setObject:@"one" forKey:@"x"];
    told("a new value");
    printf("from the right object %d\n", w->object == s);
    [s setObject:@"one" forKey:@"x"];
    told("the same value");
    [s setInteger:2 forKey:@"x"];
    told("a number");
    [s setObject:@"other" forKey:@"y"];
    told("another key");
    [s removeObjectForKey:@"x"];
    told("no value");
    [s registerDefaults:@{@"x": @"registered"}];
    told("a registered value");
    [s setURL:[NSURL URLWithString:@"http://localhost/page?a=b"] forKey:@"url"];
    printf("web address %s\n", [[[s URLForKey:@"url"] absoluteString] UTF8String]);
    [s setURL:[NSURL fileURLWithPath:@"/tmp/file"] forKey:@"url"];
    printf("file %s, kept as %s\n", [[[s URLForKey:@"url"] path] UTF8String], text(s, @"url"));
    [s setURL:nil forKey:@"url"];
    printf("no address: %s\n", text(s, @"url"));
    w->notes = 0;

    NSUserDefaultsController *u = argc > 1 ? [[NSUserDefaultsController alloc] initWithDefaults:s initialValues:nil]
                                           : [NSUserDefaultsController sharedUserDefaultsController];
    NSUserDefaults *store = argc > 1 ? s : a;
    printf("controller has the program's store %d\n", [u defaults] == store);
    if ([u defaults] != store) return 1;
    [store setObject:@"big" forKey:@"size"];
    printf("through the controller %s\n", [[[u values] valueForKey:@"size"] UTF8String]);
    [[u values] setValue:@"small" forKey:@"size"];
    printf("set by the controller %s\n", text(store, @"size"));
    NSTextField *field = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)];
    [field bind:@"value" toObject:u withKeyPath:@"values.size" options:nil];
    printf("control shows %s\n", [[field stringValue] UTF8String]);
    [store setObject:@"medium" forKey:@"size"];
    printf("control follows: %s\n", [[field stringValue] UTF8String]);
    [u setAppliesImmediately:NO];
    [[u values] setValue:@"later" forKey:@"size"];
    printf("waiting: %s, changes %d\n", text(store, @"size"), [u hasUnappliedChanges]);
    [u save:nil];
    printf("saved: %s, changes %d\n", text(store, @"size"), [u hasUnappliedChanges]);
    [u setInitialValues:@{@"size": @"first"}];
    [u revertToInitialValues:nil];
    [u save:nil];
    printf("initial value %s\n", text(store, @"size"));
    [field unbind:@"value"];
    for (NSString *key in @[@"size", @"x", @"y"]) {
        [store removeObjectForKey:key];
        [s removeObjectForKey:key];
    }
    [pool release];
    return 0;
}
