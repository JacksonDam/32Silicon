#include "gl_offscreen.h"
#include <mach/mach.h>

/* Like a game that makes its programs again with each level: a few programs get their text again and again, and all draw each time.
   What was made for the old ones is given back, and each draw still has the right colour; one program stays all the time.
   Apple's OpenGL keeps it all: gl_programs_again.rosetta.expected. */

enum { SIDE = 16, PROGRAMS = 8, ROUNDS = 400, MOST = 40 };

/* what the process takes in all; newer than the SDK */
static int megabytes(void)
{
    enum { VM_INFO = 22, FOOTPRINT = 36 };
    natural_t info[256];
    mach_msg_type_number_t count = 256;
    return task_info(mach_task_self(), VM_INFO, (task_info_t)info, &count) ? -1 : (int)(info[FOOTPRINT + 1] << 12 | info[FOOTPRINT] >> 20);
}

static GLuint names[PROGRAMS + 1];

static void load(int k)
{
    char text[128];
    snprintf(text, sizeof(text), "!!ARBfp1.0\nMOV result.color, {%.8f, %.8f, 1, 1};\nEND\n", (k + 1) * 20 / 255.0, (200 - k * 20) / 255.0);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, names[k]);
    glProgramStringARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)strlen(text), text);
}

static int draw(int k)
{
    unsigned char p[4] = {0};
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, names[k]);
    glClear(GL_COLOR_BUFFER_BIT);
    glRecti(-1, -1, 1, 1);
    glReadPixels(4, 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    return abs(p[0] - (k + 1) * 20) <= 1 && abs(p[1] - (200 - k * 20)) <= 1 && p[2] == 255;
}

static int rounds(int n)
{
    int right = 0;
    for (int r = 0; r < n; ++r) {
        for (int k = 0; k < PROGRAMS; ++k) {
            load(k);
            right += draw(k);
        }
        right += draw(PROGRAMS);
    }
    return right;
}

int main(void)
{
    if (!offscreen_open(SIDE, SIDE, 0, 0)) return 1;
    glGenProgramsARB(PROGRAMS + 1, names);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    load(PROGRAMS);
    printf("first: %d of %d right\n", rounds(20), 20 * (PROGRAMS + 1));
    int before = megabytes();
    printf("then: %d of %d right\n", rounds(ROUNDS), ROUNDS * (PROGRAMS + 1));
    int more = megabytes() - before;
    printf("%s, error %x\n", more < MOST ? "no growth" : "grows", glGetError());
    fprintf(stderr, "%d MB more\n", more);
    offscreen_close();
    return 0;
}
