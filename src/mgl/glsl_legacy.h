#ifndef S32_MGL_GLSL_LEGACY_H
#define S32_MGL_GLSL_LEGACY_H

#include <set>
#include <string>

namespace mgl_glsl {

enum {
    VARYING_FRONT_COLOR = 1 << 0,
    VARYING_BACK_COLOR = 1 << 1,
    VARYING_FRONT_SECONDARY = 1 << 2,
    VARYING_BACK_SECONDARY = 1 << 3,
    VARYING_TEXCOORD = 1 << 4,
    VARYING_FOG = 1 << 5,
};

struct stage_info {
    int version = 0;
    unsigned reads = 0;
    unsigned writes = 0;
};

enum { COLOR_OUTPUT = 1, DATA_OUTPUTS = 2 };

bool legacy_source(const std::string &source, int *version);
stage_info scan(int stage, const std::string &source);
std::string rewrite(int stage, const std::string &source, unsigned extra_outputs, std::set<std::string> *rect = nullptr,
                    unsigned idle_outputs = 0);
std::string start_outputs(const std::string &source);
std::string rename_vulkan_words(const std::string &source); /* for shaders that rewrite is not for */
std::string given_name(const std::string &name); /* what the program calls something that rewrite or rename_vulkan_words renamed */

}

#endif
