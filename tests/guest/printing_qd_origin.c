// sdk: 10.6
// framework: Carbon
// QuickDraw and Core Graphics on a printed page after SetOrigin and SyncCGContextOriginWithPort. QuickdrawAPI.h, SetOrigin:
// what is drawn follows the new coordinates; a context starts at the port's corner, as it does on a GWorld (qd_port_context,
// checked on Mac OS X 10.7), and the margins and the resolution of the page stay.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <ApplicationServices/ApplicationServices.h>
#include "printing_check.h"

static void squares(CGrafPtr port, int before, int during, int size)
{
    RGBColor red = {0xFFFF, 0, 0};
    CGContextRef context = NULL;
    SetPort((GrafPtr)port);
    SetOrigin(before, before);
    Rect sq = {before + size, before + size, before + 2 * size, before + 2 * size};
    RGBForeColor(&red);
    PaintRect(&sq);
    if (QDBeginCGContext(port, &context) != noErr) {
        printf("no context\n");
        return;
    }
    int at = before;
    if (during != before) {
        SetOrigin(at = during, during);
        SyncCGContextOriginWithPort(context, port);
    }
    SyncCGContextOriginWithPort(context, port);
    Rect b;
    GetPortBounds(port, &b);
    printf("bounds %d %d %d %d\n", b.top, b.left, b.bottom, b.right);
    CGContextSetRGBFillColor(context, 0, 0, 1, 1);
    CGContextFillRect(context, CGRectMake(at + 3 * size, (b.bottom - b.top) - (at + 2 * size), size, size));
    QDEndCGContext(port, &context);
    sq = (Rect){at + size, at + 5 * size, at + 2 * size, at + 6 * size};
    PaintRect(&sq);
    SetOrigin(-7, -7);
    sq = (Rect){-7 + size, -7 + 7 * size, -7 + 2 * size, -7 + 8 * size};
    PaintRect(&sq);
}

static void page(int before, int during, int dpi)
{
    PMPrintSession session = NULL;
    PMPrintSettings ps = NULL;
    PMPageFormat pf = NULL;
    PMPrinter generic = NULL;
    PMPaper paper = NULL;
    PMPaperMargins margins = {10, 20, 60, 60};
    PMCreateSession(&session);
    PMCreatePrintSettings(&ps);
    PMCreateGenericPrinter(&generic);
    PMPaperCreateCustom(generic, CFSTR("origin-paper"), CFSTR("Origin Test"), 300, 400, &margins, &paper);
    PMCreatePageFormatWithPMPaper(&pf, paper);
    PMResolution res = {dpi, dpi};
    PMSetResolution(pf, &res);
    PMSessionValidatePageFormat(session, pf, kPMDontWantBoolean);
    PMSessionSetDestination(session, ps, kPMDestinationFile, kPMDocumentFormatPDF, pr_url("origin-qd.pdf"));
    PMSessionBeginDocumentNoDialog(session, ps, pf);
    PMSessionBeginPageNoDialog(session, pf, NULL);
    CGrafPtr port = NULL;
    PMSessionGetGraphicsContext(session, kPMGraphicsContextQuickdraw, (void **)&port);
    squares(port, before, during, 20 * dpi / 72);
    PMSessionEndPageNoDialog(session);
    PMSessionEndDocumentNoDialog(session);
    int probes[8][2];
    for (int k = 0; k < 8; ++k) probes[k][0] = 20 + 30 + 20 * k, probes[k][1] = 400 - 10 - 30;
    pr_pdf("page", "origin-qd.pdf", 1, probes, 8);
    PMRelease(pf);
    PMRelease(ps);
    PMRelease(session);
}

int main(void)
{
    static const int cases[][3] = {{0, 0, 72}, {100, 100, 72}, {-30, 50, 72}, {0, 0, 144}, {40, -60, 144}};
    for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
        printf("origin %d, then %d, at %d dpi\n", cases[k][0], cases[k][1], cases[k][2]);
        page(cases[k][0], cases[k][1], cases[k][2]);
    }
    return 0;
}
