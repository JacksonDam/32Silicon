// sdk: 10.6
// A search for the certificate with "Apple Root CA" in its subject finds the one that programs from before 2014 know, and not
// the newer G2 and G3 beside it. Searches for those two and by name are as macOS answers them.
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <stdio.h>

extern OSStatus SecItemCopyMatching(CFDictionaryRef, CFTypeRef *);
extern const CFTypeRef kSecClass, kSecClassCertificate, kSecReturnRef, kSecReturnData, kSecMatchLimit, kSecMatchLimitAll, kSecMatchSearchList,
    kSecMatchSubjectContains, kSecAttrLabel;
extern CFDataRef SecCertificateCopyData(SecCertificateRef);

static void show(SecCertificateRef c)
{
    CFStringRef s = NULL;
    char text[200] = "?";
    SecCertificateCopyCommonName(c, &s);
    if (s) CFStringGetCString(s, text, sizeof(text), kCFStringEncodingUTF8);
    CFDataRef d = SecCertificateCopyData(c);
    printf("  %s, %ld bytes\n", text, d ? (long)CFDataGetLength(d) : -1L);
    if (d) CFRelease(d);
    if (s) CFRelease(s);
}

static void ask(const char *what, CFTypeRef key, CFStringRef text, int all, CFTypeRef want)
{
    SecKeychainRef keychain = NULL;
    if (SecKeychainOpen("/System/Library/Keychains/SystemRootCertificates.keychain", &keychain)) return;
    CFMutableDictionaryRef q = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFArrayRef list = CFArrayCreate(NULL, (const void **)&keychain, 1, &kCFTypeArrayCallBacks);
    CFTypeRef found = NULL;
    CFDictionaryAddValue(q, kSecClass, kSecClassCertificate);
    CFDictionaryAddValue(q, want, kCFBooleanTrue);
    if (all) CFDictionaryAddValue(q, kSecMatchLimit, kSecMatchLimitAll);
    CFDictionaryAddValue(q, kSecMatchSearchList, list);
    CFDictionaryAddValue(q, key, text);
    OSStatus status = SecItemCopyMatching(q, &found);
    int several = found && CFGetTypeID(found) == CFArrayGetTypeID();
    printf("%s: %d, %ld\n", what, (int)status, !found ? 0L : several ? (long)CFArrayGetCount(found) : 1L);
    for (CFIndex k = 0; want == kSecReturnRef && several && k < CFArrayGetCount(found); ++k) show((SecCertificateRef)CFArrayGetValueAtIndex(found, k));
    if (found && !several && want == kSecReturnRef) show((SecCertificateRef)found);
    if (found) CFRelease(found);
    CFRelease(list);
    CFRelease(q);
    CFRelease(keychain);
}

int main(void)
{
    ask("all by subject", kSecMatchSubjectContains, CFSTR("Apple Root CA"), 1, kSecReturnRef);
    ask("one by subject", kSecMatchSubjectContains, CFSTR("Apple Root CA"), 0, kSecReturnRef);
    ask("all by name", kSecAttrLabel, CFSTR("Apple Root CA"), 1, kSecReturnRef);
    ask("the second", kSecMatchSubjectContains, CFSTR("Apple Root CA - G2"), 1, kSecReturnRef);
    ask("the third", kSecMatchSubjectContains, CFSTR("Apple Root CA - G3"), 0, kSecReturnRef);
    ask("none", kSecMatchSubjectContains, CFSTR("No Such Root CA"), 1, kSecReturnRef);
    printf("no query: %d\n", (int)SecItemCopyMatching(NULL, NULL));
    return 0;
}
