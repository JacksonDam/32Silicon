// sdk: 10.6
// Display numbers are large, as on the Macs of that time, and the same number goes through every function that takes
// or gives one. The table at the end is built the way Direct3D in Halo and in Aspyr's games builds it: the display
// before the first is number 1, and an entry on the same display as the one before shares its list of modes.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#import <Cocoa/Cocoa.h>
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <CoreVideo/CoreVideo.h>
#include <stdio.h>

struct mode {
    int w, h, flags;
};

struct entry {
    DisplayIDType display;
    int count;
    struct mode *modes;
};

static void mode_proc(void *user, DMListIndexType item, DMDisplayModeListEntryPtr entry)
{
    struct mode *m = user;
    m->w = (int)entry->displayModeResolutionInfo->csHorizontalPixels;
    m->h = (int)entry->displayModeResolutionInfo->csVerticalLines;
    m->flags = 0;
    for (UInt32 k = 0; k < entry->displayModeDepthBlockInfo->depthBlockCount; ++k) {
        short size = entry->displayModeDepthBlockInfo->depthVPBlock[k].depthVPBlock->vpPixelSize;
        m->flags |= size == 16 ? 1 : size == 32 ? 2 : 0;
    }
}

static void fill(struct entry *table, int n)
{
    DisplayIDType before = 1;
    for (int k = 0; k < n; ++k) {
        struct entry *e = &table[k];
        if (e->display == before) {
            e->count = e[-1].count;
            e->modes = e[-1].modes;
            continue;
        }
        DMListIndexType count = 0;
        DMListType list = NULL;
        DMNewDisplayModeList(e->display, 0, 0, &count, &list);
        e->modes = calloc(count, sizeof(*e->modes));
        e->count = (int)count;
        DMDisplayModeListIteratorUPP upp = NewDMDisplayModeListIteratorUPP(mode_proc);
        for (DMListIndexType m = 0; m < count; ++m) DMGetIndexedDisplayModeFromList(list, m, 0, upp, &e->modes[m]);
        DMDisposeList(list);
        before = e->display;
    }
}

int main(void)
{
    [NSAutoreleasePool new];
    CGDirectDisplayID main_display = CGMainDisplayID(), list[4] = {0};
    uint32_t n = 0;
    printf("large %d\n", main_display > 0xffff);
    CGGetActiveDisplayList(4, list, &n);
    printf("in the list %d, its mask leads back %d\n", list[0] == main_display,
           CGOpenGLDisplayMaskToDisplayID(CGDisplayIDToOpenGLDisplayMask(main_display)) == main_display);
    printf("NSScreen %d\n", [[[[NSScreen screens] objectAtIndex:0] deviceDescription] objectForKey:@"NSScreenNumber"] != nil &&
                                [[[[[NSScreen screens] objectAtIndex:0] deviceDescription] objectForKey:@"NSScreenNumber"] unsignedIntValue] == main_display);
    CVDisplayLinkRef link = NULL, second = NULL;
    printf("display link %d", CVDisplayLinkCreateWithCGDisplay(main_display, &link));
    printf(" %d %d\n", CVDisplayLinkGetCurrentCGDisplay(link) == main_display, CVDisplayLinkCreateWithCGDisplays(list, 1, &second));
    DisplayIDType dm = 0;
    DMGetDisplayIDByGDevice(GetMainDevice(), &dm, false);
    printf("display manager %d, quickdraw %d\n", dm == main_display, QDGetCGDirectDisplayID(GetMainDevice()) == main_display);
    AGLRendererInfo info = aglQueryRendererInfoForCGDirectDisplayIDs(&main_display, 1);
    printf("agl %d\n", info != NULL);
    CGColorSpaceRef space = CGDisplayCopyColorSpace(main_display);
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(main_display, NULL);
    CGDisplayModeRef now = CGDisplayCopyDisplayMode(main_display);
    printf("colour space %d, modes %d, mode %d\n", space != NULL, modes && CFArrayGetCount(modes) > 0, now != NULL);
    CMProfileRef profile = NULL;
    printf("profile %d %d\n", (int)CMGetProfileByAVID(main_display, &profile), profile != NULL);

    struct entry room[3] = {{0, 77, NULL}, {dm, 0, NULL}, {dm, 0, NULL}};
    fill(room + 1, 2);
    int both = 0;
    for (int k = 0; k < room[1].count; ++k) both += room[1].modes && room[1].modes[k].flags == 3 && room[1].modes[k].w > 0;
    printf("table: modes %d, the program's list %d, in 16 and 32 bits %d, shared %d\n", room[1].count > 0, room[1].modes != NULL,
           room[1].modes && both == room[1].count, room[2].modes == room[1].modes);
    return 0;
}
