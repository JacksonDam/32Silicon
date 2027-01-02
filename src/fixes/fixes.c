#include "fixes.h"
#include "../cpu/cpu.h"
#include "../gmem.h"
#include "../loader/loader.h"
#include "../log.h"

#include <mach-o/loader.h>
#include <mach-o/nlist.h>
#include <stdlib.h>
#include <string.h>

static const struct game_fix *const fixes[] = {&fix_portal_fonts, &fix_zuma_revenge_capture, &fix_zuma_revenge_aspect,
                                               &fix_bioshock_infinite_displays, &fix_bioshock_infinite_physics,
                                               &fix_popcap_sound_release, &fix_half_life_steam_hw, &fix_half_life_steam_software,
                                               &fix_half_life_steam_browser, &fix_half_life_properties,
                                               &fix_half_life_classes_server, &fix_half_life_classes_client,
                                               &fix_half_life_demos_hw, &fix_half_life_demos_software, &fix_half_life_menus,
                                               &fix_source_events_server, &fix_source_events_client,
                                               &fix_source_window, &fix_source_panels, &fix_source_shaders,
                                               &fix_source_workers, &fix_source_drawing_system, &fix_source_drawing_device,
                                               &fix_source_drawing_togl, &fix_source_drawing_launcher, &fix_left_4_dead_2_steam, &fix_garrys_mod_formats,
                                               &fix_garrys_mod_shaders, &fix_garrys_mod_drawing,
                                               &fix_age_of_wonders_3, &fix_age_of_wonders_3_debug,
                                               &fix_duke_nukem_forever_focus, &fix_civilization_iv_messages,
                                               &fix_civilization_iv_sizes, &fix_aspyr_first_display,
                                               &fix_equilibrio_full_screen, &fix_mini_ninjas_pointer, &fix_mini_ninjas_pause,
                                               &fix_mini_ninjas_speed, &fix_mini_ninjas_grass, &fix_steady_frames,
                                               &fix_wheres_waldo_clock, &fix_wheres_waldo_video_levels,
                                               &fix_wheres_waldo_wide_picture, &fix_age_of_empires_3_shaders,
                                               &fix_zuma_revenge_name_box, &fix_zuma_revenge_title_bar,
                                               &fix_shank_film_edge, &fix_shank_picture_shape, &fix_shank_lost_time,
                                               &fix_scrabble_journey_scenery, &fix_eon_exceptions};

/* These look for their code once more when a program that came wrapped, as from Steam, has unpacked itself. */
static const struct game_fix *const unpacked_fixes[] = {&fix_popcap_sound_release, &fix_aspyr_first_display, &fix_age_of_empires_3_shaders,
                                                        &fix_shank_film_edge, &fix_shank_picture_shape, &fix_shank_lost_time, &fix_eon_exceptions};

static const struct windows_fix *const windows_fixes[] = {&fix_max_payne_3_film, &fix_max_payne_3_memory};
static int enabled;
static struct gimage *program;

uint32_t fixes_code_hash(uint32_t address, uint32_t length)
{
    if (!gmem_is_mapped(address, length)) return 0;
    const uint8_t *code = g2h(address);
    uint32_t hash = 2166136261u;
    for (uint32_t k = 0; k < length; ++k) hash = (hash ^ code[k]) * 16777619u;
    return hash;
}

int fixes_patch(uint32_t address, const void *bytes, uint32_t length)
{
    if (!length || !gmem_is_mapped(address, length)) return -1;
    uint32_t end = address + length - 1;
    int first = gmem_page_prot(address), last = gmem_page_prot(end);
    if (gmem_protect(address, length, (first | last | GPROT_RWX)) != 0) return -1;
    memcpy(g2h(address), bytes, length);
    gmem_protect(address, 1, first);
    gmem_protect(end, 1, last);
    cpu_flush_code(address, length);
    return 0;
}

static int write_branch(uint8_t opcode, uint32_t from, uint32_t to)
{
    uint8_t code[5] = {opcode};
    int32_t relative = (int32_t)(to - (from + 5));
    memcpy(code + 1, &relative, 4);
    return fixes_patch(from, code, sizeof(code));
}

int fixes_jump(uint32_t from, uint32_t to)
{
    return write_branch(0xe9, from, to);
}

int fixes_call(uint32_t from, uint32_t to)
{
    return write_branch(0xe8, from, to);
}

/* The length of the plain instructions at the start of a function that a jump can take the place of. */
uint32_t fixes_prologue(uint32_t function)
{
    uint32_t at = function;
    while (at < function + 5) {
        uint8_t op = gr8(at), next = gr8(at + 1);
        if (op >= 0x50 && op <= 0x57) at += 1;
        else if (op == 0x6a) at += 2;
        else if (op == 0x68 || (op >= 0xb8 && op <= 0xbf)) at += 5;
        else if ((op == 0x89 && next == 0xe5) || (op == 0x31 && next == 0xc0)) at += 2;
        else if (op == 0x83 && next == 0xec) at += 3;
        else if (op == 0x81 && next == 0xec) at += 6;
        else if (op == 0x8b && (next & 0xc7) == 0x45) at += 3;
        else return 0;
    }
    return at - function;
}

uint32_t fixes_find(const uint8_t *code, uint32_t size, const int16_t *pattern, uint32_t length, unsigned *count)
{
    uint32_t found = 0;
    for (const uint8_t *p = code, *end = code + size; p + length <= end; ++p) {
        p = memchr(p, pattern[0], (size_t)(end - p) - length + 1);
        if (!p) break;
        uint32_t k = 1;
        while (k < length && (pattern[k] == FIXES_ANY || pattern[k] == p[k])) ++k;
        if (k < length) continue;
        found = (uint32_t)(p - code);
        ++*count;
    }
    return found;
}

/* Points the image's imports that replacement returns a function for at that function, and returns how many. */
unsigned fixes_imports(struct gimage *image, uint32_t (*replacement)(const char *name))
{
    if (!image->symtab || !image->dysymtab) return 0;
    const uint32_t *indirect = (const void *)(image->file + image->dysymtab->indirectsymoff);
    const struct nlist *symbols = (const void *)(image->file + image->symtab->symoff);
    const char *names = (const char *)image->file + image->symtab->stroff;
    unsigned changed = 0;
    for (unsigned k = 0; k < image->nsections; ++k) {
        const struct gsection *s = &image->sections[k];
        uint32_t type = s->flags & SECTION_TYPE;
        if (type != S_LAZY_SYMBOL_POINTERS && type != S_NON_LAZY_SYMBOL_POINTERS) continue;
        for (uint32_t n = 0; n < s->size / 4 && s->reserved1 + n < image->dysymtab->nindirectsyms; ++n) {
            uint32_t index = indirect[s->reserved1 + n];
            if (index >= image->symtab->nsyms || symbols[index].n_un.n_strx >= image->symtab->strsize) continue;
            uint32_t function = replacement(names + symbols[index].n_un.n_strx);
            if (function && fixes_patch(s->addr + 4 * n, &function, 4) == 0) ++changed;
        }
    }
    return changed;
}

static void apply_all(const struct game_fix *const *list, size_t count, struct gimage *image)
{
    const char *base = strrchr(image->path, '/');
    base = base ? base + 1 : image->path;
    for (size_t k = 0; k < count; ++k) {
        if (!list[k]->image || !strcmp(base, list[k]->image)) list[k]->apply(image);
    }
}

static void observe(struct gimage *image)
{
    if (image->filetype == MH_EXECUTE) program = image;
    apply_all(fixes, sizeof(fixes) / sizeof(fixes[0]), image);
}

void fixes_executable(uint32_t address, uint32_t length)
{
    for (size_t k = 0; enabled && k < sizeof(windows_fixes) / sizeof(windows_fixes[0]); ++k) {
        if (windows_fixes[k]->code - address < length) windows_fixes[k]->apply();
    }
    const struct gsection *text = enabled && program ? loader_section(program, "__TEXT", "__text") : NULL;
    if (!text || address > text->addr || (uint64_t)address + length < (uint64_t)text->addr + text->size) return;
    apply_all(unpacked_fixes, sizeof(unpacked_fixes) / sizeof(unpacked_fixes[0]), program);
}

void fixes_init(void)
{
    const char *setting = getenv("S32_GAME_FIXES");
    if (setting && !strcmp(setting, "0")) return;
    enabled = 1;
    loader_add_image_observer(observe);
}
