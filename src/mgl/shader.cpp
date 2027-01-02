#define GL_SILENCE_DEPRECATION
#include "shader.h"
#include "glsl_legacy.h"
#include "shader_parts.h"

#include <OpenGL/gl3.h>
#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>
#include <spirv_msl.hpp>

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <CommonCrypto/CommonDigest.h>
#include <dirent.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#include <malloc/malloc.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

using spirv_cross::CompilerMSL;
using spirv_cross::SPIRType;

/* glslang has 16 MB of symbol tables from the first shader on. A while after the last one they go. */
static const int64_t KEPT_FOR = 30 * NSEC_PER_SEC;
static std::mutex using_lock;
static unsigned users, uses;
static bool started, timed;

static void finish_unless_used(void *seen)
{
    std::lock_guard<std::mutex> held(using_lock);
    timed = false;
    if (!started || users) return;
    if (uses == (unsigned)(uintptr_t)seen) {
        glslang::FinalizeProcess();
        started = false;
        malloc_zone_pressure_relief(nullptr, 0);
        return;
    }
    timed = true;
    dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, KEPT_FOR), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0),
                     (void *)(uintptr_t)uses, finish_unless_used);
}

struct Using {
    Using()
    {
        std::lock_guard<std::mutex> held(using_lock);
        if (!started) glslang::InitializeProcess();
        started = true;
        ++users;
    }
    ~Using()
    {
        std::lock_guard<std::mutex> held(using_lock);
        ++uses;
        if (--users || timed) return;
        timed = true;
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, KEPT_FOR), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0),
                         (void *)(uintptr_t)uses, finish_unless_used);
    }
};

static EShLanguage language(int stage)
{
    return stage == MGL_VERTEX ? EShLangVertex : EShLangFragment;
}

static const EShMessages messages = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);

static size_t word_at(const std::string &s, const char *word, size_t from)
{
    const size_t n = strlen(word);
    auto part = [&](size_t at) { return at < s.size() && (isalnum((unsigned char)s[at]) || s[at] == '_'); };
    for (size_t at = s.find(word, from); at != std::string::npos; at = s.find(word, at + 1))
        if (!(at && part(at - 1)) && !part(at + n)) return at;
    return std::string::npos;
}

/* glslang has no subroutines, but the eON games only declare a subroutine type at the top of every shader. */
static void drop_unused_subroutine_types(std::string &text)
{
    std::vector<std::pair<size_t, size_t>> types;
    for (size_t at = word_at(text, "subroutine", 0); at != std::string::npos; at = word_at(text, "subroutine", at + 1)) {
        size_t line = text.rfind('\n', at), first = text.find_first_not_of(" \t", line == std::string::npos ? 0 : line + 1);
        if (text[first] == '#' || text.compare(first, 2, "//") == 0) continue;
        size_t next = text.find_first_not_of(" \t\r\n", at + strlen("subroutine")), end = text.find(';', at);
        if (next == std::string::npos || end == std::string::npos || text[next] == '(' || word_at(text, "uniform", next) == next) return;
        types.push_back({at, end + 1});
    }
    for (const auto &t : types)
        for (size_t k = t.first; k < t.second; ++k)
            if (text[k] != '\n') text[k] = ' ';
}

static std::string prepared(int stage, const char *source, unsigned extra, std::set<std::string> *rect = nullptr, unsigned idle = 0)
{
    std::string text = source;
    drop_unused_subroutine_types(text);
    if (mgl_glsl::legacy_source(text, nullptr)) return mgl_glsl::rewrite(stage, text, extra, rect, idle);
    text = mgl_glsl::rename_vulkan_words(text);
    size_t at = text.find("#version");
    if (at == std::string::npos) return "#version 150\n" + text;
    int version = atoi(text.c_str() + at + 8);
    if (version < 140) {
        size_t end = text.find('\n', at);
        text.replace(at, end == std::string::npos ? std::string::npos : end - at, "#version 140");
    }
    return text;
}

static void configure(glslang::TShader &shader, EShLanguage stage)
{
    shader.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_1);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_3);
    shader.setEnvInputVulkanRulesRelaxed();
    shader.setGlobalUniformBlockName("gl_DefaultUniformBlock");
    shader.setAutoMapLocations(true);
    shader.setAutoMapBindings(true);
}

static char *copy(const std::string &s)
{
    return strdup(s.c_str());
}

/* The limits that shaders see with Apple's compiler. */
static const TBuiltInResource *limits()
{
    static const TBuiltInResource ours = [] {
        TBuiltInResource r = *GetDefaultResources();
        r.maxLights = r.maxTextureUnits = r.maxTextureCoords = r.maxDrawBuffers = 8;
        r.maxVertexAttribs = r.maxTextureImageUnits = r.maxVertexTextureImageUnits = 16;
        r.maxVaryingFloats = r.maxVaryingComponents = 128;
        return r;
    }();
    return &ours;
}

static std::string preprocessed(glslang::TShader &shader, const std::string &text, EShMessages wanted)
{
    const char *strings[1] = {text.c_str()};
    std::string out;
    glslang::TShader::ForbidIncluder includes;
    shader.setStrings(strings, 1);
    return shader.preprocess(limits(), 110, ENoProfile, false, false, wanted, &out, includes) ? out : text;
}

static std::unique_ptr<glslang::TShader> parsed(int stage, std::string &text, bool *ok)
{
    for (bool again = false;; again = true) {
        std::unique_ptr<glslang::TShader> shader(new glslang::TShader(language(stage)));
        const char *strings[1] = {text.c_str()};
        shader->setStrings(strings, 1);
        configure(*shader, language(stage));
        *ok = shader->parse(limits(), 150, ENoProfile, false, false, messages);
        if (*ok || again || !strstr(shader->getInfoLog(), "'out' :  cannot initialize")) return shader;
        glslang::TShader plain(language(stage));
        configure(plain, language(stage));
        text = mgl_glsl::start_outputs(preprocessed(plain, text, messages));
    }
}

static int compile_check_uncached(int stage, const char *source, char **log)
{
    Using glslang_now;
    std::string text = prepared(stage, source, 0);
    bool ok = false;
    std::unique_ptr<glslang::TShader> shader = parsed(stage, text, &ok);
    if (log) *log = copy(shader->getInfoLog());
    return ok;
}

static unsigned written_outputs(const std::vector<uint32_t> &words)
{
    std::map<uint32_t, std::string> names;
    std::map<uint32_t, uint32_t> base;
    std::map<uint32_t, bool> constants;
    std::map<uint32_t, std::vector<uint32_t>> next, stores;
    uint32_t function = 0, block = 0, start = 0;
    for (size_t at = 5; at < words.size(); at += words[at] >> 16) {
        const uint32_t *w = &words[at];
        const uint32_t n = w[0] >> 16;
        if (!n || at + n > words.size()) break;
        switch (w[0] & 0xffff) {
        case spv::OpName: names[w[1]] = std::string((const char *)(w + 2), strnlen((const char *)(w + 2), 4 * (n - 2))); break;
        case spv::OpConstantTrue: constants[w[2]] = true; break;
        case spv::OpConstantFalse: constants[w[2]] = false; break;
        case spv::OpFunction:
            function = w[2];
            block = 0;
            if (names[function] == "mgl_user_main(") start = function;
            break;
        case spv::OpLabel:
            if (!block) next[function].push_back(w[1]);
            block = w[1];
            break;
        case spv::OpInBoundsAccessChain:
        case spv::OpAccessChain: base[w[2]] = w[3]; break;
        case spv::OpStore:
        case spv::OpCopyMemory: stores[block].push_back(w[1]); break;
        case spv::OpFunctionCall:
            next[block].push_back(w[3]);
            stores[block].insert(stores[block].end(), w + 4, w + n);
            break;
        case spv::OpBranch: next[block].push_back(w[1]); break;
        case spv::OpBranchConditional: {
            auto known = constants.find(w[1]);
            if (known == constants.end() || known->second) next[block].push_back(w[2]);
            if (known == constants.end() || !known->second) next[block].push_back(w[3]);
            break;
        }
        case spv::OpSwitch:
            for (uint32_t k = 2; k < n; k += 2) next[block].push_back(w[k]);
            break;
        }
    }
    unsigned written = 0;
    std::set<uint32_t> seen = {start};
    for (std::vector<uint32_t> todo = {start}; !todo.empty();) {
        uint32_t id = todo.back();
        todo.pop_back();
        for (uint32_t p : stores[id]) {
            for (auto b = base.find(p); b != base.end(); b = base.find(p)) p = b->second;
            const std::string &name = names[p];
            if (name == "mgl_FragColor") written |= mgl_glsl::COLOR_OUTPUT;
            else if (!name.compare(0, strlen("mgl_FragData"), "mgl_FragData")) written |= mgl_glsl::DATA_OUTPUTS;
        }
        for (uint32_t to : next[id])
            if (seen.insert(to).second) todo.push_back(to);
    }
    return written;
}

/* The elements that a shader writes of each output, as bits; an output that is no array has one. */
static std::map<uint32_t, uint32_t> written_elements(const std::vector<uint32_t> &words)
{
    std::map<uint32_t, uint32_t> written, constants, length, pointed, variable;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> parts;
    auto all = [&](uint32_t output) { return length[output] >= 32 ? ~0u : (1u << length[output]) - 1; };
    auto write = [&](uint32_t id) {
        auto part = parts.find(id);
        if (part != parts.end()) written[part->second.first] |= part->second.second;
        else if (variable.count(id)) written[id] |= all(id);
    };
    for (size_t at = 5; at < words.size(); at += words[at] >> 16) {
        const uint32_t *w = &words[at];
        const uint32_t n = w[0] >> 16;
        if (!n || at + n > words.size()) break;
        switch (w[0] & 0xffff) {
        case spv::OpConstant: constants[w[2]] = w[3]; break;
        case spv::OpTypeArray: length[w[1]] = constants[w[3]]; break;
        case spv::OpTypePointer: pointed[w[1]] = w[3]; break;
        case spv::OpVariable: {
            if (w[3] != spv::StorageClassOutput) break;
            auto array = length.find(pointed[w[1]]);
            variable[w[2]] = array != length.end();
            length[w[2]] = array != length.end() ? array->second : 1;
            written[w[2]] = 0;
            break;
        }
        case spv::OpInBoundsAccessChain:
        case spv::OpAccessChain: {
            auto part = parts.find(w[3]);
            if (part != parts.end()) {
                parts[w[2]] = part->second;
            } else if (variable.count(w[3])) {
                auto index = constants.find(w[4]);
                const bool known = variable[w[3]] && index != constants.end() && index->second < 32;
                parts[w[2]] = {w[3], known ? 1u << index->second : all(w[3])};
            }
            break;
        }
        case spv::OpStore:
        case spv::OpCopyMemory: write(w[1]); break;
        case spv::OpFunctionCall:
            for (uint32_t k = 4; k < n; ++k) write(w[k]);
            break;
        case spv::OpExtInst:
            for (uint32_t k = 5; k < n; ++k) write(w[k]);
            break;
        }
    }
    return written;
}

/* A shader may name both gl_FragColor and gl_FragData, as long as it writes only one of them. */
static bool one_output(const char *source, unsigned *idle)
{
    if (!strstr(source, "gl_FragColor") || !strstr(source, "gl_FragData") || !mgl_glsl::legacy_source(source, nullptr)) return true;
    std::string text = prepared(MGL_FRAGMENT, source, 0);
    const char *strings[1] = {text.c_str()};
    glslang::TShader shader(EShLangFragment);
    glslang::TProgram program;
    shader.setStrings(strings, 1);
    configure(shader, EShLangFragment);
    if (!shader.parse(limits(), 150, ENoProfile, false, false, messages)) return true;
    program.addShader(&shader);
    if (!program.link(messages) || !program.mapIO()) return true;
    std::vector<uint32_t> spirv;
    glslang::SpvOptions options;
    options.disableOptimizer = true;
    glslang::GlslangToSpv(*program.getIntermediate(EShLangFragment), spirv, &options);
    unsigned written = written_outputs(spirv);
    *idle = written & mgl_glsl::COLOR_OUTPUT ? mgl_glsl::DATA_OUTPUTS : mgl_glsl::COLOR_OUTPUT;
    return written != (mgl_glsl::COLOR_OUTPUT | mgl_glsl::DATA_OUTPUTS);
}

static unsigned scalar_type(const SPIRType &t)
{
    static const unsigned floats[4][4] = {
        {GL_FLOAT, GL_FLOAT_VEC2, GL_FLOAT_VEC3, GL_FLOAT_VEC4},
        {0, GL_FLOAT_MAT2, GL_FLOAT_MAT3x2, GL_FLOAT_MAT4x2},
        {0, GL_FLOAT_MAT2x3, GL_FLOAT_MAT3, GL_FLOAT_MAT4x3},
        {0, GL_FLOAT_MAT2x4, GL_FLOAT_MAT3x4, GL_FLOAT_MAT4},
    };
    unsigned n = t.vecsize ? t.vecsize - 1 : 0, cols = t.columns ? t.columns - 1 : 0;
    if (n > 3 || cols > 3) return 0;
    switch (t.basetype) {
    case SPIRType::Float:
        if (cols) return floats[n][cols];
        return floats[0][n];
    case SPIRType::Int: {
        static const unsigned v[4] = {GL_INT, GL_INT_VEC2, GL_INT_VEC3, GL_INT_VEC4};
        return v[n];
    }
    case SPIRType::UInt: {
        static const unsigned v[4] = {GL_UNSIGNED_INT, GL_UNSIGNED_INT_VEC2, GL_UNSIGNED_INT_VEC3, GL_UNSIGNED_INT_VEC4};
        return v[n];
    }
    case SPIRType::Boolean: {
        static const unsigned v[4] = {GL_BOOL, GL_BOOL_VEC2, GL_BOOL_VEC3, GL_BOOL_VEC4};
        return v[n];
    }
    default:
        return 0;
    }
}

static unsigned pick(unsigned a, unsigned b, unsigned c, int kind)
{
    return kind == 1 ? b : kind == 2 ? c : a;
}

static unsigned sampler_type(CompilerMSL &c, const SPIRType &t, unsigned *target, int *shadow)
{
    const auto &image = t.image;
    SPIRType::BaseType component = c.get_type(image.type).basetype;
    int kind = component == SPIRType::Int ? 1 : component == SPIRType::UInt ? 2 : 0;
    *shadow = image.depth ? 1 : 0;
    switch (image.dim) {
    case spv::Dim1D:
        *target = image.arrayed ? GL_TEXTURE_1D_ARRAY : GL_TEXTURE_1D;
        if (image.depth) return image.arrayed ? GL_SAMPLER_1D_ARRAY_SHADOW : GL_SAMPLER_1D_SHADOW;
        return image.arrayed ? pick(GL_SAMPLER_1D_ARRAY, GL_INT_SAMPLER_1D_ARRAY, GL_UNSIGNED_INT_SAMPLER_1D_ARRAY, kind)
                             : pick(GL_SAMPLER_1D, GL_INT_SAMPLER_1D, GL_UNSIGNED_INT_SAMPLER_1D, kind);
    case spv::Dim2D:
        if (image.ms) {
            *target = image.arrayed ? GL_TEXTURE_2D_MULTISAMPLE_ARRAY : GL_TEXTURE_2D_MULTISAMPLE;
            return image.arrayed ? GL_SAMPLER_2D_MULTISAMPLE_ARRAY : GL_SAMPLER_2D_MULTISAMPLE;
        }
        *target = image.arrayed ? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
        if (image.depth) return image.arrayed ? GL_SAMPLER_2D_ARRAY_SHADOW : GL_SAMPLER_2D_SHADOW;
        return image.arrayed ? pick(GL_SAMPLER_2D_ARRAY, GL_INT_SAMPLER_2D_ARRAY, GL_UNSIGNED_INT_SAMPLER_2D_ARRAY, kind)
                             : pick(GL_SAMPLER_2D, GL_INT_SAMPLER_2D, GL_UNSIGNED_INT_SAMPLER_2D, kind);
    case spv::Dim3D:
        *target = GL_TEXTURE_3D;
        return pick(GL_SAMPLER_3D, GL_INT_SAMPLER_3D, GL_UNSIGNED_INT_SAMPLER_3D, kind);
    case spv::DimCube:
        *target = GL_TEXTURE_CUBE_MAP;
        if (image.depth) return GL_SAMPLER_CUBE_SHADOW;
        return pick(GL_SAMPLER_CUBE, GL_INT_SAMPLER_CUBE, GL_UNSIGNED_INT_SAMPLER_CUBE, kind);
    case spv::DimRect:
        *target = GL_TEXTURE_RECTANGLE;
        if (image.depth) return GL_SAMPLER_2D_RECT_SHADOW;
        return pick(GL_SAMPLER_2D_RECT, GL_INT_SAMPLER_2D_RECT, GL_UNSIGNED_INT_SAMPLER_2D_RECT, kind);
    case spv::DimBuffer:
        *target = GL_TEXTURE_BUFFER;
        return pick(GL_SAMPLER_BUFFER, GL_INT_SAMPLER_BUFFER, GL_UNSIGNED_INT_SAMPLER_BUFFER, kind);
    default:
        *target = GL_TEXTURE_2D;
        return GL_SAMPLER_2D;
    }
}

struct uniform_entry {
    unsigned type = 0;
    int array = 1, stride = 0, matrix_stride = 0;
    int offset[MGL_STAGES] = {-1, -1};
    int slot = -1;
    int used[MGL_STAGES] = {0, 0};
    unsigned target = 0;
    int shadow = 0, sampled = 0, bindable = 0;
};

struct linker {
    std::vector<std::string> uniform_order;
    std::map<std::string, uniform_entry> uniforms;
    std::vector<std::string> block_order;
    std::map<std::string, std::pair<int, std::array<int, MGL_STAGES>>> blocks;
    std::set<std::string> bools;
    int bindable = 0;

    uniform_entry &uniform(const std::string &name)
    {
        auto it = uniforms.find(name);
        if (it == uniforms.end()) {
            uniform_order.push_back(name);
            return uniforms[name];
        }
        return it->second;
    }

    void members(CompilerMSL &c, int stage, const SPIRType &type, const std::string &prefix, int base,
                 const std::set<uint32_t> *read = NULL)
    {
        for (uint32_t i = 0; i < type.member_types.size(); ++i) {
            if (read && !read->count(i)) continue;
            const SPIRType &m = c.get_type(type.member_types[i]);
            std::string name = prefix + c.get_member_name(type.self, i);
            int offset = base + (int)c.type_struct_member_offset(type, i);
            int count = m.array.empty() ? 1 : (int)m.array[0];
            int stride = m.array.empty() ? 0 : (int)c.type_struct_member_array_stride(type, i);
            if (m.basetype == SPIRType::Struct) {
                const SPIRType &inner = c.get_type(m.self);
                if (m.array.empty()) {
                    members(c, stage, inner, name + ".", offset);
                } else {
                    for (int k = 0; k < count; ++k)
                        members(c, stage, inner, name + "[" + std::to_string(k) + "].", offset + k * stride);
                }
                continue;
            }
            uniform_entry &u = uniform(name);
            u.type = scalar_type(m);
            if (m.basetype == SPIRType::UInt && m.columns <= 1 && bools.count(name)) {
                static const unsigned types[4] = {GL_BOOL, GL_BOOL_VEC2, GL_BOOL_VEC3, GL_BOOL_VEC4};
                u.type = types[(m.vecsize - 1) & 3];
            }
            u.array = count;
            u.stride = stride;
            u.matrix_stride = m.columns > 1 ? (int)c.type_struct_member_matrix_stride(type, i) : 0;
            u.offset[stage] = offset;
            u.used[stage] = 1;
            u.bindable = bindable;
        }
    }
};

static bool is_bindable(const std::string &name) { return name.compare(0, strlen("mgl_Bindable_"), "mgl_Bindable_") == 0; }

static std::string block_name(CompilerMSL &c, const spirv_cross::Resource &r)
{
    std::string name = c.get_name(r.base_type_id);
    if (name.empty()) name = r.name;
    return name;
}

/* Attributes that are only declared are not there for the program: they have no place, and an array in it points anywhere. */
static void drop_idle_attributes(const CompilerMSL &c, spirv_cross::ShaderResources &res)
{
    auto active = c.get_active_interface_variables();
    auto &inputs = res.stage_inputs;
    for (size_t k = inputs.size(); k-- > 0;)
        if (!active.count(inputs[k].id)) inputs.erase(inputs.begin() + (ptrdiff_t)k);
}

/* Uniforms that the shader never reads are not active: they have no name and no place for the program, and take no buffer
   and no texture unit. */
static void drop_idle_uniforms(CompilerMSL &c, spirv_cross::ShaderResources &res)
{
    auto active = c.get_active_interface_variables(), kept = active;
    auto &blocks = res.uniform_buffers;
    auto &images = res.sampled_images;
    size_t before = blocks.size() + images.size();
    for (size_t k = blocks.size(); k-- > 0;)
        if (is_bindable(block_name(c, blocks[k])) && !active.count(blocks[k].id)) blocks.erase(blocks.begin() + (ptrdiff_t)k);
    for (size_t k = images.size(); k-- > 0;)
        if (!active.count(images[k].id)) images.erase(images.begin() + (ptrdiff_t)k);
    if (blocks.size() + images.size() == before) return;
    for (const auto *list : {&res.uniform_buffers, &res.stage_inputs, &res.stage_outputs, &res.sampled_images})
        for (const auto &r : *list) kept.insert(r.id);
    for (const auto *list : {&res.builtin_inputs, &res.builtin_outputs})
        for (const auto &r : *list) kept.insert(r.resource.id);
    c.set_enabled_interface_variables(std::move(kept));
}

static int explicit_location(const std::string &s, const char *keyword, const std::string &name)
{
    const size_t n = s.size(), kl = strlen(keyword);
    for (size_t at = s.find("layout"); at != std::string::npos; at = s.find("layout", at + 1)) {
        size_t p = at + 6;
        auto space = [&] {
            size_t b = p;
            while (p < n && isspace((unsigned char)s[p])) ++p;
            return p > b;
        };
        auto word = [&] {
            size_t b = p;
            while (p < n && (isalnum((unsigned char)s[p]) || s[p] == '_')) ++p;
            return p - b;
        };
        space();
        if (p >= n || s[p] != '(') continue;
        ++p;
        space();
        if (s.compare(p, 8, "location") != 0) continue;
        p += 8;
        space();
        if (p >= n || s[p] != '=') continue;
        ++p;
        space();
        size_t digits = p;
        while (p < n && isdigit((unsigned char)s[p])) ++p;
        if (p == digits) continue;
        int location = atoi(s.c_str() + digits);
        space();
        if (p >= n || s[p] != ')') continue;
        ++p;
        space();
        if (s.compare(p, kl, keyword) != 0) continue;
        p += kl;
        if (!space()) continue;
        for (int words = 1;; ++words) {
            size_t begin = p, length = word();
            if (!length) break;
            int separated = space();
            if (p < n && (s[p] == ';' || s[p] == '[')) {
                if (words >= 2 && s.compare(begin, length, name) == 0 && length == name.size()) return location;
                break;
            }
            if (!separated) break;
        }
    }
    return -1;
}

static size_t word_at(const std::string &s, const std::string &word)
{
    auto letter = [&](size_t k) { return k < s.size() && (isalnum((unsigned char)s[k]) || s[k] == '_'); };
    size_t at = s.find(word);
    while (at != std::string::npos && ((at && letter(at - 1)) || letter(at + word.size()))) at = s.find(word, at + 1);
    return at;
}

static int location_count(CompilerMSL &c, const SPIRType &t)
{
    int n = t.columns > 1 ? (int)t.columns : 1;
    for (uint32_t a : t.array) n *= (int)a;
    if (t.basetype == SPIRType::Struct) {
        int total = 0;
        for (uint32_t m : t.member_types) total += location_count(c, c.get_type(m));
        n = total * (t.array.empty() ? 1 : (int)t.array[0]);
    }
    return n;
}

/* Stages of different programs, and those the cache keeps from another run, meet by the names of their varyings. Programs may
   use one name for different types, so the room it takes is part of it; arrays can differ in length between stages. */
struct varying_names {
    struct range {
        int first, count;
    };
    std::map<std::string, range> known;
    int next = 64;

    int location(const std::string &variable, int count, bool array)
    {
        const std::string name = variable + "_" + (array ? "n" : std::to_string(count));
        if (array) count *= 32;
        if (count < 1) count = 1;
        auto it = known.find(name);
        if (it != known.end()) return it->second.first;
        known[name] = {next, count};
        next += count;
        return next - count;
    }

    std::string applied(const std::string &msl) const
    {
        static const std::string from = "user(locn";
        std::string out;
        size_t done = 0;
        for (size_t at; (at = msl.find(from, done)) != std::string::npos;) {
            size_t digits = at + from.size(), end = digits;
            while (end < msl.size() && isdigit((unsigned char)msl[end])) ++end;
            int number = atoi(msl.c_str() + digits);
            out.append(msl, done, at - done);
            done = end;
            auto it = known.begin();
            while (it != known.end() && (number < it->second.first || number >= it->second.first + it->second.count)) ++it;
            if (it == known.end()) out.append(msl, at, end - at);
            else out += "user(" + it->first + "_" + std::to_string(number - it->second.first);
        }
        return out.append(msl, done, std::string::npos);
    }
};

static int legacy_location(const std::string &name, const char *prefix, int base)
{
    size_t n = strlen(prefix);
    if (name.compare(0, n, prefix) || name.size() == n || !isdigit((unsigned char)name[n])) return -1;
    return base + atoi(name.c_str() + n);
}

static int legacy_attribute(const std::string &name)
{
    if (name == "mgl_Vertex") return 0;
    if (name == "mgl_Normal") return 2;
    if (name == "mgl_Color") return 3;
    if (name == "mgl_SecondaryColor") return 4;
    if (name == "mgl_FogCoord") return 5;
    int k = legacy_location(name, "mgl_MultiTexCoord", 8);
    return k >= 0 ? k : legacy_location(name, "mgl_Attrib", 0);
}

static unsigned attribute_kind(const SPIRType &t)
{
    if (t.basetype == SPIRType::Int) return GL_INT;
    if (t.basetype == SPIRType::UInt) return GL_UNSIGNED_INT;
    return GL_FLOAT;
}

/* SPIRV-Cross pads the elements of arrays also where there is nothing to pad, and Metal refuses arrays of no length. */
static std::string without_empty_padding(std::string msl)
{
    static const std::string from = "template <typename T, int stride>\nstruct spvPaddedArrayElement {";
    size_t at = msl.find(from), end = at == std::string::npos ? at : msl.find('\n', at + from.size());
    if (end == std::string::npos) return msl;
    msl.insert(end, "\ntemplate <typename T, int stride>\nstruct spvPaddedArrayElement<T, stride, false> { T data; };");
    msl.replace(at, strlen("template <typename T, int stride>"), "template <typename T, int stride, bool pad = (stride > int(sizeof(T)))>");
    return msl;
}

/* OpenGL keeps what is compared with a depth of 16 or 24 bits between 0 and 1; Metal compares with the number as it is. */
static std::string clamped_references(std::string msl)
{
    bool any = false;
    for (const char *call : {".sample_compare(", ".gather_compare("})
        for (size_t at = 0; (at = msl.find(call, at)) != std::string::npos;) {
            std::vector<std::pair<size_t, size_t>> args;
            size_t begin = at + strlen(call), k = begin;
            int depth = 0;
            for (; k < msl.size(); ++k) {
                char ch = msl[k];
                if ((ch == ',' && !depth) || (ch == ')' && !depth)) {
                    args.push_back({begin, k - begin});
                    begin = k + 1;
                    if (ch == ')') break;
                }
                depth += (ch == '(' || ch == '[' || ch == '{') - (ch == ')' || ch == ']' || ch == '}');
            }
            at += strlen(call);
            size_t which = args.size() > 3 && !msl.compare(args[2].first, 6, " uint(") ? 3 : 2;
            if (args.size() <= which || msl.compare(at, args[which].first + args[which].second - at, "params...") == 0) continue;
            msl.insert(args[which].first + args[which].second, ")");
            msl.insert(args[which].first, " mgl_ref(");
            any = true;
        }
    static const std::string names = "using namespace metal;\n";
    size_t at = any ? msl.find(names) : std::string::npos;
    if (at != std::string::npos) msl.insert(at + names.size(), "\nstatic inline float mgl_ref(float d) { return saturate(d); }\n");
    return msl;
}

/* Frames are stored bottom row first, so Metal counts the rows of a point from below. */
static std::string upright_points(std::string msl)
{
    static const std::string from = "float2 gl_PointCoord [[point_coord]]";
    size_t at = msl.find(from), open = at == std::string::npos ? at : msl.find('{', at);
    if (open == std::string::npos) return msl;
    msl.insert(open + 1, "\n    float2 gl_PointCoord = float2(mgl_upward.x, 1.0 - mgl_upward.y);");
    msl.replace(at, from.size(), "float2 mgl_upward [[point_coord]]");
    return msl;
}

/* Turns the output declared at AT into a variable of the function. */
static bool idle_output(std::string &msl, size_t at, const std::string &variable)
{
    static const std::string open = "main0_out out = {};";
    if (msl.find(open) == std::string::npos) return false;
    const size_t line = msl.rfind('\n', at) + 1, end = msl.find('\n', at);
    const std::string decl = msl.substr(line, at - line);
    const size_t name_at = decl.find_last_of(" \t");
    const std::string from = "out." + decl.substr(name_at + 1);
    msl.erase(line, end + 1 - line);
    for (size_t k = msl.find(from); k != std::string::npos; k = msl.find(from, k + 1)) {
        const char next = k + from.size() < msl.size() ? msl[k + from.size()] : ' ';
        if (isalnum((unsigned char)next) || next == '_') continue;
        msl.replace(k, from.size(), variable);
    }
    msl.insert(msl.find(open) + open.size(), "\n" + decl.substr(0, name_at) + " " + variable + " = {};");
    return true;
}

static std::string without_depth_output(std::string msl)
{
    size_t at = msl.find(" [[depth(");
    return at != std::string::npos && idle_output(msl, at, "mgl_depth_sink") ? msl : "";
}

/* A program may declare more than the eight outputs that Metal has, and those it never writes leave their picture alone. */
static std::string used_outputs(std::string msl, const std::set<std::string> &idle)
{
    const size_t first = msl.find("struct main0_out"), last = first == std::string::npos ? first : msl.find("};", first);
    if (last == std::string::npos) return msl;
    int kept = 0;
    std::vector<size_t> drop;
    for (size_t at = msl.find(" [[", first); at < last; at = msl.find(" [[", at + 1)) {
        const size_t name = msl.find_last_of(" \t", at - 1) + 1;
        const bool color = !msl.compare(at, strlen(" [[color("), " [[color(");
        if (color && (atoi(msl.c_str() + at + strlen(" [[color(")) >= 8 || idle.count(msl.substr(name, at - name)))) drop.push_back(at);
        else ++kept;
    }
    for (size_t k = drop.size(); k-- > (kept ? 0 : 1);) idle_output(msl, drop[k], "mgl_idle" + std::to_string(k));
    return msl;
}

static std::string broadcast_output(const std::string &msl, unsigned mask)
{
    size_t at = msl.find(" [[color(0)]];");
    if (at == std::string::npos) return "";
    size_t line = msl.rfind('\n', at) + 1, end = msl.find('\n', at);
    std::string decl = msl.substr(line, at - line);
    size_t name_at = decl.find_last_of(" \t");
    std::string name = decl.substr(name_at + 1), type = decl.substr(0, name_at);
    std::string fields, copies;
    for (int k = 1; k < 8; ++k) {
        if (!(mask & (1u << k))) continue;
        fields += type + " mgl_broadcast" + std::to_string(k) + " [[color(" + std::to_string(k) + ")]];\n";
        copies += "out.mgl_broadcast" + std::to_string(k) + " = out." + name + "; ";
    }
    std::string out = msl.substr(0, end + 1) + fields + msl.substr(end + 1);
    const std::string ret = "return out;";
    int found = 0;
    for (size_t k = out.find(ret); k != std::string::npos; k = out.find(ret, k + copies.size() + ret.size() + 4)) {
        out.replace(k, ret.size(), "{ " + copies + ret + " }");
        found = 1;
    }
    return found ? out : "";
}

extern "C" char *mgl_sl_broadcast(const char *msl, unsigned mask)
{
    std::string out = msl ? broadcast_output(msl, mask) : "";
    return out.empty() ? nullptr : copy(out);
}

/* Names that GLSL leaves to programs and that mean something in Metal's language, a C++: its words, its types, and the
   functions that the translation calls. */
static const std::set<std::string> metal_names = {
    "alignas", "alignof", "and", "and_eq", "asm", "auto", "bitand", "bitor", "catch", "char", "char16_t", "char32_t", "class",
    "compl", "concept", "const_cast", "constexpr", "decltype", "delete", "dynamic_cast", "enum", "explicit", "export", "extern",
    "friend", "goto", "inline", "mutable", "namespace", "new", "noexcept", "not", "not_eq", "nullptr", "operator", "or", "or_eq",
    "private", "protected", "public", "register", "reinterpret_cast", "requires", "restrict", "short", "signed", "sizeof", "static",
    "static_assert", "static_cast", "template", "this", "thread_local", "throw", "try", "typedef", "typeid", "typename", "typeof",
    "union", "unsigned", "using", "virtual", "volatile", "wchar_t", "xor", "xor_eq",
    "threadgroup_imageblock", "ray_data", "object_data", "half", "bfloat", "uchar", "ushort", "ulong", "long", "array", "packed_float3",
    "access", "sampler", "depth2d", "depth2d_array", "depthcube", "texture1d", "texture1d_array", "texture2d", "texture2d_array",
    "texture3d", "texturecube", "texture_buffer",
    "all", "any", "as_type", "atan2", "dfdx", "dfdy", "discard_fragment", "fast", "fmod", "powr", "precise", "rint", "rsqrt", "select",
};

static bool means_something_in_metal(const std::string &name)
{
    if (metal_names.count(name)) return true;
    size_t n = name.find_last_not_of("0123456789x");
    if (n == std::string::npos || n + 1 == name.size()) return false;
    const std::string type = name.substr(0, n + 1);
    return type == "float" || type == "half" || type == "int" || type == "uint" || type == "bool" || type == "short" || type == "ushort" ||
           type == "char" || type == "uchar";
}

struct translator : CompilerMSL {
    using CompilerMSL::CompilerMSL;

    /* Functions and structures stand beside all of Metal's library, in which no name but those of macros has a capital. */
    void rename_for_metal()
    {
        auto beside = [](const std::string &n) {
            const std::string word = n.substr(0, n.find('('));
            return !word.empty() && word.compare(0, 4, "mgl_") && word.compare(0, 3, "gl_") &&
                   (std::none_of(word.begin(), word.end(), isupper) || std::none_of(word.begin(), word.end(), islower));
        };
        std::vector<std::pair<uint32_t, std::string>> names;
        std::vector<std::pair<uint32_t, uint32_t>> members;
        ir.for_each_typed_id<spirv_cross::SPIRFunction>([&](uint32_t id, const spirv_cross::SPIRFunction &) {
            if (id != ir.default_entry_point && beside(get_name(id))) names.push_back({id, get_name(id)});
        });
        ir.for_each_typed_id<SPIRType>([&](uint32_t id, const SPIRType &t) {
            if (t.basetype != SPIRType::Struct) return;
            if (beside(get_name(id))) names.push_back({id, get_name(id)});
            for (uint32_t k = 0; k < t.member_types.size(); ++k)
                if (means_something_in_metal(get_member_name(id, k))) members.push_back({id, k});
        });
        ir.for_each_typed_id<spirv_cross::SPIRVariable>([&](uint32_t id, const spirv_cross::SPIRVariable &) {
            if (means_something_in_metal(get_name(id))) names.push_back({id, get_name(id)});
        });
        for (const auto &n : names) set_name(n.first, n.second.substr(0, n.second.find('(')) + "_mgl");
        for (const auto &m : members) set_member_name(m.first, m.second, get_member_name(m.first, m.second) + "_mgl");
    }
};

static int link_uncached(const char *const sources[MGL_STAGES], const struct mgl_sl_binding *attributes,
                         int nattributes, const struct mgl_sl_binding *outputs, int noutputs,
                         struct mgl_sl_program *out)
{
    Using glslang_now;
    memset(out, 0, sizeof(*out));
    for (int s = 0; s < MGL_STAGES; ++s) out->default_index[s] = -1;
    std::string text[MGL_STAGES];
    std::unique_ptr<glslang::TShader> shaders[MGL_STAGES];
    glslang::TProgram program;
    std::string log;
    unsigned extra = 0, idle = 0;
    std::set<std::string> rect;
    if (sources[MGL_FRAGMENT] && !one_output(sources[MGL_FRAGMENT], &idle)) {
        out->log = copy("ERROR: Cannot mix builtin fragment outputs 'gl_FragColor' and 'gl_FragData'.\n");
        return 0;
    }
    if (sources[MGL_VERTEX] && sources[MGL_FRAGMENT] && mgl_glsl::legacy_source(sources[MGL_VERTEX], nullptr) &&
        mgl_glsl::legacy_source(sources[MGL_FRAGMENT], nullptr))
        extra = mgl_glsl::scan(MGL_FRAGMENT, sources[MGL_FRAGMENT]).reads & ~mgl_glsl::scan(MGL_VERTEX, sources[MGL_VERTEX]).writes;
    for (int s = 0; s < MGL_STAGES; ++s) {
        if (!sources[s]) continue;
        text[s] = prepared(s, sources[s], s == MGL_VERTEX ? extra : 0, &rect, s == MGL_FRAGMENT ? idle : 0);
        bool ok = false;
        shaders[s] = parsed(s, text[s], &ok);
        if (!ok) {
            out->log = copy(shaders[s]->getInfoLog());
            return 0;
        }
        program.addShader(shaders[s].get());
    }
    if (!program.link(messages) || !program.mapIO()) {
        out->log = copy(program.getInfoLog());
        return 0;
    }

    std::unique_ptr<translator> comp[MGL_STAGES];
    std::map<uint32_t, uint32_t> written;
    try {
        for (int s = 0; s < MGL_STAGES; ++s) {
            if (!shaders[s]) continue;
            std::vector<uint32_t> spirv;
            glslang::SpvOptions options;
            options.disableOptimizer = true;
            glslang::GlslangToSpv(*program.getIntermediate(language(s)), spirv, &options);
            if (s == MGL_FRAGMENT) written = written_elements(spirv);
            comp[s].reset(new translator(std::move(spirv)));
        }

        linker link;
        varying_names varyings;
        if (program.buildReflection(EShReflectionAllBlockVariables))
            for (int k = 0; k < program.getNumUniformVariables(); ++k) {
                const glslang::TObjectReflection &u = program.getUniform(k);
                std::string name = u.name;
                if (u.glDefineType != GL_BOOL && (u.glDefineType < GL_BOOL_VEC2 || u.glDefineType > GL_BOOL_VEC4)) continue;
                if (name.size() > 3 && !name.compare(name.size() - 3, 3, "[0]")) name.resize(name.size() - 3);
                link.bools.insert(name);
            }
        spirv_cross::ShaderResources res[MGL_STAGES];
        for (int s = 0; s < MGL_STAGES; ++s) {
            if (!comp[s]) continue;
            CompilerMSL &c = *comp[s];
            res[s] = c.get_shader_resources();
            if (s == MGL_VERTEX) drop_idle_attributes(c, res[s]);
            drop_idle_uniforms(c, res[s]);
        }
        for (int pass = 0; pass < 2 * MGL_STAGES; ++pass) {
            int s = pass % MGL_STAGES;
            if (!comp[s]) continue;
            CompilerMSL &c = *comp[s];
            for (auto &r : res[s].uniform_buffers) {
                std::string name = block_name(c, r);
                if (name == "gl_DefaultUniformBlock" || is_bindable(name) != (pass >= MGL_STAGES)) continue;
                auto it = link.blocks.find(name);
                if (it == link.blocks.end()) {
                    link.block_order.push_back(name);
                    std::array<int, MGL_STAGES> used = {0, 0};
                    link.blocks[name] = {(int)c.get_declared_struct_size(c.get_type(r.base_type_id)), used};
                }
                link.blocks[name].second[s] = 1;
            }
        }
        int nblocks = (int)link.block_order.size(), bindables[MGL_STAGES] = {0, 0}, vertex_blocks = 0;
        for (int k = 0; k < nblocks; ++k) {
            const std::string &name = link.block_order[k];
            auto &b = link.blocks[name];
            if (b.second[MGL_VERTEX]) vertex_blocks = k + 1;
            if (!is_bindable(name)) continue;
            b.first = (b.first + 15) & ~15;
            for (int s = 0; s < MGL_STAGES; ++s) bindables[s] += b.second[s];
            if (b.first <= MGL_BINDABLE_SIZE) continue;
            out->log = copy("ERROR: Bindable uniform " + name.substr(strlen("mgl_Bindable_")) + " too large (" + std::to_string(b.first) +
                            " exceeds max " + std::to_string(MGL_BINDABLE_SIZE) + ")\n");
            return 0;
        }
        if (bindables[MGL_VERTEX] && vertex_blocks > MGL_VERTEX_BINDABLE) bindables[MGL_VERTEX] = vertex_blocks;
        if (bindables[MGL_VERTEX] > MGL_VERTEX_BINDABLE || bindables[MGL_FRAGMENT] > MGL_FRAGMENT_BINDABLE) {
            out->log = copy("ERROR: Too many bindable uniforms\n");
            return 0;
        }
        for (int s = 0; s < MGL_STAGES; ++s) {
            if (!comp[s]) continue;
            CompilerMSL &c = *comp[s];
            for (auto &r : res[s].uniform_buffers) {
                std::string name = block_name(c, r);
                c.set_decoration(r.id, spv::DecorationDescriptorSet, 0);
                if (name == "gl_DefaultUniformBlock") {
                    int index = bindables[s] && s == MGL_VERTEX ? vertex_blocks : nblocks;
                    c.set_decoration(r.id, spv::DecorationBinding, (uint32_t)index);
                    out->default_index[s] = index;
                    const SPIRType &type = c.get_type(r.base_type_id);
                    out->default_size[s] = (int)c.get_declared_struct_size(type);
                    std::set<uint32_t> read;
                    for (const auto &range : c.get_active_buffer_ranges(r.id)) read.insert(range.index);
                    link.members(c, s, type, "", 0, &read);
                    continue;
                }
                int index = 0;
                while (link.block_order[index] != name) ++index;
                c.set_decoration(r.id, spv::DecorationBinding, (uint32_t)index);
                if (!is_bindable(name)) continue;
                link.bindable = index + 1;
                link.members(c, s, c.get_type(r.base_type_id), "", 0);
                link.bindable = 0;
            }
            for (auto &r : res[s].sampled_images) {
                std::string name = c.get_name(r.id);
                uniform_entry &u = link.uniform(name);
                const SPIRType &t = c.get_type(r.type_id);
                u.type = sampler_type(c, t, &u.target, &u.shadow);
                if (rect.count(name)) {
                    u.target = GL_TEXTURE_RECTANGLE;
                    u.type = u.shadow ? GL_SAMPLER_2D_RECT_SHADOW : pick(GL_SAMPLER_2D_RECT, GL_INT_SAMPLER_2D_RECT,
                        GL_UNSIGNED_INT_SAMPLER_2D_RECT, u.type == GL_INT_SAMPLER_2D ? 1 : u.type == GL_UNSIGNED_INT_SAMPLER_2D ? 2 : 0);
                }
                u.sampled = 1;
                u.array = t.array.empty() ? 1 : (int)t.array[0];
                u.used[s] = 1;
            }
        }
        int slots = 0;
        for (auto &name : link.uniform_order) {
            uniform_entry &u = link.uniforms[name];
            if (!u.sampled) continue;
            u.slot = slots;
            slots += u.array;
        }
        out->nsamplers = slots;
        for (int s = 0; s < MGL_STAGES; ++s) {
            if (!comp[s]) continue;
            CompilerMSL &c = *comp[s];
            for (auto &r : res[s].sampled_images) {
                c.set_decoration(r.id, spv::DecorationDescriptorSet, 0);
                c.set_decoration(r.id, spv::DecorationBinding, (uint32_t)link.uniforms[c.get_name(r.id)].slot);
            }
        }

        std::vector<mgl_sl_attribute> attrs;
        if (comp[MGL_VERTEX]) {
            CompilerMSL &c = *comp[MGL_VERTEX];
            std::set<int> taken;
            std::vector<std::pair<spirv_cross::ID, int>> pending;
            for (auto &r : res[MGL_VERTEX].stage_inputs) {
                std::string name = c.get_name(r.id);
                const SPIRType &t = c.get_type(r.type_id);
                int count = location_count(c, t);
                int location = explicit_location(text[MGL_VERTEX], "in", name);
                for (int k = 0; location < 0 && k < nattributes; ++k)
                    if (mgl_glsl::given_name(name) == attributes[k].name) location = attributes[k].location;
                if (location < 0) location = legacy_attribute(name);
                mgl_sl_attribute a = {};
                a.name = copy(mgl_glsl::given_name(name));
                a.type = scalar_type(t);
                a.array = t.array.empty() ? 1 : (int)t.array[0];
                a.kind = attribute_kind(t);
                a.location = location;
                if (location >= 0) {
                    for (int k = 0; k < count; ++k) taken.insert(location + k);
                    c.set_decoration(r.id, spv::DecorationLocation, (uint32_t)location);
                } else {
                    pending.push_back({r.id, (int)attrs.size()});
                }
                attrs.push_back(a);
            }
            int next = 0;
            for (auto &p : pending) {
                int count = location_count(c, c.get_type_from_variable(p.first));
                for (;;) {
                    bool free = true;
                    for (int k = 0; k < count; ++k) free = free && !taken.count(next + k);
                    if (free) break;
                    ++next;
                }
                for (int k = 0; k < count; ++k) taken.insert(next + k);
                c.set_decoration(p.first, spv::DecorationLocation, (uint32_t)next);
                attrs[p.second].location = next;
                next += count;
            }
        }

        for (int s = 0; s < MGL_STAGES; ++s) {
            if (!comp[s]) continue;
            CompilerMSL &c = *comp[s];
            auto &list = s == MGL_VERTEX ? res[s].stage_outputs : res[s].stage_inputs;
            for (auto &r : list) {
                const SPIRType &t = c.get_type(r.type_id);
                std::string name = t.basetype == SPIRType::Struct ? block_name(c, r) : c.get_name(r.id);
                int location = explicit_location(text[s], s == MGL_VERTEX ? "out" : "in", c.get_name(r.id));
                if (location < 0) location = varyings.location(name, location_count(c, t), !t.array.empty());
                c.set_decoration(r.id, spv::DecorationLocation, (uint32_t)location);
            }
        }

        std::vector<mgl_sl_attribute> outs;
        if (comp[MGL_FRAGMENT]) {
            CompilerMSL &c = *comp[MGL_FRAGMENT];
            auto &list = res[MGL_FRAGMENT].stage_outputs;
            auto declared = [&](const spirv_cross::Resource &r) { return word_at(text[MGL_FRAGMENT], c.get_name(r.id)); };
            std::stable_sort(list.begin(), list.end(), [&](const spirv_cross::Resource &a, const spirv_cross::Resource &b) {
                return declared(a) < declared(b);
            });
            std::vector<int> locations;
            uint64_t taken = 0;
            for (auto &r : list) {
                std::string name = c.get_name(r.id);
                int location = -1;
                for (int k = 0; k < noutputs; ++k)
                    if (mgl_glsl::given_name(name) == outputs[k].name) location = outputs[k].location;
                if (location < 0) location = explicit_location(text[MGL_FRAGMENT], "out", name);
                if (location < 0 && name == "mgl_FragColor") location = 0;
                if (location < 0) location = legacy_location(name, "mgl_FragData", 0);
                if (location >= 0 && location < 32) taken |= (uint64_t)written[r.id] << location;
                locations.push_back(location);
            }
            for (size_t k = 0; k < list.size(); ++k) {
                auto &r = list[k];
                const uint64_t elements = written[r.id];
                std::string name = c.get_name(r.id);
                int location = locations[k];
                if (location < 0) {
                    for (location = 0; elements && location < 32 && (taken & elements << location);) ++location;
                    if (location < 32) taken |= elements << location;
                }
                c.set_decoration(r.id, spv::DecorationLocation, (uint32_t)location);
                mgl_sl_attribute a = {};
                a.name = copy(mgl_glsl::given_name(name));
                a.location = elements || !name.compare(0, 4, "mgl_") ? location : -1;
                a.array = c.get_type(r.type_id).array.empty() ? 0 : (int)c.get_type(r.type_id).array[0];
                a.type = scalar_type(c.get_type(r.type_id));
                a.kind = attribute_kind(c.get_type(r.type_id));
                outs.push_back(a);
            }
        }

        for (int s = 0; s < MGL_STAGES; ++s) {
            if (!comp[s]) continue;
            CompilerMSL &c = *comp[s];
            CompilerMSL::Options options = c.get_msl_options();
            options.platform = CompilerMSL::Options::macOS;
            options.set_msl_version(2, 3);
            options.enable_decoration_binding = true;
            options.pad_fragment_output_components = true;
            options.texture_buffer_native = true;
            options.texture_1D_as_2D = true;
            c.set_msl_options(options);
            auto common = c.get_common_options();
            if (s == MGL_VERTEX) {
                common.vertex.flip_vert_y = true;
                common.vertex.fixup_clipspace = true;
            }
            c.set_common_options(common);
            comp[s]->rename_for_metal();
            std::string msl = varyings.applied(clamped_references(upright_points(without_empty_padding(c.compile()))));
            if (s == MGL_FRAGMENT) {
                std::set<std::string> idle;
                for (auto &r : res[s].stage_outputs) {
                    auto &array = c.get_type(r.type_id).array;
                    for (uint32_t k = 0; k < (array.empty() ? 1 : array[0]); ++k)
                        if (k > 31 || !(written[r.id] >> k & 1)) idle.insert(c.get_name(r.id) + (array.empty() ? "" : "_" + std::to_string(k)));
                }
                msl = used_outputs(msl, idle);
            }
            out->msl[s] = copy(msl);
            for (auto &sc : c.get_specialization_constants())
                if (s == MGL_FRAGMENT && sc.constant_id == 0 && c.get_name(sc.id) == "mgl_alpha_testing") out->alpha_test = 1;
            if (s == MGL_FRAGMENT) {
                std::string plain = without_depth_output(out->msl[s]);
                if (!plain.empty()) out->msl_no_depth = copy(plain);
            }
        }

        out->nblocks = nblocks;
        out->blocks = (mgl_sl_block *)calloc(nblocks ? nblocks : 1, sizeof(mgl_sl_block));
        for (int k = 0; k < nblocks; ++k) {
            auto &b = link.blocks[link.block_order[k]];
            out->blocks[k].name = copy(mgl_glsl::given_name(link.block_order[k]));
            out->blocks[k].size = b.first;
            out->blocks[k].bindable = is_bindable(link.block_order[k]);
            for (int s = 0; s < MGL_STAGES; ++s) out->blocks[k].used[s] = b.second[s];
        }
        out->nuniforms = (int)link.uniform_order.size();
        out->uniforms = (mgl_sl_uniform *)calloc(out->nuniforms ? out->nuniforms : 1, sizeof(mgl_sl_uniform));
        for (int k = 0; k < out->nuniforms; ++k) {
            const uniform_entry &u = link.uniforms[link.uniform_order[k]];
            mgl_sl_uniform &o = out->uniforms[k];
            o.name = copy(mgl_glsl::given_name(link.uniform_order[k]));
            o.type = u.type;
            o.array = u.array;
            o.stride = u.stride;
            o.matrix_stride = u.matrix_stride;
            o.slot = u.slot;
            o.target = u.target;
            o.shadow = u.shadow;
            o.sampled = u.sampled;
            o.bindable = u.bindable;
            for (int s = 0; s < MGL_STAGES; ++s) {
                o.offset[s] = u.offset[s];
                o.used[s] = u.used[s];
            }
        }
        out->nattributes = (int)attrs.size();
        out->attributes = (mgl_sl_attribute *)calloc(attrs.size() + 1, sizeof(mgl_sl_attribute));
        for (size_t k = 0; k < attrs.size(); ++k) out->attributes[k] = attrs[k];
        out->noutputs = (int)outs.size();
        out->outputs = (mgl_sl_attribute *)calloc(outs.size() + 1, sizeof(mgl_sl_attribute));
        for (size_t k = 0; k < outs.size(); ++k) out->outputs[k] = outs[k];
        out->log = copy(program.getInfoLog());
        return 1;
    } catch (const std::exception &e) {
        mgl_sl_free(out);
        out->log = copy(std::string("translation failed: ") + e.what());
        return 0;
    }
}

extern "C" void mgl_sl_free(struct mgl_sl_program *p)
{
    free(p->log);
    for (int s = 0; s < MGL_STAGES; ++s) free(p->msl[s]);
    free(p->msl_no_depth);
    for (int k = 0; k < p->nuniforms; ++k) free(p->uniforms[k].name);
    free(p->uniforms);
    for (int k = 0; k < p->nblocks; ++k) free(p->blocks[k].name);
    free(p->blocks);
    for (int k = 0; k < p->nattributes; ++k) free(p->attributes[k].name);
    free(p->attributes);
    for (int k = 0; k < p->noutputs; ++k) free(p->outputs[k].name);
    free(p->outputs);
    memset(p, 0, sizeof(*p));
}

namespace {

struct cache_writer {
    std::string bytes;
    void i32(int32_t v) { bytes.append((const char *)&v, 4); }
    void str(const char *t)
    {
        if (!t) {
            i32(-1);
            return;
        }
        int32_t n = (int32_t)strlen(t);
        i32(n);
        bytes.append(t, (size_t)n);
    }
};

struct cache_reader {
    const std::string &bytes;
    size_t at = 0;
    bool bad = false;
    explicit cache_reader(const std::string &b) : bytes(b) {}
    int32_t i32()
    {
        int32_t v = 0;
        if (at + 4 > bytes.size()) {
            bad = true;
            return 0;
        }
        memcpy(&v, bytes.data() + at, 4);
        at += 4;
        return v;
    }
    char *str()
    {
        int32_t n = i32();
        if (n < 0 || bad) return nullptr;
        if (at + (size_t)n > bytes.size()) {
            bad = true;
            return nullptr;
        }
        char *t = (char *)malloc((size_t)n + 1);
        memcpy(t, bytes.data() + at, (size_t)n);
        t[n] = 0;
        at += (size_t)n;
        return t;
    }
};

const time_t day = 24 * 60 * 60, keep = 14 * day;

/* Once a day, removes translations that no game has used for two weeks. */
void *tidy(void *arg)
{
    std::unique_ptr<std::string> dir((std::string *)arg);
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY, 0);
    std::string mark = *dir + "/tidied";
    struct stat st;
    time_t now = time(NULL);
    if (stat(mark.c_str(), &st) == 0 && now - st.st_mtime < day) return NULL;
    DIR *d = opendir(dir->c_str());
    if (!d) return NULL;
    while (struct dirent *e = readdir(d)) {
        if ((e->d_name[0] != 'c' && e->d_name[0] != 'p') || e->d_name[1] != '-') continue;
        if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISREG(st.st_mode) && now - st.st_mtime > keep)
            unlinkat(dirfd(d), e->d_name, 0);
    }
    closedir(d);
    int fd = open(mark.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    futimens(fd, NULL);
    close(fd);
    return NULL;
}

const std::string &cache_dir()
{
    static std::string dir;
    static std::once_flag once;
    std::call_once(once, [] {
        const char *set = getenv("S32_MGL_SHADER_CACHE");
        if (set && !strcmp(set, "0")) return;
        std::string d;
        if (set && *set) d = set;
        else if (const char *home = getenv("HOME")) d = std::string(home) + "/Library/Caches/32Silicon/mgl-shaders";
        else return;
        std::string partial;
        for (size_t k = 1; k <= d.size(); ++k)
            if (k == d.size() || d[k] == '/') mkdir(d.substr(0, k).c_str(), 0755);
        struct stat st;
        if (stat(d.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) return;
        dir = d;
        pthread_t thread;
        std::string *copy = new std::string(d);
        if (pthread_create(&thread, NULL, tidy, copy) == 0) pthread_detach(thread);
        else delete copy;
    });
    return dir;
}

const std::string &build_identity()
{
    static const std::string id = MGL_TRANSLATOR_ID;
    return id;
}

std::string cache_path(const char *prefix, const std::string &material)
{
    const std::string &dir = cache_dir();
    if (dir.empty() || build_identity().empty()) return std::string();
    std::string all = build_identity() + material;
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(all.data(), (CC_LONG)all.size(), digest);
    char hex[2 * CC_SHA256_DIGEST_LENGTH + 1];
    for (int k = 0; k < CC_SHA256_DIGEST_LENGTH; ++k) snprintf(hex + 2 * k, 3, "%02x", digest[k]);
    return dir + "/" + prefix + hex;
}

bool read_file(const std::string &path, std::string &out)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    struct stat st;
    if (fstat(fileno(f), &st) == 0 && time(NULL) - st.st_mtime > day) futimens(fileno(f), NULL);
    fclose(f);
    return true;
}

void write_file(const std::string &path, const std::string &bytes)
{
    char tmp[1100];
    snprintf(tmp, sizeof(tmp), "%s.%d.tmp", path.c_str(), (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    bool ok = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp, path.c_str()) != 0) unlink(tmp);
}

void put_attributes(cache_writer &w, const mgl_sl_attribute *a, int n)
{
    w.i32(n);
    for (int k = 0; k < n; ++k) {
        w.str(a[k].name);
        w.i32((int32_t)a[k].type);
        w.i32(a[k].array);
        w.i32(a[k].location);
        w.i32((int32_t)a[k].kind);
    }
}

mgl_sl_attribute *get_attributes(cache_reader &r, int *n)
{
    *n = r.i32();
    if (r.bad || *n < 0 || *n > 4096) {
        r.bad = true;
        *n = 0;
        return (mgl_sl_attribute *)calloc(1, sizeof(mgl_sl_attribute));
    }
    mgl_sl_attribute *a = (mgl_sl_attribute *)calloc((size_t)*n + 1, sizeof(mgl_sl_attribute));
    for (int k = 0; k < *n; ++k) {
        a[k].name = r.str();
        a[k].type = (unsigned)r.i32();
        a[k].array = r.i32();
        a[k].location = r.i32();
        a[k].kind = (unsigned)r.i32();
    }
    return a;
}

const int32_t cache_magic = 0x4d474c36;

std::string serialize(const mgl_sl_program *p)
{
    cache_writer w;
    w.i32(cache_magic);
    w.str(p->log);
    for (int s = 0; s < MGL_STAGES; ++s) w.str(p->msl[s]);
    w.str(p->msl_no_depth);
    for (int s = 0; s < MGL_STAGES; ++s) {
        w.i32(p->default_index[s]);
        w.i32(p->default_size[s]);
    }
    w.i32(p->nuniforms);
    for (int k = 0; k < p->nuniforms; ++k) {
        const mgl_sl_uniform &u = p->uniforms[k];
        w.str(u.name);
        w.i32((int32_t)u.type);
        w.i32(u.array);
        w.i32(u.stride);
        w.i32(u.matrix_stride);
        for (int s = 0; s < MGL_STAGES; ++s) w.i32(u.offset[s]);
        w.i32(u.slot);
        for (int s = 0; s < MGL_STAGES; ++s) w.i32(u.used[s]);
        w.i32((int32_t)u.target);
        w.i32(u.shadow);
        w.i32(u.sampled);
        w.i32(u.bindable);
    }
    w.i32(p->nblocks);
    for (int k = 0; k < p->nblocks; ++k) {
        w.str(p->blocks[k].name);
        w.i32(p->blocks[k].size);
        w.i32(p->blocks[k].bindable);
        for (int s = 0; s < MGL_STAGES; ++s) w.i32(p->blocks[k].used[s]);
    }
    put_attributes(w, p->attributes, p->nattributes);
    put_attributes(w, p->outputs, p->noutputs);
    w.i32(p->nsamplers);
    w.i32(p->alpha_test);
    w.i32(cache_magic);
    return w.bytes;
}

bool deserialize(const std::string &bytes, mgl_sl_program *p)
{
    cache_reader r(bytes);
    memset(p, 0, sizeof(*p));
    if (r.i32() != cache_magic) return false;
    p->log = r.str();
    for (int s = 0; s < MGL_STAGES; ++s) p->msl[s] = r.str();
    p->msl_no_depth = r.str();
    for (int s = 0; s < MGL_STAGES; ++s) {
        p->default_index[s] = r.i32();
        p->default_size[s] = r.i32();
    }
    int n = r.i32();
    if (r.bad || n < 0 || n > 65536) {
        mgl_sl_free(p);
        return false;
    }
    p->nuniforms = n;
    p->uniforms = (mgl_sl_uniform *)calloc((size_t)n + 1, sizeof(mgl_sl_uniform));
    for (int k = 0; k < n; ++k) {
        mgl_sl_uniform &u = p->uniforms[k];
        u.name = r.str();
        u.type = (unsigned)r.i32();
        u.array = r.i32();
        u.stride = r.i32();
        u.matrix_stride = r.i32();
        for (int s = 0; s < MGL_STAGES; ++s) u.offset[s] = r.i32();
        u.slot = r.i32();
        for (int s = 0; s < MGL_STAGES; ++s) u.used[s] = r.i32();
        u.target = (unsigned)r.i32();
        u.shadow = r.i32();
        u.sampled = r.i32();
        u.bindable = r.i32();
    }
    n = r.i32();
    if (r.bad || n < 0 || n > 65536) {
        mgl_sl_free(p);
        return false;
    }
    p->nblocks = n;
    p->blocks = (mgl_sl_block *)calloc((size_t)n + 1, sizeof(mgl_sl_block));
    for (int k = 0; k < n; ++k) {
        p->blocks[k].name = r.str();
        p->blocks[k].size = r.i32();
        p->blocks[k].bindable = r.i32();
        for (int s = 0; s < MGL_STAGES; ++s) p->blocks[k].used[s] = r.i32();
    }
    p->attributes = get_attributes(r, &p->nattributes);
    p->outputs = get_attributes(r, &p->noutputs);
    p->nsamplers = r.i32();
    p->alpha_test = r.i32();
    if (r.bad || r.i32() != cache_magic || r.at != bytes.size()) {
        mgl_sl_free(p);
        return false;
    }
    return true;
}

void add_text(std::string &m, const char *t)
{
    if (!t) {
        m.append("\x01", 1);
        return;
    }
    m.append("\x02", 1);
    m.append(t);
    m.append("\0", 1);
}

/* Valve's engine writes a number that changes with every start into a comment of each shader. */
void add_code(std::string &m, const char *t)
{
    if (!t) {
        add_text(m, t);
        return;
    }
    m.append("\x02", 1);
    while (*t) {
        if (t[0] == '/' && t[1] == '/') {
            size_t n = strcspn(t, "\r\n");
            if (memchr(t, '\\', n)) m.append(t, n);
            else m.append("//");
            t += n;
        } else if (t[0] == '/' && t[1] == '*') {
            const char *end = strstr(t + 2, "*/");
            if (!end) {
                m.append(t);
                break;
            }
            m.append("/*");
            for (; t < end; ++t)
                if (*t == '\n' || *t == '\r') m.push_back(*t);
            m.append("*/");
            t = end + 2;
        } else {
            m.push_back(*t++);
        }
    }
    m.append("\0", 1);
}

}

extern "C" char *mgl_sl_join(int stage, const char *const *sources, int count)
{
    Using glslang_now;
    std::vector<std::string> parts;
    for (int k = 0; k < count; ++k) {
        glslang::TShader shader(language(stage));
        parts.push_back(preprocessed(shader, sources[k], EShMsgRelaxedErrors));
    }
    return copy(mgl_glsl::join_parts(parts));
}

extern "C" int mgl_sl_link(const char *const sources[MGL_STAGES], const struct mgl_sl_binding *attributes,
                           int nattributes, const struct mgl_sl_binding *outputs, int noutputs,
                           struct mgl_sl_program *out)
{
    std::string path;
    {
        std::string m("link", 4);
        for (int s = 0; s < MGL_STAGES; ++s) add_code(m, sources[s]);
        for (int k = 0; k < nattributes; ++k) {
            add_text(m, attributes[k].name);
            m.append((const char *)&attributes[k].location, sizeof(int));
        }
        m.append("|", 1);
        for (int k = 0; k < noutputs; ++k) {
            add_text(m, outputs[k].name);
            m.append((const char *)&outputs[k].location, sizeof(int));
        }
        path = cache_path("p-", m);
        std::string bytes;
        if (!path.empty() && read_file(path, bytes) && deserialize(bytes, out)) return 1;
    }
    int ok = link_uncached(sources, attributes, nattributes, outputs, noutputs, out);
    if (ok && !path.empty()) write_file(path, serialize(out));
    return ok;
}

extern "C" int mgl_sl_compile_check(int stage, const char *source, char **log)
{
    std::string m("check", 5);
    m.append((const char *)&stage, sizeof(stage));
    add_code(m, source);
    std::string path = cache_path("c-", m);
    std::string bytes;
    if (!path.empty() && read_file(path, bytes)) {
        if (log) *log = copy(bytes);
        return 1;
    }
    char *text = nullptr;
    int ok = compile_check_uncached(stage, source, &text);
    if (ok && !path.empty()) write_file(path, text ? std::string(text) : std::string());
    if (log) *log = text;
    else free(text);
    return ok;
}
