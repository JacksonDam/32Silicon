/* With S32_NO_NETWORK a request fails at once instead of waiting for a server. */
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <time.h>

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    const char *addresses[] = {"http://192.0.2.1/keys", "https://192.0.2.1:8443/", "ftp://192.0.2.1/x"};
    time_t start = time(NULL);
    for (int k = 0; k < 3; ++k) {
        NSError *error = nil;
        NSURLRequest *request = [NSURLRequest requestWithURL:[NSURL URLWithString:[NSString stringWithUTF8String:addresses[k]]]
                                                 cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:20];
        NSData *data = [NSURLConnection sendSynchronousRequest:request returningResponse:NULL error:&error];
        printf("%s: %s, %s %d\n", addresses[k], data ? "data" : "nothing", [[error domain] UTF8String], (int)[error code]);
    }
    printf("%s\n", time(NULL) - start < 10 ? "at once" : "waited");
    [pool drain];
    return 0;
}
