// sdk: 10.6
// framework: QTKit
// A video preview output keeps the visual contexts it is given: a program may let go of one as soon as it is set.
// The camera is the synthetic one of qtcapture_model.
#import <Cocoa/Cocoa.h>
#import <QTKit/QTKit.h>
#import <QuickTime/QuickTime.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static QTVisualContextRef pixels(void)
{
    NSDictionary *buffers = [NSDictionary dictionaryWithObject:[NSNumber numberWithInt:k32ARGBPixelFormat] forKey:(id)kCVPixelBufferPixelFormatTypeKey];
    QTVisualContextRef context = NULL;
    QTPixelBufferContextCreate(NULL, (CFDictionaryRef)[NSDictionary dictionaryWithObject:buffers forKey:(id)kQTVisualContextPixelBufferAttributesKey], &context);
    return context;
}

static CVImageBufferRef picture(QTCaptureVideoPreviewOutput *preview, QTCaptureConnection *connection)
{
    CVImageBufferRef image = NULL;
    NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:10];
    while (!image && [limit timeIntervalSinceNow] > 0) {
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];
        QTVisualContextCopyImageForTime([preview visualContextForConnection:connection], NULL, NULL, &image);
    }
    return image;
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    QTCaptureDevice *camera = [QTCaptureDevice defaultInputDeviceWithMediaType:QTMediaTypeVideo];
    NSError *error = nil;
    [camera open:&error];
    QTCaptureSession *session = [[QTCaptureSession alloc] init];
    [session addInput:[QTCaptureDeviceInput deviceInputWithDevice:camera] error:&error];
    QTCaptureVideoPreviewOutput *preview = [[QTCaptureVideoPreviewOutput alloc] init];
    [session addOutput:preview error:&error];
    QTCaptureConnection *connection = [[preview connections] lastObject];
    printf("connection %d\n", connection != nil);

    QTVisualContextRef context = pixels(), other = pixels();
    [preview setVisualContext:context forConnection:connection];
    QTVisualContextRelease(context);
    [session startRunning];
    CVImageBufferRef image = picture(preview, connection);
    printf("picture %d, same context %d\n", image != NULL, [preview visualContextForConnection:connection] == context);
    CVBufferRelease(image);
    [session stopRunning];

    long alone = CFGetRetainCount(other);
    [preview setVisualContext:other forConnection:connection];
    long set = CFGetRetainCount(other) - alone;
    [preview setVisualContext:other forConnection:connection];
    long again = CFGetRetainCount(other) - alone;
    [preview setVisualContext:NULL forConnection:connection];
    long gone = CFGetRetainCount(other) - alone;
    printf("kept %ld, set again %ld, taken away %ld, none left %d\n", set, again, gone, [preview visualContextForConnection:connection] == NULL);
    [preview setVisualContext:other forConnection:connection];
    [session removeOutput:preview];
    [session release];
    [preview release];
    [pool drain];
    printf("with the output %ld\n", CFGetRetainCount(other) - alone);
    QTVisualContextRelease(other);
    return 0;
}
