#include "cpu.h"
#include "load.h"
#include "../log.h"

#include <mach-o/nlist.h>
#include <sys/mman.h>

/* Something that runs before a function of the program */

static void jump(uint64_t at, uint64_t to)
{
    static const uint8_t code[6] = {0xff, 0x25};
    memcpy((void *)at, code, 6);
    memcpy((void *)(at + 6), &to, 8);
}

/* the same instruction does the same elsewhere */
static int can_move(const struct xinsn *i)
{
    int op = i->op, jumps = (op >= 0x70 && op <= 0x7f) || (op >= 0x180 && op <= 0x18f) || (op >= 0xe0 && op <= 0xe3) || (op >= 0xe8 && op <= 0xeb) || op == 0xc2 || op == 0xc3 || op == 0xff;
    return !jumps && !(i->has_modrm && i->mod == 0 && (i->modrm & 7) == 5);
}

/* The function's beginning moves behind the code, which can also jump to a function of ours that goes on at the address
   that this returns. */
uint64_t x64_before(uint64_t function, const void *code, size_t count, uint64_t ours)
{
    enum { JUMP = 14, PAGE = 0x4000 };
    uint64_t size = 0;
    struct xinsn i;
    while (size < JUMP) {
        if (!x64_decode(function + size, &i) || !can_move(&i)) return 0;
        size += i.len;
    }
    void *memory = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (memory == MAP_FAILED) return 0;
    uint64_t start = (uint64_t)memory, rest = start + count;
    if (ours) jump(start, ours), rest = start + JUMP;
    else memcpy(memory, code, count);
    memcpy((void *)rest, (const void *)function, size);
    jump(rest + size, function + size);
    x64_code(start, PAGE, X64_CODE);
    jump(function, start);
    return rest;
}

/* A buffer for sound that many programs have maps its memory twice in a row, with a length in pages of 4 KB. */
void x64_double_buffers(struct x64_image *image)
{
    static const uint8_t longer[] = {0x81, 0xc6, 0xff, 0x3f, 0, 0, 0x81, 0xe6, 0, 0xc0, 0xff, 0xff}; /* add $0x3fff, %esi; and $-0x4000, %esi */
    for (uint32_t k = 0; image->symbols && k < image->symtab->nsyms; ++k) {
        const struct nlist_64 *s = &image->symbols[k];
        if (s->n_type & N_STAB || (s->n_type & N_TYPE) != N_SECT) continue;
        const char *name = image->strings + s->n_un.n_strx;
        if (strcmp(name, "_TPCircularBufferInit") && strcmp(name, "__TPCircularBufferInit")) continue;
        if (!x64_before(s->n_value + (uint64_t)image->slide, longer, sizeof(longer), 0)) s32_warn("%s: its buffer for sound may fail", image->path);
    }
}
