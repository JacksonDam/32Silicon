// link: -framework ApplicationServices
#include <ApplicationServices/ApplicationServices.h>
#include <math.h>
#include <search.h>
#include <stdio.h>
#include <stdlib.h>

static int compare(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static int compare_with(void *context, const void *a, const void *b)
{
    ++*(int *)context;
    return *(const int *)b - *(const int *)a;
}

static void show(const char *name, CGRect r) { printf("%s %g %g %g %g\n", name, r.origin.x, r.origin.y, r.size.width, r.size.height); }

static void element(void *info, const CGPathElement *e)
{
    static const int count[] = {1, 1, 2, 3, 0};
    printf("%d:", e->type);
    for (int k = 0; k < count[e->type]; ++k) printf(" %.2f,%.2f", e->points[k].x, e->points[k].y);
    printf("%s", (const char *)info);
}

static const void *retain(CFAllocatorRef allocator, const void *value)
{
    printf("retain %s\n", (const char *)value);
    return value;
}
static void release(CFAllocatorRef allocator, const void *value) { printf("release %s\n", (const char *)value); }
static CFStringRef describe(const void *value) { return CFStringCreateWithFormat(NULL, NULL, CFSTR("<%s %d>"), value, 5); }
static Boolean equal(const void *a, const void *b) { return !strcmp(a, b); }

static void each(const void *value, void *context) { printf("each %s %s\n", (const char *)value, (const char *)context); }

static void timer_fired(CFRunLoopTimerRef timer, void *info)
{
    printf("timer %s\n", (const char *)info);
    CFRunLoopStop(CFRunLoopGetCurrent());
}

static void shade(void *info, const CGFloat *in, CGFloat *out)
{
    ++*(int *)info;
    out[0] = in[0];
    out[1] = out[2] = 0;
    out[3] = 1;
}

static void walk(const void *node, VISIT which, int level)
{
    if (which == postorder || which == leaf) printf("%d ", **(int *const *)node);
}

int main(void)
{
    int numbers[] = {5, 3, 9, 1, 7}, key = 7, count = 0;
    qsort(numbers, 5, sizeof(int), compare);
    for (int k = 0; k < 5; ++k) printf("%d ", numbers[k]);
    printf("%ld\n", (int *)bsearch(&key, numbers, 5, sizeof(int), compare) - numbers);
    qsort_r(numbers, 5, sizeof(int), &count, compare_with);
    for (int k = 0; k < 5; ++k) printf("%d ", numbers[k]);
    printf("%d\n", count > 0);
    void *root = NULL;
    for (int k = 0; k < 5; ++k) tsearch(&numbers[k], &root, compare);
    twalk(root, walk);
    puts("");

    CGRect a = CGRectMake(10, 20, 30, 40), b = CGRectMake(25, 5, 50, 30);
    show("union", CGRectUnion(a, b));
    show("intersection", CGRectIntersection(a, b));
    show("inset", CGRectInset(a, 1.5, 2.5));
    show("integral", CGRectIntegral(CGRectMake(1.2, 2.7, 3.1, 4.9)));
    printf("%d %d %g\n", CGRectIntersectsRect(a, b), CGRectContainsPoint(a, CGPointMake(11, 21)), CGRectGetMaxX(a));
    CGAffineTransform t = CGAffineTransformRotate(CGAffineTransformMakeTranslation(5, 6), M_PI / 2);
    CGPoint p = CGPointApplyAffineTransform(CGPointMake(1, 2), t);
    show("transformed", CGRectApplyAffineTransform(a, t));
    printf("%.3f %.3f %.3f %.3f %.3f %.3f  %.3f %.3f\n", t.a, t.b, t.c, t.d, t.tx, t.ty, p.x, p.y);
    CGRect slice, rest;
    CGRectDivide(a, &slice, &rest, 10, CGRectMinXEdge);
    show("slice", slice);
    show("rest", rest);
    CFDictionaryRef d = CGRectCreateDictionaryRepresentation(a);
    CGRect back;
    printf("%d ", CGRectMakeWithDictionaryRepresentation(d, &back));
    show("back", back);

    CGMutablePathRef path = CGPathCreateMutable();
    CGPathMoveToPoint(path, NULL, 1, 2);
    CGPathAddCurveToPoint(path, &t, 1, 2, 3, 4, 5, 6);
    CGPathAddRect(path, NULL, a);
    CGPathAddRoundedRect(path, &t, CGRectMake(0, 0, 10, 10), 2, 3);
    CGPathAddArc(path, NULL, 0, 0, 5, 0, 1, false);
    CGPathApply(path, ";", element);
    puts("");
    show("bounds", CGPathGetBoundingBox(path));

    CFArrayCallBacks calls = {0, retain, release, describe, equal};
    CFMutableArrayRef array = CFArrayCreateMutable(NULL, 0, &calls);
    CFArrayAppendValue(array, "one");
    CFArrayAppendValue(array, "two");
    CFArrayApplyFunction(array, CFRangeMake(0, 2), each, "context");
    printf("%ld\n", CFArrayGetFirstIndexOfValue(array, CFRangeMake(0, 2), "two"));
    CFStringRef text = CFStringCreateWithFormat(NULL, NULL, CFSTR("%@ %d %.2f %s %@"), CFSTR("object"), 5, 2.5, "c", CFSTR("last"));
    char buffer[200];
    CFStringGetCString(text, buffer, sizeof(buffer), kCFStringEncodingUTF8);
    puts(buffer);
    CFRange found = CFStringFind(text, CFSTR("2.50"), 0);
    printf("%ld %ld\n", found.location, found.length);
    CFArrayRemoveAllValues(array);
    CFRelease(array);

    CFRunLoopTimerContext context = {0, "info"};
    CFRunLoopTimerRef timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 0.01, 0, 0, 0, timer_fired, &context);
    CFRunLoopAddTimer(CFRunLoopGetCurrent(), timer, kCFRunLoopDefaultMode);
    printf("%d\n", CFRunLoopRunInMode(kCFRunLoopDefaultMode, 5, false));

    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    unsigned char pixels[16 * 4 * 4] = {0};
    CGContextRef bitmap = CGBitmapContextCreate(pixels, 16, 4, 8, 64, space, kCGImageAlphaPremultipliedLast);
    CGContextSetRGBFillColor(bitmap, 1, 0.5, 0.25, 1);
    CGContextFillRect(bitmap, CGRectMake(2, 1, 5, 2));
    printf("%d %d %d %d\n", pixels[64 + 8], pixels[64 + 9], pixels[64 + 10], pixels[64 + 28]);
    int calls_made = 0;
    CGFunctionCallbacks function = {0, shade, NULL};
    CGFunctionRef shading = CGFunctionCreate(&calls_made, 1, (CGFloat[]){0, 1}, 4, (CGFloat[]){0, 1, 0, 1, 0, 1, 0, 1}, &function);
    CGShadingRef gradient = CGShadingCreateAxial(space, CGPointMake(0, 0), CGPointMake(16, 0), shading, true, true);
    CGContextDrawShading(bitmap, gradient);
    printf("%d %d\n", calls_made > 0, pixels[4 * 15] > pixels[4 * 2]);

    div_t q = div(17, 5);
    ldiv_t r = ldiv(-17, 5);
    printf("%d %d %ld %ld\n", q.quot, q.rem, r.quot, r.rem);
    double s, c;
    __sincos(1, &s, &c);
    float sf = sinf(0.5f), cf = cosf(0.5f);
    printf("%.4f %.4f %.4f %.4f\n", s, c, sf, cf);
    printf("%.6f %.6f %.6f %.6f\n", pow(2, 0.5), fmaf(2, 3, 4), ldexp(1.5, 4), copysign(2, -1));
    return 0;
}
