// sdk: 10.6
/* App Transport Security: an app built with the 10.11 SDK or a later one gets no address with http:, an older one does. */
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { REFUSED = -1022 };

static int ask(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSURLResponse *response = nil;
    NSError *error = nil;
    NSURLRequest *request = [NSURLRequest requestWithURL:[NSURL URLWithString:@"http://nosuch.invalid/"]
                                             cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:5];
    [NSURLConnection sendSynchronousRequest:request returningResponse:&response error:&error];
    printf("%s\n", [error code] == REFUSED ? "refused" : "tried");
    [pool drain];
    return 0;
}

int main(int argc, char **argv)
{
    if (getenv("S32_TEST_BUNDLE")) return ask();
    char runtime[1024] = "", folder[1024], command[8192];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    snprintf(folder, sizeof(folder), "%s", runtime);
    *strrchr(folder, '/') = 0;
    snprintf(command, sizeof(command),
             "C=\"$TMPDIR/Asks.app/Contents\"; mkdir -p \"$C/MacOS\" \"$C/Resources\" \"$C/SharedSupport/32Silicon\" && cp -c '%s' \"$C/MacOS/Asks\" && "
             "if test -f '%s/libs32host.dylib'; then cp -c '%s/libs32host.dylib' \"$C/MacOS/\"; fi && cp -Rc '%s/../runtime/i386' \"$C/SharedSupport/32Silicon/Runtime\" && "
             "cp '%s' \"$C/Resources/program\"", runtime, folder, folder, folder, argv[0]);
    if (system(command)) return 2;
    snprintf(command, sizeof(command), "%s/Asks.app/Contents/Info.plist", getenv("TMPDIR"));
    if (!(f = fopen(command, "w"))) return 3;
    fprintf(f, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>CFBundleExecutable</key><string>Asks</string>"
               "<key>CFBundleIdentifier</key><string>com.example.asks</string><key>S32GuestImage</key><string>Resources/program</string>"
               "</dict></plist>\n");
    fclose(f);
    for (int sdk = 6; sdk <= 13; ++sdk) {
        printf("10.%d: ", sdk);
        fflush(stdout);
        snprintf(command, sizeof(command), "unset S32_NO_NETWORK; S32_TEST_BUNDLE=1 S32_NO_LOG_FILE=1 S32_SDK_VERSION=10.%d \"$TMPDIR/Asks.app/Contents/MacOS/Asks\"", sdk);
        if (system(command)) return 4;
    }
    return 0;
}
