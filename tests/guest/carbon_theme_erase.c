// sdk: 10.6
// framework: Carbon
// A window's background and what a program erases with SetThemeBackground have the same colour (Appearance.h: both name a
// ThemeBrush), so REALbasic's labels, which it erases first, do not stand out from the sheet they are on.
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    static const ThemeBrush brushes[] = {kThemeBrushDialogBackgroundActive, kThemeBrushAlertBackgroundActive,
        kThemeBrushModelessDialogBackgroundActive, kThemeBrushUtilityWindowBackgroundActive, kThemeBrushDocumentWindowBackground,
        kThemeBrushDragHilite, kThemeBrushWhite, kThemeBrushBlack, kThemeBrushDrawerBackground, kThemeBrushSheetBackgroundOpaque,
        kThemeBrushSheetBackgroundTransparent, kThemeBrushMovableModalBackground, kThemeBrushToolbarBackground,
        kThemeBrushListViewBackground};
    Rect all = {0, 0, 8, 8};
    GWorldPtr world = NULL;
    NewGWorld(&world, 32, &all, NULL, NULL, 0);
    LockPixels(GetGWorldPixMap(world));
    SetGWorld(world, NULL);
    for (unsigned k = 0; k < sizeof(brushes) / sizeof(brushes[0]); ++k) {
        RGBColor named = {0, 0, 0}, erased = {0, 0, 0};
        unsigned char drawn[4] = {0};
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGContextRef context = CGBitmapContextCreate(drawn, 1, 1, 8, 4, space, kCGImageAlphaPremultipliedLast);
        CGColorRef color = NULL;
        HIThemeBrushCreateCGColor(brushes[k], &color);
        CGContextSetFillColorWithColor(context, color);
        CGContextFillRect(context, CGRectMake(0, 0, 1, 1));
        for (int c = 0; drawn[3] && c < 3; ++c) drawn[c] = (unsigned char)((drawn[c] * 255 + drawn[3] / 2) / drawn[3]);
        OSStatus status = SetThemeBackground(brushes[k], 32, true);
        EraseRect(&all);
        GetCPixel(4, 4, &erased);
        GetThemeBrushAsColor(brushes[k], 32, true, &named);
        printf("brush %d: status %d, erased as drawn %d, named as drawn %d\n", (int)brushes[k], (int)status,
               abs((erased.red >> 8) - drawn[0]) < 2 && abs((erased.blue >> 8) - drawn[2]) < 2,
               abs((named.red >> 8) - drawn[0]) < 2 && abs((named.blue >> 8) - drawn[2]) < 2);
        CGColorRelease(color);
        CGContextRelease(context);
        CGColorSpaceRelease(space);
    }
    DisposeGWorld(world);
    return 0;
}
