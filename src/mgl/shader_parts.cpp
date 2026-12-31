/* A stage of a program can consist of several shaders that share their global variables. They become one source: what more than
   one of them declares stays once. Their texts come here after the preprocessor, so there are no comments and macros left. */
#include "shader_parts.h"

#include <ctype.h>
#include <map>
#include <set>

namespace mgl_glsl {

typedef std::vector<std::string> tokens;

static tokens split(const std::string &text)
{
    tokens out;
    for (size_t k = 0; k < text.size();) {
        const unsigned char ch = (unsigned char)text[k];
        size_t from = k;
        if (isspace(ch)) {
            ++k;
            continue;
        }
        if (ch == '#') {
            k = text.find('\n', k);
            if (k == std::string::npos) k = text.size();
        } else if (isalnum(ch) || ch == '_' || (ch == '.' && k + 1 < text.size() && isdigit((unsigned char)text[k + 1]))) {
            const bool number = !isalpha(ch) && ch != '_';
            for (++k; k < text.size(); ++k) {
                const unsigned char next = (unsigned char)text[k], before = (unsigned char)text[k - 1];
                if (isalnum(next) || next == '_') continue;
                if (number && (next == '.' || ((next == '+' || next == '-') && (before == 'e' || before == 'E')))) continue;
                break;
            }
        } else {
            static const char *const pairs[] = {"<<=", ">>=", "++", "--", "<<", ">>", "<=", ">=", "==", "!=", "&&", "||", "^^",
                                                "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^="};
            k += 1;
            for (const char *p : pairs)
                if (!text.compare(from, strlen(p), p)) {
                    k = from + strlen(p);
                    break;
                }
        }
        out.push_back(text.substr(from, k - from));
    }
    return out;
}

static std::string text_of(const tokens &t, size_t from, size_t to)
{
    std::string out;
    for (size_t k = from; k < to; ++k) {
        if (k > from) out += ' ';
        out += t[k];
    }
    return out;
}

static int depth_change(const std::string &t)
{
    return t == "(" || t == "[" || t == "{" ? 1 : t == ")" || t == "]" || t == "}" ? -1 : 0;
}

struct joiner {
    std::vector<std::string> lines;
    std::set<std::string> seen;
    std::map<std::string, size_t> variables;
    std::map<std::string, std::string> types;

    void whole(const std::string &text)
    {
        if (seen.insert(text).second) lines.push_back(text);
    }

    void variable(const std::string &type, const std::string &name, const std::string &size, const std::string &value)
    {
        const std::string text = type + " " + name + size + value + ";";
        auto known = variables.find(name);
        if (known == variables.end() || types[name] != type) {
            types[name] = type;
            variables[name] = lines.size();
            lines.push_back(text);
        } else if (lines[known->second].size() < text.size()) {
            lines[known->second] = text; /* with the size or the value the other one left out */
        }
    }

    /* TYPE NAME [SIZE] = VALUE, NAME ...; */
    void variables_of(const tokens &t, size_t from, size_t to)
    {
        std::string type;
        for (size_t at = from; at < to;) {
            size_t end = at, value = 0;
            for (int depth = 0; end < to && (depth || t[end] != ","); ++end) {
                if (!depth && !value && t[end] == "=") value = end;
                depth += depth_change(t[end]);
            }
            size_t name = value ? value : end;
            while (name > at && t[name - 1] == "]") {
                int depth = 0;
                do depth += depth_change(t[--name]);
                while (name > at && depth);
            }
            const size_t size = name;
            if (name-- == at || (at == from && name == at)) {
                whole(text_of(t, from, to) + ";");
                return;
            }
            if (at == from) type = text_of(t, at, name);
            variable(type, t[name], text_of(t, size, value ? value : end), value ? " " + text_of(t, value, end) : "");
            at = end + 1;
        }
    }

    void part(const tokens &t)
    {
        for (size_t at = 0; at < t.size();) {
            if (t[at] == ";" || t[at][0] == '#') {
                ++at;
                continue;
            }
            size_t end = at;
            bool call = false, body = false, value = false;
            for (int depth = 0; end < t.size(); ++end) {
                if (!depth && t[end] == ";") break;
                if (!depth && t[end] == "=") value = true;
                if (!depth && t[end] == "(" && !value && t[end - (end > at)] != "layout") call = true;
                if (!depth && t[end] == "{" && !value) body = true;
                depth += depth_change(t[end]);
                if (!depth && call && body) break;
            }
            if (body && call) lines.push_back(text_of(t, at, end < t.size() ? end + 1 : end));
            else if (body || call) whole(text_of(t, at, end) + ";");
            else variables_of(t, at, end);
            at = end + 1;
        }
    }
};

std::string join_parts(const std::vector<std::string> &parts)
{
    joiner all;
    int version = 0;
    std::set<std::string> extensions;
    std::string profile, head;
    for (const std::string &part : parts) {
        const tokens t = split(part);
        for (const std::string &line : t) {
            if (line[0] != '#') continue;
            size_t word = line.find_first_not_of(" \t", 1);
            if (word == std::string::npos) continue;
            if (!line.compare(word, 7, "version")) {
                const char *from = line.c_str() + word + 7;
                char *rest = nullptr;
                const int number = (int)strtol(from, &rest, 10);
                if (number > version) version = number, profile = rest;
            } else if (!line.compare(word, 9, "extension") && extensions.insert(line).second) {
                head += line + "\n";
            }
        }
        all.part(t);
    }
    if (version) head = "#version " + std::to_string(version) + profile + "\n" + head;
    for (const std::string &line : all.lines) head += line + "\n";
    return head;
}

}
