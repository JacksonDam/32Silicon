#include "fixes.h"

#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Mini Ninjas, the game executable.

   The game draws its own pointer and moves it by what the mouse has moved. Every scene starts it at 0, 0, where only the tip
   of its picture is on the screen, and it looks like a fault in the corner of the menus until the mouse moves. The fix
   starts it in the middle of the picture. */

enum { SETUP = 0x211840, LENGTH = 0x129, HASH = 0xd8d719f8u, CLEARS = 0x29, /* the instructions that clear X and Y */
       ENGINE = 0xa92084 };

static void apply(struct gimage *image)
{
    /* esi: the windows, with the pointer's X at 0x64 and Y at 0x68. Like the code it stands for, it leaves 0 in eax and the
       other registers alone. */
    uint8_t code[] = {0x31, 0xc0,                               /* xor %eax, %eax */
                      0x89, 0x46, 0x64,                         /* mov %eax, 0x64(%esi) */
                      0x89, 0x46, 0x68,                         /* mov %eax, 0x68(%esi) */
                      0xc6, 0x86, 0xe5, 0x01, 0x00, 0x00, 0x01, /* movb $1, 0x1e5(%esi): the picture moves to it */
                      0xa1, 0, 0, 0, 0,                         /* mov ENGINE, %eax */
                      0x85, 0xc0,                               /* test %eax, %eax */
                      0x74, 0x29,                               /* je the end */
                      0x8b, 0x00,                               /* mov (%eax), %eax */
                      0x85, 0xc0,                               /* test %eax, %eax */
                      0x74, 0x23,                               /* je the end */
                      0x51,                                     /* push %ecx */
                      0x8b, 0x48, 0x78,                         /* mov 0x78(%eax), %ecx: the picture's width */
                      0xd1, 0xf9,                               /* sar %ecx */
                      0x51,                                     /* push %ecx */
                      0x78, 0x06,                               /* js past the next two */
                      0xdb, 0x04, 0x24,                         /* fildl (%esp) */
                      0xd9, 0x5e, 0x64,                         /* fstps 0x64(%esi) */
                      0x8b, 0x48, 0x7c,                         /* mov 0x7c(%eax), %ecx: its height */
                      0xd1, 0xf9,                               /* sar %ecx */
                      0x89, 0x0c, 0x24,                         /* mov %ecx, (%esp) */
                      0x78, 0x06,                               /* js past the next two */
                      0xdb, 0x04, 0x24,                         /* fildl (%esp) */
                      0xd9, 0x5e, 0x68,                         /* fstps 0x68(%esi) */
                      0x59, 0x59,                               /* pop %ecx, twice */
                      0x31, 0xc0,                               /* xor %eax, %eax */
                      0xc3};                                    /* the end: ret */
    static const uint8_t nothing[] = {0x0f, 0x1f, 0x00};
    uint32_t setup = SETUP + image->slide, engine = ENGINE + image->slide;
    if (fixes_code_hash(setup, LENGTH) != HASH) return;
    uint32_t page = gmem_map(0, GMEM_PAGE, GPROT_RWX, 0);
    if (!page) return;
    memcpy(code + 16, &engine, 4);
    if (!fixes_patch(page, code, sizeof(code)) && !fixes_patch(setup + CLEARS, nothing, sizeof(nothing)) &&
        !fixes_call(setup + CLEARS + sizeof(nothing), page))
        s32_debug("game fix: Mini Ninjas starts its pointer in the middle");
}

const struct game_fix fix_mini_ninjas_pointer = {"Mini Ninjas", "Mini Ninjas", apply};
