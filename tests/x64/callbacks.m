// link: -framework Foundation -fno-objc-arc
/* Functions, blocks and methods that the system calls while the program waits for it, often enough to be translated. */
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <fenv.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

enum { N = 200, ROUNDS = 100 };

static int numbers[N];
static void fill(int *a, unsigned n) { for (unsigned k = 0, r = 7; k < n; ++k) a[k] = (int)((r = r * 1103515245 + 12345) >> 4); }
static int sorted(const int *a, unsigned n) { for (unsigned k = 1; k < n; ++k) if (a[k - 1] > a[k]) return 0; return 1; }
static int up(const void *a, const void *b) { int x = *(const int *)a, y = *(const int *)b; return x < y ? -1 : x > y; }
static void sort(void) { fill(numbers, N); qsort(numbers, N, 4, up); }

/* registers */

extern int busy(const void *a, const void *b);
extern uint64_t keeps(void (*what)(void));
__asm__(".text\n"
        "_busy: push %rbx\npush %r12\npush %r13\npush %r14\npush %r15\npush %rbp\n"
        "mov (%rdi), %eax\nxor %ebx, %ebx\nmov $-5, %r12\nmov $-6, %r13\nmov $-7, %r14\nmov $-8, %r15\nmov $-9, %rbp\npcmpeqd %xmm8, %xmm8\npcmpeqd %xmm15, %xmm15\n"
        "cmp (%rsi), %eax\nsetg %bl\nmov $-1, %eax\ncmovge %ebx, %eax\npop %rbp\npop %r15\npop %r14\npop %r13\npop %r12\npop %rbx\nret\n"
        "_keeps: push %rbx\npush %r12\npush %r13\npush %r14\npush %r15\npush %rbp\nsub $8, %rsp\n"
        "mov $1, %rbx\nmov $20, %r12\nmov $300, %r13\nmov $4000, %r14\nmov $50000, %r15\nmov $600000, %rbp\ncall *%rdi\n"
        "lea (%rbx, %r12), %rax\nadd %r13, %rax\nadd %r14, %rax\nadd %r15, %rax\nadd %rbp, %rax\n"
        "add $8, %rsp\npop %rbp\npop %r15\npop %r14\npop %r13\npop %r12\npop %rbx\nret\n");
static void sort_busy(void) { fill(numbers, N); qsort(numbers, N, 4, busy); }

static void registers(void)
{
    uint64_t sum = 0;
    int right = 0;
    for (int k = 0; k < ROUNDS; ++k) sum += keeps(sort_busy), right += sorted(numbers, N);
    printf("registers: %llu, sorted %d\n", sum, right);
}

/* results that leave something in the rest of the register */

extern id result_char(id, SEL), result_uchar(id, SEL), result_short(id, SEL), result_ushort(id, SEL), result_int(id, SEL), result_equal(id, SEL, id), result_letter(id, SEL, NSUInteger);
__asm__(".text\n"
        "_result_char: movabs $0x123456789abcde85, %rax\nret\n_result_uchar: movabs $0x123456789abcde86, %rax\nret\n"
        "_result_short: movabs $0x123456789abc8007, %rax\nret\n_result_ushort: movabs $0x123456789abc8008, %rax\nret\n"
        "_result_int: movabs $0x12345678ffffffff, %rax\nret\n_result_equal: movl $0x55555500, %eax\nret\n"
        "_result_letter: mov %edx, %eax\nand $15, %eax\nadd $0x77770041, %eax\nret\n");

@interface Text : NSString
@end
@implementation Text
- (NSUInteger)length { return 40; }
@end

static void results(void)
{
    static const struct { const char *name; IMP code; const char *types; } methods[] = {
        {"aChar", (IMP)result_char, "c@:"}, {"aUchar", (IMP)result_uchar, "C@:"}, {"aShort", (IMP)result_short, "s@:"}, {"aUshort", (IMP)result_ushort, "S@:"}, {"anInt", (IMP)result_int, "i@:"},
    };
    Class class = objc_allocateClassPair([NSObject class], "Results", 0);
    for (int k = 0; k < 5; ++k) class_addMethod(class, sel_registerName(methods[k].name), methods[k].code, methods[k].types);
    class_addMethod(class, @selector(isEqual:), (IMP)result_equal, "c@:@");
    objc_registerClassPair(class);
    id object = [[class alloc] init], other = [[class alloc] init];
    class_addMethod([Text class], @selector(characterAtIndex:), (IMP)result_letter, "S@:Q");
    for (int k = 0; k < 5; ++k) {
        long long sum = 0;
        for (int r = 0; r < ROUNDS; ++r) @autoreleasepool { sum += [[object valueForKey:@(methods[k].name)] longLongValue]; }
        printf("%s: %lld\n", methods[k].name, sum);
    }
    NSArray *list = @[object, object, object];
    unsigned found = 0;
    for (int r = 0; r < ROUNDS; ++r) found += [list containsObject:other];
    printf("equal: %u\n", found);
    Text *text = [[Text alloc] init];
    for (int r = 0; r < ROUNDS; ++r) @autoreleasepool { found += [text isEqualToString:@"ABCDEFGHIJKLMNOPABCDEFGHIJKLMNOPABCDEFGH"]; }
    printf("letters: %u %s\n", found, [text UTF8String]);
}

/* more arguments than registers */

static long flags;
@interface Many : NSObject
@end
@implementation Many
- (void)flag:(BOOL)a letter:(unichar)b small:(char)c { flags += a + 10 * b + 100000 * c; }
- (long)a:(long)a b:(int)b c:(short)c d:(long)d e:(long)e f:(char)f g:(long)g h:(double)h i:(float)i j:(NSRect)j k:(long)k
{
    return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + (long)(8 * h) + (long)(9 * i) + (long)(10 * j.origin.x + 11 * j.size.height) + 12 * k;
}
- (void)setByte:(unsigned char)v { flags += v * 1000000000l; }
- (void)setHalf:(short)v { flags += v * 1000000000000l; }
- (long)l:(long)a m:(long)b n:(long)c o:(long)d p:(long)e q:(long)f r:(long)g s:(long)h { return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h; }
@end

static void many(void)
{
    Many *object = [[Many alloc] init];
    long v[] = {1, 20, 300, 4000, 50000, 600000, 7000000, 80000000}, result = 0, sum = 0;
    int b = -7;
    short c = 8;
    char f = 9;
    double h = 1.5;
    float i = 2.25;
    NSRect j = {{1, 2}, {3, 4}};
    const void *mixed[] = {&v[0], &b, &c, &v[1], &v[2], &f, &v[3], &h, &i, &j, &v[4]};
    for (int which = 0; which < 2; ++which) {
        SEL name = which ? @selector(l:m:n:o:p:q:r:s:) : @selector(a:b:c:d:e:f:g:h:i:j:k:);
        NSInvocation *call = [NSInvocation invocationWithMethodSignature:[object methodSignatureForSelector:name]];
        call.selector = name;
        for (int k = 0; k < (which ? 8 : 11); ++k) [call setArgument:which ? (void *)&v[k] : (void *)mixed[k] atIndex:2 + k];
        for (int r = 0; r < ROUNDS; ++r) {
            [call invokeWithTarget:object];
            [call getReturnValue:&result];
            sum += result;
        }
        printf("arguments: %ld\n", sum);
    }
    BOOL yes = YES;
    NSInvocation *call = [NSInvocation invocationWithMethodSignature:[object methodSignatureForSelector:@selector(flag:letter:small:)]];
    call.selector = @selector(flag:letter:small:);
    [call setArgument:&yes atIndex:2];
    [call setArgument:&(unichar){0xfff0} atIndex:3];
    [call setArgument:&f atIndex:4];
    for (int r = 0; r < ROUNDS; ++r) [call invokeWithTarget:object], [object setValue:@200 forKey:@"byte"], [object setValue:@-3 forKey:@"half"];
    printf("small arguments: %ld\n", flags);
}

/* messages to the class above */

static unsigned started;
#define LEVEL(name, above, by) \
    @interface name : above \
    @end \
    @implementation name \
    + (void)initialize { ++started; sort(); if (self != [name class]) [super initialize]; } \
    + (BOOL)resolveInstanceMethod:(SEL)selector \
    { \
        if (selector != @selector(late:)) return [super resolveInstanceMethod:selector]; \
        sort(); \
        if (by == 1) return class_addMethod(self, selector, imp_implementationWithBlock(^long(id object, long v) { return v + 1000; }), "q@:q"); \
        return NO; \
    } \
    - (long)add:(long)v { return [super add:v] + by * v; } \
    - (id)copyWithZone:(NSZone *)zone { return [self retain]; } \
    - (BOOL)isEqual:(id)other { return [super isEqual:other]; } \
    - (NSString *)description { return [NSString stringWithFormat:@"%d%@", by, [[super description] substringToIndex:1]]; } \
    - (void)dealloc { gone += by; [super dealloc]; } \
    @end
static long gone;
@interface Lowest : NSObject
- (long)add:(long)v;
- (long)late:(long)v;
@end
@implementation Lowest
- (long)add:(long)v { return v; }
@end
LEVEL(First, Lowest, 1)
LEVEL(Second, First, 10)
LEVEL(Third, Second, 100)
@interface Third (More)
- (long)later:(long)v;
@end
@implementation Third (More)
- (long)later:(long)v { return [super late:v]; }
@end

static void above(void)
{
    long sum = 0, late = 0;
    unsigned right = 0;
    for (int k = 0; k < ROUNDS; ++k) @autoreleasepool {
        Third *object = [[Third alloc] init];
        sum += [object add:k];
        @try {
            late += [object later:k];
        } @catch (NSException *e) {
            late += 1000000;
        }
        right += [@[object] containsObject:[[object copy] autorelease]];
        if (k == ROUNDS - 1) printf("%s\n", object.description.UTF8String);
        [object release];
    }
    printf("above: %ld %ld %u, ends %ld, started %u\n", sum, late, right, gone, started);
}

/* exceptions and jumps */

static jmp_buf out;
static int leave_after;
static int leaves(const void *a, const void *b)
{
    if (!leave_after--) longjmp(out, 5);
    return up(a, b);
}
static int leaves_deeper(const void *a, const void *b)
{
    int some[8];
    fill(some, 8);
    qsort(some, 8, 4, leaves);
    return up(a, b);
}

@interface Thrower : NSObject
- (void)throws:(id)what;
@end
@implementation Thrower
- (void)throws:(id)what { sort(); [NSException raise:@"Thrown" format:@"%@", what]; }
@end

static void leaving(void)
{
    unsigned jumped = 0, right = 0;
    for (volatile int k = 0; k < ROUNDS; ++k) {
        leave_after = k;
        fill(numbers, N);
        if (setjmp(out)) ++jumped;
        else qsort(numbers, N, 4, k & 1 ? leaves : leaves_deeper);
        sort();
        right += sorted(numbers, N);
    }
    printf("jumps: %u, sorted %u\n", jumped, right);

    NSArray *list = @[@3, @1, @2, @5];
    __block unsigned inner = 0;
    unsigned outer = 0, kept = 0;
    for (int k = 0; k < ROUNDS; ++k) @autoreleasepool {
        @try {
            [list enumerateObjectsUsingBlock:^(id object, NSUInteger at, BOOL *stop) {
                @try {
                    [list objectAtIndex:at + 2]; /* the system throws */
                } @catch (NSException *e) {
                    ++inner;
                }
                if (at == 3) (void)[list sortedArrayUsingComparator:^NSComparisonResult(id a, id b) {
                    if ([a intValue] == 5 || [b intValue] == 5) @throw [NSException exceptionWithName:@"Five" reason:nil userInfo:nil];
                    return [a compare:b];
                }];
            }];
        } @catch (NSException *e) {
            outer += [e.name isEqualToString:@"Five"];
        }
        /* this one catches it itself, and goes on */
        NSInvocationOperation *operation = [[NSInvocationOperation alloc] initWithTarget:[[Thrower new] autorelease] selector:@selector(throws:) object:list];
        [operation start];
        sort();
        @try {
            (void)operation.result;
        } @catch (NSException *e) {
            kept += [e.name isEqualToString:@"Thrown"];
        }
        [operation release];
        right += sorted(numbers, N);
    }
    printf("exceptions: %u %u %u, sorted %u\n", inner, outer, kept, right);
}

/* depth */

static long deepest;
static long down(long n);
static int further(const void *a, const void *b) { deepest += down(((const long *)a)[0]); return 0; }
__attribute__((noinline)) static long down(long n)
{
    volatile long here = n;
    if (!n) return 0;
    if (n % 100) return down(n - 1) + here - n + 1;
    long pair[2] = {n - 1, n - 1};
    qsort(pair, 2, 8, further);
    return 1;
}

/* rounding */

static double third;
static int divides(const void *a, const void *b) { volatile double one = 1, three = 3; third = one / three; return up(a, b); }
static int turns(const void *a, const void *b) { fesetround(FE_DOWNWARD); return up(a, b); }

static void rounding(void)
{
    static const int modes[] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
    for (int k = 0; k < 4; ++k) {
        fesetround(modes[k]);
        for (int r = 0; r < 20; ++r) fill(numbers, N), qsort(numbers, N, 4, divides);
        printf("rounding %d: %a\n", k, third);
    }
    fesetround(FE_TONEAREST);
    fill(numbers, N);
    qsort(numbers, N, 4, turns);
    volatile double one = 1, three = 3;
    printf("afterwards %d %a\n", fegetround() == FE_DOWNWARD, one / three);
    fesetround(FE_TONEAREST);
}

/* a function of the system is the last thing that it does */

static int words(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void last(void)
{
    const char *some[] = {"pear", "apple", "fig", "cherry", "banana", "date", "grape", "elder"};
    for (int r = 0; r < ROUNDS; ++r) {
        const char *copy[8];
        memcpy(copy, some, sizeof(some));
        qsort(copy, 8, sizeof(*copy), words);
        if (r == ROUNDS - 1) for (int k = 0; k < 8; ++k) printf("%s%s", copy[k], k < 7 ? " " : "\n");
    }
}

/* signals, threads, children */

static volatile sig_atomic_t alarms;
static void on_alarm(int number) { int some[16]; fill(some, 16); qsort(some, 16, 4, up); alarms += sorted(some, 16); }

static void *sorts(void *context)
{
    int mine[N];
    long right = 0;
    for (int k = 0; k < 10 * ROUNDS; ++k) fill(mine, N), qsort(mine, N, 4, up), right += sorted(mine, N);
    return (void *)right;
}

static int ends(const void *a, const void *b) { pthread_exit((void *)77); }
static void *sorts_and_ends(void *context) { int mine[8]; fill(mine, 8); qsort(mine, 8, 4, ends); return NULL; }

static pid_t child;
static int forks(const void *a, const void *b)
{
    if (!child && !(child = fork())) {
        int some[N];
        fill(some, N);
        qsort(some, N, 4, up);
        _exit(sorted(some, N) + 40);
    }
    return up(a, b);
}

static void others(void)
{
    struct itimerval often = {{0, 300}, {0, 300}}, never = {{0, 0}, {0, 0}};
    signal(SIGALRM, on_alarm);
    setitimer(ITIMER_REAL, &often, NULL);
    unsigned right = 0, rounds = 0;
    while (alarms < 300 && rounds < 1000000) ++rounds, sort(), right += sorted(numbers, N);
    setitimer(ITIMER_REAL, &never, NULL);
    printf("signals: %d %d\n", right == rounds, alarms >= 300);

    fill(numbers, N);
    qsort(numbers, N, 4, forks);
    int status = 0;
    waitpid(child, &status, 0);
    printf("child: %d, sorted %d\n", WEXITSTATUS(status), sorted(numbers, N));

    pthread_t threads[4];
    void *result;
    long sum = 0;
    for (int k = 0; k < 4; ++k) pthread_create(&threads[k], NULL, sorts, NULL);
    for (int k = 0; k < 4; ++k) pthread_join(threads[k], &result), sum += (long)result;
    pthread_create(&threads[0], NULL, sorts_and_ends, NULL);
    pthread_join(threads[0], &result);
    printf("threads: %ld, %ld\n", sum, (long)result);

    dispatch_queue_t queue = dispatch_queue_create("some", NULL);
    __block long blocks = 0;
    for (int k = 0; k < 1000; ++k) dispatch_async(queue, ^{ int mine[N]; fill(mine, N); qsort_b(mine, N, 4, ^(const void *a, const void *b) { return up(a, b); }); blocks += sorted(mine, N); });
    dispatch_sync(queue, ^{ blocks += 10000; });
    dispatch_release(queue);
    printf("blocks: %ld\n", blocks);
}

int main(void)
{
    @autoreleasepool {
        registers();
        results();
        many();
        above();
        leaving();
        for (int k = 0; k < 3; ++k) deepest = 0, down(100000), printf("depth: %ld\n", deepest);
        rounding();
        last();
        others();
        registers();
    }
    return 0;
}
