// A program that catches what goes wrong at its start and ends leaves a record of it.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <vector>

extern "C" char **environ;

namespace engine {
struct Failure {
    int code;
    Failure(int c) : code(c) {}
};
}

struct Missing : std::runtime_error {
    Missing(const std::string &what) : std::runtime_error(what) {}
};

struct Tidy {
    ~Tidy() { std::printf("tidied\n"); }
};

static int step(int k)
{
    Tidy tidy;
    if (k == 0) throw std::runtime_error("no " + std::string("renderer"));
    if (k == 1) throw engine::Failure(7);
    if (k == 2) throw Missing("intro.cmo");
    if (k == 3) throw 5;
    if (k == 5) throw "no sound";
    if (k == 4) return std::vector<int>(3).at(9);
    return 0;
}

static int start()
{
    for (int k = 0; k < 7; ++k) {
        try {
            try {
                step(k);
            } catch (const Missing &) {
                throw;
            }
        } catch (const std::exception &e) {
            std::printf("%d: %s\n", k, k == 4 ? "out of range" : e.what());
        } catch (const engine::Failure &f) {
            std::printf("%d: failure %d\n", k, f.code);
        } catch (const char *text) {
            std::printf("%d: %s\n", k, text);
        } catch (int number) {
            std::printf("%d: number %d\n", k, number);
        }
    }
    return 3;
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
    std::fflush(stdout);
    if (posix_spawn(&pid, argv[0], NULL, NULL, arguments, environ)) return 1;
    waitpid(pid, &status, 0);
    std::printf("ended with %d\n", WEXITSTATUS(status));
    std::FILE *f = std::fopen(record.c_str(), "r");
    if (!f) return 2;
    std::fread(text, 1, sizeof(text) - 1, f);
    std::fclose(f);
    char *notes = std::strstr(text, "\"notes\": ["), *end = notes ? std::strstr(notes, "], \"crash\"") : NULL;
    if (end) *end = 0;
    for (char *note = notes ? std::strtok(notes + 10, "\"") : NULL; note; note = std::strtok(NULL, "\""))
        if (std::strcmp(note, ", ")) std::printf("%s\n", note);
    return 0;
}
