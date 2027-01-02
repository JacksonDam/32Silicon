#ifndef S32_FIXES_H
#define S32_FIXES_H

#include <stdint.h>

struct gimage;

/* A fix for a bug in one game's own code, applied when an image with that file name (any image if NULL) loads and
   its code matches the broken build exactly. Each fix lives in its own file; S32_GAME_FIXES=0 turns them all off. */
struct game_fix {
    const char *game;
    const char *image;
    void (*apply)(struct gimage *image);
};

/* The same for a Windows program, which comes without an image: applied when the code at that address becomes executable. */
struct windows_fix {
    const char *game;
    uint32_t code;
    void (*apply)(void);
};

void fixes_init(void);
void fixes_executable(uint32_t address, uint32_t length);
uint32_t fixes_code_hash(uint32_t address, uint32_t length);
int fixes_patch(uint32_t address, const void *bytes, uint32_t length);
int fixes_jump(uint32_t from, uint32_t to);
int fixes_call(uint32_t from, uint32_t to);
uint32_t fixes_prologue(uint32_t function);
/* Where the pattern is in the code, whose bytes it gives or leaves open with FIXES_ANY; with more than one, the last. */
enum { FIXES_ANY = -1 };
uint32_t fixes_find(const uint8_t *code, uint32_t size, const int16_t *pattern, uint32_t length, unsigned *count);
unsigned fixes_imports(struct gimage *image, uint32_t (*replacement)(const char *name));

extern const struct game_fix fix_portal_fonts;
extern const struct game_fix fix_zuma_revenge_capture;
extern const struct game_fix fix_zuma_revenge_aspect;
extern const struct game_fix fix_zuma_revenge_name_box;
extern const struct game_fix fix_zuma_revenge_title_bar;
extern const struct game_fix fix_shank_film_edge;
extern const struct game_fix fix_shank_picture_shape;
extern const struct game_fix fix_shank_lost_time;
extern const struct game_fix fix_bioshock_infinite_displays;
extern const struct game_fix fix_bioshock_infinite_physics;
extern const struct game_fix fix_popcap_sound_release;
extern const struct game_fix fix_half_life_steam_hw;
extern const struct game_fix fix_half_life_steam_software;
extern const struct game_fix fix_half_life_steam_browser;
extern const struct game_fix fix_half_life_properties;
extern const struct game_fix fix_half_life_classes_server;
extern const struct game_fix fix_half_life_classes_client;
extern const struct game_fix fix_half_life_demos_hw;
extern const struct game_fix fix_half_life_demos_software;
extern const struct game_fix fix_half_life_menus;
extern const struct game_fix fix_source_events_server;
extern const struct game_fix fix_source_events_client;
extern const struct game_fix fix_source_window;
extern const struct game_fix fix_source_panels;
extern const struct game_fix fix_source_shaders;
extern const struct game_fix fix_source_workers;
extern const struct game_fix fix_source_drawing_system;
extern const struct game_fix fix_source_drawing_device;
extern const struct game_fix fix_source_drawing_togl;
extern const struct game_fix fix_source_drawing_launcher;
extern const struct game_fix fix_left_4_dead_2_steam;
extern const struct game_fix fix_garrys_mod_formats;
extern const struct game_fix fix_garrys_mod_shaders;
extern const struct game_fix fix_garrys_mod_drawing;
extern const struct game_fix fix_age_of_empires_3_shaders;
extern const struct game_fix fix_age_of_wonders_3;
extern const struct game_fix fix_age_of_wonders_3_debug;
extern const struct game_fix fix_duke_nukem_forever_focus;
extern const struct game_fix fix_civilization_iv_messages;
extern const struct game_fix fix_civilization_iv_sizes;
extern const struct game_fix fix_aspyr_first_display;
extern const struct game_fix fix_equilibrio_full_screen;
extern const struct game_fix fix_mini_ninjas_pointer;
extern const struct game_fix fix_mini_ninjas_pause;
extern const struct game_fix fix_mini_ninjas_speed;
extern const struct game_fix fix_mini_ninjas_grass;
extern const struct game_fix fix_steady_frames;
extern const struct game_fix fix_wheres_waldo_clock;
extern const struct game_fix fix_wheres_waldo_video_levels;
extern const struct game_fix fix_wheres_waldo_wide_picture;
extern const struct game_fix fix_scrabble_journey_scenery;
extern const struct game_fix fix_eon_exceptions;
extern const struct windows_fix fix_max_payne_3_film;
extern const struct windows_fix fix_max_payne_3_memory;

#endif
