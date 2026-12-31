// framework: CoreFoundation
// The record of a run stays readable whatever bytes the program's texts hold.
#include <CoreFoundation/CoreFoundation.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>

extern "C" char **environ;

static void fail(const std::string &text)
{
    try {
        throw std::runtime_error(text);
    } catch (const std::exception &) {
    }
}

static int start()
{
    struct stat st;
    fail("Latin-1 L\xf6we.dat, Mac Roman L\x9awe.dat");
    fail("UTF-8 L\xc3\xb6we.dat, \xe2\x82\xac, \xf0\x9f\x98\x80");
    fail("none \xc0\xaf \xe0\x80\x80 \xed\xa0\x80 \xf4\x90\x80\x80 \xff, half \xe2\x82");
    fail("\"quoted\" C:\\DATA\\ \t");
    std::string longer("/tmp/none");
    for (int k = 0; k < 400; ++k) longer += "\xc3\xb6";
    stat(longer.substr(0, 9 + 300).c_str(), &st);
    fail(longer);
    fail("x" + longer);
    stat("/usr/none/a.txt", &st);
    stat("/Library/Preferences/none/a.txt", &st);
    stat("/Library/Application Support/none/a.txt", &st);
    fail("the end");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1) return start();
    static char text[65536];
    std::string record = std::string(getenv("TMPDIR")) + "/noted.json";
    setenv("S32_RECORD", record.c_str(), 1);
    unsetenv("S32_RECORD_PID");
    char *arguments[] = {argv[0], (char *)"start", NULL};
    pid_t pid;
    int status = 0;
    if (posix_spawn(&pid, argv[0], NULL, NULL, arguments, environ)) return 1;
    waitpid(pid, &status, 0);
    std::FILE *f = std::fopen(record.c_str(), "r");
    if (!f) return 2;
    size_t size = std::fread(text, 1, sizeof(text) - 1, f);
    std::fclose(f);
    CFStringRef all = CFStringCreateWithBytes(NULL, (const UInt8 *)text, size, kCFStringEncodingUTF8, false);
    std::printf("the record is %s\n", all ? "UTF-8" : "not UTF-8");
    char *notes = std::strstr(text, "\"notes\": ["), *end = notes ? std::strstr(notes, "], \"crash\"") : NULL;
    if (!end) return 3;
    *end = 0;
    for (char *note = notes + 11; note; note = end ? end + 4 : NULL) {
        end = std::strstr(note, "\", \"");
        if (end) *end = 0;
        if (std::strlen(note) < 150) std::printf("%s\n", note);
        else std::printf("%.*s ... %s\n", (int)std::strcspn(note, "\xc3"), note, std::strstr(note, "\\\\xc3") ? "cut inside a character" : "whole");
    }
    return 0;
}
