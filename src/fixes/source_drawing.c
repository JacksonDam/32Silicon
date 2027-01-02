#include "fixes.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

/* Left 4 Dead, bin/materialsystem.dylib, bin/shaderapidx9.dylib and bin/launcher.dylib, and Portal 2,
   bin/osx32/materialsystem.dylib, bin/osx32/libtogl.dylib and bin/osx32/launcher.dylib.

   On Windows these games draw on a thread of their own while the main thread prepares the next frame. The Mac versions
   have all of that code, but CMaterialSystem::AllowThreading always says no. The reason is that the main thread still makes
   and fills buffers and textures while a frame is drawn, which Direct3D's multithreaded mode allows, and the Mac's
   replacement for Direct3D has no such mode.

   The fix adds it: while a frame is drawn, each call of Direct3D that uses the device has it to itself. The drawing
   thread marks the calls it is in, which is nearly free, and another thread's call waits for the end of the current
   one and holds up the next. A call that began before the frame ends before the drawing starts. The launcher's window
   functions, which clear and show the window themselves, count as such calls. With that in place AllowThreading does what
   it does on Windows. */

enum { MAX_CALLS = 96, MAX_ARGS = 12, PAGE = 0x1000, CODE_PAGES = 8, ENTRY_SIZE = 256, THREADED = 2 };

struct call {
    uint32_t bridge, original;
};

/* what the code made here shares with the code below; on a page without code */
enum { DRAWING = 0, INSIDE = 4, WANTED = 8, RETURN = 12, JOB_RETURN = 16, EARLY = 20, EARLY_RETURN = 24 };

static struct call calls[MAX_CALLS];
static unsigned call_count;
static uint32_t data, code, code_end, give_way, wait_early;
static uint32_t allow_field, mode_field;
static int refuses, ready;
static struct gimage *device; /* the library that stands in for Direct3D */
static struct gimage *launcher;
static pthread_mutex_t others = PTHREAD_MUTEX_INITIALIZER;
static __thread unsigned depth;

static _Atomic uint32_t *shared(uint32_t field) { return (_Atomic uint32_t *)g2h(data + field); }

/* The drawing thread is about to call Direct3D while another thread waits for the device or has it. */
BRIDGE(b_give_way)
{
    (void)c;
    do {
        atomic_store(shared(INSIDE), 0);
        pthread_mutex_lock(&others);
        pthread_mutex_unlock(&others);
        atomic_store(shared(INSIDE), 1);
    } while (atomic_load(shared(WANTED)));
}

static inline void relax(void)
{
#if defined(__x86_64__)
    __asm__ volatile("pause");
#else
    __asm__ volatile("yield");
#endif
}

static void wait_until_clear(uint32_t field)
{
    for (unsigned turns = 0; atomic_load(shared(field)); ++turns) {
        if (turns < 2000) relax();
        else usleep(50);
    }
}

/* A frame is about to be drawn, and a call that began before is not over. */
BRIDGE(b_wait_early)
{
    (void)c;
    wait_until_clear(EARLY);
}

/* Another thread calls Direct3D while a frame is drawn. */
BRIDGE(b_other_thread)
{
    uint32_t address = STUB_BASE + c->id * STUB_SIZE, original = 0, args[MAX_ARGS];
    for (unsigned k = 0; k < call_count && !original; ++k)
        if (calls[k].bridge == address) original = calls[k].original;
    for (unsigned k = 0; k < MAX_ARGS; ++k) args[k] = A(c, k);
    if (!depth++) {
        pthread_mutex_lock(&others);
        atomic_store(shared(WANTED), 1);
        wait_until_clear(INSIDE);
    }
    uint32_t result = (uint32_t)cpu_call(original, args, MAX_ARGS);
    if (!--depth) {
        atomic_store(shared(WANTED), 0);
        pthread_mutex_unlock(&others);
    }
    R32(c, result);
}

BRIDGE(b_allow_threading)
{
    uint32_t system = A(c, 0), allow = ready && (A(c, 1) & 0xff), before = gr8(system + allow_field);
    gw8(system + allow_field, (uint8_t)allow);
    if (allow && !gr32(system + mode_field)) {
        gw32(system + mode_field, THREADED);
        gw32(system + mode_field + 4, A(c, 2));
    }
    R32(c, before);
}

static void put(const void *bytes, uint32_t size)
{
    memcpy(g2h(code_end), bytes, size);
    code_end += size;
}

static void put_field(const char *opcode, uint32_t size, uint32_t field)
{
    uint32_t address = data + field;
    put(opcode, size);
    put(&address, 4);
}

static void put_branch(const char *opcode, uint32_t size, uint32_t to)
{
    put(opcode, size);
    uint32_t relative = to - (code_end + 4);
    put(&relative, 4);
}

static void put_compare(uint32_t field)
{
    put_field("\x83\x3d", 2, field); /* cmpl $0, field */
    put("", 1);
}

/* A short jump forward, to where land() is called. */
static uint32_t put_forward(uint8_t opcode)
{
    put((const uint8_t[]){opcode, 0}, 2);
    return code_end;
}

static void land(uint32_t from) { gw8(from - 1, (uint8_t)(code_end - from)); }

static void put_clear(uint32_t field)
{
    static const uint32_t zero;
    put_field("\xc7\x05", 2, field);
    put(&zero, 4);
}

/* Returns a copy of the start of a function that goes on with the rest of it. */
static uint32_t copy_start(uint32_t function, uint32_t length)
{
    uint32_t copy = code_end;
    put(g2h(function), length);
    put_branch("\xe9", 1, function + length);
    return copy;
}

static int wrap_call(uint32_t function, const char *name)
{
    uint32_t length = fixes_prologue(function);
    if (!length || call_count == MAX_CALLS || code_end + ENTRY_SIZE > code + CODE_PAGES * PAGE) return -1;
    struct call *call = &calls[call_count++];
    call->original = copy_start(function, length);
    call->bridge = bridge_callback(b_other_thread, name);
    uint32_t entry = code_end;
    put_compare(DRAWING);
    uint32_t busy = put_forward(0x75);
    put_compare(EARLY);
    put_branch("\x0f\x85", 2, call->original);
    put_field("\x8f\x05", 2, EARLY_RETURN);
    put("\xb8\x01\0\0\0", 5); /* movl $1, %eax */
    put_field("\x87\x05", 2, EARLY);
    put_compare(DRAWING);
    uint32_t late = put_forward(0x75);
    put_branch("\xe8", 1, call->original);
    put_clear(EARLY);
    put_field("\xff\x35", 2, EARLY_RETURN);
    put("\xc3", 1);
    land(late);
    put_clear(EARLY);
    put_field("\xff\x35", 2, EARLY_RETURN);
    land(busy);
    put("\x65\xa1\0\0\0\0", 6); /* movl %gs:0, %eax */
    put_field("\x3b\x05", 2, DRAWING);
    put_branch("\x0f\x85", 2, call->bridge);
    put_compare(INSIDE);
    put_branch("\x0f\x85", 2, call->original);
    put_field("\x8f\x05", 2, RETURN);
    put("\xb8\x01\0\0\0", 5); /* movl $1, %eax */
    put_field("\x87\x05", 2, INSIDE);
    put_compare(WANTED);
    put("\x74\x05", 2); /* je over the call */
    put_branch("\xe8", 1, give_way);
    put_branch("\xe8", 1, call->original);
    put_clear(INSIDE);
    put_field("\xff\x35", 2, RETURN);
    put("\xc3", 1);
    return fixes_jump(function, entry);
}

static int wrap_job(uint32_t function)
{
    uint32_t length = fixes_prologue(function);
    if (!length) return -1;
    uint32_t original = copy_start(function, length), entry = code_end;
    put_field("\x8f\x05", 2, JOB_RETURN);
    put("\x65\xa1\0\0\0\0", 6);
    put_field("\x87\x05", 2, DRAWING);
    put_compare(EARLY);
    put("\x74\x05", 2); /* je over the call */
    put_branch("\xe8", 1, wait_early);
    put_branch("\xe8", 1, original);
    put_clear(DRAWING);
    put_field("\xff\x35", 2, JOB_RETURN);
    put("\xc3", 1);
    return fixes_jump(function, entry);
}

/* Whether a function of the replacement for Direct3D uses the device, and not only what is set for the next draw. */
static int uses_device(const char *name)
{
    static const char *const classes[] = {"Device", "Texture", "BaseTexture", "CubeTexture", "VolumeTexture", "Surface",
                                          "VertexBuffer", "IndexBuffer", "PixelShader", "VertexShader", "Query"};
    static const char *const others[] = {
        "SetRenderState", "SetSamplerState", "SetTextureStageState", "SetViewport", "SetScissorRect", "SetClipPlane",
        "SetVertexDeclaration", "SetPixelShaderConstant", "SetVertexShaderConstant", "SetGammaRamp", "SetFVF", "SetLight",
        "SetMaterial", "SetTransform", "LightEnable", "Flush", "Released", "BeginScene", "EndScene", "CreateE",
        "CreateVertexDeclaration", "TestCooperativeLevel", "ValidateDevice", "ShowCursor", "EvictManagedResources",
        "GetDeviceCaps", "GetFVF", "GetTexture", "GetType", "GetDesc", "GetLevelDesc", "GetLevelCount", "GetSurfaceLevel",
        "GetCubeMapSurface"};
    char *end;
    if (strncmp(name, "__ZN", 4)) return 0;
    unsigned long length = strtoul(name + 4, &end, 10);
    if (length < 10 || strncmp(end, "IDirect3D", 9) || strnlen(end, length + 2) < length + 2) return 0;
    const char *class = end + 9, *method = end + length;
    int known = 0;
    for (unsigned k = 0; k < sizeof(classes) / sizeof(classes[0]); ++k)
        known |= strlen(classes[k]) + 10 == length && !strncmp(class, classes[k], length - 10) && class[length - 10] == '9';
    if (!known) return 0;
    if (method[0] == 'D') return strncmp(class, "Device", 6) != 0; /* the destructors, but not the device's own */
    if (!strtoul(method, &end, 10)) return 0;
    for (unsigned k = 0; k < sizeof(others) / sizeof(others[0]); ++k)
        if (!strncmp(end, others[k], strlen(others[k]))) return 0;
    return 1;
}

static int wrap_window(const char *name)
{
    uint32_t function = loader_local_symbol(launcher, name);
    return function ? wrap_call(function, name) : -1;
}

static void start(void)
{
    struct gimage *image = device;
    if (!refuses || ready || !image || !launcher || !image->symtab) return;
    const struct nlist *symbols = (const void *)(image->file + image->symtab->symoff);
    const char *names = (const char *)image->file + image->symtab->stroff;
    int failed = wrap_window("__ZN9CCocoaMgr10SizeWindowEii") || wrap_window("__ZN9CCocoaMgr20InternalCreateWindowEPKcbP7_NSRect");
    if (failed) s32_debug("game fix: can't wrap the launcher's window functions");
    for (uint32_t k = 0; k < image->symtab->nsyms; ++k) {
        const char *name = names + symbols[k].n_un.n_strx;
        if ((symbols[k].n_type & N_STAB) || (symbols[k].n_type & N_TYPE) != N_SECT || !uses_device(name)) continue;
        uint32_t function = symbols[k].n_value + image->slide;
        /* a destructor that only goes on to another one */
        if (!memcmp(g2h(function), "\x55\x89\xe5\x5d\xe9", 5)) continue;
        if (wrap_call(function, name) == 0) continue;
        s32_debug("game fix: can't wrap %s", name);
        failed = 1;
    }
    cpu_flush_code(code, CODE_PAGES * PAGE);
    ready = !failed && call_count > 40;
    refuses = ready;
    s32_debug(ready ? "game fix: the Source engine draws on its own thread" : "game fix: the drawing thread stays off");
}

static void apply_device(struct gimage *image)
{
    device = image;
    start();
}

static void apply_launcher(struct gimage *image)
{
    launcher = image;
    start();
}

static void apply_system(struct gimage *image)
{
    /* pushl %ebp; movl %esp, %ebp; movl 8(%ebp), %eax; movb $0, allowed(%eax); xorl %eax, %eax; popl %ebp; ret */
    static const uint8_t no[] = {0x55, 0x89, 0xe5, 0x8b, 0x45, 0x08, 0xc6, 0x80}, end[] = {0x00, 0x31, 0xc0, 0x5d, 0xc3};
    uint32_t allow = loader_local_symbol(image, "__ZN15CMaterialSystem14AllowThreadingEbi");
    uint32_t mode = loader_local_symbol(image, "__ZN15CMaterialSystem13SetThreadModeE20MaterialThreadMode_ti");
    uint32_t job = loader_local_symbol(image, "__ZN15CMaterialSystem26ThreadExecuteQueuedContextEP23CMatQueuedRenderContext");
    if (!allow || !mode || !job || memcmp(g2h(allow), no, sizeof(no)) || memcmp(g2h(allow + 12), end, sizeof(end))) return;
    if (gr8(mode + 12) != 0x89 || gr8(mode + 13) != 0x8a) return; /* movl %ecx, mode(%edx) */
    data = gmem_map(0, PAGE, GPROT_R | GPROT_W, 0);
    code = code_end = gmem_map(0, CODE_PAGES * PAGE, GPROT_RWX, 0);
    if (!data || !code) return;
    allow_field = gr32(allow + 8);
    mode_field = gr32(mode + 14);
    give_way = bridge_callback(b_give_way, "Source engine fix: let another thread use the device");
    wait_early = bridge_callback(b_wait_early, "Source engine fix: wait for a call that began before the frame");
    refuses = wrap_job(job) == 0 &&
              fixes_jump(allow, bridge_callback(b_allow_threading, "Source engine fix: may a thread draw?")) == 0;
    start();
}

const struct game_fix fix_source_drawing_system = {"Left 4 Dead and Portal 2 (drawing thread)", "materialsystem.dylib", apply_system};
const struct game_fix fix_source_drawing_device = {"Left 4 Dead (drawing thread)", "shaderapidx9.dylib", apply_device};
const struct game_fix fix_source_drawing_togl = {"Portal 2 (drawing thread)", "libtogl.dylib", apply_device};
const struct game_fix fix_source_drawing_launcher = {"Left 4 Dead and Portal 2 (drawing thread)", "launcher.dylib", apply_launcher};
