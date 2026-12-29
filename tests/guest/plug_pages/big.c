/* Code and constants on many pages, and data that points to them. */
#define FUNCTION(n) \
    __attribute__((noinline, aligned(4096))) int big_##n(int x) { return x * 3 + n; }
FUNCTION(0) FUNCTION(1) FUNCTION(2) FUNCTION(3) FUNCTION(4) FUNCTION(5) FUNCTION(6) FUNCTION(7)
FUNCTION(8) FUNCTION(9) FUNCTION(10) FUNCTION(11) FUNCTION(12) FUNCTION(13) FUNCTION(14) FUNCTION(15)

#define EIGHT(x) x, x + 1, x + 2, x + 3, x + 4, x + 5, x + 6, x + 7
#define SIXTY(x) EIGHT(x), EIGHT(x + 8), EIGHT(x + 16), EIGHT(x + 24), EIGHT(x + 32), EIGHT(x + 40), EIGHT(x + 48), EIGHT(x + 56)
#define MANY(x) SIXTY(x), SIXTY(x + 64), SIXTY(x + 128), SIXTY(x + 192), SIXTY(x + 256), SIXTY(x + 320), SIXTY(x + 384), SIXTY(x + 448)
#define MORE(x) MANY(x), MANY(x + 512), MANY(x + 1024), MANY(x + 1536), MANY(x + 2048), MANY(x + 2560), MANY(x + 3072), MANY(x + 3584)
const int big_table[32768] = {MORE(0), MORE(4096), MORE(8192), MORE(12288), MORE(16384), MORE(20480), MORE(24576), MORE(28672)};

int (*const big_functions[16])(int) = {big_0, big_1, big_2, big_3, big_4, big_5, big_6, big_7,
                                       big_8, big_9, big_10, big_11, big_12, big_13, big_14, big_15};
int big_count = 16;
