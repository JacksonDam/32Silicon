#include "fixes.h"
#include "../bridge/bridge.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <string.h>

/* Portal (Steam app 400), Half-Life 2 (app 220) and its episodes, Valve's November 2024 Mac build,
   bin/vguimatsurface.dylib.

   Its font manager keeps fonts as IVGuiFontImpl, an interface this build introduced, but the Mac font class
   COSXFont was never made one: it still has its own older virtual table and derives from nothing. So the
   Mac build of CFontManager::CreateOrFindWin32Font has no way to make a font. The compiler kept only an
   empty slot appended to the font list, the function returns NULL, and the next call reads through that
   slot. The game has no text at all and crashes while loading its first scheme.

   This fix replaces that function. It makes a COSXFont as Portal 2's build of the same function does and
   hands the font manager a proxy: an object whose virtual table is laid out as IVGuiFontImpl, read off the
   calls this library makes through it, and whose second word is the COSXFont. COSXFont keeps its own table,
   which its methods use on themselves. A proxy slot whose COSXFont method takes the same arguments is a
   few bytes of i386 code that swap the proxy for the font and jump to the method; the rest are bridges
   here. Bitmap fonts are left alone: Portal's schemes use them only on the Xbox 360.

   The game's own fonts are missing for another reason. AddCustomFontFile asks the file system for a copy of the
   font and gets a path relative to the game's folder, such as resource/halflife2.ttf, which FSPathMakeRef does not
   find. The second fix turns it into a full path with the file system's GetLocalPath. */

enum {
    BROKEN_LENGTH = 0xd6,
    BROKEN_HASH = 0xd77b0a85u,
    FONT_SIZE = 0x100,
    LIST = 0x14,
    LIST_ALLOCATED = 0x18,
    LIST_COUNT = 0x20,
    LIST_ELEMENTS = 0x24,
    FONT_NAME = 0x4,
    FONT_HEIGHT = 0x30,
    FONT_WIDTH = 0x34,
    SLOTS = 19,
    THUNK_SIZE = 16,
    IS_EQUAL_SLOT = 0x10,
    FONT_FILE_CALL = 0x49,
    FONT_FILE_SLOT = 0x1e0,
    LOCAL_PATH_SLOT = 0x80,
};

static const char *const methods[SLOTS] = {
    "__ZN8COSXFontD2Ev", NULL, "__ZN8COSXFont6CreateEPKciiiii", NULL,
    "__ZN8COSXFont9IsEqualToEPKciiiii", "__ZN8COSXFont7IsValidEv", "__ZN8COSXFont16GetCharABCWidthsEiRiS0_S0_Pi",
    NULL, "__ZN8COSXFont9GetHeightEv", "__ZN8COSXFont18GetHeightRequestedEv", "__ZN8COSXFont9GetAscentEv",
    "__ZN8COSXFont15GetMaxCharWidthEv", "__ZN8COSXFont8GetFlagsEv", "__ZN8COSXFont13GetUnderlinedEv", NULL, NULL,
    NULL, NULL, NULL,
};

static uint32_t font_init, font_create, font_destroy, font_widths, font_letter, list_grow, string_get, table;

static uint32_t call(uint32_t function, const uint32_t *args, unsigned count)
{
    return (uint32_t)cpu_call(function, args, count);
}

static uint32_t font_of(uint32_t proxy)
{
    return gr32(proxy + 4);
}

static void destroy(uint32_t font)
{
    const uint32_t args[] = {font};
    call(font_destroy, args, 1);
    uint32_t release = loader_lookup_global("__ZdlPv");
    if (release) call(release, args, 1);
}

BRIDGE(b_font_delete)
{
    destroy(font_of(A(c, 0)));
    gfree(A(c, 0));
}

BRIDGE(b_font_name)
{
    const uint32_t args[] = {font_of(A(c, 0)) + FONT_NAME};
    R32(c, call(string_get, args, 1));
}

BRIDGE(b_font_kerned_width)
{
    uint32_t widths = gcalloc(3, 4);
    const uint32_t args[] = {font_of(A(c, 0)), A(c, 1), widths, widths + 4, widths + 8, 0};
    call(font_widths, args, 6);
    int32_t a = (int32_t)gr32(widths), b = (int32_t)gr32(widths + 4), d = (int32_t)gr32(widths + 8);
    gfree(widths);
    float wide = (float)(a + b + d), before = (float)a, after = (float)d;
    memcpy(g2h(A(c, 4)), &wide, 4);
    memcpy(g2h(A(c, 5)), &before, 4);
    memcpy(g2h(A(c, 6)), &after, 4);
}

/* This build asks for a margin of two pixels, and GetCharRGBA reads on behind a letter's picture. */
BRIDGE(b_font_letter)
{
    uint32_t font = font_of(A(c, 0)), to = A(c, 4);
    int32_t wide = (int32_t)A(c, 2), tall = (int32_t)A(c, 3);
    int32_t width = (int32_t)gr32(font + FONT_WIDTH), height = (int32_t)gr32(font + FONT_HEIGHT);
    if (width > wide) width = wide;
    if (height > tall) height = tall;
    if (width <= 0 || height <= 0) return;
    uint32_t letter = gcalloc((uint32_t)width * (uint32_t)height, 4);
    const uint32_t args[] = {font, A(c, 1), (uint32_t)width, (uint32_t)height, letter};
    call(font_letter, args, 5);
    memset(g2h(to), 0, (size_t)wide * (size_t)tall * 4);
    for (int32_t y = 0; y < height; ++y)
        memcpy(g2h(to + (uint32_t)(y * wide) * 4), g2h(letter + (uint32_t)(y * width) * 4), (size_t)width * 4);
    gfree(letter);
}

BRIDGE(b_font_covers_all) { R32(c, 1); }

BRIDGE(b_font_unknown)
{
    static int warned;
    if (!warned++) s32_warn("Portal font fix: the game called a font method this fix does not know; it returns 0");
    R32(c, 0);
}

static uint32_t build_table(struct gimage *image)
{
    static const uint8_t swap[] = {0x8b, 0x44, 0x24, 0x04, 0x8b, 0x40, 0x04, 0x89, 0x44, 0x24, 0x04, 0xe9};
    uint32_t page = gmem_map(0, 0x1000, GPROT_RWX, 0);
    if (!page) return 0;
    uint32_t slots = page + 8, code = page + 0x100;
    uint32_t unknown = bridge_callback(b_font_unknown, "Portal font fix: unknown");
    for (uint32_t k = 0; k < SLOTS; ++k) {
        uint32_t target = methods[k] ? loader_local_symbol(image, methods[k]) : 0;
        if (methods[k] && !target) return 0;
        if (!target) {
            gw32(slots + 4 * k, unknown);
            continue;
        }
        uint32_t thunk = code + THUNK_SIZE * k;
        int32_t relative = (int32_t)(target - (thunk + THUNK_SIZE));
        memcpy(g2h(thunk), swap, sizeof(swap));
        memcpy(g2h(thunk + sizeof(swap)), &relative, 4);
        gw32(slots + 4 * k, thunk);
    }
    gw32(slots + 0x04, bridge_callback(b_font_delete, "Portal font fix: delete"));
    gw32(slots + 0x0c, bridge_callback(b_font_letter, "Portal font fix: letter"));
    gw32(slots + 0x38, bridge_callback(b_font_name, "Portal font fix: name"));
    gw32(slots + 0x3c, bridge_callback(b_font_name, "Portal font fix: family name"));
    gw32(slots + 0x44, bridge_callback(b_font_kerned_width, "Portal font fix: kerned width"));
    gw32(slots + 0x48, bridge_callback(b_font_covers_all, "Portal font fix: covers all characters"));
    gmem_protect(page, 0x1000, GPROT_R | GPROT_X);
    cpu_flush_code(page, 0x1000);
    return slots;
}

BRIDGE(b_create_or_find_font)
{
    uint32_t manager = A(c, 0);
    uint32_t request[7];
    for (unsigned k = 0; k < 7; ++k) request[k] = A(c, k);
    uint32_t count = gr32(manager + LIST_COUNT), elements = gr32(manager + LIST);
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t proxy = gr32(elements + 4 * k);
        if (!proxy) continue;
        request[0] = proxy;
        if (call(gr32(gr32(proxy) + IS_EQUAL_SLOT), request, 7) & 0xff) {
            R32(c, proxy);
            return;
        }
    }
    uint32_t allocate = loader_lookup_global("__Znwm");
    const uint32_t size[] = {FONT_SIZE};
    uint32_t font = allocate ? call(allocate, size, 1) : 0, proxy = font ? gcalloc(2, 4) : 0;
    if (!proxy) {
        R32(c, 0);
        return;
    }
    const uint32_t self[] = {font};
    call(font_init, self, 1);
    request[0] = font;
    if (!(call(font_create, request, 7) & 0xff)) {
        destroy(font);
        gfree(proxy);
        R32(c, 0);
        return;
    }
    gw32(proxy, table);
    gw32(proxy + 4, font);
    count = gr32(manager + LIST_COUNT);
    uint32_t allocated = gr32(manager + LIST_ALLOCATED);
    if (count >= allocated) {
        const uint32_t grow[] = {manager + LIST, count + 1 - allocated};
        call(list_grow, grow, 2);
    }
    elements = gr32(manager + LIST);
    gw32(elements + 4 * count, proxy);
    gw32(manager + LIST_COUNT, count + 1);
    gw32(manager + LIST_ELEMENTS, elements);
    R32(c, proxy);
}

BRIDGE(b_font_file)
{
    uint32_t files = A(c, 0), path = A(c, 2), methods_of_files = gr32(files);
    const uint32_t args[] = {files, A(c, 1), path, A(c, 3)};
    uint32_t found = call(gr32(methods_of_files + FONT_FILE_SLOT), args, 4) & 0xff;
    if (found && gr8(path) != '/') {
        uint32_t name = gstrdup(g2h(path));
        const uint32_t local[] = {files, name, path, A(c, 3)};
        found = call(gr32(methods_of_files + LOCAL_PATH_SLOT), local, 4) != 0;
        gfree(name);
    }
    R32(c, found);
}

static void find_font_files(struct gimage *image)
{
    static const uint8_t ask[] = {0xff, 0x91, 0xe0, 0x01, 0x00, 0x00, 0x84, 0xc0}; /* call *0x1e0(%ecx); test %al, %al */
    static const uint8_t nop = 0x90;
    uint32_t add = loader_local_symbol(image, "__ZN17CMatSystemSurface17AddCustomFontFileEPKcS1_");
    if (!add || memcmp(g2h(add + FONT_FILE_CALL), ask, sizeof(ask))) return;
    if (fixes_call(add + FONT_FILE_CALL, bridge_callback(b_font_file, "Portal font fix: font file")) == 0 &&
        fixes_patch(add + FONT_FILE_CALL + 5, &nop, 1) == 0)
        s32_debug("game fix: Portal finds its own font files");
}

static void apply(struct gimage *image)
{
    uint32_t broken = loader_local_symbol(image, "__ZN12CFontManager21CreateOrFindWin32FontEPKciiiii");
    if (!broken || fixes_code_hash(broken, BROKEN_LENGTH) != BROKEN_HASH) return;
    find_font_files(image);
    font_init = loader_local_symbol(image, "__ZN8COSXFontC2Ev");
    font_create = loader_local_symbol(image, "__ZN8COSXFont6CreateEPKciiiii");
    font_destroy = loader_local_symbol(image, "__ZN8COSXFontD2Ev");
    font_widths = loader_local_symbol(image, "__ZN8COSXFont16GetCharABCWidthsEiRiS0_S0_Pi");
    font_letter = loader_local_symbol(image, "__ZN8COSXFont11GetCharRGBAEwiiPh");
    list_grow = loader_local_symbol(image, "__ZN10CUtlMemoryIP13IVGuiFontImpliE4GrowEi");
    string_get = loader_local_symbol(image, "__ZNK10CUtlString3GetEv");
    if (!font_init || !font_create || !font_destroy || !font_widths || !font_letter || !list_grow || !string_get) return;
    table = build_table(image);
    if (!table) return;
    if (fixes_jump(broken, bridge_callback(b_create_or_find_font, "Portal font fix")) == 0)
        s32_debug("game fix: Portal's fonts are COSXFonts behind IVGuiFontImpl proxies");
}

const struct game_fix fix_portal_fonts = {"Portal", "vguimatsurface.dylib", apply};
