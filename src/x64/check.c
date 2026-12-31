#include "load.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct found {
    const char *name, *library;
    const struct x64_image *image;
    int there, weak;
    unsigned references;
};

static struct found *all, **slots;
static uint32_t count, room;

static uint32_t hash(const char *name)
{
    uint32_t h = 2166136261u;
    while (*name) h = (h ^ (uint8_t)*name++) * 16777619u;
    return h;
}

static struct found **slot_of(const char *name)
{
    for (uint32_t at = hash(name);; ++at) {
        struct found **slot = &slots[at & (2 * room - 1)];
        if (!*slot || !strcmp((*slot)->name, name)) return slot;
    }
}

static void looked_up(const struct x64_image *image, const char *name, const char *library, int there, int weak)
{
    if (count == room) {
        room = room ? 2 * room : 4096;
        all = realloc(all, room * sizeof(*all));
        free(slots);
        slots = calloc(2 * room, sizeof(*slots));
        for (uint32_t k = 0; k < count; ++k) *slot_of(all[k].name) = &all[k];
    }
    struct found **slot = slot_of(name);
    if (!*slot) {
        *slot = &all[count++];
        **slot = (struct found){name, library, image, there, weak, 0};
    } else if ((*slot)->there != there ? !there : (*slot)->weak && !weak) {
        **slot = (struct found){name, library, image, there, weak, (*slot)->references};
    }
    ++(*slot)->references;
}

static void put(const char *text)
{
    putchar('"');
    for (const unsigned char *p = (const unsigned char *)text; *p; ++p) {
        if (*p == '"' || *p == '\\') printf("\\%c", *p);
        else if (*p < 0x20) printf("\\u%04x", *p);
        else putchar(*p);
    }
    putchar('"');
}

static int compare(const void *a, const void *b)
{
    const struct found *x = a, *y = b;
    return x->weak != y->weak ? x->weak - y->weak : strcmp(x->name, y->name);
}

static int is_class(const char *name) { return !strncmp(name, "_OBJC_CLASS_$_", 14) || !strncmp(name, "_OBJC_METACLASS_$_", 18); }

static const char *plain(const char *name) { return is_class(name) ? strstr(name, "$_") + 2 : name[0] == '_' ? name + 1 : name; }

int x64_check_json(const char *path)
{
    uint32_t bridged = 0, missing = 0, classes = 0, strong = 0;
    const char *between = "";
    x64_looked_up = looked_up;
    x64_start_engine();
    int ok = x64_load(path, NULL, NULL) != NULL;
    if (!ok) count = 0;
    for (uint32_t k = 0; k < count; ++k) {
        if (all[k].there) {
            ++bridged;
            continue;
        }
        strong += !all[k].weak;
        classes += is_class(all[k].name);
        all[missing++] = all[k];
    }
    qsort(all, missing, sizeof(*all), compare);
    printf("{\n  \"program\": ");
    put(path);
    printf(",\n  \"ok\": %s,\n  \"error\": ", ok ? "true" : "false");
    put(ok ? "" : x64_load_error);
    printf(",\n  \"counts\": {\"bridged\": %u, \"missing\": %u, \"strong\": %u, \"weak\": %u, \"classes\": %u},\n  \"images\": [",
           bridged, missing, strong, missing - strong, classes);
    for (const struct x64_image *image = ok ? x64_images : NULL; image; image = image->next, between = ",") {
        printf("%s\n    {\"path\": ", between);
        put(image->path);
        printf("}");
    }
    printf("\n  ],\n  \"libraries_not_found\": [");
    between = "";
    for (const struct x64_image *image = ok ? x64_images : NULL; image; image = image->next) {
        for (unsigned k = 0; k < image->nlibraries; ++k) {
            const struct x64_library *l = &image->library[k];
            if (l->image || l->system) continue;
            printf("%s\n    {\"name\": ", between);
            put(l->name);
            printf(", \"image\": ");
            put(image->path);
            printf(", \"weak\": %s}", l->weak ? "true" : "false");
            between = ",";
        }
    }
    printf("\n  ],\n  \"missing\": [");
    between = "";
    for (uint32_t k = 0; k < missing; ++k, between = ",") {
        printf("%s\n    {\"name\": ", between);
        put(plain(all[k].name));
        printf(", \"symbol\": ");
        put(all[k].name);
        printf(", \"kind\": \"%s\", \"weak\": %s, \"library\": ", is_class(all[k].name) ? "class" : "symbol", all[k].weak ? "true" : "false");
        put(all[k].library);
        printf(", \"image\": ");
        put(all[k].image->path);
        printf(", \"references\": %u}", all[k].references);
    }
    printf("\n  ]\n}\n");
    return ok ? 0 : 66;
}
