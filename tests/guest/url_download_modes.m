// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <unistd.h>

/* A download goes on while only a modal window's run loop mode runs, and its delegate is asked on the main thread. */

@interface Receiver : NSObject {
@public
    NSString *to;
    long long length;
    int over, failed;
}
@end

@implementation Receiver
- (void)step:(const char *)name
{
    printf("%s, main thread %d, %s\n", name, pthread_main_np(),
           [[[NSRunLoop currentRunLoop] currentMode] isEqualToString:NSModalPanelRunLoopMode] ? "modal" : "another mode");
}
- (void)downloadDidBegin:(NSURLDownload *)download { [self step:"begin"]; }
- (NSURLRequest *)download:(NSURLDownload *)download willSendRequest:(NSURLRequest *)request redirectResponse:(NSURLResponse *)response
{
    return [NSURLRequest requestWithURL:[request URL]];
}
- (void)download:(NSURLDownload *)download didReceiveResponse:(NSURLResponse *)response { [self step:"response"]; }
- (void)download:(NSURLDownload *)download decideDestinationWithSuggestedFilename:(NSString *)name
{
    printf("name %s\n", [name UTF8String]);
    [download setDestination:to allowOverwrite:YES];
}
- (void)download:(NSURLDownload *)download didReceiveDataOfLength:(NSUInteger)count { length += count; }
- (void)downloadDidFinish:(NSURLDownload *)download
{
    [self step:"finished"];
    over = 1;
}
- (void)download:(NSURLDownload *)download didFailWithError:(NSError *)error
{
    printf("failed: %s\n", [[error domain] UTF8String]);
    failed = over = 1;
}
- (void)dealloc
{
    printf("delegate released\n");
    [super dealloc];
}
@end

static void run(Receiver *receiver, double most)
{
    NSDate *end = [NSDate dateWithTimeIntervalSinceNow:most];
    while (!receiver->over && [end timeIntervalSinceNow] > 0)
        if (CFRunLoopRunInMode((CFStringRef)NSModalPanelRunLoopMode, 0.05, true) == kCFRunLoopRunFinished) usleep(10000);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSApplicationLoad();
    NSString *folder = NSTemporaryDirectory(), *from = [folder stringByAppendingPathComponent:@"download from.bin"];
    NSMutableData *data = [NSMutableData dataWithLength:300000];
    for (int k = 0; k < 300000; ++k) ((unsigned char *)[data mutableBytes])[k] = (unsigned char)(k * 7 + k / 251);
    [data writeToFile:from atomically:NO];
    NSURLRequest *request = [NSURLRequest requestWithURL:[NSURL fileURLWithPath:from]];

    Receiver *receiver = [[Receiver alloc] init];
    receiver->to = [folder stringByAppendingPathComponent:@"download to.bin"];
    NSURLDownload *download = [[NSURLDownload alloc] initWithRequest:request delegate:receiver];
    printf("made %d, %s\n", download != nil, [[[[download request] URL] lastPathComponent] UTF8String]);
    run(receiver, 10);
    printf("length %lld, same %d\n", receiver->length, [[NSData dataWithContentsOfFile:receiver->to] isEqualToData:data]);
    [download release];
    [receiver release];

    receiver = [[Receiver alloc] init];
    receiver->to = [folder stringByAppendingPathComponent:@"download stopped.bin"];
    download = [[NSURLDownload alloc] initWithRequest:request delegate:receiver];
    [download cancel];
    run(receiver, 0.3);
    printf("cancelled: %lld, over %d\n", receiver->length, receiver->over);
    [download release];
    [receiver release];

    receiver = [[Receiver alloc] init];
    request = [NSURLRequest requestWithURL:[NSURL fileURLWithPath:[folder stringByAppendingPathComponent:@"not there"]]];
    download = [[NSURLDownload alloc] initWithRequest:request delegate:receiver];
    run(receiver, 10);
    [download release];
    [receiver release];
    [pool release];
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
    return 0;
}
