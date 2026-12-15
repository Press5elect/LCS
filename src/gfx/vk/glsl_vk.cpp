// PS5_GTALCS - OpenGL ES shaders made into Vulkan SPIR-V (see glsl_vk.h).
// Copyright (C) 2026 Press5elect. GPL-3.0-or-later; see LICENSE and NOTICE.
#include "gfx/vk/glsl_vk.h"

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#include <SPIRV/GlslangToSpv.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>

namespace lcs::glsl_vk {
namespace {

// ---- GL types --------------------------------------------------------------------------------
enum : unsigned {
    T_FLOAT = 0x1406, T_INT = 0x1404, T_UINT = 0x1405,
    T_VEC2 = 0x8B50, T_VEC3 = 0x8B51, T_VEC4 = 0x8B52,
    T_IVEC2 = 0x8B53, T_IVEC3 = 0x8B54, T_IVEC4 = 0x8B55,
    T_BOOL = 0x8B56, T_BVEC2 = 0x8B57, T_BVEC3 = 0x8B58, T_BVEC4 = 0x8B59,
    T_MAT2 = 0x8B5A, T_MAT3 = 0x8B5B, T_MAT4 = 0x8B5C,
    T_SAMPLER_2D = 0x8B5E, T_SAMPLER_CUBE = 0x8B60, T_SAMPLER_2D_SHADOW = 0x8B62,
};

struct TypeInfo {
    unsigned gl;
    int columns, rows;  // vectors: 1 column of `rows`; matrices: columns x rows
    bool is_int, sampler, cube;
};

const std::unordered_map<std::string, TypeInfo>& types() {
    static const std::unordered_map<std::string, TypeInfo> t = {
        {"float", {T_FLOAT, 1, 1, false, false, false}}, {"vec2", {T_VEC2, 1, 2, false, false, false}},
        {"vec3", {T_VEC3, 1, 3, false, false, false}},   {"vec4", {T_VEC4, 1, 4, false, false, false}},
        {"int", {T_INT, 1, 1, true, false, false}},      {"ivec2", {T_IVEC2, 1, 2, true, false, false}},
        {"ivec3", {T_IVEC3, 1, 3, true, false, false}},  {"ivec4", {T_IVEC4, 1, 4, true, false, false}},
        {"uint", {T_UINT, 1, 1, true, false, false}},    {"bool", {T_BOOL, 1, 1, true, false, false}},
        {"bvec2", {T_BVEC2, 1, 2, true, false, false}},  {"bvec3", {T_BVEC3, 1, 3, true, false, false}},
        {"bvec4", {T_BVEC4, 1, 4, true, false, false}},  {"mat2", {T_MAT2, 2, 2, false, false, false}},
        {"mat3", {T_MAT3, 3, 3, false, false, false}},   {"mat4", {T_MAT4, 4, 4, false, false, false}},
        {"sampler2D", {T_SAMPLER_2D, 1, 1, false, true, false}},
        {"samplerCube", {T_SAMPLER_CUBE, 1, 1, false, true, true}},
        {"sampler2DShadow", {T_SAMPLER_2D_SHADOW, 1, 1, false, true, false}},
    };
    return t;
}

// ---- glslang, once --------------------------------------------------------------------------
std::mutex g_lock;  // glslang's process state; one compile at a time keeps it simple
void init_once() {
    static bool done = false;
    if (!done) {
        glslang::InitializeProcess();
        done = true;
    }
}

// Integer constants declared at global scope (const int N = 4;), by name
using Consts = std::unordered_map<std::string, long>;

// An integer constant expression of literals, named integer constants, + - * / % and
// parentheses ("64 * 3", "N * 2"); the preprocessor has already replaced macros. False if it is
// anything else.
bool const_eval(const std::vector<std::string>& t, std::size_t b, std::size_t e, const Consts* consts, long& out) {
    std::size_t i = b;
    bool ok = true;
    std::function<long(void)> expr, term, factor;
    factor = [&]() -> long {
        if (i >= e) { ok = false; return 0; }
        if (t[i] == "(") { ++i; long v = expr(); if (i < e && t[i] == ")") ++i; else ok = false; return v; }
        if (t[i] == "-") { ++i; return -factor(); }
        if (t[i] == "+") { ++i; return factor(); }
        if (consts && !t[i].empty() && (std::isalpha(static_cast<unsigned char>(t[i][0])) || t[i][0] == '_')) {
            auto c = consts->find(t[i]);
            if (c == consts->end()) { ok = false; return 0; }
            ++i;
            return c->second;
        }
        char* end = nullptr;
        long v = std::strtol(t[i].c_str(), &end, 0);
        if (!end || (*end && *end != 'u' && *end != 'U')) ok = false;
        ++i;
        return v;
    };
    term = [&]() -> long {
        long v = factor();
        while (ok && i < e && (t[i] == "*" || t[i] == "/" || t[i] == "%")) {
            const std::string op = t[i++];
            long r = factor();
            if (op == "*") v *= r;
            else if (r == 0) ok = false;
            else v = op == "/" ? v / r : v % r;
        }
        return v;
    };
    expr = [&]() -> long {
        long v = term();
        while (ok && i < e && (t[i] == "+" || t[i] == "-")) {
            const bool add = t[i++] == "+";
            long r = term();
            v = add ? v + r : v - r;
        }
        return v;
    };
    const long v = expr();
    if (!ok || i != e) return false;
    out = v;
    return true;
}

// An array size (see const_eval): 0 if it is not a positive constant
int const_int(const std::vector<std::string>& t, std::size_t b, std::size_t e, const Consts* consts) {
    long v = 0;
    return const_eval(t, b, e, consts, v) && v > 0 && v < (1 << 20) ? int(v) : 0;
}

bool preprocess(EShLanguage stage, const std::string& src, std::string& out, std::string& log) {
    glslang::TShader sh(stage);
    const char* s = src.c_str();
    sh.setStrings(&s, 1);
    sh.setEnvInput(glslang::EShSourceGlsl, stage, glslang::EShClientNone, 0);
    glslang::TShader::ForbidIncluder inc;
    if (!sh.preprocess(GetDefaultResources(), 100, EEsProfile, false, false, EShMsgOnlyPreprocessor, &out, inc)) {
        log += sh.getInfoLog();
        return false;
    }
    return true;
}

// ---- text helpers -----------------------------------------------------------------------------
bool ident_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '_'; }
bool ident_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// Replaces whole identifiers (the preprocessed text has no comments or strings)
std::string rename(const std::string& s, const std::unordered_map<std::string, std::string>& map) {
    std::string out;
    out.reserve(s.size() + 64);
    size_t i = 0;
    while (i < s.size()) {
        char c = s[i];
        if (ident_start(c)) {
            size_t j = i;
            while (j < s.size() && ident_char(s[j])) ++j;
            std::string id = s.substr(i, j - i);
            auto it = map.find(id);
            out += it != map.end() ? it->second : id;
            i = j;
        } else if (std::isdigit(static_cast<unsigned char>(c)) || (c == '.' && i + 1 < s.size() && std::isdigit(static_cast<unsigned char>(s[i + 1])))) {
            size_t j = i;  // a number, with its exponent and suffix
            while (j < s.size() && (ident_char(s[j]) || s[j] == '.' ||
                                    ((s[j] == '+' || s[j] == '-') && (s[j - 1] == 'e' || s[j - 1] == 'E'))))
                ++j;
            out.append(s, i, j - i);
            i = j;
        } else {
            out += c;
            ++i;
        }
    }
    return out;
}

std::vector<std::string> tokens(const std::string& s) {
    std::vector<std::string> t;
    size_t i = 0;
    while (i < s.size()) {
        char c = s[i];
        if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
        size_t j = i + 1;
        if (ident_start(c)) while (j < s.size() && ident_char(s[j])) ++j;
        else if (std::isdigit(static_cast<unsigned char>(c))) while (j < s.size() && (ident_char(s[j]) || s[j] == '.')) ++j;
        t.push_back(s.substr(i, j - i));
        i = j;
    }
    return t;
}

// The preprocessed text in top-level statements: declarations end at ';', functions and their
// bodies at the closing brace, structs at the ';' after theirs.
std::vector<std::string> statements(const std::string& text) {
    std::vector<std::string> out;
    std::string cur;
    int depth = 0, paren = 0;
    bool is_struct = false;
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        cur += c;
        if (c == '(') ++paren;
        else if (c == ')') --paren;
        else if (c == '{') {
            if (depth == 0) {
                auto t = tokens(cur);
                is_struct = std::find(t.begin(), t.end(), "struct") != t.end();
            }
            ++depth;
        } else if (c == '}') {
            if (--depth == 0 && !is_struct) {
                out.push_back(cur);
                cur.clear();
            }
        } else if (c == ';' && depth == 0 && paren == 0) {
            out.push_back(cur);
            cur.clear();
            is_struct = false;
        }
    }
    if (cur.find_first_not_of(" \t\r\n") != std::string::npos) out.push_back(cur);
    return out;
}

struct Decl {
    std::string storage;  // attribute varying uniform in out
    std::string interp;   // flat / smooth / centroid ... (as written)
    std::string prec, type, name;
    int array = 1;
    bool is_array = false;
    int location = -1;    // layout(location = N) when given
};

const std::set<std::string> kInterp = {"flat", "smooth", "noperspective", "centroid", "invariant"};
const std::set<std::string> kStorage = {"attribute", "varying", "uniform", "in", "out"};
const std::set<std::string> kPrec = {"lowp", "mediump", "highp"};

// A global declaration with a storage qualifier; false for anything else (kept as written)
bool parse_decl(const std::string& stmt, std::vector<Decl>& out, std::string& err, const Consts* consts) {
    auto t = tokens(stmt);
    if (t.empty()) return false;
    size_t i = 0;
    int location = -1;
    if (t[0] == "layout") {
        // layout ( location = N , ... )
        for (i = 1; i < t.size() && t[i] != ")"; ++i)
            if (t[i] == "location" && i + 2 < t.size() && t[i + 1] == "=") location = std::atoi(t[i + 2].c_str());
        ++i;
    }
    Decl d;
    d.location = location;
    for (; i < t.size(); ++i) {
        if (kInterp.count(t[i])) d.interp += t[i] + " ";
        else if (kStorage.count(t[i])) d.storage = t[i];
        else if (kPrec.count(t[i])) d.prec = t[i];
        else break;
    }
    if (d.storage.empty() || i >= t.size()) return false;
    d.type = t[i++];
    if (d.type == "struct") {
        err += "a struct uniform or varying is not supported\n";
        return false;
    }
    if (i < t.size() && t[i] == "{") {  // an interface block (ES 3.00): an error, not dropped
        err += "the " + d.storage + " block " + d.type + " is not supported\n";
        return true;
    }
    while (i < t.size()) {
        Decl e = d;
        if (!ident_start(t[i][0])) break;
        e.name = t[i++];
        if (i < t.size() && t[i] == "[") {
            e.is_array = true;
            std::size_t j = i + 1;
            while (j < t.size() && t[j] != "]") ++j;
            e.array = const_int(t, i + 1, j, consts);
            if (e.array <= 0) {
                err += "array size of " + e.name + " is not a constant\n";
                e.array = 1;
            }
            i = j + 1;
        }
        out.push_back(e);
        if (i < t.size() && t[i] == ",") ++i;
        else break;
    }
    return true;
}

// A global integer constant (const [precision] int|uint NAME = expression;) into `consts`
void collect_const(const std::vector<std::string>& t, Consts& consts) {
    std::size_t i = 0;
    bool is_const = false;
    for (; i < t.size(); ++i) {
        if (t[i] == "const") is_const = true;
        else if (!kPrec.count(t[i])) break;
    }
    if (!is_const || i + 3 >= t.size() || (t[i] != "int" && t[i] != "uint") || t[i + 2] != "=") return;
    std::size_t e = i + 3;
    while (e < t.size() && t[e] != ";" && t[e] != ",") ++e;
    long v = 0;
    if (const_eval(t, i + 3, e, &consts, v)) consts[t[i + 1]] = v;
}

// The elements of a sampler array become samplers of their own, one binding each: name[index],
// the index a constant expression, is written lcs_sa_<name>_<index>. False (and `err`) for any
// other use of the array.
bool expand_sampler_array(std::string& body, const std::string& name, int array, const Consts& consts,
                          std::string& err) {
    std::string out;
    out.reserve(body.size() + 64);
    std::size_t i = 0;
    while (i < body.size()) {
        const char c = body[i];
        if (ident_start(c)) {
            std::size_t j = i;
            while (j < body.size() && ident_char(body[j])) ++j;
            if (body.compare(i, j - i, name) != 0) {
                out.append(body, i, j - i);
                i = j;
                continue;
            }
            std::size_t k = j, close = std::string::npos;
            while (k < body.size() && std::isspace(static_cast<unsigned char>(body[k]))) ++k;
            long v = -1;
            if (k < body.size() && body[k] == '[') {
                int depth = 0;
                for (std::size_t m = k; m < body.size(); ++m) {
                    if (body[m] == '[') ++depth;
                    else if (body[m] == ']' && --depth == 0) {
                        close = m;
                        break;
                    }
                }
                if (close != std::string::npos) {
                    const auto t = tokens(body.substr(k + 1, close - k - 1));
                    if (!const_eval(t, 0, t.size(), &consts, v)) v = -1;
                }
            }
            if (close == std::string::npos || v < 0 || v >= array) {
                err += "the sampler array " + name + " is used without a constant index in range\n";
                return false;
            }
            out += "lcs_sa_" + name + "_" + std::to_string(v);
            i = close + 1;
        } else if (std::isdigit(static_cast<unsigned char>(c))) {
            std::size_t j = i;
            while (j < body.size() && (ident_char(body[j]) || body[j] == '.')) ++j;
            out.append(body, i, j - i);
            i = j;
        } else {
            out += c;
            ++i;
        }
    }
    body = out;
    return true;
}

// Locations a varying or attribute takes
int slots(const std::string& type, int array) {
    auto it = types().find(type);
    int cols = it != types().end() ? it->second.columns : 1;
    return cols * std::max(array, 1);
}

struct Stage {
    bool es100 = true;
    std::vector<Decl> decls;
    std::string body;  // everything else, in order
    bool frag_color = false, frag_data = false;
    Consts consts;  // global integer constants (array sizes and sampler indices)
};

// Identifiers GLSL 4.50 reserves that GLSL ES 1.00 shaders may use
const char* const kReserved[] = {"texture", "sample", "buffer", "shared", "patch", "subroutine", "resource",
                                 "filter", "common", "partition", "active", "input", "output", "coherent",
                                 "volatile", "restrict", "readonly", "writeonly", "noperspective", "atomic_uint",
                                 "smooth", "layout", "centroid", "precise", "uint", "uvec2", "uvec3", "uvec4"};

bool parse_stage(EShLanguage st, const std::string& src, Stage& out, std::string& log) {
    out.es100 = src.find("#version 300") == std::string::npos && src.find("#version 310") == std::string::npos &&
                src.find("#version 320") == std::string::npos;
    std::string pre;
    if (!preprocess(st, src, pre, log)) return false;
    // drop directives (#version, #extension, #line, #pragma)
    std::string text;
    std::istringstream in(pre);
    for (std::string line; std::getline(in, line);) {
        size_t f = line.find_first_not_of(" \t");
        if (f != std::string::npos && line[f] == '#') continue;
        text += line;
        text += '\n';
    }
    std::unordered_map<std::string, std::string> ren;
    if (out.es100) {
        for (const char* r : kReserved) ren[r] = std::string("lcs_") + r;
        ren["texture2D"] = "texture";
        ren["texture2DProj"] = "textureProj";
        ren["texture2DLod"] = "textureLod";
        ren["texture2DProjLod"] = "textureProjLod";
        ren["textureCube"] = "texture";
        ren["textureCubeLod"] = "textureLod";
        ren["gl_FragColor"] = "lcs_FragColor";
        ren["gl_FragData"] = "lcs_FragData";
        // EXT_shader_texture_lod, EXT_shadow_samplers, EXT_frag_depth
        ren["texture2DLodEXT"] = "textureLod";
        ren["texture2DProjLodEXT"] = "textureProjLod";
        ren["textureCubeLodEXT"] = "textureLod";
        ren["texture2DGradEXT"] = "textureGrad";
        ren["texture2DProjGradEXT"] = "textureProjGrad";
        ren["textureCubeGradEXT"] = "textureGrad";
        ren["shadow2DEXT"] = "texture";
        ren["shadow2DProjEXT"] = "textureProj";
        ren["gl_FragDepthEXT"] = "gl_FragDepth";
    }
    // GL's point coordinate has t = 0 at the top of the point, Vulkan's at framebuffer row 0
    // (GL's bottom here): lcs_PointCoord (defined in the fragment source) turns it over
    ren["gl_PointCoord"] = "lcs_PointCoord";
    ren["main"] = "lcs_main";
    // pow(x, y) is undefined for x < 0 (GLSL ES 1.00 8.2). The game's character specular,
    // max(pow(R.V, e), 0.0), relies on what phone GPUs give: nothing (their max drops the NaN).
    // RADV's NaN survives max, and one NaN vertex turned a whole triangle black or white. lcs_pow
    // (defined in kPow) clamps the base at 0 first: the same result wherever pow is defined.
    ren["pow"] = "lcs_pow";
    std::string err;
    for (const std::string& s : statements(text)) {
        std::vector<Decl> d;
        if (parse_decl(s, d, err, &out.consts)) {
            out.decls.insert(out.decls.end(), d.begin(), d.end());  // names as the API knows them
            continue;
        }
        auto t = tokens(s);
        if (!t.empty() && t[0] == "precision") continue;  // default precision: no meaning in 4.50
        collect_const(t, out.consts);
        out.body += s;
        out.body += '\n';
    }
    if (!err.empty()) {
        log += err;
        return false;
    }
    {
        auto t = tokens(out.body);
        out.frag_color = std::find(t.begin(), t.end(), "gl_FragColor") != t.end();
        out.frag_data = std::find(t.begin(), t.end(), "gl_FragData") != t.end();
    }
    for (const Decl& d : out.decls) {
        if (d.storage != "uniform" || !d.is_array) continue;
        auto it = types().find(d.type);
        if (it != types().end() && it->second.sampler && !expand_sampler_array(out.body, d.name, d.array, out.consts, log))
            return false;
    }
    out.body = rename(out.body, ren);
    return true;
}

// See parse_stage: pow with its base clamped at 0
const char* const kPow =
    "float lcs_pow(float x, float y) { return pow(max(x, 0.0), y); }\n"
    "vec2 lcs_pow(vec2 x, vec2 y) { return pow(max(x, vec2(0.0)), y); }\n"
    "vec3 lcs_pow(vec3 x, vec3 y) { return pow(max(x, vec3(0.0)), y); }\n"
    "vec4 lcs_pow(vec4 x, vec4 y) { return pow(max(x, vec4(0.0)), y); }\n";

// The name a declared variable has in the 4.50 source
std::string shader_name(const Stage& st, const std::string& name) {
    if (!st.es100) return name;
    for (const char* r : kReserved)
        if (name == r) return std::string("lcs_") + r;
    return name;
}

std::string array_suffix(const Decl& d) { return d.is_array ? "[" + std::to_string(d.array) + "]" : ""; }

std::string prec_of(const Decl& d) { return d.prec.empty() ? "" : d.prec + " "; }

bool compile_spirv(EShLanguage st, const std::string& src, std::vector<std::uint32_t>& spirv, std::string& log) {
    glslang::TShader sh(st);
    const char* s = src.c_str();
    sh.setStrings(&s, 1);
    sh.setEnvInput(glslang::EShSourceGlsl, st, glslang::EShClientVulkan, 100);
    sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_3);
    sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_6);
    const auto msgs = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    if (!sh.parse(GetDefaultResources(), 450, ENoProfile, false, false, msgs)) {
        log += sh.getInfoLog();
        return false;
    }
    glslang::TProgram p;
    p.addShader(&sh);
    if (!p.link(msgs)) {
        log += p.getInfoLog();
        return false;
    }
    glslang::SpvOptions opt;
    opt.disableOptimizer = true;
    opt.validate = false;
    spirv.clear();
    glslang::GlslangToSpv(*p.getIntermediate(st), spirv, &opt);
    return !spirv.empty();
}

}  // namespace

const char* type_name(unsigned t) {
    for (const auto& [n, i] : types())
        if (i.gl == t) return n.c_str();
    return "?";
}

bool compile_check(bool vertex, const std::string& source, std::string& log) {
    std::lock_guard lk(g_lock);
    init_once();
    Stage st;
    return parse_stage(vertex ? EShLangVertex : EShLangFragment, source, st, log);
}

bool link(const std::string& vs_source, const std::string& fs_source, const std::map<std::string, int>& bound,
          Program& out) {
    std::lock_guard lk(g_lock);
    init_once();
    out = Program{};
    Stage vs, fs;
    if (!parse_stage(EShLangVertex, vs_source, vs, out.log) || !parse_stage(EShLangFragment, fs_source, fs, out.log)) {
        out.log = "compile: " + out.log;
        return false;
    }

    // uniforms: the vertex stage's, then the fragment stage's new ones
    std::vector<std::pair<Decl, const Stage*>> unis;
    std::set<std::string> seen;
    for (const Stage* st : {&vs, &fs})
        for (const Decl& d : st->decls) {
            if (d.storage != "uniform") continue;
            if (seen.count(d.name)) {
                for (auto& [u, s] : unis)
                    if (u.name == d.name && (u.type != d.type || u.array != d.array)) {
                        out.log += "uniform " + d.name + " differs between the stages\n";
                        return false;
                    }
                continue;
            }
            seen.insert(d.name);
            unis.emplace_back(d, st);
        }
    // Each stage declares only the uniforms it declared itself (a name of the other stage's may be
    // one of its own globals), the block members at their std140 offsets in the shared block
    auto declares = [](const Stage& st, const std::string& name) {
        for (const Decl& x : st.decls)
            if (x.storage == "uniform" && x.name == name) return true;
        return false;
    };
    unsigned offset = 0, binding = 1;
    int location = 0;
    std::string block_vs, block_fs, samplers_vs, samplers_fs;
    for (auto& [d, st] : unis) {
        const bool in_vs = declares(vs, d.name), in_fs = declares(fs, d.name);
        auto it = types().find(d.type);
        if (it == types().end()) {
            out.log += "uniform type " + d.type + " is not supported\n";
            return false;
        }
        const TypeInfo& ti = it->second;
        Uniform u;
        u.name = d.name;
        u.gl_type = ti.gl;
        u.array = d.array;
        u.location = location;
        location += d.array;
        u.columns = ti.columns;
        u.rows = ti.rows;
        u.is_int = ti.is_int;
        if (ti.sampler) {
            if (binding + unsigned(d.array) - 1 > kMaxSamplers) {
                out.log += "more than 16 samplers\n";
                return false;
            }
            u.sampler = true;
            u.cube = ti.cube;
            u.binding = binding;  // array element e: binding + e (see expand_sampler_array)
            binding += unsigned(d.array);
            for (int e = 0; e < (d.is_array ? d.array : 1); ++e) {
                const std::string name = d.is_array ? "lcs_sa_" + d.name + "_" + std::to_string(e) : "";
                const std::string decl = "layout(set = 0, binding = " + std::to_string(u.binding + unsigned(e)) +
                                         ") uniform " + prec_of(d) + d.type + " ";
                if (in_vs) samplers_vs += decl + (d.is_array ? name : shader_name(vs, d.name)) + ";\n";
                if (in_fs) samplers_fs += decl + (d.is_array ? name : shader_name(fs, d.name)) + ";\n";
            }
        } else {
            // std140
            unsigned size, align;
            if (ti.columns > 1) {
                size = unsigned(ti.columns) * 16;
                align = 16;
            } else {
                size = unsigned(ti.rows) * 4;
                align = ti.rows == 1 ? 4 : ti.rows == 2 ? 8 : 16;
            }
            if (d.is_array) {
                u.stride = (size + 15) & ~15u;
                align = 16;
            } else {
                u.stride = size;
            }
            offset = (offset + align - 1) & ~(align - 1);
            u.offset = offset;
            offset += d.is_array ? u.stride * unsigned(d.array) : size;
            const std::string member = "    layout(offset = " + std::to_string(u.offset) + ") " + prec_of(d) + d.type + " ";
            if (in_vs) block_vs += member + shader_name(vs, d.name) + array_suffix(d) + ";\n";
            if (in_fs) block_fs += member + shader_name(fs, d.name) + array_suffix(d) + ";\n";
        }
        out.uniforms.push_back(u);
    }
    out.block_size = (offset + 15) & ~15u;

    // attributes
    std::vector<Decl> attrs;
    for (const Decl& d : vs.decls)
        if (d.storage == "attribute" || d.storage == "in") attrs.push_back(d);
    std::set<int> used;
    std::vector<int> loc(attrs.size(), -1);
    for (size_t i = 0; i < attrs.size(); ++i) {
        if (attrs[i].location >= 0) loc[i] = attrs[i].location;
        else if (auto b = bound.find(attrs[i].name); b != bound.end()) loc[i] = b->second;
        if (loc[i] >= 0)
            for (int k = 0; k < slots(attrs[i].type, attrs[i].array); ++k) used.insert(loc[i] + k);
    }
    for (size_t i = 0; i < attrs.size(); ++i) {
        if (loc[i] >= 0) continue;
        int n = slots(attrs[i].type, attrs[i].array), l = 0;
        for (;; ++l) {
            bool free = true;
            for (int k = 0; k < n; ++k) free = free && !used.count(l + k);
            if (free) break;
        }
        loc[i] = l;
        for (int k = 0; k < n; ++k) used.insert(l + k);
    }
    std::string vs_in;
    for (size_t i = 0; i < attrs.size(); ++i) {
        auto it = types().find(attrs[i].type);
        out.attributes.push_back({attrs[i].name, it != types().end() ? it->second.gl : T_VEC4, loc[i]});
        vs_in += "layout(location = " + std::to_string(loc[i]) + ") in " + prec_of(attrs[i]) + attrs[i].type + " " +
                 shader_name(vs, attrs[i].name) + array_suffix(attrs[i]) + ";\n";
    }

    // varyings, matched by name
    std::map<std::string, int> vary;
    int next = 0;
    std::string vs_out, fs_in, fs_out;
    for (const Decl& d : vs.decls) {
        if (d.storage != "varying" && d.storage != "out") continue;
        vary[d.name] = next;
        vs_out += "layout(location = " + std::to_string(next) + ") " + d.interp + "out " + prec_of(d) + d.type + " " +
                  shader_name(vs, d.name) + array_suffix(d) + ";\n";
        next += slots(d.type, d.array);
    }
    int frag_out = 0;
    for (const Decl& d : fs.decls) {
        if (d.storage == "varying" || d.storage == "in") {
            int l;
            if (auto it = vary.find(d.name); it != vary.end()) l = it->second;
            else {
                l = next;
                next += slots(d.type, d.array);
            }
            fs_in += "layout(location = " + std::to_string(l) + ") " + d.interp + "in " + prec_of(d) + d.type + " " +
                     shader_name(fs, d.name) + array_suffix(d) + ";\n";
        } else if (d.storage == "out") {
            int l = d.location >= 0 ? d.location : frag_out;
            frag_out = l + slots(d.type, d.array);
            fs_out += "layout(location = " + std::to_string(l) + ") out " + prec_of(d) + d.type + " " + d.name +
                      array_suffix(d) + ";\n";
        }
    }
    if (fs.frag_color) fs_out += "layout(location = 0) out vec4 lcs_FragColor;\n";
    if (fs.frag_data) fs_out += "layout(location = 0) out vec4 lcs_FragData[1];\n";

    const std::string head = std::string("#version 450\n") + kPow;
    auto ublock = [](const std::string& members) {
        return members.empty() ? std::string()
                               : "layout(std140, set = 0, binding = 0) uniform LcsUniforms {\n" + members + "};\n";
    };
    std::string vsrc = head + ublock(block_vs) + samplers_vs + vs_in + vs_out + vs.body +
                       "void main() {\n    lcs_main();\n    gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;\n}\n";
    std::string fsrc = head + "#define lcs_PointCoord vec2(gl_PointCoord.x, 1.0 - gl_PointCoord.y)\n" + ublock(block_fs) +
                       samplers_fs + fs_in + fs_out + fs.body + "void main() { lcs_main(); }\n";
    std::string log;
    if (!compile_spirv(EShLangVertex, vsrc, out.vs, log)) {
        out.log = "vertex shader:\n" + log + "\n--- source:\n" + vsrc;
        return false;
    }
    if (!compile_spirv(EShLangFragment, fsrc, out.fs, log)) {
        out.log = "fragment shader:\n" + log + "\n--- source:\n" + fsrc;
        return false;
    }
    return true;
}

}  // namespace lcs::glsl_vk
