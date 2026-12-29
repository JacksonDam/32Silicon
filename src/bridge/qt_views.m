#import <AppKit/AppKit.h>

#include "cgdisplay.h"
#include "cocoa_display.h"
#include "qt_internal.h"
#include "qt_movie.h"
#include "qt_qtkit.h"

#include <math.h>
#include <objc/runtime.h>
#include <pthread.h>

@interface NSQuickDrawView : NSView {
    uint32_t _port;
    int _drawing;
    BOOL _flushOnly;
}
- (uint32_t)qdPort;
- (uint32_t)s32_makePort;
@end

struct view_port {
    uint32_t port;
    NSQuickDrawView *view;
    struct view_port *next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct view_port *view_ports;
static CFMutableSetRef wrapped_classes;

static void remember_port(uint32_t port, NSQuickDrawView *view)
{
    struct view_port *v = calloc(1, sizeof(*v));
    v->port = port;
    v->view = view;
    pthread_mutex_lock(&lock);
    v->next = view_ports;
    view_ports = v;
    pthread_mutex_unlock(&lock);
}

static void forget_port(uint32_t port)
{
    pthread_mutex_lock(&lock);
    for (struct view_port **p = &view_ports; *p; p = &(*p)->next) {
        if ((*p)->port == port) {
            struct view_port *old = *p;
            *p = old->next;
            free(old);
            break;
        }
    }
    pthread_mutex_unlock(&lock);
}

static NSQuickDrawView *view_for_port(uint32_t port)
{
    NSQuickDrawView *found = nil;
    pthread_mutex_lock(&lock);
    for (struct view_port *v = view_ports; v && !found; v = v->next) {
        if (v->port == port) found = v->view;
    }
    pthread_mutex_unlock(&lock);
    return found;
}

static void draw_with_port(NSQuickDrawView *view, void (^draw)(void));

static Method own_method(Class cls, SEL sel)
{
    unsigned count = 0;
    Method *list = class_copyMethodList(cls, &count), found = NULL;
    for (unsigned k = 0; k < count && !found; ++k) {
        if (method_getName(list[k]) == sel) found = list[k];
    }
    free(list);
    return found;
}

static void wrap_drawing(Class cls)
{
    Class base = [NSQuickDrawView class];
    for (Class k = cls; k && k != base; k = class_getSuperclass(k)) {
        pthread_mutex_lock(&lock);
        if (!wrapped_classes) wrapped_classes = CFSetCreateMutable(NULL, 0, NULL);
        int seen = CFSetContainsValue(wrapped_classes, (__bridge const void *)k);
        if (!seen) CFSetAddValue(wrapped_classes, (__bridge const void *)k);
        pthread_mutex_unlock(&lock);
        if (seen) continue;
        Method m = own_method(k, @selector(drawRect:));
        if (!m) continue;
        IMP original = method_getImplementation(m);
        IMP wrapper = imp_implementationWithBlock(^(NSQuickDrawView *self, NSRect dirty) {
            draw_with_port(self, ^{
                ((void (*)(id, SEL, NSRect))original)(self, @selector(drawRect:), dirty);
            });
        });
        method_setImplementation(m, wrapper);
    }
}

static void composite(NSView *view, uint32_t port)
{
    struct qt_pixels px;
    if (!qt_port_pixels(port, &px) || !px.base) return;
    int width = px.bounds[3], height = px.bounds[2];
    NSRect whole = [view bounds];
    width = MIN(width, (int)lround(NSWidth(whole)));
    height = MIN(height, (int)lround(NSHeight(whole)));
    CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
    if (width <= 0 || height <= 0 || !context) return;
    const uint8_t *first = px.base - (ptrdiff_t)px.bounds[0] * px.row_bytes - (ptrdiff_t)px.bounds[1] * 4;
    CFDataRef bytes = CFDataCreate(NULL, first, (CFIndex)px.row_bytes * (height - 1) + (CFIndex)width * 4);
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(bytes);
    CGColorSpaceRef space = CGBitmapContextGetColorSpace(context);
    if (space && CGColorSpaceGetModel(space) == kCGColorSpaceModelRGB) CGColorSpaceRetain(space);
    else space = CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate((size_t)width, (size_t)height, 8, 32, (size_t)px.row_bytes, space,
                                     kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little, provider, NULL, false,
                                     kCGRenderingIntentDefault);
    NSRect b = [view bounds];
    CGRect target = CGRectMake(NSMinX(b), [view isFlipped] ? NSMinY(b) : NSMaxY(b) - height, width, height);
    CGContextSaveGState(context);
    int smooth = s32_mode_scale([view window]) != 1 && !s32_display_sharp();
    CGContextSetInterpolationQuality(context, smooth ? kCGInterpolationDefault : kCGInterpolationNone);
    if ([view isFlipped]) {
        CGContextTranslateCTM(context, 0, target.origin.y + target.size.height);
        CGContextScaleCTM(context, 1, -1);
        target.origin.y = 0;
    }
    if (image) CGContextDrawImage(context, target, image);
    CGContextRestoreGState(context);
    CGImageRelease(image);
    CGColorSpaceRelease(space);
    CGDataProviderRelease(provider);
    CFRelease(bytes);
}

@implementation NSQuickDrawView
- (id)initWithFrame:(NSRect)frame
{
    if ((self = [super initWithFrame:frame])) wrap_drawing(object_getClass(self));
    return self;
}

- (id)initWithCoder:(NSCoder *)coder
{
    if ((self = [super initWithCoder:coder])) wrap_drawing(object_getClass(self));
    return self;
}

- (void)dealloc
{
    if (_port) {
        forget_port(_port);
        qt_view_port_dispose(_port);
    }
    [super dealloc];
}

- (BOOL)isFlipped { return YES; }
- (uint32_t)qdPort { return !_port && [[self window] isVisible] ? [self s32_makePort] : _port; }

- (uint32_t)s32_makePort
{
    wrap_drawing(object_getClass(self));
    NSSize size = [self bounds].size;
    int width = size.width > 0 ? (int)lround(size.width) : 0, height = size.height > 0 ? (int)lround(size.height) : 0;
    if (width > 32767) width = 32767;
    if (height > 32767) height = 32767;
    const int16_t rect[4] = {0, 0, (int16_t)height, (int16_t)width};
    int16_t memory[4] = {0, 0, (int16_t)height, (int16_t)width};
    NSWindow *window = [self window];
    if (window) {
        NSRect frame = [window frame], shown = [self convertRect:[self bounds] toView:nil];
        long above = lround(NSHeight(frame) - NSMaxY(shown)), left = lround(NSMinX(shown));
        long below = lround(NSMinY(shown)), right = lround(NSWidth(frame) - NSMaxX(shown));
        memory[0] = (int16_t)-MAX(0, MIN(above, 16000));
        memory[1] = (int16_t)-MAX(0, MIN(left, 16000));
        memory[2] = (int16_t)MIN(32767, height + MAX(0, MIN(below, 16000)));
        memory[3] = (int16_t)MIN(32767, width + MAX(0, MIN(right, 16000)));
    }
    if (!_port) {
        _port = qt_view_port_new(rect, memory);
        if (_port) remember_port(_port, self);
    } else {
        qt_view_port_resize(_port, rect, memory);
    }
    return _port;
}

- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    _flushOnly = NO;
    if (_port) [self s32_makePort];
}

- (void)setBoundsSize:(NSSize)size
{
    [super setBoundsSize:size];
    _flushOnly = NO;
    if (_port) [self s32_makePort];
}

- (void)setNeedsDisplay:(BOOL)flag
{
    if (flag) _flushOnly = NO;
    [super setNeedsDisplay:flag];
}

- (void)setNeedsDisplayInRect:(NSRect)rect
{
    _flushOnly = NO;
    [super setNeedsDisplayInRect:rect];
}

- (void)display
{
    _flushOnly = NO;
    [super display];
}

- (void)displayRect:(NSRect)rect
{
    _flushOnly = NO;
    [super displayRect:rect];
}

- (void)viewDidMoveToWindow
{
    _flushOnly = NO;
    wrap_drawing(object_getClass(self));
    [super viewDidMoveToWindow];
}

- (void)cacheDisplayInRect:(NSRect)rect toBitmapImageRep:(NSBitmapImageRep *)rep
{
    _flushOnly = NO;
    [super cacheDisplayInRect:rect toBitmapImageRep:rep];
}

- (void)s32_flushRect:(NSRect)rect
{
    if (![self needsDisplay]) _flushOnly = YES;
    [super setNeedsDisplayInRect:rect];
}

- (void)lockFocus
{
    [super lockFocus];
    struct qt_port_state *saved = malloc(sizeof(*saved));
    qt_port_save(saved);
    NSMutableArray *stack = objc_getAssociatedObject(self, @selector(unlockFocus));
    if (!stack) {
        stack = [NSMutableArray array];
        objc_setAssociatedObject(self, @selector(unlockFocus), stack, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    }
    [stack addObject:[NSValue valueWithPointer:saved]];
    qt_set_current_port([self s32_makePort]);
}

- (void)unlockFocus
{
    NSMutableArray *stack = objc_getAssociatedObject(self, @selector(unlockFocus));
    NSValue *top = [stack lastObject];
    if (top) {
        struct qt_port_state *saved = [top pointerValue];
        qt_port_restore(saved);
        free(saved);
        [stack removeLastObject];
    }
    [super unlockFocus];
}

- (void)drawRect:(NSRect)dirty { draw_with_port(self, nil); }

static void draw_with_port(NSQuickDrawView *view, void (^draw)(void))
{
    if (view->_drawing) {
        if (draw) draw();
        return;
    }
    uint32_t port = [view s32_makePort];
    struct qt_port_state saved;
    qt_port_save(&saved);
    qt_set_current_port(port);
    BOOL skip = view->_flushOnly;
    view->_flushOnly = NO;
    view->_drawing++;
    if (draw && !skip) draw();
    view->_drawing--;
    qt_port_restore(&saved);
    composite(view, port);
}
@end

void qt_view_port_origin(uint32_t port, int *left, int *top)
{
    NSQuickDrawView *view = view_for_port(port);
    NSWindow *window = [view window];
    if (!window) return;
    NSRect r = [window convertRectToScreen:[view convertRect:[view bounds] toView:nil]];
    double x, y;
    s32_display_to_guest(NSMinX(r), NSMaxY([[[NSScreen screens] firstObject] frame]) - NSMaxY(r), &x, &y);
    *left = (int)lround(x);
    *top = (int)lround(y);
}

void qt_view_flush(uint32_t port, const int16_t box[4])
{
    NSQuickDrawView *view = view_for_port(port);
    if (!view) return;
    NSRect b = [view bounds];
    CGFloat height = box[2] - box[0];
    CGFloat y = [view isFlipped] ? NSMinY(b) + box[0] : NSMaxY(b) - box[2];
    [view s32_flushRect:NSMakeRect(NSMinX(b) + box[1], y, box[3] - box[1], height)];
}

@interface QTMovieContentView : NSView
@end

@implementation QTMovieContentView
- (NSView *)hitTest:(NSPoint)point { return nil; }
@end

@interface QTMovieControllerView : NSView
@end

@implementation QTMovieControllerView
- (NSView *)hitTest:(NSPoint)point { return nil; }
@end

enum { kControllerBarHeight = 16 };

enum {
    BUTTON_BACK,
    BUTTON_CUSTOM,
    BUTTON_HOT_SPOT,
    BUTTON_STEP,
    BUTTON_TRANSLATE,
    BUTTON_VOLUME,
    BUTTON_ZOOM,
    BUTTON_COUNT,
};

static uint32_t movie_scrap;

static uint32_t toolbox(const char *name, const uint32_t *args, unsigned count)
{
    uint32_t function = bridge_lookup(name);
    return function ? (uint32_t)cpu_call(function, args, count) : 0;
}

@interface QTMovieView : NSView <NSCoding, NSUserInterfaceValidations> {
    NSTimer *_timer;
    int64_t _shown;
    int32_t _shownRate;
    QTMovie *_movie;
    NSColor *_fillColor;
    BOOL _controllerVisible;
    BOOL _preservesAspectRatio;
    BOOL _editable;
    BOOL _showsResizeIndicator;
    BOOL _scrubbing;
    BOOL _buttons[BUTTON_COUNT];
    id _delegate;
}
@end

@implementation QTMovieView
+ (void)initialize
{
    if (self == [QTMovieView class]) [self setVersion:1];
}

static void set_defaults(QTMovieView *v)
{
    v->_fillColor = [[NSColor blackColor] retain];
    v->_controllerVisible = YES;
    v->_preservesAspectRatio = NO;
    v->_editable = NO;
    v->_buttons[BUTTON_STEP] = YES;
    v->_buttons[BUTTON_VOLUME] = YES;
}

static BOOL decode_flag(NSCoder *coder, NSString *key, BOOL fallback)
{
    if (![coder containsValueForKey:key]) return fallback;
    @try {
        return [coder decodeBoolForKey:key];
    } @catch (NSException *e) {
    }
    id value = [coder decodeObjectForKey:key];
    return [value respondsToSelector:@selector(boolValue)] ? [value boolValue] : fallback;
}

- (id)initWithFrame:(NSRect)frame
{
    if ((self = [super initWithFrame:frame])) set_defaults(self);
    return self;
}

static BOOL number_flag(id value, BOOL fallback)
{
    return [value isKindOfClass:[NSNumber class]] ? [value boolValue] : fallback;
}

- (id)initWithCoder:(NSCoder *)coder
{
    if (!(self = [super initWithCoder:coder])) return nil;
    set_defaults(self);
    while ([[self subviews] count]) [[[self subviews] lastObject] removeFromSuperview];
    if (![coder allowsKeyedCoding]) {
        id fill = [coder decodeObject];
        id controller = [coder decodeObject];
        id preserves = [coder decodeObject];
        id movie = [coder decodeObject];
        id editable = [coder decodeObject];
        if ([fill isKindOfClass:[NSColor class]]) {
            [_fillColor release];
            _fillColor = [fill retain];
        }
        _controllerVisible = number_flag(controller, _controllerVisible);
        _preservesAspectRatio = number_flag(preserves, _preservesAspectRatio);
        if ([movie isKindOfClass:[QTMovie class]]) _movie = [movie retain];
        _editable = number_flag(editable, _editable);
        return self;
    }
    id movie = [coder decodeObjectForKey:@"kCoderMovie"];
    if ([movie isKindOfClass:[QTMovie class]]) _movie = [movie retain];
    id fill = [coder decodeObjectForKey:@"kCoderFillColor"];
    if ([fill isKindOfClass:[NSColor class]]) {
        [_fillColor release];
        _fillColor = [fill retain];
    }
    _controllerVisible = decode_flag(coder, @"kCoderControllerVisible", _controllerVisible);
    _editable = decode_flag(coder, @"kCoderEditable", _editable);
    _preservesAspectRatio = decode_flag(coder, @"kCoderPreservesAspectRatio", _preservesAspectRatio);
    return self;
}

- (void)encodeWithCoder:(NSCoder *)coder
{
    [super encodeWithCoder:coder];
    if (![coder allowsKeyedCoding]) {
        [coder encodeObject:_fillColor];
        [coder encodeObject:[NSNumber numberWithBool:_controllerVisible]];
        [coder encodeObject:[NSNumber numberWithBool:_preservesAspectRatio]];
        [coder encodeObject:_movie];
        [coder encodeObject:[NSNumber numberWithBool:_editable]];
        return;
    }
    if (_movie) [coder encodeObject:_movie forKey:@"kCoderMovie"];
    [coder encodeObject:_fillColor forKey:@"kCoderFillColor"];
    [coder encodeObject:[NSNumber numberWithBool:_controllerVisible] forKey:@"kCoderControllerVisible"];
    [coder encodeObject:[NSNumber numberWithBool:_editable] forKey:@"kCoderEditable"];
    [coder encodeObject:[NSNumber numberWithBool:_preservesAspectRatio] forKey:@"kCoderPreservesAspectRatio"];
}

- (void)dealloc
{
    [_timer invalidate];
    [_movie release];
    [_fillColor release];
    [super dealloc];
}

- (QTMovie *)movie { return _movie; }

- (void)s32_tick:(NSTimer *)timer
{
    struct qt_movie *m = _movie ? qt_movie_of([_movie quickTimeMovie]) : NULL;
    if (!m) return;
    int64_t now = qt_timebase_value(m->timebase, m->scale);
    int32_t rate = qt_timebase_rate(m->timebase);
    if (now != _shown || rate != _shownRate) {
        _shown = now;
        _shownRate = rate;
        [self setNeedsDisplay:YES];
    }
}

- (void)viewDidMoveToWindow
{
    [super viewDidMoveToWindow];
    [_timer invalidate];
    _timer = nil;
    if ([self window])
        _timer = [NSTimer scheduledTimerWithTimeInterval:1.0 / 30 target:self selector:@selector(s32_tick:) userInfo:nil
                                                 repeats:YES];
}

- (void)setMovie:(QTMovie *)movie
{
    if (movie == _movie) return;
    [_movie release];
    _movie = [movie retain];
    [_movie s32_viewed];
    [self setNeedsDisplay:YES];
}

- (BOOL)preservesAspectRatio { return _preservesAspectRatio; }

- (void)setPreservesAspectRatio:(BOOL)preserves
{
    _preservesAspectRatio = preserves;
    [self setNeedsDisplay:YES];
}

- (void)setDrawsWithFinalCutStudioCompatibleColors:(BOOL)compatible {}

- (NSColor *)fillColor { return _fillColor; }

- (void)setFillColor:(NSColor *)color
{
    [_fillColor release];
    _fillColor = [color retain];
    [self setNeedsDisplay:YES];
}

- (BOOL)isControllerVisible { return _controllerVisible; }

- (void)setControllerVisible:(BOOL)visible
{
    _controllerVisible = visible;
    [self setNeedsDisplay:YES];
}

- (void)setShowsResizeIndicator:(BOOL)show { _showsResizeIndicator = show; }

#define BUTTON_ACCESSORS(getter, setter, index)                                                                        \
    -(BOOL)getter { return _buttons[index]; }                                                                          \
    -(void)setter:(BOOL)state { _buttons[index] = state; }

BUTTON_ACCESSORS(isBackButtonVisible, setBackButtonVisible, BUTTON_BACK)
BUTTON_ACCESSORS(isCustomButtonVisible, setCustomButtonVisible, BUTTON_CUSTOM)
BUTTON_ACCESSORS(isHotSpotButtonVisible, setHotSpotButtonVisible, BUTTON_HOT_SPOT)
BUTTON_ACCESSORS(areStepButtonsVisible, setStepButtonsVisible, BUTTON_STEP)
BUTTON_ACCESSORS(isTranslateButtonVisible, setTranslateButtonVisible, BUTTON_TRANSLATE)
BUTTON_ACCESSORS(isVolumeButtonVisible, setVolumeButtonVisible, BUTTON_VOLUME)
BUTTON_ACCESSORS(areZoomButtonsVisible, setZoomButtonsVisible, BUTTON_ZOOM)

- (float)controllerBarHeight { return kControllerBarHeight; }

static NSRect bar_rect(NSView *view)
{
    NSRect b = [view bounds];
    CGFloat y = [view isFlipped] ? NSMaxY(b) - kControllerBarHeight : NSMinY(b);
    return NSMakeRect(NSMinX(b), y, NSWidth(b), kControllerBarHeight);
}

- (NSRect)movieControllerBounds { return _controllerVisible ? bar_rect(self) : NSZeroRect; }

- (NSRect)movieBounds
{
    NSRect area = [self bounds];
    CGFloat bar = _controllerVisible ? kControllerBarHeight : 0;
    if (bar > area.size.height) bar = area.size.height;
    area.size.height -= bar;
    if (![self isFlipped]) area.origin.y += bar;
    struct qt_movie *m = _movie ? qt_movie_of([_movie quickTimeMovie]) : NULL;
    if (!m) return NSZeroRect;
    if (!_preservesAspectRatio) return area;
    int32_t natural[4] = {0, 0, 0, 0};
    qt_movie_natural_bounds(m, natural);
    double w = (natural[2] - natural[0]) / 65536.0, h = (natural[3] - natural[1]) / 65536.0;
    if (w <= 0 || h <= 0 || area.size.width <= 0 || area.size.height <= 0) return area;
    double scale = fmin(area.size.width / w, area.size.height / h);
    NSSize fit = NSMakeSize(w * scale, h * scale);
    return NSMakeRect(area.origin.x + (area.size.width - fit.width) / 2, area.origin.y + (area.size.height - fit.height) / 2,
                      fit.width, fit.height);
}

static void draw_frame(NSView *view, struct qt_movie *m, NSRect box)
{
    if (NSWidth(box) < 1 || NSHeight(box) < 1) return;
    struct qt_image img;
    if (qt_movie_frame(m, qt_timebase_value(m->timebase, m->scale), (int)lround(NSWidth(box)), (int)lround(NSHeight(box)),
                       &img))
        return;
    CGContextRef context = [[NSGraphicsContext currentContext] CGContext];
    CGImageRef image = (CGImageRef)qt_image_cgimage_in(&img, 0, context ? CGBitmapContextGetColorSpace(context) : NULL);
    qt_image_free(&img);
    if (image && context) {
        CGContextSaveGState(context);
        if ([view isFlipped]) {
            CGContextTranslateCTM(context, 0, NSMaxY(box) + NSMinY(box));
            CGContextScaleCTM(context, 1, -1);
        }
        CGContextDrawImage(context, NSRectToCGRect(box), image);
        CGContextRestoreGState(context);
    }
    if (image) CGImageRelease(image);
}

static NSRect play_button(NSRect bar)
{
    return NSMakeRect(NSMinX(bar), NSMinY(bar), fmin(kControllerBarHeight, NSWidth(bar)), NSHeight(bar));
}

static NSRect scrub_track(NSRect bar)
{
    CGFloat left = NSMaxX(play_button(bar)) + 4, right = NSMaxX(bar) - 4;
    return NSMakeRect(left, NSMidY(bar) - 2, fmax(right - left, 0), 4);
}

static int scrub_fraction(NSRect bar, CGFloat x, double *fraction)
{
    NSRect track = scrub_track(bar);
    if (NSWidth(track) < 1) return 0;
    *fraction = fmin(fmax((x - NSMinX(track)) / NSWidth(track), 0), 1);
    return 1;
}

static double played_fraction(struct qt_movie *m)
{
    int64_t duration = m ? qt_movie_duration(m) : 0;
    if (duration <= 0) return 0;
    return fmin(fmax((double)qt_timebase_value(m->timebase, m->scale) / (double)duration, 0), 1);
}

static void draw_controller(NSView *view, NSRect bar, struct qt_movie *m)
{
    [[NSColor colorWithCalibratedWhite:0.82 alpha:1] setFill];
    NSRectFill(bar);
    [[NSColor colorWithCalibratedWhite:0.55 alpha:1] setFill];
    NSRectFill(NSMakeRect(NSMinX(bar), [view isFlipped] ? NSMinY(bar) : NSMaxY(bar) - 1, NSWidth(bar), 1));
    NSRect button = NSInsetRect(play_button(bar), 4, 4), track = scrub_track(bar);
    [[NSColor colorWithCalibratedWhite:0.25 alpha:1] setFill];
    if (m && qt_timebase_rate(m->timebase)) {
        CGFloat w = NSWidth(button) / 3;
        NSRectFill(NSMakeRect(NSMinX(button), NSMinY(button), w, NSHeight(button)));
        NSRectFill(NSMakeRect(NSMaxX(button) - w, NSMinY(button), w, NSHeight(button)));
    } else {
        NSBezierPath *triangle = [NSBezierPath bezierPath];
        [triangle moveToPoint:NSMakePoint(NSMinX(button), NSMinY(button))];
        [triangle lineToPoint:NSMakePoint(NSMinX(button), NSMaxY(button))];
        [triangle lineToPoint:NSMakePoint(NSMaxX(button), NSMidY(button))];
        [triangle closePath];
        [triangle fill];
    }
    if (NSWidth(track) < 1) return;
    [[NSColor colorWithCalibratedWhite:0.6 alpha:1] setFill];
    NSRectFill(track);
    CGFloat x = NSMinX(track) + NSWidth(track) * played_fraction(m);
    [[NSColor colorWithCalibratedWhite:0.25 alpha:1] setFill];
    NSRectFill(NSMakeRect(fmin(fmax(x - 1.5, NSMinX(track)), NSMaxX(track) - 3), NSMinY(bar) + 3, 3, NSHeight(bar) - 6));
}

- (void)drawRect:(NSRect)dirty
{
    if (_fillColor) {
        [_fillColor setFill];
        NSRectFill([self bounds]);
    }
    struct qt_movie *m = _movie ? qt_movie_of([_movie quickTimeMovie]) : NULL;
    if (m) draw_frame(self, m, [self movieBounds]);
    if (_controllerVisible) draw_controller(self, [self movieControllerBounds], m);
}

static void scrub_to(QTMovieView *view, CGFloat x)
{
    struct qt_movie *m = view->_movie ? qt_movie_of([view->_movie quickTimeMovie]) : NULL;
    double fraction;
    if (!m || !scrub_fraction([view movieControllerBounds], x, &fraction)) return;
    QTKitTime duration = [view->_movie duration];
    [view->_movie setCurrentTime:make_time((int64_t)llround(time_value(duration) * fraction), duration.scale, 0)];
    [view setNeedsDisplay:YES];
}

- (void)mouseDown:(NSEvent *)event
{
    NSPoint p = [self convertPoint:[event locationInWindow] fromView:nil];
    if (!_controllerVisible || !_movie || !NSMouseInRect(p, [self movieControllerBounds], [self isFlipped])) {
        [super mouseDown:event];
        return;
    }
    if (NSMouseInRect(p, play_button([self movieControllerBounds]), [self isFlipped])) {
        if ([_movie rate] != 0) {
            [self pause:self];
        } else {
            if (compare_time([_movie currentTime], [_movie duration]) >= 0) [_movie gotoBeginning];
            [self play:self];
        }
        [self setNeedsDisplay:YES];
        return;
    }
    _scrubbing = YES;
    scrub_to(self, p.x);
}

- (void)mouseDragged:(NSEvent *)event
{
    if (!_scrubbing) {
        [super mouseDragged:event];
        return;
    }
    scrub_to(self, [self convertPoint:[event locationInWindow] fromView:nil].x);
}

- (void)mouseUp:(NSEvent *)event
{
    if (!_scrubbing) {
        [super mouseUp:event];
        return;
    }
    _scrubbing = NO;
    scrub_to(self, [self convertPoint:[event locationInWindow] fromView:nil].x);
}

- (id)delegate { return _delegate; }
- (void)setDelegate:(id)delegate { _delegate = delegate; }

- (IBAction)play:(id)sender { [_movie play]; }
- (IBAction)pause:(id)sender { [_movie stop]; }
- (IBAction)gotoBeginning:(id)sender { [_movie gotoBeginning]; }
- (IBAction)gotoEnd:(id)sender { [_movie gotoEnd]; }
- (IBAction)gotoNextSelectionPoint:(id)sender { [_movie gotoNextSelectionPoint]; }
- (IBAction)gotoPreviousSelectionPoint:(id)sender { [_movie gotoPreviousSelectionPoint]; }
- (IBAction)gotoPosterFrame:(id)sender { [_movie gotoPosterTime]; }
- (IBAction)stepForward:(id)sender { [_movie stepForward]; }
- (IBAction)stepBackward:(id)sender { [_movie stepBackward]; }

- (BOOL)isEditable { return _editable; }
- (void)setEditable:(BOOL)editable { _editable = editable; }

static void keep_scrap(uint32_t movie)
{
    if (!movie) return;
    if (movie_scrap) {
        uint32_t old = movie_scrap;
        toolbox("_DisposeMovie", &old, 1);
    }
    movie_scrap = movie;
}

static uint32_t checked_movie(QTMovieView *view)
{
    if (!view->_editable || (view->_movie && ![view->_movie s32_isEditable]))
        [NSException raise:QTMovieUneditableException format:@"the movie is not editable"];
    return view->_movie ? [view->_movie quickTimeMovie] : 0;
}

static void edited(QTMovieView *view)
{
    [view->_movie s32_edited];
    [view setNeedsDisplay:YES];
}

static void movie_selection(uint32_t movie, uint32_t *start, uint32_t *duration)
{
    uint32_t out = gcalloc(1, 8);
    const uint32_t args[] = {movie, out, out + 4};
    toolbox("_GetMovieSelection", args, 3);
    *start = gr32(out);
    *duration = gr32(out + 4);
    gfree(out);
}

static uint32_t movie_now(uint32_t movie)
{
    const uint32_t args[] = {movie, 0};
    return toolbox("_GetMovieTime", args, 2);
}

- (IBAction)cut:(id)sender
{
    uint32_t movie = checked_movie(self);
    if (!movie) return;
    keep_scrap(toolbox("_CutMovieSelection", &movie, 1));
    edited(self);
}

- (IBAction)copy:(id)sender
{
    uint32_t movie = _movie ? [_movie quickTimeMovie] : 0;
    if (movie) keep_scrap(toolbox("_CopyMovieSelection", &movie, 1));
}

- (IBAction)paste:(id)sender
{
    uint32_t movie = checked_movie(self);
    if (!movie || !movie_scrap) return;
    const uint32_t args[] = {movie, movie_scrap};
    toolbox("_PasteMovieSelection", args, 2);
    edited(self);
}

- (IBAction)delete:(id)sender
{
    uint32_t movie = checked_movie(self);
    if (!movie) return;
    toolbox("_ClearMovieSelection", &movie, 1);
    edited(self);
}

- (IBAction)add:(id)sender
{
    uint32_t movie = checked_movie(self);
    if (!movie || !movie_scrap) return;
    const uint32_t select[] = {movie, movie_now(movie), 0};
    toolbox("_SetMovieSelection", select, 3);
    const uint32_t args[] = {movie, movie_scrap};
    toolbox("_AddMovieSelection", args, 2);
    edited(self);
}

- (IBAction)addScaled:(id)sender
{
    uint32_t movie = checked_movie(self);
    if (!movie || !movie_scrap) return;
    uint32_t start, duration;
    movie_selection(movie, &start, &duration);
    uint32_t length = toolbox("_GetMovieDuration", &movie_scrap, 1);
    if (!duration) {
        [self add:sender];
        return;
    }
    const uint32_t insert[] = {movie_scrap, movie, 0, length, start};
    toolbox("_InsertMovieSegment", insert, 5);
    const uint32_t scale[] = {movie, start, length, duration};
    toolbox("_ScaleMovieSegment", scale, 4);
    edited(self);
}

- (IBAction)replace:(id)sender
{
    uint32_t movie = checked_movie(self);
    if (!movie || !movie_scrap) return;
    uint32_t start, duration;
    movie_selection(movie, &start, &duration);
    if (!duration) {
        const uint32_t all[] = {movie, 0, toolbox("_GetMovieDuration", &movie, 1)};
        toolbox("_SetMovieSelection", all, 3);
    }
    toolbox("_ClearMovieSelection", &movie, 1);
    const uint32_t args[] = {movie, movie_scrap};
    toolbox("_PasteMovieSelection", args, 2);
    edited(self);
}

- (IBAction)trim:(id)sender
{
    uint32_t movie = checked_movie(self);
    struct qt_movie *m = qt_movie_of(movie);
    if (!m) return;
    uint32_t start, duration;
    movie_selection(movie, &start, &duration);
    if (!duration) {
        start = movie_now(movie);
        int64_t next = qt_movie_step(m, start, 1);
        duration = next > start ? (uint32_t)(next - start) : 1;
    }
    uint32_t total = toolbox("_GetMovieDuration", &movie, 1);
    if (start + duration < total) {
        const uint32_t tail[] = {movie, start + duration, total - start - duration};
        toolbox("_DeleteMovieSegment", tail, 3);
    }
    if (start) {
        const uint32_t head[] = {movie, 0, start};
        toolbox("_DeleteMovieSegment", head, 3);
    }
    const uint32_t select[] = {movie, 0, duration};
    toolbox("_SetMovieSelection", select, 3);
    edited(self);
}

- (IBAction)selectAll:(id)sender
{
    struct qt_movie *m = _movie ? qt_movie_of([_movie quickTimeMovie]) : NULL;
    if (!m) return;
    const uint32_t args[] = {m->handle, 0, (uint32_t)qt_movie_duration(m)};
    toolbox("_SetMovieSelection", args, 3);
}

- (IBAction)selectNone:(id)sender
{
    struct qt_movie *m = _movie ? qt_movie_of([_movie quickTimeMovie]) : NULL;
    if (!m) return;
    const uint32_t args[] = {m->handle, (uint32_t)qt_timebase_value(m->timebase, m->scale), 0};
    toolbox("_SetMovieSelection", args, 3);
}

- (BOOL)validateUserInterfaceItem:(id<NSValidatedUserInterfaceItem>)item
{
    SEL action = [item action];
    int pastes = action == @selector(paste:) || action == @selector(add:) || action == @selector(addScaled:) ||
                 action == @selector(replace:);
    if (pastes || action == @selector(cut:) || action == @selector(delete:) || action == @selector(trim:))
        return _editable && _movie && [_movie s32_isEditable] && (!pastes || movie_scrap);
    return _movie != nil;
}
@end

enum {
    NSQTMovieNormalPlayback,
    NSQTMovieLoopingPlayback,
    NSQTMovieLoopingBackAndForthPlayback,
    mcTopLeftMovie = 1 << 0,
    mcNotVisible = 1 << 3,
};

#define ARCHIVED_EDITABLE 0x80000000u
#define ARCHIVED_LOOP_MODE 0x30000000u
#define ARCHIVED_EVERY_FRAME 0x08000000u
#define ARCHIVED_SELECTION_ONLY 0x04000000u
#define ARCHIVED_CONTROLLER 0x02000000u

@interface NSMovieView : NSView <NSUserInterfaceValidations> {
    id _movie;
    uint32_t _controller;
    float _rate;
    float _volume;
    NSUInteger _loopMode;
    BOOL _volumeSet, _editable, _playsSelectionOnly, _playsEveryFrame, _controllerVisible, _scrubbing, _reversed;
    CFRunLoopTimerRef _timer;
    CFAbsoluteTime _drawn;
}
@end

@implementation NSMovieView
+ (void)initialize
{
    if (self == [NSMovieView class]) [self setVersion:2];
}

static void movie_view_defaults(NSMovieView *v)
{
    v->_rate = 1;
    v->_volume = 1;
    v->_controllerVisible = YES;
    v->_editable = YES;
}

- (id)initWithFrame:(NSRect)frame
{
    if ((self = [super initWithFrame:frame])) movie_view_defaults(self);
    return self;
}

- (id)initWithCoder:(NSCoder *)coder
{
    if (!(self = [super initWithCoder:coder])) return nil;
    movie_view_defaults(self);
    if (![coder allowsKeyedCoding]) {
        if ([coder versionForClassName:@"NSMovieView"] != 2) return self;
        id movie = nil;
        float loudness = 1;
        uint32_t flags = 0;
        [coder decodeValuesOfObjCTypes:"@ffi", &movie, &_rate, &loudness, &flags];
        _volume = loudness;
        _volumeSet = YES;
        _editable = (flags & ARCHIVED_EDITABLE) != 0;
        _loopMode = (flags & ARCHIVED_LOOP_MODE) / (ARCHIVED_LOOP_MODE & -ARCHIVED_LOOP_MODE);
        _playsEveryFrame = (flags & ARCHIVED_EVERY_FRAME) != 0;
        _playsSelectionOnly = (flags & ARCHIVED_SELECTION_ONLY) != 0;
        _controllerVisible = (flags & ARCHIVED_CONTROLLER) != 0;
        [self setMovie:movie];
        [movie release];
        return self;
    }
    _controllerVisible = [coder decodeBoolForKey:@"NSControllerVisible"];
    _editable = [coder decodeBoolForKey:@"NSEditable"];
    _playsSelectionOnly = [coder decodeBoolForKey:@"NSPlaySelectionOnly"];
    _playsEveryFrame = [coder decodeBoolForKey:@"NSPlayEveryFrame"];
    _loopMode = (NSUInteger)[coder decodeIntegerForKey:@"NSLoopMode"];
    _rate = [coder decodeFloatForKey:@"NSRate"];
    float volume = [coder decodeFloatForKey:@"NSVolume"];
    _volume = volume;
    _volumeSet = YES;
    [self setMovie:[coder decodeObjectForKey:@"NSMovie"]];
    return self;
}

- (void)encodeWithCoder:(NSCoder *)coder
{
    [super encodeWithCoder:coder];
    if (![coder allowsKeyedCoding]) {
        float loudness = [self volume];
        uint32_t flags = (_editable ? ARCHIVED_EDITABLE : 0) |
                         ((uint32_t)_loopMode * (ARCHIVED_LOOP_MODE & -ARCHIVED_LOOP_MODE) & ARCHIVED_LOOP_MODE) |
                         (_playsEveryFrame ? ARCHIVED_EVERY_FRAME : 0) | (_playsSelectionOnly ? ARCHIVED_SELECTION_ONLY : 0) |
                         (_controllerVisible ? ARCHIVED_CONTROLLER : 0);
        [coder encodeValuesOfObjCTypes:"@ffi", &_movie, &_rate, &loudness, &flags];
        return;
    }
    if (_controllerVisible) [coder encodeBool:YES forKey:@"NSControllerVisible"];
    if (_editable) [coder encodeBool:YES forKey:@"NSEditable"];
    if (_playsSelectionOnly) [coder encodeBool:YES forKey:@"NSPlaySelectionOnly"];
    if (_playsEveryFrame) [coder encodeBool:YES forKey:@"NSPlayEveryFrame"];
    if (_loopMode) [coder encodeInteger:(NSInteger)_loopMode forKey:@"NSLoopMode"];
    [coder encodeFloat:_rate forKey:@"NSRate"];
    [coder encodeFloat:[self volume] forKey:@"NSVolume"];
    [coder encodeObject:_movie forKey:@"NSMovie"];
}

static uint32_t view_movie(NSMovieView *v) { return qt_nsmovie_movie(v->_movie); }

static struct qt_movie *view_model(NSMovieView *v)
{
    uint32_t movie = view_movie(v);
    return movie ? qt_movie_of(movie) : NULL;
}

static int32_t fixed_rate(float rate)
{
    if (!(fabsf(rate) < 32768)) return 0;
    return (int32_t)lroundf(rate * 65536.0f);
}

static void set_movie_rate(struct qt_movie *m, int32_t rate)
{
    qt_timebase_set_rate(m->timebase, rate);
    qt_playback_changed(m);
}

static void play_range(NSMovieView *v, struct qt_movie *m, int64_t *start, int64_t *end)
{
    int64_t duration = qt_movie_duration(m);
    *start = 0;
    *end = duration;
    if (!v->_playsSelectionOnly || m->selection_duration <= 0) return;
    *start = m->selection_time < duration ? m->selection_time : duration;
    *end = (int64_t)m->selection_time + m->selection_duration;
    if (*end > duration) *end = duration;
}

static void redraw(NSMovieView *v, BOOL now)
{
    CFAbsoluteTime t = CFAbsoluteTimeGetCurrent();
    if (!now && t - v->_drawn < 1.0 / 30) return;
    v->_drawn = t;
    [v setNeedsDisplay:YES];
}

static void stop_timer(NSMovieView *v)
{
    if (!v->_timer) return;
    CFRunLoopTimerInvalidate(v->_timer);
    CFRelease(v->_timer);
    v->_timer = NULL;
}

static void reached_end(NSMovieView *v, struct qt_movie *m, int32_t rate, int64_t start, int64_t end)
{
    int64_t edge = rate > 0 ? end : start;
    switch (v->_loopMode) {
    case NSQTMovieLoopingPlayback:
        qt_timebase_set_value(m->timebase, rate > 0 ? start : end, m->scale);
        qt_playback_changed(m);
        break;
    case NSQTMovieLoopingBackAndForthPlayback:
        v->_reversed = !v->_reversed;
        qt_timebase_set_value(m->timebase, edge, m->scale);
        set_movie_rate(m, -rate);
        break;
    default:
        set_movie_rate(m, 0);
        qt_timebase_set_value(m->timebase, edge, m->scale);
        stop_timer(v);
        redraw(v, YES);
        break;
    }
}

static void movie_view_tick(CFRunLoopTimerRef timer, void *info)
{
    NSMovieView *v = (__bridge NSMovieView *)info;
    struct qt_movie *m = view_model(v);
    int32_t rate = m ? qt_timebase_rate(m->timebase) : 0;
    if (!rate) {
        stop_timer(v);
        redraw(v, YES);
        return;
    }
    qt_playback_task(m);
    int64_t start, end, now = qt_timebase_value(m->timebase, m->scale);
    play_range(v, m, &start, &end);
    if (rate > 0 ? now >= end : now <= start) reached_end(v, m, rate, start, end);
    else redraw(v, NO);
}

static void start_timer(NSMovieView *v)
{
    if (v->_timer) return;
    CFRunLoopTimerContext context = {0, (__bridge void *)v, NULL, NULL, NULL};
    v->_timer = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 1.0 / 60, 1.0 / 60, 0, 0, movie_view_tick, &context);
    CFRunLoopAddTimer(CFRunLoopGetMain(), v->_timer, kCFRunLoopCommonModes);
}

static void apply_volume(NSMovieView *v, float volume)
{
    struct qt_movie *m = view_model(v);
    if (m) qt_movie_set_volume(m, (int16_t)fminf(fmaxf(volume * 256, INT16_MIN), INT16_MAX));
    else v->_volumeSet = YES;
}

static void forget_controller(NSMovieView *v)
{
    if (v->_controller) qt_movie_controller_dispose(v->_controller);
    v->_controller = 0;
}

static void release_movie(NSMovieView *v)
{
    forget_controller(v);
    struct qt_movie *m = view_model(v);
    if (m && qt_timebase_rate(m->timebase)) set_movie_rate(m, 0);
    stop_timer(v);
    [v->_movie release];
    v->_movie = nil;
}

- (void)dealloc
{
    release_movie(self);
    [super dealloc];
}

- (void)setMovie:(id)movie
{
    if (movie == _movie) return;
    [movie retain];
    release_movie(self);
    _movie = movie;
    _reversed = NO;
    if (view_model(self) && !_volumeSet) _volume = view_model(self)->preferred_volume / 256.0f;
    if (movie) _volumeSet = NO;
    [self setNeedsDisplay:YES];
}

- (id)movie { return _movie; }

- (uint32_t)movieController
{
    uint32_t movie = view_movie(self);
    if (!qt_movie_of(movie) || ![self window]) return 0;
    if (!_controller) _controller = qt_movie_controller_new(movie, NULL, mcTopLeftMovie | mcNotVisible);
    return _controller;
}

- (NSRect)movieRect { return [self bounds]; }

static NSRect picture_rect(NSMovieView *v)
{
    NSRect area = [v bounds];
    CGFloat bar = v->_controllerVisible ? fmin(kControllerBarHeight, fmax(NSHeight(area), 0)) : 0;
    area.size.height -= bar;
    if (![v isFlipped]) area.origin.y += bar;
    return area;
}

- (void)start:(id)sender
{
    struct qt_movie *m = view_model(self);
    if (!m) return;
    _reversed = NO;
    int32_t rate = fixed_rate(_rate);
    int64_t start, end, now = qt_timebase_value(m->timebase, m->scale);
    play_range(self, m, &start, &end);
    if (now < start || now > end) qt_timebase_set_value(m->timebase, rate < 0 ? end : start, m->scale);
    m->active = 1;
    set_movie_rate(m, rate);
    if (rate) start_timer(self);
    redraw(self, YES);
}

- (void)stop:(id)sender
{
    struct qt_movie *m = view_model(self);
    if (m) set_movie_rate(m, 0);
    stop_timer(self);
    redraw(self, YES);
}

- (BOOL)isPlaying
{
    struct qt_movie *m = view_model(self);
    return m && qt_timebase_rate(m->timebase) != 0;
}

static void move_to(NSMovieView *v, struct qt_movie *m, int64_t value)
{
    qt_timebase_set_value(m->timebase, value, m->scale);
    redraw(v, YES);
}

- (void)gotoPosterFrame:(id)sender
{
    struct qt_movie *m = view_model(self);
    if (m) move_to(self, m, m->poster);
}

- (void)gotoBeginning:(id)sender
{
    struct qt_movie *m = view_model(self);
    if (m) move_to(self, m, 0);
}

- (void)gotoEnd:(id)sender
{
    struct qt_movie *m = view_model(self);
    if (m) move_to(self, m, qt_movie_duration(m));
}

static void step_movie(NSMovieView *v, int forward)
{
    struct qt_movie *m = view_model(v);
    if (!m) return;
    set_movie_rate(m, 0);
    stop_timer(v);
    move_to(v, m, qt_movie_step(m, qt_timebase_value(m->timebase, m->scale), forward));
}

- (void)stepForward:(id)sender { step_movie(self, 1); }
- (void)stepBack:(id)sender { step_movie(self, 0); }

- (void)setRate:(float)rate
{
    _rate = rate;
    struct qt_movie *m = view_model(self);
    if (!m || !qt_timebase_rate(m->timebase)) return;
    int32_t fixed = fixed_rate(rate);
    set_movie_rate(m, _reversed ? -fixed : fixed);
    if (fixed) start_timer(self);
    else stop_timer(self);
}

- (float)rate { return _rate; }

- (void)setVolume:(float)volume
{
    _volume = [self isMuted] ? -volume : volume;
    apply_volume(self, volume);
}

- (float)volume { return _volume; }

- (void)setMuted:(BOOL)mute
{
    if ((mute != NO) != [self isMuted]) _volume = -_volume;
    apply_volume(self, _volume);
}

- (BOOL)isMuted { return _volume < 0; }

- (void)setLoopMode:(NSUInteger)mode { _loopMode = mode; }
- (NSUInteger)loopMode { return _loopMode; }
- (void)setPlaysSelectionOnly:(BOOL)flag { _playsSelectionOnly = flag != NO; }
- (BOOL)playsSelectionOnly { return _playsSelectionOnly; }
- (void)setPlaysEveryFrame:(BOOL)flag { _playsEveryFrame = flag != NO; }
- (BOOL)playsEveryFrame { return _playsEveryFrame; }

- (void)showController:(BOOL)show adjustingSize:(BOOL)adjustSize
{
    show = show != NO;
    if (show == _controllerVisible) return;
    _controllerVisible = show;
    if (adjustSize) {
        NSSize size = [self frame].size;
        size.height = fmax(size.height + (show ? kControllerBarHeight : -kControllerBarHeight), 0);
        [self setFrameSize:size];
    }
    [self setNeedsDisplay:YES];
}

- (BOOL)isControllerVisible { return _controllerVisible; }

- (NSSize)sizeForMagnification:(CGFloat)magnification
{
    struct qt_movie *m = view_model(self);
    int32_t natural[4] = {0, 0, 0, 0};
    if (m) qt_movie_natural_bounds(m, natural);
    CGFloat w = (natural[2] - natural[0]) / 65536.0, h = (natural[3] - natural[1]) / 65536.0;
    return NSMakeSize(w * magnification, h * magnification + (_controllerVisible ? kControllerBarHeight : 0));
}

- (void)resizeWithMagnification:(CGFloat)magnification { [self setFrameSize:[self sizeForMagnification:magnification]]; }

- (void)drawRect:(NSRect)dirty
{
    struct qt_movie *m = view_model(self);
    if (m) draw_frame(self, m, picture_rect(self));
    if (_controllerVisible) draw_controller(self, bar_rect(self), m);
}

static void scrub_view(NSMovieView *v, CGFloat x)
{
    struct qt_movie *m = view_model(v);
    double fraction;
    if (!m || !scrub_fraction(bar_rect(v), x, &fraction)) return;
    move_to(v, m, (int64_t)llround(qt_movie_duration(m) * fraction));
}

- (void)mouseDown:(NSEvent *)event
{
    NSPoint p = [self convertPoint:[event locationInWindow] fromView:nil];
    struct qt_movie *m = view_model(self);
    if (!_controllerVisible || !m || !NSMouseInRect(p, bar_rect(self), [self isFlipped])) {
        [super mouseDown:event];
        return;
    }
    if (NSMouseInRect(p, play_button(bar_rect(self)), [self isFlipped])) {
        if ([self isPlaying]) {
            [self stop:self];
        } else {
            int64_t start, end;
            play_range(self, m, &start, &end);
            if (qt_timebase_value(m->timebase, m->scale) >= end) move_to(self, m, start);
            [self start:self];
        }
        return;
    }
    _scrubbing = YES;
    scrub_view(self, p.x);
}

- (void)mouseDragged:(NSEvent *)event
{
    if (!_scrubbing) {
        [super mouseDragged:event];
        return;
    }
    scrub_view(self, [self convertPoint:[event locationInWindow] fromView:nil].x);
}

- (void)mouseUp:(NSEvent *)event
{
    if (!_scrubbing) {
        [super mouseUp:event];
        return;
    }
    _scrubbing = NO;
    scrub_view(self, [self convertPoint:[event locationInWindow] fromView:nil].x);
}

- (void)setEditable:(BOOL)editable { _editable = editable != NO; }
- (BOOL)isEditable { return _editable; }

static uint32_t view_editable_movie(NSMovieView *v) { return v->_editable && view_model(v) ? view_movie(v) : 0; }

- (void)cut:(id)sender
{
    uint32_t movie = view_editable_movie(self);
    if (!movie) return;
    keep_scrap(toolbox("_CutMovieSelection", &movie, 1));
    redraw(self, YES);
}

- (void)copy:(id)sender
{
    uint32_t movie = view_editable_movie(self);
    if (movie) keep_scrap(toolbox("_CopyMovieSelection", &movie, 1));
}

- (void)paste:(id)sender
{
    uint32_t movie = view_editable_movie(self);
    if (!movie || !movie_scrap) return;
    const uint32_t args[] = {movie, movie_scrap};
    toolbox("_PasteMovieSelection", args, 2);
    redraw(self, YES);
}

- (void)delete:(id)sender
{
    uint32_t movie = view_editable_movie(self);
    if (!movie) return;
    toolbox("_ClearMovieSelection", &movie, 1);
    redraw(self, YES);
}

- (void)clear:(id)sender { [self delete:sender]; }

- (void)selectAll:(id)sender
{
    uint32_t movie = view_editable_movie(self);
    if (!movie) return;
    const uint32_t args[] = {movie, 0, (uint32_t)qt_movie_duration(qt_movie_of(movie))};
    toolbox("_SetMovieSelection", args, 3);
}

- (BOOL)validateUserInterfaceItem:(id<NSValidatedUserInterfaceItem>)item
{
    SEL action = [item action];
    if (action == @selector(cut:) || action == @selector(copy:) || action == @selector(paste:) ||
        action == @selector(delete:) || action == @selector(clear:) || action == @selector(selectAll:))
        return view_editable_movie(self) && (action != @selector(paste:) || movie_scrap);
    return view_model(self) != NULL;
}
@end
