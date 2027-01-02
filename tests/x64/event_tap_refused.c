/* macOS without a permission, and without its question */
#include <ApplicationServices/ApplicationServices.h>

static CFMachPortRef refuse(CGEventTapLocation where, CGEventTapPlacement place, CGEventTapOptions options, CGEventMask mask, CGEventTapCallBack callback, void *info)
{
    (void)where, (void)place, (void)options, (void)mask, (void)callback, (void)info;
    return NULL;
}

__attribute__((used, section("__DATA,__interpose"))) static const struct { const void *mine, *theirs; } list[] = {{refuse, CGEventTapCreate}};
