// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int differ(SInt16 (*ask)(ResType), int *low)
{
    int same = 0, previous = 0;
    for (int k = 0; k < 2000; ++k) {
        int id = ask('Uniq');
        same += id == previous;
        if (id < *low) *low = id;
        previous = id;
    }
    return !same;
}

int main(void)
{
    FSRef folder, file;
    ResFileRefNum refnum = -1;
    static const UniChar name[] = {'i', 'd', 's'};
    FSPathMakeRef((const UInt8 *)getenv("TMPDIR"), &folder, NULL);
    printf("create %d", FSCreateResourceFile(&folder, 3, name, 0, NULL, 0, NULL, &file, NULL));
    printf(" open %d\n", FSOpenResourceFile(&file, 0, NULL, fsRdWrPerm, &refnum));

    int low = 32767;
    printf("UniqueID gives another at each call %d", differ(UniqueID, &low));
    printf(" Unique1ID %d", differ(Unique1ID, &low));
    printf(" none below 128 %d\n", low >= 128);
    int calls = 1;
    while (UniqueID('FOND') < 1024 && calls < 100000)
        ++calls;
    printf("one from 1024 up %d\n", calls < 100000);

    int taken = 0;
    for (int k = 0; k < 300; ++k) {
        SInt16 id = k & 1 ? Unique1ID('Uniq') : UniqueID('Uniq');
        SetResLoad(false);
        taken += Get1Resource('Uniq', id) != NULL;
        SetResLoad(true);
        AddResource(NewHandle(4), 'Uniq', id, (const UInt8 *)"");
        if (ResError()) printf("AddResource %d\n", ResError());
    }
    printf("taken %d resources %d error %d\n", taken, Count1Resources('Uniq'), ResError());
    CloseResFile(refnum);
    return 0;
}
