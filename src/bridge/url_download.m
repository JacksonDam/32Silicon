/* NSURLDownload gives its news in the default mode only, and programs wait for it in a modal window (Sparkle 1 does). A download that
   the program starts on the main thread therefore runs on a thread of the runtime, and its delegate is asked in all common modes. */
#include "objc_internal.h"

#import <Cocoa/Cocoa.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

@interface S32DownloadEnd : NSObject {
@public
    int over;
}
@end

@implementation S32DownloadEnd
@end

/* NSURLDownload lets go of it when the download is over */
@interface S32DownloadDelegate : NSObject {
@public
    id delegate;
    S32DownloadEnd *end;
}
@end

static NSThread *download_thread(void)
{
    static NSThread *thread;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        thread = [[NSThread alloc] initWithBlock:^{
            [[NSThread currentThread] setName:@"downloads"];
            [[NSRunLoop currentRunLoop] addPort:[NSPort port] forMode:NSDefaultRunLoopMode];
            for (;;) {
                @autoreleasepool {
                    [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate distantFuture]];
                }
            }
        }];
        [thread start];
    });
    return thread;
}

@implementation S32DownloadDelegate
- (void)dealloc
{
    id object = delegate;
    [end release];
    s32_main_later(^{ [object release]; });
    [super dealloc];
}

- (BOOL)respondsToSelector:(SEL)sel
{
    return [super respondsToSelector:sel] || (strncmp(sel_getName(sel), "download", 8) == 0 && [delegate respondsToSelector:sel]);
}

- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    NSMethodSignature *known = [super methodSignatureForSelector:sel];
    return known ? known : [delegate methodSignatureForSelector:sel];
}

- (void)tell:(NSInvocation *)call
{
    if (end->over) return;
    [call invokeWithTarget:delegate];
    if (strcmp([[call methodSignature] methodReturnType], "@")) return;
    id answer = nil;
    [call getReturnValue:&answer];
    [answer retain];
}

- (void)forwardInvocation:(NSInvocation *)call
{
    const char *type = [[call methodSignature] methodReturnType];
    uint64_t nothing = 0;
    if (type[0] != 'v') [call setReturnValue:&nothing];
    [self performSelector:@selector(tell:) onThread:[NSThread mainThread] withObject:call waitUntilDone:YES
                    modes:@[NSRunLoopCommonModes]];
    if (strcmp(type, "@")) return;
    id answer = nil;
    [call getReturnValue:&answer];
    [answer autorelease];
}
@end

@interface S32DownloadStart : NSObject {
@public
    NSURLDownload *download;
    NSURLRequest *request;
    NSData *data;
    NSString *path;
    S32DownloadDelegate *delegate;
}
@end

@implementation S32DownloadStart
- (void)start
{
    download = request ? [download initWithRequest:request delegate:(id)delegate]
                       : [download initWithResumeData:data delegate:(id)delegate path:path];
}
@end

static const char end_key;

static id start_download(NSURLDownload *download, NSURLRequest *request, NSData *data, NSString *path, id delegate)
{
    S32DownloadStart *start = [[S32DownloadStart alloc] init];
    start->download = download;
    start->request = request;
    start->data = data;
    start->path = path;
    start->delegate = [[S32DownloadDelegate alloc] init];
    start->delegate->delegate = [delegate retain];
    start->delegate->end = [[S32DownloadEnd alloc] init];
    [start performSelector:@selector(start) onThread:download_thread() withObject:nil waitUntilDone:YES];
    download = start->download;
    if (download) objc_setAssociatedObject(download, &end_key, start->delegate->end, OBJC_ASSOCIATION_RETAIN);
    [start->delegate release];
    [start release];
    return download;
}

@implementation NSURLDownload (S32Modes)
- (id)s32_guestInitWithRequest:(NSURLRequest *)request delegate:(id)delegate
{
    if (!pthread_main_np() || !request || !delegate) return [self initWithRequest:request delegate:delegate];
    return start_download(self, request, nil, nil, delegate);
}

- (id)s32_guestInitWithResumeData:(NSData *)data delegate:(id)delegate path:(NSString *)path
{
    if (!pthread_main_np() || !data || !delegate) return [self initWithResumeData:data delegate:delegate path:path];
    return start_download(self, nil, data, path, delegate);
}

- (void)s32_guestCancel
{
    S32DownloadEnd *end = objc_getAssociatedObject(self, &end_key);
    if (end) end->over = 1;
    [self cancel];
}
@end
