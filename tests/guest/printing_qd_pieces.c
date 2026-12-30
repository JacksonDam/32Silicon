// sdk: 10.6
// framework: Carbon
// A page that changes between QuickDraw and Core Graphics after every item looks like one that never does, and does not grow
// with the number of changes.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <ApplicationServices/ApplicationServices.h>
#include <sys/stat.h>
#include "printing_check.h"

enum { W = 306, H = 396, ITEMS = 19 };

static void item(int k)
{
    static const RGBColor colors[] = {{0, 0, 0}, {0xffff, 0, 0}, {0, 0, 0xffff}, {0, 0x8000, 0}};
    Rect r = {20 + 12 * k, 10 + 13 * k, 60 + 12 * k, 50 + 13 * k};
    Pattern gray;
    RGBForeColor(&colors[k % 4]);
    PenNormal();
    TextFace(normal);
    TextSize(12);
    switch (k) {
    case 0: PaintRect(&r); break;
    case 1: PenSize(5, 9); FrameRect(&r); break;
    case 2: PenSize(3, 3); FrameOval(&r); break;
    case 3: FillRoundRect(&r, 12, 12, GetQDGlobalsGray(&gray)); break;
    case 4: PaintArc(&r, 30, 200); break;
    case 5: PenSize(7, 11); MoveTo(120, 60); LineTo(20, 80); break;
    case 6: MoveTo(298, 10); LineTo(298, 250); break;
    case 7: TextFace(italic); TextSize(24); MoveTo(30, 200); DrawString("\012""fjord Quay"); break;
    case 8: TextFace(shadow | bold); TextSize(18); MoveTo(30, 230); DrawString("\006""Shadow"); break;
    case 9: TextFace(outline | underline | extend); MoveTo(30, 250); DrawString("\016""Outline, gypsy"); break;
    case 10: MoveTo(-10, 270); DrawString("\074""wwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwww"); break;
    case 11: {
        PolyHandle poly = OpenPoly();
        MoveTo(210, 200);
        LineTo(250, 260);
        LineTo(180, 240);
        LineTo(210, 200);
        ClosePoly();
        PenSize(4, 6);
        FramePoly(poly);
        KillPoly(poly);
        break;
    }
    case 12: {
        RgnHandle a = NewRgn(), b = NewRgn();
        SetRectRgn(a, 220, 280, 260, 300);
        SetRectRgn(b, 240, 290, 280, 320);
        UnionRgn(a, b, a);
        PaintRgn(a);
        DisposeRgn(a);
        DisposeRgn(b);
        break;
    }
    case 13: {
        Rect clip = {300, 40, 320, 80}, all = {-32000, -32000, 32000, 32000};
        ClipRect(&clip);
        SetRect(&r, 0, 0, 300, 390);
        PaintRect(&r);
        ClipRect(&all);
        break;
    }
    case 14: SetRect(&r, 60, 100, 90, 110); EraseRect(&r); break;
    case 15: {
        GWorldPtr world, was;
        GDHandle device;
        Rect b = {0, 0, 16, 16}, to = {330, 100, 362, 150};
        GetGWorld(&was, &device);
        NewGWorld(&world, 32, &b, NULL, NULL, 0);
        SetGWorld(world, NULL);
        EraseRect(&b);
        SetRect(&r, 0, 0, 8, 16);
        PaintRect(&r);
        SetGWorld(was, device);
        ForeColor(blackColor);
        CopyBits(GetPortBitMapForCopyBits(world), GetPortBitMapForCopyBits(was), &b, &to, srcCopy, NULL);
        DisposeGWorld(world);
        break;
    }
    case 16: {
        SetRect(&r, 0, 0, 40, 40);
        PicHandle pic = NULL;
        GWorldPtr world, was;
        GDHandle device;
        GetGWorld(&was, &device);
        NewGWorld(&world, 32, &r, NULL, NULL, 0);
        SetGWorld(world, NULL);
        pic = OpenPicture(&r);
        ClipRect(&r);
        PaintOval(&r);
        ClosePicture();
        SetGWorld(was, device);
        SetRect(&r, 20, 330, 80, 370);
        DrawPicture(pic, &r);
        KillPicture(pic);
        DisposeGWorld(world);
        break;
    }
    case 17: SetOrigin(50, 50); SetRect(&r, 250, 60, 260, 70); PaintRect(&r); break;
    case 18: MoveTo(150, 420); DrawString("\005""moved"); SetOrigin(0, 0); break;
    }
}

static unsigned char *pixels(const char *name)
{
    char path[1024];
    pr_path(path, sizeof(path), name);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CGPDFDocumentRef doc = CGPDFDocumentCreateWithURL(url);
    unsigned char *p = calloc(4 * W * H, 16);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(p, 4 * W, 4 * H, 8, 16 * W, space, kCGImageAlphaPremultipliedLast);
    CGContextSetRGBFillColor(ctx, 1, 1, 1, 1);
    CGContextFillRect(ctx, CGRectMake(0, 0, 4 * W, 4 * H));
    CGContextScaleCTM(ctx, 4, 4);
    if (doc) CGContextDrawPDFPage(ctx, CGPDFDocumentGetPage(doc, 1));
    CGContextRelease(ctx);
    return p;
}

static void print(const char *name, int rows, int changes)
{
    PMPrintSession session = NULL;
    PMPrintSettings ps = NULL;
    PMPageFormat pf = NULL;
    PMPrinter generic = NULL;
    PMPaper paper = NULL;
    PMPaperMargins margins = {0, 0, 0, 0};
    PMCreateSession(&session);
    PMCreatePrintSettings(&ps);
    PMCreateGenericPrinter(&generic);
    PMPaperCreateCustom(generic, CFSTR("pieces-paper"), CFSTR("Pieces Test"), W, H, &margins, &paper);
    PMCreatePageFormatWithPMPaper(&pf, paper);
    PMSessionValidatePageFormat(session, pf, kPMDontWantBoolean);
    PMSessionSetDestination(session, ps, kPMDestinationFile, kPMDocumentFormatPDF, pr_url(name));
    PMSessionBeginDocumentNoDialog(session, ps, pf);
    PMSessionBeginPageNoDialog(session, pf, NULL);
    CGrafPtr port = NULL;
    PMSessionGetGraphicsContext(session, kPMGraphicsContextQuickdraw, (void **)&port);
    SetPort((GrafPtr)port);
    for (int k = 0; k < (rows ? rows : ITEMS); ++k) {
        CGContextRef context = NULL;
        if (rows) MoveTo(20, 15 + k * 350 / rows), DrawString("\015""A row of text");
        else item(k);
        if (changes && QDBeginCGContext(port, &context) == noErr) QDEndCGContext(port, &context);
    }
    PMSessionEndPageNoDialog(session);
    PMSessionEndDocumentNoDialog(session);
    PMRelease(pf);
    PMRelease(ps);
    PMRelease(session);
}

static long long size_of(const char *name)
{
    char path[1024];
    struct stat st = {0};
    pr_path(path, sizeof(path), name);
    stat(path, &st);
    return st.st_size;
}

int main(void)
{
    print("pieces-one.pdf", 0, 0);
    print("pieces-many.pdf", 0, 1);
    unsigned char *one = pixels("pieces-one.pdf"), *many = pixels("pieces-many.pdf");
    int drawn = 0, differ = 0;
    for (int k = 0; k < 16 * W * H; ++k) {
        drawn += one[4 * k] < 250 || one[4 * k + 1] < 250 || one[4 * k + 2] < 250;
        differ += abs(one[4 * k] - many[4 * k]) > 8 || abs(one[4 * k + 1] - many[4 * k + 1]) > 8 ||
                  abs(one[4 * k + 2] - many[4 * k + 2]) > 8;
    }
    for (int y = 0; y < H; y += 12) for (int x = 0; x < W; x += 12) { int n = 0, w = 0; for (int j = 0; j < 48; ++j) for (int i = 0; i < 48; ++i) { int k = (y * 4 + j) * 4 * W + x * 4 + i; if (k < 16 * W * H && (abs(one[4 * k] - many[4 * k]) > 8 || abs(one[4 * k + 1] - many[4 * k + 1]) > 8)) ++n, w = k; } if (n) printf("ZZ at %d %d: %d  %d %d %d / %d %d %d\n", x, y, n, one[4*w], one[4*w+1], one[4*w+2], many[4*w], many[4*w+1], many[4*w+2]); }
    printf("something is drawn %d, pixels that differ %d\n", drawn > 50000, differ);
    const unsigned char *copied = one + 16 * W * 4 * 345 + 16 * 112, *line = one + 16 * W * 4 * 150 + 16 * 290;
    int wide = 0;
    for (int k = 0; k < 4 * 16; ++k) wide += line[4 * k] < 128;
    printf("copied pixels are there %d, a line is a point wide %d\n", copied[0] < 9 && copied[4 * 100] > 250, wide == 4);
    print("pieces-rows.pdf", 60, 0);
    print("pieces-lines.pdf", 60, 1);
    printf("both files are there %d, sixty changes make the page less than ten times as large %d\n",
           size_of("pieces-rows.pdf") > 1000 && size_of("pieces-lines.pdf") > 1000,
           size_of("pieces-lines.pdf") < 10 * size_of("pieces-rows.pdf"));
    return 0;
}
