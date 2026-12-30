// sdk: 10.6
// Images in the program's memory opened through a pointer data reference, on a second thread, as games load textures.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static const unsigned char png[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00,
    0x00, 0x04, 0x00, 0x00, 0x00, 0x02, 0x08, 0x02, 0x00, 0x00, 0x00, 0xf0, 0xca, 0xea, 0x34, 0x00, 0x00, 0x00,
    0x22, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xe0, 0x17, 0x39, 0xe1, 0x2d, 0xb2, 0xaa, 0x5d, 0xa4, 0xe7,
    0xb0, 0x48, 0x1e, 0x03, 0x7f, 0xc5, 0x09, 0xef, 0x8a, 0x55, 0xed, 0x15, 0x3d, 0x87, 0x2b, 0xf2, 0x00, 0x76,
    0xee, 0x0a, 0x51, 0xed, 0x71, 0x36, 0x4c, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60,
    0x82,
};

static void draw(const char *what, long err, GraphicsImportComponent importer)
{
    printf("%s %ld, importer %d\n", what, err, importer != NULL);
    if (!importer) return;
    Rect r = {0};
    ImageDescriptionHandle description = NULL;
    err = GraphicsImportGetNaturalBounds(importer, &r);
    printf("  bounds %ld %d,%d,%d,%d", err, r.top, r.left, r.bottom, r.right);
    err = GraphicsImportGetImageDescription(importer, &description);
    printf(", description %ld %d x %d depth %d\n", err, (*description)->width, (*description)->height,
           (*description)->depth);
    DisposeHandle((Handle)description);
    unsigned char pixels[2][16] = {{0}};
    GWorldPtr world = NULL;
    err = QTNewGWorldFromPtr(&world, k32BGRAPixelFormat, &r, NULL, NULL, 0, pixels, sizeof(pixels[0]));
    if (!err) err = GraphicsImportSetGWorld(importer, world, NULL);
    if (!err) err = GraphicsImportDraw(importer);
    printf("  draw %ld", err);
    for (int k = 0; k < 8; ++k) printf(" %d,%d,%d", pixels[0][k * 4 + 2], pixels[0][k * 4 + 1], pixels[0][k * 4]);
    printf("\n");
    DisposeGWorld(world);
}

static void *load(void *unused)
{
    printf("enter %d\n", EnterMoviesOnThread(0));
    PointerDataRefRecord record = {(void *)png, sizeof(png)};
    Handle ref = NULL;
    PtrToHand(&record, &ref, sizeof(record));
    GraphicsImportComponent importer = NULL;
    OSErr err = GetGraphicsImporterForDataRef(ref, PointerDataHandlerSubType, &importer);
    draw("found", err, importer);
    if (importer) {
        Handle back = NULL;
        OSType type = 0;
        long got = GraphicsImportGetDataReference(importer, &back, &type);
        printf("  reference %ld same %d type %d\n", got, back && !memcmp(*back, &record, sizeof(record)),
               type == PointerDataHandlerSubType);
        DisposeHandle(back);
        CloseComponent(importer);
    }
    importer = NULL;
    OpenADefaultComponent(GraphicsImporterComponentType, kQTFileTypePNG, &importer);
    draw("chosen", GraphicsImportSetDataReference(importer, ref, PointerDataHandlerSubType), importer);
    CloseComponent(importer);
    DisposeHandle(ref);
    ExitMoviesOnThread();
    return NULL;
}

int main(void)
{
    pthread_t thread;
    EnterMovies();
    pthread_create(&thread, NULL, load, NULL);
    pthread_join(thread, NULL);
    return 0;
}
