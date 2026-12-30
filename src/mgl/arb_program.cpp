#include "shader.h"

#include <ctype.h>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace {

enum kind { IDENT, NUMBER, PUNCT, END };

struct token {
    kind k;
    std::string text;
    size_t at;
};

struct failure {
    size_t at;
    std::string message;
};

std::vector<token> lex(const std::string &s, size_t start)
{
    std::vector<token> out;
    size_t i = start, n = s.size();
    while (i < n) {
        char c = s[i];
        if (isspace((unsigned char)c)) {
            ++i;
            continue;
        }
        if (c == '#') {
            while (i < n && s[i] != '\n' && s[i] != '\r') ++i;
            continue;
        }
        size_t at = i;
        if (isalpha((unsigned char)c) || c == '_' || c == '$') {
            while (i < n && (isalnum((unsigned char)s[i]) || s[i] == '_' || s[i] == '$')) ++i;
            out.push_back({IDENT, s.substr(at, i - at), at});
            continue;
        }
        if (c == '.' && i + 1 < n && s[i + 1] == '.') {
            out.push_back({PUNCT, "..", at});
            i += 2;
            continue;
        }
        bool after_name = !out.empty() && (out.back().k == IDENT || out.back().text == "]");
        if (isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1]) && !after_name)) {
            while (i < n && isdigit((unsigned char)s[i])) ++i;
            if (i < n && s[i] == '.' && !(i + 1 < n && s[i + 1] == '.')) {
                ++i;
                while (i < n && isdigit((unsigned char)s[i])) ++i;
            }
            if (i < n && (s[i] == 'e' || s[i] == 'E')) {
                size_t j = i + 1;
                if (j < n && (s[j] == '+' || s[j] == '-')) ++j;
                if (j < n && isdigit((unsigned char)s[j])) {
                    i = j;
                    while (i < n && isdigit((unsigned char)s[i])) ++i;
                }
            }
            out.push_back({NUMBER, s.substr(at, i - at), at});
            continue;
        }
        out.push_back({PUNCT, std::string(1, c), at});
        ++i;
    }
    out.push_back({END, "", n});
    return out;
}

std::string number(double v)
{
    char text[64];
    snprintf(text, sizeof(text), "%.9g", v);
    std::string s = text;
    if (s.find_first_of(".eEn") == std::string::npos) s += ".0";
    if (s == "inf") return "3.4028235e38";
    if (s == "-inf") return "-3.4028235e38";
    if (s == "nan" || s == "-nan") return "0.0";
    return s;
}

struct element {
    std::string expr;
    std::string uniform;
    int index = -1;
};

enum symkind { TEMP, ADDRESS, PARAM, ATTRIB, OUTPUT };

struct symbol {
    symkind k;
    std::string expr;
    std::vector<element> elems;
    bool array = false;
    int size = 0;
    std::string helper;
};

struct operand {
    std::string base;
    std::string swizzle;
    bool negate = false, absolute = false;
};

const char *const opcodes[] = {
    "ABS", "ADD", "ARA", "ARL", "ARR", "BRA", "BRK", "CAL", "CMP", "COS", "DDX", "DDY", "DIV", "DP2A", "DP2", "DP3",
    "DP4", "DPH", "DST", "ELSE", "ENDIF", "ENDLOOP", "ENDREP", "EX2", "EXP", "FLR", "FRC", "IF", "KIL", "LG2", "LIT",
    "LOG", "LOOP", "LRP", "MAD", "MAX", "MIN", "MOV", "MUL", "NRM", "PK2H", "PK2US", "PK4B", "PK4UB", "POW", "RCC",
    "RCP", "REP", "RET", "RFL", "RSQ", "SCS", "SEQ", "SFL", "SGE", "SGT", "SIN", "SLE", "SLT", "SNE", "SSG", "STR",
    "SUB", "SWZ", "TEX", "TXB", "TXD", "TXL", "TXP", "UP2H", "UP2US", "UP4B", "UP4UB", "X2D", "XPD",
};

class translator {
public:
    translator(int stage, const std::string &source) : stage_(stage), source_(source) {}
    std::string run(mgl_arb_info *info);

private:
    int stage_;
    const std::string &source_;
    std::vector<token> t_;
    size_t p_ = 0;
    std::set<std::string> options_;
    std::map<std::string, symbol> syms_;
    std::vector<std::string> globals_, body_;
    std::set<std::string> outputs_;
    std::map<int, std::string> samplers_;
    std::set<int> shadow_units_;
    int env_size_ = 0, local_size_ = 0;
    std::map<std::string, int> matrices_;
    int depth_ = 1, loops_ = 0;
    int instructions_ = 0, tex_ = 0, temps_ = 0, params_ = 0, attribs_ = 0, addresses_ = 0;
    std::map<std::string, std::string> helper_text_;
    std::set<std::string> helpers_used_;
    bool uses_cc_ = false;
    std::string guard_op_, guard_swizzle_;
    std::map<std::string, int> labels_;
    std::set<std::string> passed_;
    bool jumps_ = false, repeats_ = false;
    int calls_ = 0;
    int texture_targets_[16] = {0};

    const token &peek(size_t ahead = 0) const { return t_[p_ + ahead < t_.size() ? p_ + ahead : t_.size() - 1]; }
    const token &next() { return t_[p_ < t_.size() - 1 ? p_++ : p_]; }
    bool accept(const char *text)
    {
        if (peek().text != text || peek().k == END) return false;
        ++p_;
        return true;
    }
    [[noreturn]] void fail(const std::string &message) const { throw failure{peek().at, message}; }
    void expect(const char *text)
    {
        if (!accept(text)) fail(std::string("expected '") + text + "'");
    }
    int integer()
    {
        if (peek().k != NUMBER) fail("expected an integer");
        return atoi(next().text.c_str());
    }
    double signed_number()
    {
        double sign = 1;
        if (accept("-")) sign = -1;
        else accept("+");
        if (peek().k != NUMBER) fail("expected a number");
        return sign * strtod(next().text.c_str(), nullptr);
    }
    std::string name()
    {
        if (peek().k != IDENT) fail("expected a name");
        return next().text;
    }
    void emit(const std::string &line) { body_.push_back(std::string((size_t)depth_ * 4, ' ') + line); }
    std::string param_uniform(bool env, int index);
    std::vector<element> binding();
    std::vector<element> vertex_binding();
    std::vector<element> fragment_binding();
    std::vector<element> state_binding();
    std::vector<element> matrix_binding();
    std::string result_binding(std::string *mask);
    std::vector<element> constant_vector();
    void declaration(const std::string &word);
    void instruction(const std::string &word);
    std::string source_operand();
    std::string destination(std::string *mask, bool *address);
    std::string relative(const symbol &s, const std::string &reg, int offset);
    std::string condition();
    std::string condition_test(std::string *swizzle);
    std::string guard(char component) const;
    void find_labels();
    void open_block();
    void close_block();
    void label(const std::string &name);
    void jump(const std::string &op);
    std::string texture_sample(const std::string &op, const std::string &coord, const std::string &dx = "", const std::string &dy = "");
    std::string swizzle_suffix(bool allow_rgba);
};

std::string translator::param_uniform(bool env, int index)
{
    if (index < 0 || index >= MGL_ARB_PARAMS) fail("parameter index out of range");
    int &size = env ? env_size_ : local_size_;
    if (index + 1 > size) size = index + 1;
    return std::string(stage_ == MGL_VERTEX ? "mgl_Vertex" : "mgl_Fragment") + (env ? "Env" : "Local");
}

std::vector<element> translator::constant_vector()
{
    double v[4] = {0, 0, 0, 1};
    int n = 0;
    expect("{");
    do {
        if (n == 4) fail("too many components");
        v[n++] = signed_number();
    } while (accept(","));
    expect("}");
    element e;
    e.expr = "vec4(" + number(v[0]) + ", " + number(v[1]) + ", " + number(v[2]) + ", " + number(v[3]) + ")";
    return {e};
}

std::vector<element> translator::vertex_binding()
{
    std::string what = name();
    if (what == "position") return {{"gl_Vertex"}};
    if (what == "normal") return {{"vec4(gl_Normal, 1.0)"}};
    if (what == "fogcoord") return {{"vec4(gl_FogCoord, 0.0, 0.0, 1.0)"}};
    if (what == "color") {
        if (peek().text == "." && (peek(1).text == "primary" || peek(1).text == "secondary")) {
            next();
            if (name() == "secondary") return {{"gl_SecondaryColor"}};
        }
        return {{"gl_Color"}};
    }
    if (what == "texcoord") {
        int unit = 0;
        if (accept("[")) {
            unit = integer();
            expect("]");
        }
        if (unit < 0 || unit > 7) fail("texture coordinate out of range");
        return {{"gl_MultiTexCoord" + std::to_string(unit)}};
    }
    int attrib = -1;
    if (what == "attrib") {
        expect("[");
        attrib = integer();
        expect("]");
    } else if (what == "weight") {
        if (accept("[")) {
            integer();
            expect("]");
        }
        attrib = 1;
    } else if (what == "matrixindex") {
        if (accept("[")) {
            integer();
            expect("]");
        }
        return {{"vec4(0.0)"}};
    } else {
        fail("unknown vertex attribute");
    }
    if (attrib < 0 || attrib > 15) fail("generic attribute out of range");
    std::string n = "mgl_Attrib" + std::to_string(attrib);
    std::string decl = "attribute vec4 " + n + ";";
    bool seen = false;
    for (const std::string &g : globals_) seen = seen || g == decl;
    if (!seen) globals_.push_back(decl);
    return {{n}};
}

std::vector<element> translator::fragment_binding()
{
    std::string what = name();
    if (what == "color") {
        if (peek().text == "." && (peek(1).text == "primary" || peek(1).text == "secondary")) {
            next();
            if (name() == "secondary") return {{"gl_SecondaryColor"}};
        }
        return {{"gl_Color"}};
    }
    if (what == "texcoord") {
        int unit = 0;
        if (accept("[")) {
            unit = integer();
            expect("]");
        }
        if (unit < 0 || unit > 7) fail("texture coordinate out of range");
        return {{"gl_TexCoord[" + std::to_string(unit) + "]"}};
    }
    if (what == "fogcoord") return {{"vec4(gl_FogFragCoord, 0.0, 0.0, 1.0)"}};
    if (what == "position") return {{"gl_FragCoord"}};
    if (what == "facing") return {{"vec4(gl_FrontFacing ? 1.0 : -1.0, 0.0, 0.0, 1.0)"}};
    fail("unknown fragment attribute");
}

std::vector<element> translator::matrix_binding()
{
    std::string m = name(), base;
    int index = -1;
    if (m == "modelview") base = "ModelViewMatrix";
    else if (m == "projection") base = "ProjectionMatrix";
    else if (m == "mvp") base = "ModelViewProjectionMatrix";
    else if (m == "texture") base = "TextureMatrix";
    else if (m == "program") base = "";
    else if (m == "palette") fail("there are no palette matrices");
    else fail("unknown matrix");
    if (accept("[")) {
        index = integer();
        expect("]");
    }
    if (base == "TextureMatrix" && index < 0) index = 0;
    std::string array;
    if (m == "modelview" && index > 0 && index < 4) array = "mgl_BlendMatrix", --index;
    if (m == "program") {
        if (index < 0 || index > 7) fail("bad program matrix");
        array = "mgl_ProgramMatrix";
    }
    std::string form = "Transpose";
    int first = 0, last = 3;
    while (peek().text == "." && (peek(1).text == "inverse" || peek(1).text == "transpose" || peek(1).text == "invtrans" ||
                                  peek(1).text == "row")) {
        next();
        std::string w = name();
        if (w == "inverse") form = "InverseTranspose";
        else if (w == "transpose") form = form == "InverseTranspose" ? "Inverse" : "";
        else if (w == "invtrans") form = "Inverse";
        else if (w == "row") {
            expect("[");
            first = last = integer();
            if (accept("..")) last = integer();
            expect("]");
            if (first < 0 || last > 3 || last < first) fail("bad matrix row range");
        } else fail("unknown matrix modifier");
    }
    std::vector<element> out;
    for (int r = first; r <= last; ++r) {
        element e;
        if (!array.empty()) {
            bool inverse = form == "InverseTranspose" || form == "Inverse";
            std::string all = inverse ? array + "InverseTranspose" : array, row = "][" + std::to_string(r) + "]";
            matrices_[all] = m == "program" ? 8 : 3;
            all += "[" + std::to_string(index);
            if (form.empty() || form == "InverseTranspose") {
                e.expr = all + row;
            } else {
                e.expr = "vec4(";
                for (int c = 0; c < 4; ++c) e.expr += (c ? ", " : "") + all + "][" + std::to_string(c) + "][" + std::to_string(r) + "]";
                e.expr += ")";
            }
        } else if (base.empty()) {
            static const char *const rows[] = {"vec4(1.0, 0.0, 0.0, 0.0)", "vec4(0.0, 1.0, 0.0, 0.0)",
                                               "vec4(0.0, 0.0, 1.0, 0.0)", "vec4(0.0, 0.0, 0.0, 1.0)"};
            e.expr = rows[r];
        } else if (base == "TextureMatrix") {
            e.expr = "gl_" + base + form + "[" + std::to_string(index) + "][" + std::to_string(r) + "]";
        } else {
            e.expr = "gl_" + base + form + "[" + std::to_string(r) + "]";
        }
        out.push_back(e);
    }
    return out;
}

std::vector<element> translator::state_binding()
{
    std::string what = name();
    if (peek().text != "[") expect(".");
    if (what == "matrix") return matrix_binding();
    if (what == "material") {
        std::string face = "Front", prop = name();
        if (prop == "front" || prop == "back") {
            face = prop == "back" ? "Back" : "Front";
            expect(".");
            prop = name();
        }
        std::string m = "gl_" + face + "Material.";
        if (prop == "shininess") return {{"vec4(" + m + "shininess, 0.0, 0.0, 1.0)"}};
        if (prop == "ambient" || prop == "diffuse" || prop == "specular" || prop == "emission") return {{m + prop}};
        fail("unknown material property");
    }
    if (what == "light") {
        expect("[");
        int n = integer();
        expect("]");
        expect(".");
        std::string l = "gl_LightSource[" + std::to_string(n) + "].", prop = name();
        if (prop == "ambient" || prop == "diffuse" || prop == "specular" || prop == "position") return {{l + prop}};
        if (prop == "half") return {{l + "halfVector"}};
        if (prop == "attenuation")
            return {{"vec4(" + l + "constantAttenuation, " + l + "linearAttenuation, " + l + "quadraticAttenuation, " + l +
                     "spotExponent)"}};
        if (prop == "spot") {
            expect(".");
            if (name() != "direction") fail("unknown spot property");
            return {{"vec4(" + l + "spotDirection, " + l + "spotCosCutoff)"}};
        }
        fail("unknown light property");
    }
    if (what == "lightmodel") {
        std::string prop = name(), face = "Front";
        if (prop == "ambient") return {{"gl_LightModel.ambient"}};
        if (prop == "front" || prop == "back") {
            face = prop == "back" ? "Back" : "Front";
            expect(".");
            prop = name();
        }
        if (prop != "scenecolor") fail("unknown light model property");
        return {{"vec4(gl_" + face + "LightModelProduct.sceneColor.rgb, gl_" + face + "Material.diffuse.a)"}};
    }
    if (what == "lightprod") {
        expect("[");
        int n = integer();
        expect("]");
        expect(".");
        std::string prop = name(), face = "Front";
        if (prop == "front" || prop == "back") {
            face = prop == "back" ? "Back" : "Front";
            expect(".");
            prop = name();
        }
        if (prop != "ambient" && prop != "diffuse" && prop != "specular") fail("unknown light product");
        std::string e = "gl_" + face + "LightProduct[" + std::to_string(n) + "]." + prop;
        if (prop == "diffuse") e = "vec4(" + e + ".rgb, gl_" + face + "Material.diffuse.a)";
        return {{e}};
    }
    if (what == "texgen") {
        int n = 0;
        if (accept("[")) {
            n = integer();
            expect("]");
            expect(".");
        }
        std::string space = name();
        expect(".");
        std::string coord = name();
        if ((space != "eye" && space != "object") || coord.size() != 1 || !strchr("strq", coord[0]))
            fail("unknown texgen plane");
        std::string plane = std::string(space == "eye" ? "gl_EyePlane" : "gl_ObjectPlane") + (char)toupper(coord[0]);
        return {{plane + "[" + std::to_string(n) + "]"}};
    }
    if (what == "fog") {
        std::string prop = name();
        if (prop == "color") return {{"gl_Fog.color"}};
        if (prop == "params") return {{"vec4(gl_Fog.density, gl_Fog.start, gl_Fog.end, gl_Fog.scale)"}};
        fail("unknown fog property");
    }
    if (what == "clip") {
        expect("[");
        int n = integer();
        expect("]");
        expect(".");
        if (name() != "plane") fail("unknown clip property");
        return {{"gl_ClipPlane[" + std::to_string(n) + "]"}};
    }
    if (what == "point") {
        std::string prop = name();
        if (prop == "size") return {{"vec4(gl_Point.size, gl_Point.sizeMin, gl_Point.sizeMax, gl_Point.fadeThresholdSize)"}};
        if (prop == "attenuation")
            return {{"vec4(gl_Point.distanceConstantAttenuation, gl_Point.distanceLinearAttenuation, "
                     "gl_Point.distanceQuadraticAttenuation, 1.0)"}};
        fail("unknown point property");
    }
    if (what == "texenv") {
        int n = 0;
        if (accept("[")) {
            n = integer();
            expect("]");
            expect(".");
        }
        if (name() != "color") fail("unknown texenv property");
        return {{"gl_TextureEnvColor[" + std::to_string(n) + "]"}};
    }
    if (what == "depth") {
        if (name() != "range") fail("unknown depth property");
        return {{"vec4(gl_DepthRange.near, gl_DepthRange.far, gl_DepthRange.diff, 1.0)"}};
    }
    fail("unknown state binding");
}

std::vector<element> translator::binding()
{
    if (peek().text == "{") return constant_vector();
    if (peek().k == NUMBER || peek().text == "-" || peek().text == "+") {
        std::string v = number(signed_number());
        return {{"vec4(" + v + ")"}};
    }
    std::string first = name();
    if (first == "vertex" && stage_ == MGL_VERTEX) {
        expect(".");
        return vertex_binding();
    }
    if (first == "fragment" && stage_ == MGL_FRAGMENT) {
        expect(".");
        return fragment_binding();
    }
    if (first == "state") {
        expect(".");
        return state_binding();
    }
    if (first == "program") {
        expect(".");
        std::string which = name();
        if (which != "env" && which != "local") fail("unknown program parameter");
        expect("[");
        int a = integer(), b = a;
        if (accept("..")) b = integer();
        expect("]");
        std::vector<element> out;
        for (int k = a; k <= b; ++k) {
            element e;
            e.uniform = param_uniform(which == "env", k);
            e.index = k;
            e.expr = e.uniform + "[" + std::to_string(k) + "]";
            out.push_back(e);
        }
        return out;
    }
    auto it = syms_.find(first);
    if (it != syms_.end() && it->second.k == PARAM) {
        if (!it->second.array) return it->second.elems;
        if (accept("[")) {
            int a = integer(), b = a;
            if (accept("..")) b = integer();
            expect("]");
            if (a < 0 || b >= (int)it->second.elems.size() || b < a) fail("parameter array index out of range");
            return std::vector<element>(it->second.elems.begin() + a, it->second.elems.begin() + b + 1);
        }
        return it->second.elems;
    }
    fail("unknown binding '" + first + "'");
}

std::string translator::result_binding(std::string *mask)
{
    std::string what = name(), out;
    if (stage_ == MGL_VERTEX) {
        if (what == "position") out = "o_position";
        else if (what == "fogcoord") out = "o_fog";
        else if (what == "pointsize") out = "o_pointsize";
        else if (what == "texcoord") {
            int unit = 0;
            if (accept("[")) {
                unit = integer();
                expect("]");
            }
            if (unit < 0 || unit > 7) fail("texture coordinate out of range");
            out = "o_texcoord" + std::to_string(unit);
        } else if (what == "clip") {
            expect("[");
            int plane = integer();
            expect("]");
            if (plane < 0 || plane > 7) fail("clip distance out of range");
            out = "o_clip" + std::to_string(plane);
        } else if (what == "color") {
            std::string face = "front", which = "primary";
            while (peek().text == "." && peek(1).k == IDENT &&
                   (peek(1).text == "front" || peek(1).text == "back" || peek(1).text == "primary" || peek(1).text == "secondary")) {
                next();
                std::string w = name();
                if (w == "front" || w == "back") face = w;
                else which = w;
            }
            out = "o_" + face + "_" + which;
        } else {
            fail("unknown vertex result");
        }
    } else {
        if (what == "color") {
            out = "o_color";
            if (accept("[")) {
                int n = integer();
                expect("]");
                if (n < 0 || n > 7) fail("draw buffer out of range");
                out = "o_data" + std::to_string(n);
            }
        } else if (what == "depth") {
            out = "o_depth";
        } else {
            fail("unknown fragment result");
        }
    }
    outputs_.insert(out);
    if (mask) *mask = "";
    return out;
}

std::string translator::swizzle_suffix(bool allow_rgba)
{
    if (!(peek().text == "." && peek(1).k == IDENT)) return "";
    std::string s = peek(1).text;
    if (s.size() != 1 && s.size() != 4) return "";
    std::string out;
    for (char c : s) {
        const char *xyzw = strchr("xyzw", c);
        const char *rgba = allow_rgba ? strchr("rgba", c) : nullptr;
        if (!xyzw && !rgba) return "";
        out += xyzw ? c : "xyzw"[rgba - "rgba"];
    }
    p_ += 2;
    if (out.size() == 1) out = std::string(4, out[0]);
    return out;
}

/* One indexed read for each stretch of the array that lies in one piece in its uniform, found by halving. Metal needs
 * seconds to compile a program that asks for every element on its own. */
static std::string array_lookup(const std::vector<element> &elems)
{
    std::vector<size_t> starts;
    for (size_t k = 0; k < elems.size(); ++k)
        if (!k || elems[k].uniform.empty() || elems[k].uniform != elems[k - 1].uniform ||
            elems[k].index != elems[k - 1].index + 1)
            starts.push_back(k);
    std::function<std::string(size_t, size_t)> choose = [&](size_t first, size_t last) -> std::string {
        if (last - first > 1) {
            size_t middle = (first + last) / 2;
            return "if (i < " + std::to_string(starts[middle]) + ") {\n" + choose(first, middle) + "}\n" + choose(middle, last);
        }
        size_t from = starts[first], to = first + 1 < starts.size() ? starts[first + 1] : elems.size();
        const element &e = elems[from];
        if (to - from == 1) return "return " + e.expr + ";\n";
        int offset = e.index - (int)from;
        return "return " + e.uniform + "[i" + (offset ? (offset > 0 ? " + " : " - ") + std::to_string(abs(offset)) : "") + "];\n";
    };
    return choose(0, starts.size());
}

std::string translator::relative(const symbol &s, const std::string &reg, int offset)
{
    std::string fn = s.helper;
    if (fn.empty()) fail("relative addressing on a parameter that does not allow it");
    helpers_used_.insert(fn);
    return fn + "(" + reg + " + " + std::to_string(offset) + ")";
}

std::string translator::source_operand()
{
    operand o;
    if (accept("-")) o.negate = true;
    else accept("+");
    if (accept("|")) o.absolute = true;
    std::string base;
    if (peek().k == NUMBER) {
        base = "vec4(" + number(strtod(next().text.c_str(), nullptr)) + ")";
    } else if (peek().text == "{") {
        base = constant_vector()[0].expr;
    } else {
        const token &n = peek();
        auto it = syms_.find(n.text);
        if (it != syms_.end()) {
            next();
            const symbol &s = it->second;
            if (s.k == PARAM && s.array) {
                expect("[");
                if (peek().k == NUMBER) {
                    int k = integer();
                    if (k < 0 || k >= (int)s.elems.size()) fail("parameter array index out of range");
                    base = s.elems[(size_t)k].expr;
                } else {
                    std::string reg = name();
                    auto r = syms_.find(reg);
                    if (r == syms_.end() || r->second.k != ADDRESS) fail("expected an address register");
                    expect(".");
                    std::string comp = name();
                    if (comp.size() != 1 || !strchr("xyzw", comp[0])) fail("bad address component");
                    int offset = 0;
                    if (accept("+")) offset = integer();
                    else if (accept("-")) offset = -integer();
                    base = relative(s, r->second.expr + "." + comp, offset);
                }
                expect("]");
            } else if (s.k == OUTPUT) {
                base = s.expr;
            } else {
                base = s.k == PARAM ? s.elems[0].expr : s.expr;
            }
        } else {
            std::vector<element> b = binding();
            if (b.size() != 1) fail("a binding with more than one vector used as an operand");
            base = b[0].expr;
        }
    }
    std::string swizzle = swizzle_suffix(stage_ == MGL_FRAGMENT);
    if (o.absolute) expect("|");
    if (swizzle.empty()) swizzle = swizzle_suffix(stage_ == MGL_FRAGMENT);
    std::string e = "(" + base + ")";
    if (!swizzle.empty() && swizzle != "xyzw") e += "." + swizzle;
    if (o.absolute) e = "abs(" + e + ")";
    if (o.negate) e = "(-" + e + ")";
    return e;
}

std::string translator::destination(std::string *mask, bool *address)
{
    *address = false;
    std::string base;
    if (peek().text == "result") {
        next();
        expect(".");
        base = result_binding(nullptr);
    } else {
        std::string n = name();
        auto it = syms_.find(n);
        if (it == syms_.end()) fail("unknown destination '" + n + "'");
        const symbol &s = it->second;
        if (s.k != TEMP && s.k != OUTPUT && s.k != ADDRESS) fail("destination is not writable");
        *address = s.k == ADDRESS;
        base = s.expr;
    }
    *mask = "";
    if (peek().text == "." && peek(1).k == IDENT) {
        std::string m = peek(1).text;
        std::string out;
        const char *order = "xyzw";
        size_t last = 0;
        bool ok = true;
        for (char c : m) {
            const char *xyzw = strchr("xyzw", c);
            const char *rgba = stage_ == MGL_FRAGMENT ? strchr("rgba", c) : nullptr;
            if (!xyzw && !rgba) {
                ok = false;
                break;
            }
            size_t k = xyzw ? (size_t)(xyzw - order) : (size_t)(rgba - "rgba");
            if (!out.empty() && k <= last) {
                ok = false;
                break;
            }
            last = k;
            out += order[k];
        }
        if (ok) {
            p_ += 2;
            *mask = out == "xyzw" ? "" : out;
        }
    }
    guard_op_ = "";
    if (accept("(")) {
        guard_op_ = condition_test(&guard_swizzle_);
        expect(")");
        if (*address) fail("conditional address writes are not supported");
    }
    return base;
}

std::string translator::guard(char component) const
{
    if (guard_op_ == "TR") return "true";
    if (guard_op_ == "FL") return "false";
    return std::string("a_CC.") + guard_swizzle_[(size_t)(strchr("xyzw", component) - "xyzw")] + " " + guard_op_ + " 0.0";
}

void translator::find_labels()
{
    for (size_t k = 0; k + 1 < t_.size(); ++k) {
        bool first = !k || t_[k - 1].text == ";" || t_[k - 1].text == ":";
        if (!first || t_[k].k != IDENT) continue;
        if (t_[k + 1].text == ":") labels_[t_[k].text] = 0;
        else if (t_[k].text == "BRA" || t_[k].text == "CAL" || t_[k].text == "RET") jumps_ = true;
    }
    int id = 0;
    for (auto &l : labels_) l.second = ++id;
}

void translator::open_block()
{
    emit("if (i_jump == 0)");
    emit("{");
    ++depth_;
}

void translator::close_block()
{
    if (depth_ != 2) fail("a branch inside other flow control is not supported");
    --depth_;
    emit("}");
}

void translator::label(const std::string &name)
{
    if (!passed_.insert(name).second) fail("redeclared label '" + name + "'");
    if (!jumps_) return;
    close_block();
    emit("if (i_jump == " + std::to_string(labels_[name]) + ") i_jump = 0;");
    open_block();
}

void translator::jump(const std::string &op)
{
    int target = -1;
    if (op != "RET") {
        std::string to = name();
        if (!labels_.count(to)) fail("unknown label '" + to + "'");
        target = labels_[to];
        repeats_ = repeats_ || op == "CAL" || passed_.count(to);
    }
    std::string when;
    if (accept("(")) {
        when = "if " + condition() + " ";
        expect(")");
    }
    expect(";");
    if (op == "BRA") {
        emit(when + "i_jump = " + std::to_string(target) + ";");
    } else if (op == "CAL") {
        int back = (int)labels_.size() + ++calls_;
        emit(when + "{ if (i_calls < 4) i_return[i_calls++] = " + std::to_string(back) + "; i_jump = " + std::to_string(target) + "; }");
        close_block();
        emit("if (i_jump == " + std::to_string(back) + ") i_jump = 0;");
        open_block();
        return;
    } else {
        emit(when + "i_jump = i_calls > 0 ? i_return[--i_calls] : -1;");
    }
    close_block();
    open_block();
}

std::string translator::condition_test(std::string *swizzle)
{
    std::string c = name();
    static const char *const tests[][2] = {{"EQ", "=="}, {"NE", "!="}, {"LT", "<"}, {"LE", "<="}, {"GT", ">"}, {"GE", ">="}};
    std::string op;
    for (const auto &t : tests)
        if (c == t[0]) op = t[1];
    if (c == "TR" || c == "FL") op = c;
    if (op.empty()) fail("unknown condition");
    *swizzle = "xyzw";
    if (accept(".")) {
        std::string s = name();
        if (s.size() == 1) s = std::string(4, s[0]);
        if (s.size() != 4 || s.find_first_not_of("xyzw") != std::string::npos) fail("bad condition swizzle");
        *swizzle = s;
    }
    uses_cc_ = true;
    return op;
}

std::string translator::condition()
{
    std::string swizzle, op = condition_test(&swizzle);
    if (op == "TR") return "true";
    if (op == "FL") return "false";
    std::set<char> comps(swizzle.begin(), swizzle.end());
    std::string out;
    for (char comp : comps) {
        out += (out.empty() ? "" : " || ") + std::string("a_CC.") + comp + " " + op + " 0.0";
    }
    return "(" + out + ")";
}

std::string translator::texture_sample(const std::string &op, const std::string &coord, const std::string &dx, const std::string &dy)
{
    expect(",");
    std::string unit_word = name();
    if (unit_word != "texture") fail("expected a texture unit");
    int unit = 0;
    if (accept("[")) {
        unit = integer();
        expect("]");
    }
    if (unit < 0 || unit > 15) fail("texture unit out of range");
    expect(",");
    std::string target;
    if (peek().k == NUMBER && peek(1).k == IDENT && peek(1).at == peek().at + peek().text.size()) {
        target = next().text;
        target += next().text;
    } else {
        target = name();
        if (peek().k == NUMBER && peek().at == t_[p_ - 1].at + target.size()) {
            target += next().text;
            if (peek().k == IDENT && peek().at == t_[p_ - 1].at + t_[p_ - 1].text.size()) target += next().text;
        }
    }
    bool shadow = !target.compare(0, 6, "SHADOW");
    std::string plain = shadow ? target.substr(6) : target;
    std::string sampler, fn, c, shadow_sampler;
    int dims;
    if (plain == "1D") sampler = "sampler1D", fn = "texture1D", dims = 1;
    else if (plain == "2D") sampler = "sampler2D", fn = "texture2D", dims = 2;
    else if (plain == "3D") sampler = "sampler3D", fn = "texture3D", dims = 3;
    else if (plain == "CUBE") sampler = "samplerCube", fn = "textureCube", dims = 3;
    else if (plain == "RECT") sampler = "sampler2DRect", fn = "texture2DRect", dims = 2;
    else fail("unknown texture target");
    if (shadow && (plain == "3D" || plain == "CUBE")) fail("unknown texture target");
    static const int gl_targets[] = {0x0DE0, 0x0DE1, 0x806F, 0x8513, 0x84F5};
    int gl_target = plain == "1D" ? gl_targets[0] : plain == "2D" ? gl_targets[1] : plain == "3D" ? gl_targets[2]
                  : plain == "CUBE" ? gl_targets[3] : gl_targets[4];
    if (texture_targets_[unit] && texture_targets_[unit] != gl_target) fail("two targets on one texture unit");
    texture_targets_[unit] = gl_target;
    std::string s = "mgl_Texture" + std::to_string(unit);
    auto have = samplers_.find(unit);
    if (have == samplers_.end()) samplers_[unit] = "uniform " + sampler + " " + s + ";";
    ++tex_;
    const char *comps = dims == 1 ? "x" : dims == 2 ? "xy" : "xyz";
    std::string q = "(" + coord + ")";
    std::string lookup;
    std::string projected = op == "TXP" && plain != "CUBE" ? q + "." + comps + " / " + q + ".w" : q + "." + comps;
    if (op == "TXL") {
        if (plain == "RECT") lookup = fn + "(" + s + ", " + q + ".xy)";
        else lookup = fn + "Lod(" + s + ", " + q + "." + comps + ", " + q + ".w)";
    } else if (op == "TXB" && stage_ == MGL_FRAGMENT && plain != "RECT") {
        lookup = fn + "(" + s + ", " + q + "." + comps + ", " + q + ".w)";
    } else if (op == "TXD") {
        lookup = fn + "GradARB(" + s + ", " + q + "." + comps + ", (" + dx + ")." + comps + ", (" + dy + ")." + comps + ")";
    } else {
        lookup = fn + "(" + s + ", " + projected + ")";
    }
    if (!shadow) return lookup;
    shadow_units_.insert(unit);
    std::string ss = "mgl_Shadow" + std::to_string(unit);
    std::string ssampler = plain == "1D" ? "sampler1DShadow" : plain == "2D" ? "sampler2DShadow" : "sampler2DRectShadow";
    std::string sfn = plain == "1D" ? "shadow1D" : plain == "2D" ? "shadow2D" : "shadow2DRect";
    samplers_[100 + unit] = "uniform " + ssampler + " " + ss + ";";
    std::string ref = op == "TXP" ? "vec3(" + q + ".xy / " + q + ".w, " + q + ".z / " + q + ".w)" : q + ".xyz";
    if (plain == "1D") ref = op == "TXP" ? "vec3(" + q + ".x / " + q + ".w, 0.0, " + q + ".z / " + q + ".w)" : "vec3(" + q + ".x, 0.0, " + q + ".z)";
    std::string compare;
    if (op == "TXL" && plain != "RECT") compare = sfn + "Lod(" + ss + ", " + ref + ", " + q + ".w)";
    else if (op == "TXB" && stage_ == MGL_FRAGMENT && plain != "RECT") compare = sfn + "(" + ss + ", " + ref + ", " + q + ".w)";
    else if (op == "TXD" && plain == "2D") compare = sfn + "GradARB(" + ss + ", " + ref + ", (" + dx + ").xy, (" + dy + ").xy)";
    else compare = sfn + "(" + ss + ", " + ref + ")";
    return "(mgl_ShadowCompare[" + std::to_string(unit) + "] != 0.0 ? " + compare + " : " + lookup + ")";
}

void translator::declaration(const std::string &word)
{
    if (word == "OPTION") {
        std::string o = name();
        options_.insert(o);
        expect(";");
        return;
    }
    if (word == "TEMP" || word == "ADDRESS") {
        do {
            std::string n = name();
            if (syms_.count(n)) fail("redeclared name '" + n + "'");
            symbol s;
            s.k = word == "TEMP" ? TEMP : ADDRESS;
            s.expr = "a_" + n;
            syms_[n] = s;
            globals_.push_back(word == "TEMP" ? "vec4 a_" + n + ";" : "ivec4 a_" + n + ";");
            if (word == "TEMP") ++temps_;
            else ++addresses_;
        } while (accept(","));
        expect(";");
        return;
    }
    if (word == "ATTRIB") {
        std::string n = name();
        expect("=");
        std::string first = name();
        if ((stage_ == MGL_VERTEX && first != "vertex") || (stage_ == MGL_FRAGMENT && first != "fragment"))
            fail("bad attribute binding");
        expect(".");
        std::vector<element> b = stage_ == MGL_VERTEX ? vertex_binding() : fragment_binding();
        symbol s;
        s.k = ATTRIB;
        s.expr = b[0].expr;
        syms_[n] = s;
        ++attribs_;
        expect(";");
        return;
    }
    if (word == "OUTPUT") {
        std::string n = name();
        expect("=");
        if (name() != "result") fail("bad output binding");
        expect(".");
        symbol s;
        s.k = OUTPUT;
        s.expr = result_binding(nullptr);
        syms_[n] = s;
        expect(";");
        return;
    }
    if (word == "ALIAS") {
        std::string n = name();
        expect("=");
        auto it = syms_.find(peek().text);
        if (it != syms_.end() && peek(1).text == ";") {
            syms_[n] = it->second;
            p_ += 2;
            return;
        }
        /* a name for a binding, a piece of an array or something that is declared further on */
        std::vector<token> meaning;
        while (peek().k != END && peek().text != ";") meaning.push_back(next());
        if (meaning.empty()) fail("expected a name");
        expect(";");
        std::vector<token> rest;
        for (size_t k = p_; k < t_.size(); ++k) {
            if (t_[k].k != IDENT || t_[k].text != n || t_[k - 1].text == ".") {
                rest.push_back(t_[k]);
                continue;
            }
            for (token part : meaning) {
                part.at = t_[k].at;
                rest.push_back(part);
            }
        }
        t_.resize(p_);
        t_.insert(t_.end(), rest.begin(), rest.end());
        return;
    }
    if (word == "PARAM") {
        std::string n = name();
        symbol s;
        s.k = PARAM;
        int size = -1;
        if (accept("[")) {
            s.array = true;
            if (peek().k == NUMBER) size = integer();
            expect("]");
        }
        expect("=");
        if (s.array) {
            expect("{");
            do {
                std::vector<element> b = binding();
                s.elems.insert(s.elems.end(), b.begin(), b.end());
            } while (accept(","));
            expect("}");
            if (size >= 0 && size != (int)s.elems.size()) fail("parameter array size mismatch");
        } else {
            s.elems = binding();
            if (s.elems.size() != 1) fail("a single parameter bound to several vectors");
        }
        s.size = (int)s.elems.size();
        params_ += s.size;
        expect(";");
        if (s.array) {
            std::string fn = "a_" + n + "_at";
            helper_text_[fn] = "vec4 " + fn + "(int i)\n{\n    i = clamp(i, 0, " + std::to_string(s.size - 1) + ");\n" +
                               array_lookup(s.elems) + "}\n";
            s.helper = fn;
        }
        syms_[n] = s;
        return;
    }
    fail("unknown declaration");
}

void translator::instruction(const std::string &word)
{
    std::string op;
    for (const char *o : opcodes)
        if (!word.compare(0, strlen(o), o) && strlen(o) > op.size()) op = o;
    if (op.empty()) fail("unknown instruction '" + word + "'");
    std::string rest = word.substr(op.size());
    bool sat = false, ssat = false, cc = false;
    if (rest.size() >= 5 && !rest.compare(rest.size() - 5, 5, "_SSAT")) {
        ssat = true;
        rest.resize(rest.size() - 5);
    } else if (rest.size() >= 4 && !rest.compare(rest.size() - 4, 4, "_SAT")) {
        sat = true;
        rest.resize(rest.size() - 4);
    }
    if (!rest.empty() && rest.back() == 'C') {
        cc = true;
        rest.pop_back();
    }
    if (rest.size() > 1 || (rest.size() == 1 && !strchr("RHX", rest[0]))) fail("unknown instruction '" + word + "'");
    ++instructions_;

    if (op == "IF") {
        bool paren = accept("(");
        std::string c = condition();
        if (paren) expect(")");
        emit("if " + c);
        emit("{");
        ++depth_;
        expect(";");
        return;
    }
    if (op == "ELSE") {
        --depth_;
        emit("}");
        emit("else");
        emit("{");
        ++depth_;
        expect(";");
        return;
    }
    if (op == "ENDIF" || op == "ENDREP" || op == "ENDLOOP") {
        if (depth_ <= 1) fail("unbalanced flow control");
        --depth_;
        emit("}");
        expect(";");
        return;
    }
    if (op == "REP" || op == "LOOP") {
        std::string count;
        if (peek().text != ";") count = source_operand();
        std::string v = "i_rep" + std::to_string(loops_++);
        if (count.empty()) emit("for (int " + v + " = 0; " + v + " < 65536; ++" + v + ")");
        else emit("for (int " + v + " = 0; " + v + " < int(" + count + ".x); ++" + v + ")");
        emit("{");
        ++depth_;
        expect(";");
        return;
    }
    if (op == "BRK") {
        if (peek().text == "(") {
            next();
            std::string c = condition();
            expect(")");
            emit("if " + c + " break;");
        } else if (peek().k == IDENT) {
            emit("if " + condition() + " break;");
        } else {
            emit("break;");
        }
        expect(";");
        return;
    }
    if (op == "KIL") {
        static const char *const tests[] = {"EQ", "NE", "LT", "LE", "GT", "GE", "TR", "FL"};
        bool test = false;
        for (const char *t : tests) test = test || (peek().text == t && !syms_.count(t));
        if (test || peek().text == "(") {
            bool paren = accept("(");
            std::string c = condition();
            if (paren) expect(")");
            emit("if " + c + " discard;");
        } else {
            std::string a = source_operand();
            emit("if (any(lessThan(" + a + ", vec4(0.0)))) discard;");
        }
        expect(";");
        return;
    }
    if (op == "BRA" || op == "CAL" || op == "RET") {
        jump(op);
        return;
    }
    if (op == "RFL" || op == "X2D" || op == "ARA" || !op.compare(0, 2, "PK") || !op.compare(0, 2, "UP"))
        fail("unsupported instruction " + op);

    std::string mask;
    bool address;
    std::string dst = destination(&mask, &address);
    std::vector<std::string> src;
    std::string value;
    if (op == "SWZ") {
        expect(",");
        std::string base = source_operand();
        std::string comps[4];
        for (int k = 0; k < 4; ++k) {
            expect(",");
            std::string sign;
            if (accept("-")) sign = "-";
            else accept("+");
            const token &c = next();
            if (c.text == "0") comps[k] = "0.0";
            else if (c.text == "1") comps[k] = sign + "1.0";
            else if (c.text.size() == 1 && strchr("xyzwrgba", c.text[0])) {
                const char *x = strchr("xyzw", c.text[0]);
                char comp = x ? c.text[0] : "xyzw"[strchr("rgba", c.text[0]) - "rgba"];
                comps[k] = sign + base + "." + comp;
            } else {
                fail("bad extended swizzle");
            }
        }
        value = "vec4(" + comps[0] + ", " + comps[1] + ", " + comps[2] + ", " + comps[3] + ")";
    } else {
        while (accept(",")) {
            if (op.size() == 3 && op[0] == 'T' && op[1] == 'X' && src.size() == (op == "TXD" ? 3 : 1)) {
                --p_;
                break;
            }
            if (op == "TEX" && src.size() == 1) {
                --p_;
                break;
            }
            src.push_back(source_operand());
        }
        auto need = [&](size_t n) {
            if (src.size() != n) fail(op + " takes " + std::to_string(n) + " operands");
        };
        const std::string &a = src.size() > 0 ? src[0] : dst;
        const std::string b = src.size() > 1 ? src[1] : "", c = src.size() > 2 ? src[2] : "";
        if (op == "ABS") need(1), value = "abs(" + a + ")";
        else if (op == "MOV") need(1), value = a;
        else if (op == "ADD") need(2), value = a + " + " + b;
        else if (op == "SUB") need(2), value = a + " - " + b;
        else if (op == "MUL") need(2), value = a + " * " + b;
        else if (op == "DIV") need(2), value = a + " / " + b + ".x";
        else if (op == "MAD") need(3), value = a + " * " + b + " + " + c;
        else if (op == "DP2") need(2), value = "vec4(dot(" + a + ".xy, " + b + ".xy))";
        else if (op == "DP2A") need(3), value = "vec4(dot(" + a + ".xy, " + b + ".xy) + " + c + ".x)";
        else if (op == "DP3") need(2), value = "vec4(dot(" + a + ".xyz, " + b + ".xyz))";
        else if (op == "DP4") need(2), value = "vec4(dot(" + a + ", " + b + "))";
        else if (op == "DPH") need(2), value = "vec4(dot(" + a + ".xyz, " + b + ".xyz) + " + b + ".w)";
        else if (op == "DST") need(2), value = "vec4(1.0, " + a + ".y * " + b + ".y, " + a + ".z, " + b + ".w)";
        else if (op == "EX2") need(1), value = "vec4(exp2(" + a + ".x))";
        else if (op == "LG2") need(1), value = "vec4(log2(" + a + ".x))";
        else if (op == "EXP") need(1), value = "vec4(exp2(floor(" + a + ".x)), fract(" + a + ".x), exp2(" + a + ".x), 1.0)";
        else if (op == "LOG")
            need(1), value = "vec4(floor(log2(abs(" + a + ".x))), abs(" + a + ".x) / exp2(floor(log2(abs(" + a + ".x)))), log2(abs(" + a +
                             ".x)), 1.0)";
        else if (op == "FLR") need(1), value = "floor(" + a + ")";
        else if (op == "FRC") need(1), value = "fract(" + a + ")";
        else if (op == "LIT") need(1), value = "mgl_lit(" + a + ")";
        else if (op == "MAX") need(2), value = "max(" + a + ", " + b + ")";
        else if (op == "MIN") need(2), value = "min(" + a + ", " + b + ")";
        else if (op == "POW") need(2), value = "vec4(mgl_pow(" + a + ".x, " + b + ".x))";
        else if (op == "RCP" && word == "RCP") need(1), value = "vec4(mgl_rcp(" + a + ".x))";
        else if (op == "RCP") need(1), value = "vec4(1.0 / " + a + ".x)";
        else if (op == "RCC") need(1), value = "vec4(mgl_rcc(" + a + ".x))";
        else if (op == "SSG") need(1), value = "sign(" + a + ")";
        else if (op == "RSQ" && word == "RSQ") need(1), value = "vec4(inversesqrt(max(abs(" + a + ".x), 1e-20)))";
        else if (op == "RSQ") need(1), value = "vec4(inversesqrt(abs(" + a + ".x)))";
        else if (op == "SGE") need(2), value = "vec4(greaterThanEqual(" + a + ", " + b + "))";
        else if (op == "SLT") need(2), value = "vec4(lessThan(" + a + ", " + b + "))";
        else if (op == "SGT") need(2), value = "vec4(greaterThan(" + a + ", " + b + "))";
        else if (op == "SLE") need(2), value = "vec4(lessThanEqual(" + a + ", " + b + "))";
        else if (op == "SEQ") need(2), value = "vec4(equal(" + a + ", " + b + "))";
        else if (op == "SNE") need(2), value = "vec4(notEqual(" + a + ", " + b + "))";
        else if (op == "SFL") need(2), value = "vec4(0.0)";
        else if (op == "STR") need(2), value = "vec4(1.0)";
        else if (op == "XPD") need(2), value = "vec4(cross(" + a + ".xyz, " + b + ".xyz), 1.0)";
        else if (op == "CMP") need(3), value = "mix(" + c + ", " + b + ", lessThan(" + a + ", vec4(0.0)))";
        else if (op == "LRP") need(3), value = "mix(" + c + ", " + b + ", " + a + ")";
        else if (op == "SCS") need(1), value = "vec4(cos(" + a + ".x), sin(" + a + ".x), 0.0, 0.0)";
        else if (op == "SIN") need(1), value = "vec4(sin(" + a + ".x))";
        else if (op == "COS") need(1), value = "vec4(cos(" + a + ".x))";
        else if (op == "NRM") need(1), value = "vec4(normalize(" + a + ".xyz), 0.0)";
        else if (op == "DDX") need(1), value = "dFdx(" + a + ")";
        else if (op == "DDY") need(1), value = "dFdy(" + a + ")";
        else if (op == "ARL" || op == "ARR") need(1), value = a;
        else if (op == "TEX" || op == "TXP" || op == "TXB" || op == "TXL") need(1), value = texture_sample(op, a);
        else if (op == "TXD") need(3), value = texture_sample(op, a, b, c);
        else fail("unsupported instruction " + op);
    }
    expect(";");
    if (sat) value = "clamp(" + value + ", 0.0, 1.0)";
    if (ssat) value = "clamp(" + value + ", -1.0, 1.0)";
    if (address) {
        std::string comps = mask.empty() ? "xyzw" : mask;
        emit("{");
        emit("    vec4 v = vec4(" + value + ");");
        for (char c : comps)
            emit("    " + dst + "." + c + " = int(" + std::string(op == "ARR" ? "floor(v." : "floor(v.") + c +
                 (op == "ARR" ? " + 0.5" : "") + "));");
        emit("}");
        return;
    }
    if (!guard_op_.empty()) {
        emit("{");
        emit("    vec4 v = vec4(" + value + ");");
        if (cc) emit("    vec4 c = a_CC;");
        for (char k : mask.empty() ? std::string("xyzw") : mask) {
            std::string part = std::string(".") + k;
            emit("    if (" + guard(k) + ") " + (cc ? "{ " + dst + part + " = v" + part + "; c" + part + " = v" + part + "; }"
                                                    : dst + part + " = v" + part + ";"));
        }
        if (cc) emit("    a_CC = c;");
        emit("}");
    } else if (mask.empty()) {
        emit(dst + " = vec4(" + value + ");");
        if (cc) emit("a_CC = " + dst + ";");
    } else {
        emit(dst + "." + mask + " = vec4(" + value + ")." + mask + ";");
        if (cc) emit("a_CC." + mask + " = " + dst + "." + mask + ";");
    }
    if (cc) uses_cc_ = true;
}

std::string translator::run(mgl_arb_info *info)
{
    bool vertex = !source_.compare(0, 10, "!!ARBvp1.0");
    bool fragment = !source_.compare(0, 10, "!!ARBfp1.0");
    if ((stage_ == MGL_VERTEX && !vertex) || (stage_ == MGL_FRAGMENT && !fragment)) throw failure{0, "bad program header"};
    t_ = lex(source_, 10);
    find_labels();
    if (jumps_) open_block();
    bool ended = false;
    while (peek().k != END) {
        std::string word = name();
        if (word == "END") {
            ended = true;
            break;
        }
        if (accept(":")) {
            label(word);
            continue;
        }
        if (word == "SHORT" || word == "LONG") word = name();
        if (word == "OPTION" || word == "TEMP" || word == "ADDRESS" || word == "ATTRIB" || word == "OUTPUT" ||
            word == "PARAM" || word == "ALIAS")
            declaration(word);
        else
            instruction(word);
    }
    if (!ended) fail("missing END");
    if (jumps_) close_block();
    if (depth_ != 1) fail("unbalanced flow control");

    std::string out = "#version 120\n";
    if (env_size_) out += std::string("uniform vec4 ") + (stage_ == MGL_VERTEX ? "mgl_VertexEnv[" : "mgl_FragmentEnv[") +
                          std::to_string(env_size_) + "];\n";
    if (local_size_) out += std::string("uniform vec4 ") + (stage_ == MGL_VERTEX ? "mgl_VertexLocal[" : "mgl_FragmentLocal[") +
                            std::to_string(local_size_) + "];\n";
    for (const auto &m : matrices_) out += "uniform mat4 " + m.first + "[" + std::to_string(m.second) + "];\n";
    if (!shadow_units_.empty()) out += "uniform float mgl_ShadowCompare[16];\n";
    for (const auto &s : samplers_) out += s.second + "\n";
    for (const std::string &g : globals_)
        if (!g.compare(0, 10, "attribute ")) out += g + "\n";
    out += "float mgl_rcp(float x)\n{\n    return (x < 0.0 ? -1.0 : 1.0) / max(abs(x), 1e-20);\n}\n";
    out += "float mgl_rcc(float x)\n{\n    return (x < 0.0 ? -1.0 : 1.0) * clamp(1.0 / max(abs(x), 1e-30), 5.42101e-20, 1.884467e19);\n}\n";
    out += "float mgl_pow(float x, float y)\n{\n    return x == 0.0 ? 0.0 : pow(x, y);\n}\n";
    out += "vec4 mgl_lit(vec4 s)\n{\n    float x = max(s.x, 0.0), y = max(s.y, 0.0), w = clamp(s.w, -127.9961, 127.9961);\n"
           "    return vec4(1.0, x, x > 0.0 ? exp2(w * log2(max(y, 1e-37))) : 0.0, 1.0);\n}\n";
    for (const std::string &h : helpers_used_) out += helper_text_[h];
    out += "void main()\n{\n";
    for (const std::string &g : globals_)
        if (g.compare(0, 10, "attribute ")) out += "    " + g.substr(0, g.size() - 1) + " = " + (g[0] == 'i' ? "ivec4(0)" : "vec4(0.0)") + ";\n";
    if (uses_cc_) out += "    vec4 a_CC = vec4(0.0);\n";
    for (const std::string &o : outputs_) out += "    vec4 " + o + " = vec4(0.0, 0.0, 0.0, 1.0);\n";
    if (jumps_) out += "    int i_jump = 0, i_calls = 0;\n    int i_return[4];\n";
    if (repeats_) out += "    for (int i_pass = 0; i_pass < 65536; ++i_pass)\n    {\n";
    for (const std::string &line : body_) out += line + "\n";
    if (repeats_) out += "    if (i_jump <= 0) break;\n    }\n";
    bool invariant = options_.count("ARB_position_invariant") != 0;
    if (stage_ == MGL_VERTEX) {
        if (invariant) out += "    gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n";
        else if (outputs_.count("o_position")) out += "    gl_Position = o_position;\n";
        if (outputs_.count("o_front_primary")) out += "    gl_FrontColor = o_front_primary;\n";
        if (outputs_.count("o_front_secondary")) out += "    gl_FrontSecondaryColor = o_front_secondary;\n";
        if (outputs_.count("o_back_primary")) out += "    gl_BackColor = o_back_primary;\n";
        if (outputs_.count("o_back_secondary")) out += "    gl_BackSecondaryColor = o_back_secondary;\n";
        if (outputs_.count("o_fog")) out += "    gl_FogFragCoord = o_fog.x;\n";
        if (outputs_.count("o_pointsize")) out += "    gl_PointSize = o_pointsize.x;\n";
        for (int k = 0; k < 8; ++k) {
            std::string n = std::to_string(k);
            if (outputs_.count("o_clip" + n))
                out += "    gl_ClipDistance[" + n + "] = mgl_ClipEnabled[" + n + "].x != 0.0 ? o_clip" + n + ".x : 1.0;\n";
        }
        for (int k = 0; k < 8; ++k)
            if (outputs_.count("o_texcoord" + std::to_string(k)))
                out += "    gl_TexCoord[" + std::to_string(k) + "] = o_texcoord" + std::to_string(k) + ";\n";
    } else {
        const char *fog = options_.count("ARB_fog_linear") ? "(gl_Fog.end - gl_FogFragCoord) * gl_Fog.scale"
                        : options_.count("ARB_fog_exp")    ? "exp(-gl_Fog.density * gl_FogFragCoord)"
                        : options_.count("ARB_fog_exp2")   ? "exp(-(gl_Fog.density * gl_FogFragCoord) * (gl_Fog.density * gl_FogFragCoord))"
                                                           : nullptr;
        std::string color = outputs_.count("o_color") ? "o_color" : outputs_.count("o_data0") ? "o_data0" : "";
        if (fog && !color.empty())
            out += "    " + color + ".rgb = mix(gl_Fog.color.rgb, " + color + ".rgb, clamp(" + fog + ", 0.0, 1.0));\n";
        if (outputs_.count("o_color")) out += "    gl_FragColor = o_color;\n";
        for (int k = 0; k < 8; ++k)
            if (outputs_.count("o_data" + std::to_string(k)))
                out += "    gl_FragData[" + std::to_string(k) + "] = o_data" + std::to_string(k) + ";\n";
        if (outputs_.count("o_depth")) out += "    gl_FragDepth = o_depth.z;\n";
    }
    out += "}\n";
    if (info) {
        info->instructions = instructions_;
        info->tex_instructions = tex_;
        info->temporaries = temps_;
        info->parameters = params_;
        info->attributes = attribs_;
        info->address_registers = addresses_;
        info->env_size = env_size_;
        info->local_size = local_size_;
        info->position_invariant = invariant;
        memcpy(info->texture_targets, texture_targets_, sizeof(texture_targets_));
        info->shadow_units = 0;
        for (int u : shadow_units_) info->shadow_units |= 1u << u;
    }
    return out;
}

}

extern "C" char *mgl_arb_translate(int stage, const char *source, size_t size, struct mgl_arb_info *info, char **error)
{
    std::string text(source, size);
    if (info) {
        memset(info, 0, sizeof(*info));
        info->error_position = -1;
    }
    try {
        translator t(stage, text);
        return strdup(t.run(info).c_str());
    } catch (const failure &f) {
        if (info) info->error_position = (int)f.at;
        if (error) {
            char line[64];
            int row = 1;
            for (size_t k = 0; k < f.at && k < text.size(); ++k) row += text[k] == '\n';
            snprintf(line, sizeof(line), "line %d: ", row);
            *error = strdup((line + f.message).c_str());
        }
        return nullptr;
    }
}
