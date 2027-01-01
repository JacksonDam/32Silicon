#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>
#include <vector>

static const int SIZE = 56098;

static void say(const char *what, long long n)
{
    printf("%s: %lld\n", what, n);
}

int main()
{
    char path[] = "/tmp/s32 file sizes XXXXXX";
    int fd = mkstemp(path);
    std::string bytes(SIZE, 0);
    for (int i = 0; i < SIZE; ++i) bytes[i] = char(i * 7 ^ 0x5a);
    write(fd, bytes.data(), bytes.size());
    close(fd);
    {
        std::ifstream in(path, std::ios::in | std::ios::binary);
        say("open", in.is_open());
        in.seekg(0, std::ios::end);
        std::streampos end = in.tellg();
        say("end", end);
        in.seekg(0, std::ios::beg);
        say("begin", in.tellg());
        std::vector<char> all(end);
        in.read(&all[0], all.size());
        say("read", in.gcount());
        say("same", std::string(all.begin(), all.end()) == bytes);
        say("good", in.good());
        in.seekg(-10, std::ios::end);
        say("ten before the end", in.tellg());
        in.seekg(std::streampos(1234));
        say("position", in.tellg());
        say("byte", in.get() == (unsigned char)bytes[1234]);
        say("difference", end - in.tellg());
    }
    {
        std::ifstream in(path, std::ios::in | std::ios::binary | std::ios::ate);
        say("at the end", in.tellg());
        std::filebuf *buffer = in.rdbuf();
        say("buffer end", buffer->pubseekoff(0, std::ios::end, std::ios::in));
        say("buffer position", buffer->pubseekpos(100, std::ios::in));
        say("bytes left at least", buffer->in_avail() >= 0);
    }
    {
        std::ifstream in(path);
        std::string all((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        say("iterated", all.size());
        say("after the end", in.tellg());
    }
    {
        std::ifstream in("/tmp/no such s32 file", std::ios::binary);
        say("missing opens", in.is_open());
        in.seekg(0, std::ios::end);
        say("missing end", in.tellg());
    }
    {
        std::fstream both(path, std::ios::in | std::ios::out | std::ios::binary);
        both.seekp(0, std::ios::end);
        both << "more";
        say("written", both.tellp());
        both.flush();
        both.seekg(0, std::ios::end);
        say("longer", both.tellg());
    }
    {
        FILE *f = fopen(path, "rb");
        fseek(f, 0, SEEK_END);
        say("stdio", ftell(f));
        fpos_t pos;
        say("fgetpos", fgetpos(f, &pos) ? -1 : pos);
        rewind(f);
        say("rewound", ftell(f));
        fclose(f);
    }
    unlink(path);
    return 0;
}
