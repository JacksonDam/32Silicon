// framework: CoreServices
// Threads that make and dispose of text converters at the same time.
#include <CoreServices/CoreServices.h>
#include <pthread.h>
#include <stdio.h>

static int wrong;

static void *convert(void *unused)
{
    TextEncoding roman = CreateTextEncoding(kTextEncodingMacRoman, kTextEncodingDefaultVariant, kTextEncodingDefaultFormat);
    for (int k = 0; k < 4000; ++k) {
        TextToUnicodeInfo info = NULL;
        UniChar text[8] = {0};
        ByteCount read = 0, written = 0;
        OSStatus status = CreateTextToUnicodeInfoByEncoding(roman, &info);
        if (!status) status = ConvertFromTextToUnicode(info, 3, "abc", 0, 0, NULL, NULL, NULL, sizeof(text), &read, &written, text);
        if (status || written != 6 || text[2] != 'c') __sync_add_and_fetch(&wrong, 1);
        if (DisposeTextToUnicodeInfo(&info)) __sync_add_and_fetch(&wrong, 1);
    }
    return NULL;
}

int main(void)
{
    pthread_t threads[4];
    for (int k = 0; k < 4; ++k) pthread_create(&threads[k], NULL, convert, NULL);
    for (int k = 0; k < 4; ++k) pthread_join(threads[k], NULL);
    printf("wrong %d\n", wrong);
    return 0;
}
