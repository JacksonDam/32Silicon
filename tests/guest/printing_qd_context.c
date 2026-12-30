// sdk: 10.6
// framework: Carbon
// Core Graphics on a QuickDraw page. QuickdrawAPI.h, QDBeginCGContext: "if the current port is a printing port, the
// CreateCGContextForPort fails ... If, instead, the CoreGraphics drawing is bracketed by QDBeginCGContext/QDEndCGContext calls,
// the drawing will also appear in print"; the calls cannot be nested. The page keeps the order in which it was drawn.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <ApplicationServices/ApplicationServices.h>
#include "printing_check.h"

int main(void)
{
    PMPrintSession session = NULL;
    PMPrintSettings ps = NULL;
    PMPageFormat pf = NULL;
    PMPrinter generic = NULL;
    PMPaper paper = NULL;
    PMPaperMargins margins = {10, 20, 30, 40};
    PMCreateSession(&session);
    PMCreatePrintSettings(&ps);
    PMCreateGenericPrinter(&generic);
    PMPaperCreateCustom(generic, CFSTR("ctx-paper"), CFSTR("Context Test"), 400, 300, &margins, &paper);
    PMCreatePageFormatWithPMPaper(&pf, paper);
    PMSessionValidatePageFormat(session, pf, kPMDontWantBoolean);
    CFURLRef url = pr_url("ctx-qd.pdf");
    PMSessionSetDestination(session, ps, kPMDestinationFile, kPMDocumentFormatPDF, url);
    printf("begin document %d\n", (int)PMSessionBeginDocumentNoDialog(session, ps, pf));
    PMSessionBeginPageNoDialog(session, pf, NULL);
    CGrafPtr port = NULL;
    PMSessionGetGraphicsContext(session, kPMGraphicsContextQuickdraw, (void **)&port);
    SetPort((GrafPtr)port);
    RGBColor red = {0xFFFF, 0, 0}, black = {0, 0, 0};
    Rect first = {0, 0, 50, 50}, last = {60, 60, 70, 70};
    RGBForeColor(&red);
    PaintRect(&first);
    CGContextRef context = NULL, other = NULL;
    printf("a context for the port fails %d\n", CreateCGContextForPort(port, &other) != noErr);
    OSStatus status = QDBeginCGContext(port, &context);
    printf("begin %d, given %d, a second one fails %d\n", (int)status, context != NULL, QDBeginCGContext(port, &other) != noErr);
    CGContextSetRGBFillColor(context, 0, 0, 1, 1);
    CGContextFillRect(context, CGRectMake(25, 185, 50, 50));
    CGContextSetLineWidth(context, 2);
    CGContextMoveToPoint(context, 100, 100);
    CGContextAddLineToPoint(context, 200, 100);
    CGContextStrokePath(context);
    CGContextTranslateCTM(context, 500, 500);
    status = QDEndCGContext(port, &context);
    printf("end %d, taken back %d\n", (int)status, context == NULL);
    RGBForeColor(&black);
    PaintRect(&last);
    QDBeginCGContext(port, &context);
    CGContextSetRGBFillColor(context, 1, 0, 0, 1);
    CGContextFillRect(context, CGRectMake(0, 0, 20, 20));
    QDEndCGContext(port, &context);
    PMSessionEndPageNoDialog(session);
    status = PMSessionEndDocumentNoDialog(session);
    printf("end document %d, error %d\n", (int)status, (int)PMSessionError(session));
    static const int probes[7][2] = {{30, 280}, {60, 250}, {85, 225}, {92, 240}, {170, 130}, {170, 135}, {30, 40}};
    pr_pdf("page", "ctx-qd.pdf", 1, probes, 7);
    PMRelease(pf);
    PMRelease(ps);
    PMRelease(session);
    return 0;
}
