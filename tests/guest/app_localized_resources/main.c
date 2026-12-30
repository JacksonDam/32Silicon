// sdk: 10.6
/* The resources of an application are those of its .rsrc file and of the Localized.rsrc in its language, as one map in which the
   localized ones count. */
#include <Carbon/Carbon.h>
#include <stdio.h>

int main(void)
{
    ResFileRefNum app = CurResFile();
    for (short id = 128; id <= 131; ++id) {
        Handle h = Get1Resource('DATA', id);
        if (h) printf("%d is %02x%02x of %d bytes, from the application's file %d\n", id, ((unsigned char *)*h)[0],
                      ((unsigned char *)*h)[1], (int)GetHandleSize(h), HomeResFile(h) == app);
        else printf("%d missing, %d\n", id, ResError());
    }
    Str255 text;
    GetIndString(text, 200, 1);
    printf("%d of DATA, string \"%.*s\"\n", Count1Resources('DATA'), text[0], (char *)text + 1);
    return 0;
}
