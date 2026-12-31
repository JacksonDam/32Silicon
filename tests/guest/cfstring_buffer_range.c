#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>

/* Age of Empires III asks for as many characters as its buffer holds and looks for the terminator. */
int main(void)
{
    CFStringRef s = CFStringCreateWithCString(NULL, "abc", kCFStringEncodingUTF8);
    UniChar buffer[16];
    for (int k = 0; k < 16; ++k) buffer[k] = 0xffff;
    CFStringGetCharacters(s, CFRangeMake(0, 16), buffer);
    printf("%c%c%c terminator %d untouched %d\n", buffer[0], buffer[1], buffer[2], buffer[3] == 0, buffer[4] == 0xffff);
    CFRelease(s);
    return 0;
}
