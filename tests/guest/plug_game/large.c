static volatile char large[100 << 20];
static int count;
__attribute__((used)) static const volatile int mark[4] = {0x4c455645, 0x4c4d4152, 0x4b484552, 0};
int large_next(void)
{
    if (large[0] || large[sizeof(large) - 1]) return -1;
    large[0] = large[sizeof(large) - 1] = 1;
    return ++count;
}
int large_mark(void) { return mark[3]; }
