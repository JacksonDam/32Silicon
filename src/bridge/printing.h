#ifndef S32_PRINTING_H
#define S32_PRINTING_H

#include <ApplicationServices/ApplicationServices.h>
#include <stdint.h>

struct pr_panel {
    int setup;
    PMPrintSettings settings;
    PMPageFormat format;
    int has_options;
    uint32_t options;
    CFStringRef presets;
};

int pr_panel_modal(const struct pr_panel *p, CFURLRef *pdf);
int pr_panel_sheet(const struct pr_panel *p, uint32_t window_ref, void (*done)(void *context, int accepted, CFURLRef pdf),
                   void *context);

/* printing objects of the host and the program's handles for them */
enum { S32_PRINT_SESSION = 1, S32_PRINT_FORMAT, S32_PRINT_SETTINGS, S32_PRINT_PRINTER };
uint32_t s32_print_object(int kind, const void *host);
void *s32_print_host_object(uint32_t guest);

#endif
