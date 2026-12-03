// SPDX-License-Identifier: GPL-2.0-or-later
// Film fit (gpu_v2/gpu/film_fit.h): runs the film pixel shader before and after the rewrite in a
// small SPIR-V interpreter, over the pixels of the game's full-screen film quad, for several screen
// shapes. Checks the complete 16:9 picture (proportions, centring, black outside, no padding rows,
// half-texel insets), both triangles, and that draws that do not match are bit-for-bit unchanged.
// The built-in modules have the recompiler's shape for b03b3012/3c0d3fe8 (RGB, BGR, no output).
// Optional: more modules (e.g. the dumped .spv permutations) as arguments; --write DIR writes the
// rewritten modules for spirv-val; --source PORT_DIR checks the wiring in the sources.
// c++ -std=c++20 -O2 -I port/gpu_v2/gpu port/tests/test_film_fit.cpp
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include "film_fit.h"

using iss::film_fit::Word;
static int failures = 0, checks = 0;
#define CHECK(x) \
    do { ++checks; if (!(x)) { ++failures; if (failures < 40) std::printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static float F(Word w) { float f; std::memcpy(&f, &w, 4); return f; }
static Word W(float f) { Word w; std::memcpy(&w, &f, 4); return w; }

// ---- A module with the recompiler's shape (ids as in the dumped b03b3012_0.spv).
struct Asm {
    std::vector<Word> w{0x07230203u, 0x00010600u, 0, 300, 0};
    void op(Word opcode, std::initializer_list<Word> ops) {
        w.push_back(Word((ops.size() + 1) << 16) | opcode);
        w.insert(w.end(), ops);
    }
    void op_str(Word opcode, std::initializer_list<Word> pre, const char* s, std::initializer_list<Word> post = {}) {
        std::vector<Word> words(pre);
        const size_t n = std::strlen(s) / 4 + 1;
        std::vector<Word> text(n, 0);
        std::memcpy(text.data(), s, std::strlen(s));
        words.insert(words.end(), text.begin(), text.end());
        words.insert(words.end(), post);
        w.push_back(Word((words.size() + 1) << 16) | opcode);
        w.insert(w.end(), words.begin(), words.end());
    }
};
enum Shape { Rgb, Bgr, NoOutput };
static std::vector<Word> MakeFilmShader(const char* hash, Word brightness_dword, Shape shape) {
    Asm a;
    for (Word cap : {1u, 35u, 52u, 5284u}) a.op(17, {cap});
    a.op_str(10, {}, "SPV_KHR_fragment_shader_barycentric");
    a.op_str(11, {82}, "GLSL.std.450");
    a.op(14, {0, 1});
    if (shape == NoOutput) a.op_str(15, {4, 70}, "main", {46, 48, 49, 53, 60, 63, 65, 68});
    else a.op_str(15, {4, 70}, "main", {46, 48, 49, 53, 55, 60, 63, 65, 68});
    a.op(16, {70, 7});
    a.op_str(7, {1}, hash);
    a.op(71, {44, 2});
    const Word offsets[] = {0, 4, 8, 12, 16, 32, 48};
    for (Word m = 0; m < 7; ++m) a.op(72, {44, m, 35, offsets[m]});
    a.op(71, {48, 11, 5286});
    a.op(71, {49, 11, 18});
    a.op(71, {49, 14});
    a.op(71, {53, 30, 0});
    a.op(71, {53, 5285});
    if (shape != NoOutput) a.op(71, {55, 30, 0});
    a.op(71, {56, 6, 4});
    a.op(71, {57, 2});
    a.op(72, {57, 0, 35, 0});
    a.op(71, {60, 33, 0}); a.op(71, {60, 34, 0}); a.op(71, {60, 24});
    a.op(71, {63, 33, 1}); a.op(71, {63, 34, 0});
    a.op(71, {65, 33, 2}); a.op(71, {65, 34, 0});
    a.op(71, {68, 33, 3}); a.op(71, {68, 34, 0});
    a.op(19, {2}); a.op(20, {3}); a.op(22, {8, 32}); a.op(21, {9, 32, 1}); a.op(21, {10, 32, 0});
    a.op(23, {12, 8, 2}); a.op(23, {13, 9, 2}); a.op(23, {14, 10, 2}); a.op(23, {16, 8, 3});
    a.op(23, {20, 8, 4}); a.op(23, {22, 10, 4});
    a.op(43, {10, 29, 1}); a.op(43, {10, 30, 0}); a.op(43, {10, 50, 3}); a.op(43, {10, 74, 4});
    a.op(43, {10, 77, 8}); a.op(43, {10, 79, 2});
    a.op(32, {35, 1, 8}); a.op(32, {36, 1, 10}); a.op(32, {38, 3, 8});
    a.op(30, {44, 8, 8, 8, 8, 22, 22, 14}); a.op(32, {45, 9, 44});
    a.op(32, {47, 1, 16});
    a.op(28, {51, 20, 50}); a.op(32, {52, 1, 51});
    a.op(32, {54, 3, 20});
    a.op(29, {56, 10}); a.op(30, {57, 56}); a.op(32, {58, 12, 57}); a.op(32, {59, 12, 10});
    a.op(25, {61, 8, 1, 0, 0, 0, 1, 0}); a.op(32, {62, 0, 61}); a.op(27, {64, 61});
    a.op(26, {66}); a.op(32, {67, 0, 66});
    a.op(33, {69, 2});
    a.op(32, {73, 9, 10});
    a.op(43, {10, 107, 0xFFFFFFFEu}); a.op(43, {10, 129, brightness_dword});
    a.op(43, {8, 133, W(1.16412353515625f)}); a.op(43, {8, 135, W(-0.8134765625f)});
    a.op(43, {8, 138, W(-0.391448974609375f)}); a.op(43, {8, 141, W(1.595794677734375f)});
    a.op(43, {8, 144, W(2.017822265625f)}); a.op(43, {8, 147, W(0.529705047607421875f)});
    a.op(43, {8, 149, W(-0.870655059814453125f)}); a.op(43, {8, 151, W(-1.081668853759765625f)});
    a.op(43, {8, 160, W(1.0f)});
    a.op(59, {45, 46, 9}); a.op(59, {47, 48, 1}); a.op(59, {36, 49, 1}); a.op(59, {52, 53, 1});
    if (shape != NoOutput) a.op(59, {54, 55, 3});
    a.op(59, {58, 60, 12}); a.op(59, {62, 63, 0}); a.op(59, {62, 65, 0}); a.op(59, {67, 68, 0});
    a.op(54, {2, 70, 0, 69});
    a.op(248, {71});
    if (shape != NoOutput) {
        a.op(65, {73, 75, 46, 74, 30}); a.op(61, {10, 76, 75}); a.op(203, {10, 78, 76, 30, 77});
        a.op(194, {10, 80, 78, 79});
        a.op(61, {10, 81, 49}); a.op(12, {16, 83, 82, 77, 48, 81}); a.op(81, {8, 84, 83, 1});
        a.op(61, {10, 85, 49}); a.op(12, {16, 86, 82, 77, 48, 85}); a.op(81, {8, 87, 86, 2});
        a.op(65, {35, 88, 53, 30, 30}); a.op(61, {8, 89, 88});
        a.op(65, {35, 90, 53, 29, 30}); a.op(61, {8, 91, 90});
        a.op(131, {8, 92, 91, 89}); a.op(12, {8, 93, 82, 50, 92, 84, 89});
        a.op(65, {35, 94, 53, 30, 30}); a.op(61, {8, 95, 94});
        a.op(65, {35, 96, 53, 79, 30}); a.op(61, {8, 97, 96});
        a.op(131, {8, 98, 97, 95}); a.op(12, {8, 99, 82, 50, 98, 87, 93});
        a.op(124, {10, 100, 99});
        a.op(65, {35, 101, 53, 30, 29}); a.op(61, {8, 102, 101});
        a.op(65, {35, 103, 53, 29, 29}); a.op(61, {8, 104, 103});
        a.op(131, {8, 105, 104, 102}); a.op(12, {8, 106, 82, 50, 105, 84, 102});
        a.op(199, {10, 108, 107, 100});
        a.op(65, {35, 109, 53, 30, 29}); a.op(61, {8, 110, 109});
        a.op(65, {35, 111, 53, 79, 29}); a.op(61, {8, 112, 111});
        a.op(131, {8, 113, 112, 110}); a.op(12, {8, 114, 82, 50, 113, 87, 106});
        a.op(124, {8, 115, 108});
        a.op(80, {12, 116, 115, 114});
        a.op(61, {61, 117, 63}); a.op(61, {66, 118, 68}); a.op(86, {64, 119, 117, 118});
        a.op(87, {20, 120, 119, 116, 0}); a.op(81, {8, 121, 120, 0});
        a.op(80, {12, 122, 115, 114});
        a.op(61, {61, 123, 65}); a.op(61, {66, 124, 68}); a.op(86, {64, 125, 123, 124});
        a.op(87, {20, 126, 125, 122, 0}); a.op(81, {8, 127, 126, 0}); a.op(81, {8, 128, 126, 1});
        a.op(128, {10, 130, 129, 80}); a.op(65, {59, 131, 60, 30, 130}); a.op(61, {10, 132, 131});
        a.op(133, {8, 134, 133, 121}); a.op(133, {8, 136, 128, 135}); a.op(129, {8, 137, 136, 134});
        a.op(133, {8, 139, 127, 138}); a.op(129, {8, 140, 139, 137});
        a.op(133, {8, 142, 128, 141}); a.op(129, {8, 143, 142, 134});
        a.op(133, {8, 145, 127, 144}); a.op(129, {8, 146, 145, 134});
        a.op(129, {8, 148, 147, 140}); a.op(129, {8, 150, 149, 143}); a.op(129, {8, 152, 151, 146});
        a.op(124, {8, 153, 132});
        a.op(133, {8, 154, 153, 148}); a.op(133, {8, 155, 153, 150}); a.op(133, {8, 156, 153, 152});
        a.op(65, {38, 157, 55, 30}); a.op(62, {157, shape == Bgr ? 155u : 156u});
        a.op(65, {38, 158, 55, 29}); a.op(62, {158, 154});
        a.op(65, {38, 159, 55, 79}); a.op(62, {159, shape == Bgr ? 156u : 155u});
        a.op(65, {38, 161, 55, 50}); a.op(62, {161, 160});
    }
    a.op(249, {72});
    a.op(248, {72});
    a.op(253, {});
    a.op(56, {});
    a.w[3] = 162;
    return a.w;
}

// ---- A SPIR-V interpreter for these fragment shaders (one invocation, straight-line blocks).
struct Inputs {
    float attr[3][2];   // per-vertex U, V
    float bary[3];
    int size[3][2];     // by binding: 1 = luma, 2 = chroma
};
struct Outputs {
    Word color[4]{};
    bool stored[4]{};
    float coord[3][2]{};
    Word coord_bits[3][2]{};
    bool sampled[3]{};
};
struct V { int n = 1; Word c[4]{}; };
enum Kind { KOther, KBary, KSampleId, KPerVertex, KPush, KSsbo, KImage, KSampler, KOutput };
struct Program {
    std::vector<Word> code;
    std::vector<size_t> body;              // instruction offsets of the function
    std::unordered_map<Word, size_t> label;  // label id -> index in body
    std::vector<V> constants;
    std::vector<bool> is_constant;
    std::vector<int> kind, binding;
    std::vector<int> components;           // per type id
    Word bound = 0;
};
static Program Prepare(const std::vector<Word>& code) {
    Program p;
    p.code = code;
    p.bound = code[3];
    p.constants.resize(p.bound); p.is_constant.resize(p.bound); p.kind.resize(p.bound);
    p.binding.resize(p.bound, -1); p.components.resize(p.bound, 1);
    std::unordered_map<Word, Word> builtin, pointee, storage, type_op;
    std::unordered_map<Word, bool> per_vertex;
    std::vector<std::pair<Word, Word>> vars;  // id, pointer type
    bool in_function = false;
    for (size_t i = 5; i < code.size();) {
        const Word count = code[i] >> 16, opcode = code[i] & 0xFFFF;
        const Word* o = &code[i + 1];
        switch (opcode) {
        case 71:
            if (o[1] == 11) builtin[o[0]] = o[2];
            if (o[1] == 33) p.binding[o[0]] = int(o[2]);
            if (o[1] == 5285) per_vertex[o[0]] = true;
            break;
        case 23: p.components[o[0]] = int(o[2]); type_op[o[0]] = opcode; break;
        case 32: pointee[o[0]] = o[2]; storage[o[0]] = o[1]; break;
        case 25: case 26: type_op[o[0]] = opcode; break;
        case 43: p.constants[o[1]].c[0] = o[2]; p.is_constant[o[1]] = true; break;
        case 59: vars.push_back({o[1], o[0]}); break;
        case 54: in_function = true; break;
        case 56: in_function = false; break;
        default: break;
        }
        if (in_function && opcode != 54) {
            if (opcode == 248) p.label[o[0]] = p.body.size();
            p.body.push_back(i);
        }
        i += count;
    }
    for (const auto& [id, type] : vars) {
        const Word sc = storage[type], t = pointee[type];
        int k = KOther;
        if (builtin.count(id) && builtin[id] == 5286) k = KBary;
        else if (builtin.count(id) && builtin[id] == 18) k = KSampleId;
        else if (per_vertex.count(id)) k = KPerVertex;
        else if (sc == 9) k = KPush;
        else if (sc == 12) k = KSsbo;
        else if (sc == 0 && type_op[t] == 25) k = KImage;
        else if (sc == 0 && type_op[t] == 26) k = KSampler;
        else if (sc == 3) k = KOutput;
        p.kind[id] = k;
    }
    return p;
}
static Outputs Run(const Program& p, const Inputs& in) {
    Outputs out;
    std::vector<V> val(p.bound);
    struct Ptr { Word var = 0; Word idx[3]{}; int n = 0; };
    std::vector<Ptr> ptr(p.bound);
    const auto get = [&](Word id) -> const V& { return p.is_constant[id] ? p.constants[id] : val[id]; };
    const auto f = [&](Word id, int c = 0) { return F(get(id).c[c]); };
    const auto u = [&](Word id, int c = 0) { return get(id).c[c]; };
    const auto setf = [&](Word id, float x) { val[id] = {}; val[id].c[0] = W(x); };
    const auto setu = [&](Word id, Word x) { val[id] = {}; val[id].c[0] = x; };
    const auto resolve = [&](Word id) { return p.kind[id] != KOther || ptr[id].var == 0 ? Ptr{id, {}, 0} : ptr[id]; };
    for (size_t pc = 0; pc < p.body.size(); ++pc) {
        const size_t at = p.body[pc];
        const Word count = p.code[at] >> 16, opcode = p.code[at] & 0xFFFF;
        const Word* o = &p.code[at + 1];
        switch (opcode) {
        case 248: break;
        case 249: pc = p.label.at(o[0]); break;
        case 253: return out;
        case 65: {
            Ptr q = resolve(o[2]);
            for (Word k = 3; k < count - 1; ++k) q.idx[q.n++] = u(o[k]);
            ptr[o[1]] = q;
            break;
        }
        case 61: {
            const Ptr q = ptr[o[2]].var ? ptr[o[2]] : Ptr{o[2], {}, 0};
            V r{};
            switch (p.kind[q.var]) {
            case KSampleId: r.c[0] = 0; break;
            case KPerVertex: r.c[0] = W(in.attr[q.idx[0]][q.idx[1]]); break;
            case KPush: r.c[0] = 0; break;           // buf_offsets0.x
            case KSsbo: r.c[0] = W(1.25f); break;    // brightness
            case KImage: r.c[0] = Word(p.binding[q.var]); break;
            case KSampler: break;
            default: std::printf("load from unknown variable %u\n", q.var); std::exit(2);
            }
            val[o[1]] = r;
            break;
        }
        case 62: {
            const Ptr q = ptr[o[0]];
            if (p.kind[q.var] != KOutput || q.n != 1 || q.idx[0] > 3) { std::printf("bad store\n"); std::exit(2); }
            out.color[q.idx[0]] = u(o[1]);
            out.stored[q.idx[0]] = true;
            break;
        }
        case 12: {
            const Word inst = o[3];
            if (inst == 77) {  // InterpolateAtSample(bary, sample)
                V r{}; r.n = 3;
                for (int k = 0; k < 3; ++k) r.c[k] = W(in.bary[k]);
                val[o[1]] = r;
            } else if (inst == 50) setf(o[1], std::fma(f(o[4]), f(o[5]), f(o[6])));
            else if (inst == 37) setf(o[1], std::fmin(f(o[4]), f(o[5])));
            else if (inst == 40) setf(o[1], std::fmax(f(o[4]), f(o[5])));
            else if (inst == 43) setf(o[1], std::fmin(std::fmax(f(o[4]), f(o[5])), f(o[6])));
            else if (inst == 4) setf(o[1], std::fabs(f(o[4])));
            else { std::printf("ext inst %u\n", inst); std::exit(2); }
            break;
        }
        case 129: setf(o[1], f(o[2]) + f(o[3])); break;
        case 131: setf(o[1], f(o[2]) - f(o[3])); break;
        case 133: setf(o[1], f(o[2]) * f(o[3])); break;
        case 136: setf(o[1], f(o[2]) / f(o[3])); break;
        case 128: setu(o[1], u(o[2]) + u(o[3])); break;
        case 132: setu(o[1], u(o[2]) * u(o[3])); break;
        case 199: setu(o[1], u(o[2]) & u(o[3])); break;
        case 194: setu(o[1], u(o[2]) >> u(o[3])); break;
        case 195: setu(o[1], Word(std::int32_t(u(o[2])) >> u(o[3]))); break;
        case 203: setu(o[1], (u(o[2]) >> u(o[3])) & (u(o[4]) >= 32 ? ~0u : ((1u << u(o[4])) - 1))); break;
        case 124: val[o[1]] = get(o[2]); break;
        case 111: setf(o[1], float(std::int32_t(u(o[2])))); break;
        case 180: setu(o[1], f(o[2]) == f(o[3])); break;
        case 184: setu(o[1], f(o[2]) < f(o[3])); break;
        case 186: setu(o[1], f(o[2]) > f(o[3])); break;
        case 188: setu(o[1], f(o[2]) <= f(o[3])); break;
        case 190: setu(o[1], f(o[2]) >= f(o[3])); break;
        case 170: setu(o[1], u(o[2]) == u(o[3])); break;
        case 173: setu(o[1], std::int32_t(u(o[2])) > std::int32_t(u(o[3]))); break;
        case 175: setu(o[1], std::int32_t(u(o[2])) >= std::int32_t(u(o[3]))); break;
        case 166: setu(o[1], u(o[2]) || u(o[3])); break;
        case 167: setu(o[1], u(o[2]) && u(o[3])); break;
        case 169: val[o[1]] = u(o[2]) ? get(o[3]) : get(o[4]); break;
        case 80: {
            V r{}; r.n = 0;
            for (Word k = 2; k + 1 < count; ++k)
                for (int c = 0; c < get(o[k]).n; ++c) r.c[r.n++] = get(o[k]).c[c];
            val[o[1]] = r;
            break;
        }
        case 81: setu(o[1], get(o[2]).c[o[3]]); break;
        case 86: val[o[1]] = get(o[2]); break;
        case 87: {
            const int b = int(u(o[2]));
            out.sampled[b] = true;
            out.coord[b][0] = f(o[3], 0); out.coord[b][1] = f(o[3], 1);
            out.coord_bits[b][0] = u(o[3], 0); out.coord_bits[b][1] = u(o[3], 1);
            V r{}; r.n = 4;
            r.c[0] = W(b == 1 ? 0.5f : 0.45f); r.c[1] = W(b == 1 ? 0.0f : 0.55f); r.c[3] = W(1.0f);
            val[o[1]] = r;
            break;
        }
        case 103: {
            const int b = int(u(o[2]));
            V r{}; r.n = 2;
            r.c[0] = Word(in.size[b][0]); r.c[1] = Word(in.size[b][1]);
            val[o[1]] = r;
            break;
        }
        default: std::printf("opcode %u not interpreted\n", opcode); std::exit(2);
        }
    }
    return out;
}

// ---- The film quad: strip (1,1)(-1,1)(1,-1)(-1,-1); triangles (0,1,2) and (2,1,3).
struct Scenario {
    const char* name;
    int sw, sh;            // output size
    float uv[4][2];        // per strip vertex
    int luma[2], chroma[2];
    bool expect_fit;
};
static const double kCorner[4][2] = {{1, 1}, {0, 1}, {1, 0}, {0, 0}};  // (x, y) in 0..1 per vertex
static const int kTri[2][3] = {{0, 1, 2}, {2, 1, 3}};

// Barycentrics of (x, y) (0..1 screen units) in triangle t; false if outside.
static bool Bary(int t, double x, double y, double b[3]) {
    const double* A = kCorner[kTri[t][0]]; const double* B = kCorner[kTri[t][1]]; const double* C = kCorner[kTri[t][2]];
    const double d = (B[1] - C[1]) * (A[0] - C[0]) + (C[0] - B[0]) * (A[1] - C[1]);
    b[0] = ((B[1] - C[1]) * (x - C[0]) + (C[0] - B[0]) * (y - C[1])) / d;
    b[1] = ((C[1] - A[1]) * (x - C[0]) + (A[0] - C[0]) * (y - C[1])) / d;
    b[2] = 1 - b[0] - b[1];
    return b[0] >= -1e-12 && b[1] >= -1e-12 && b[2] >= -1e-12;
}
static Inputs MakeInputs(const Scenario& s, int t, const double b[3], int rotate = 0) {
    Inputs in{};
    for (int k = 0; k < 3; ++k) {
        const int src = (k + rotate) % 3;
        const int vtx = kTri[t][src];
        in.attr[k][0] = s.uv[vtx][0]; in.attr[k][1] = s.uv[vtx][1];
        in.bary[k] = float(b[src]);
    }
    in.size[1][0] = s.luma[0]; in.size[1][1] = s.luma[1];
    in.size[2][0] = s.chroma[0]; in.size[2][1] = s.chroma[1];
    return in;
}

// The game's crop for an output shape (cover fit), as traced on 3440x1440; `inset` adds the
// traced extra top row.
static Scenario GameCrop(const char* name, int sw, int sh, bool inset = false) {
    Scenario s{name, sw, sh, {}, {1920, 1088}, {960, 544}, true};
    const double a = double(sw) / sh, ac = 16.0 / 9.0;
    double u0 = 0, u1 = 1, v0 = 0, v1 = 1080.0 / 1088;
    if (a > ac + 1e-9) {
        const double rows = 1080 * ac / a;
        v0 = (540 - rows / 2 + (inset ? 1.0 : 0.0)) / 1088; v1 = (540 + rows / 2) / 1088;
    } else if (a < ac - 1e-9) {
        const double cols = 1920 * a / ac;
        u0 = (960 - cols / 2) / 1920; u1 = (960 + cols / 2) / 1920;
    } else {
        s.expect_fit = false;
    }
    const float uv[4][2] = {{float(u1), float(v0)}, {float(u0), float(v0)}, {float(u1), float(v1)}, {float(u0), float(v1)}};
    std::memcpy(s.uv, uv, sizeof(uv));
    return s;
}

static void CheckScenario(const Program& original, const Program& fitted, const Scenario& s, const char* module) {
    const int failures_before = failures;
    const double ac = 16.0 / 9.0, a = double(s.sw) / s.sh;
    double umin = 1e9, umax = -1e9, vmin = 1e9, vmax = -1e9;
    for (const auto& c : s.uv) { umin = std::min<double>(umin, c[0]); umax = std::max<double>(umax, c[0]); vmin = std::min<double>(vmin, c[1]); vmax = std::max<double>(vmax, c[1]); }
    const double full_v = 1080.0 / 1088;
    const bool measured = std::strstr(s.name, "traced") || std::strstr(s.name, "inset");
    const double tol_u = measured ? 0.0025 : 3e-5, tol_v = measured ? 0.0025 : 3e-5;
    double min_luma_v = 9, max_luma_v = -9, min_luma_u = 9, max_luma_u = -9;
    const auto eval = [&](double x, double y, int row_or_col, std::vector<int>* black_line) {
        for (int t = 0; t < 2; ++t) {
            double b[3];
            if (!Bary(t, x, y, b)) continue;
            const Inputs in = MakeInputs(s, t, b);
            const Outputs o0 = Run(original, in), o1 = Run(fitted, in);
            CHECK(o1.sampled[1] && o1.sampled[2] && o1.stored[0] && o1.stored[1] && o1.stored[2] && o1.stored[3]);
            if (!s.expect_fit) {
                for (int k = 0; k < 4; ++k) CHECK(o0.color[k] == o1.color[k]);
                for (int pl = 1; pl <= 2; ++pl)
                    for (int c = 0; c < 2; ++c) CHECK(o0.coord_bits[pl][c] == o1.coord_bits[pl][c]);
                continue;
            }
            // Reference: screen position along the U and V axes, then the contain fit.
            double us = 0, vs = 0;
            for (int k = 0; k < 3; ++k) { us += b[k] * s.uv[kTri[t][k]][0]; vs += b[k] * s.uv[kTri[t][k]][1]; }
            const double sx = (us - umin) / (umax - umin), sy = (vs - vmin) / (vmax - vmin);
            double px = sx, py = sy;
            if (a > ac) px = (sx - 0.5) / (ac / a) + 0.5; else py = (sy - 0.5) / (a / ac) + 0.5;
            const double edge = measured ? 0.003 : 1e-4;
            const bool near_edge = std::fabs(px) < edge || std::fabs(px - 1) < edge || std::fabs(py) < edge || std::fabs(py - 1) < edge;
            const bool inside = px >= 0 && px <= 1 && py >= 0 && py <= 1;
            const bool black = o1.color[0] == 0 && o1.color[1] == 0 && o1.color[2] == 0;
            CHECK(o1.color[3] == W(1.0f));
            if (black_line) black_line->push_back(black ? 1 : 0);
            if (!near_edge) {
                CHECK(black == !inside);
                if (inside) for (int k = 0; k < 3; ++k) CHECK(o1.color[k] == o0.color[k]);
            }
            for (int pl = 1; pl <= 2; ++pl) {
                const double tw = pl == 1 ? 1920 : 960, th = pl == 1 ? 1088 : 544;
                const double cu = o1.coord[pl][0], cv = o1.coord[pl][1];
                // Never outside the picture's texel centres: no padding row, no edge clamp.
                CHECK(cu >= 0.5 / tw - 1e-7 && cu <= 1 - 0.5 / tw + 1e-7);
                CHECK(cv >= 0.5 / th - 1e-7 && cv <= full_v - 0.5 / th + 1e-7);
                CHECK((o1.coord_bits[pl][0] & 1u) == 0);
                const double eu = std::clamp(px, 0.5 / tw, 1 - 0.5 / tw);
                const double ev = std::clamp(py * full_v, 0.5 / th, full_v - 0.5 / th);
                CHECK(std::fabs(cu - eu) <= tol_u);
                CHECK(std::fabs(cv - ev) <= tol_v);
                if (pl == 1 && !black) {  // what the shader shows
                    min_luma_v = std::min(min_luma_v, cv); max_luma_v = std::max(max_luma_v, cv);
                    min_luma_u = std::min(min_luma_u, cu); max_luma_u = std::max(max_luma_u, cu);
                }
            }
            (void)row_or_col;
        }
    };
    // Every column of the middle row and every row of the middle column (pixel centres), plus a grid.
    std::vector<int> row_black, col_black;
    for (int i = 0; i < s.sw; ++i) {
        std::vector<int> one;
        eval((i + 0.5) / s.sw, (s.sh / 2 + 0.5) / s.sh, i, &one);
        row_black.push_back(one.empty() ? 0 : one[0]);
    }
    for (int j = 0; j < s.sh; ++j) {
        std::vector<int> one;
        eval((s.sw / 2 + 0.5) / s.sw, (j + 0.5) / s.sh, j, &one);
        col_black.push_back(one.empty() ? 0 : one[0]);
    }
    for (int gy = 0; gy <= 24; ++gy)
        for (int gx = 0; gx <= 40; ++gx) eval((gx + 0.37) / 41.0, (gy + 0.61) / 25.0, 0, nullptr);
    if (s.expect_fit) {
        // Complete picture: first and last rows and columns are reached.
        CHECK(min_luma_v <= 1.5 / 1088 && max_luma_v >= full_v - 1.5 / 1088);
        CHECK(min_luma_u <= 1.5 / 1920 && max_luma_u >= 1 - 1.5 / 1920);
        // Centred black bars; picture proportions 16:9.
        const auto bars = [](const std::vector<int>& line, int& lead, int& trail) {
            lead = 0; trail = 0;
            while (lead < int(line.size()) && line[lead]) ++lead;
            while (trail < int(line.size()) && line[line.size() - 1 - trail]) ++trail;
        };
        int l, r, t, b;
        bars(row_black, l, r);
        bars(col_black, t, b);
        CHECK(std::abs(l - r) <= 1 && std::abs(t - b) <= 1);
        const double shape = double(s.sw - l - r) / double(s.sh - t - b);
        CHECK(std::fabs(shape / ac - 1) < 0.004);
        if (a > ac) CHECK(t == 0 && b == 0 && l > 0); else CHECK(l == 0 && r == 0 && t > 0);
        // No black inside the picture.
        for (int i = l; i < s.sw - r; ++i) CHECK(!row_black[i]);
        // Both triangles agree on the shared edge (x + y = 1), in either vertex rotation.
        for (int k = 1; k < 200; ++k) {
            const double x = k / 200.0, y = 1 - x;
            double b0[3], b1[3];
            Bary(0, x, y, b0); Bary(1, x, y, b1);
            const Outputs t0 = Run(fitted, MakeInputs(s, 0, b0)), t1 = Run(fitted, MakeInputs(s, 1, b1));
            const Outputs t2 = Run(fitted, MakeInputs(s, 0, b0, 1)), t3 = Run(fitted, MakeInputs(s, 1, b1, 2));
            for (int pl = 1; pl <= 2; ++pl)
                for (int c = 0; c < 2; ++c) {
                    CHECK(std::fabs(t0.coord[pl][c] - t1.coord[pl][c]) < 2e-6);
                    CHECK(std::fabs(t0.coord[pl][c] - t2.coord[pl][c]) < 2e-6);
                    CHECK(std::fabs(t1.coord[pl][c] - t3.coord[pl][c]) < 2e-6);
                }
        }
        std::printf("  %-34s %-12s fitted: bars %d|%d x %d|%d, picture %dx%d\n", s.name, module, l, r, t, b,
                    s.sw - l - r, s.sh - t - b);
    } else {
        std::printf("  %-34s %-12s unchanged (bit-for-bit)\n", s.name, module);
    }
    if (failures != failures_before) std::printf("  ^ failures in %s / %s\n", s.name, module);
}

static std::vector<Scenario> Scenarios() {
    std::vector<Scenario> list;
    // The traced 3440x1440 draw.
    list.push_back({"3440x1440 traced", 3440, 1440, {{1, 0.12791f}, {0, 0.12791f}, {1, 0.86568f}, {0, 0.86568f}},
                    {1920, 1088}, {960, 544}, true});
    list.push_back(GameCrop("3440x1440 inset", 3440, 1440, true));
    list.push_back(GameCrop("2560x1080 (21:9)", 2560, 1080));
    list.push_back(GameCrop("3440x1440 (21:9)", 3440, 1440));
    list.push_back(GameCrop("3840x1600 (12:5)", 3840, 1600));
    list.push_back(GameCrop("5120x1440 (32:9)", 5120, 1440));
    list.push_back(GameCrop("3840x1080 (32:9)", 3840, 1080));
    // Unchanged. Narrower than 16:9 first: that layout is unobserved, so it must not be touched.
    for (Scenario s : {GameCrop("1920x1200 (16:10)", 1920, 1200), GameCrop("2560x1600 (16:10)", 2560, 1600),
                       GameCrop("1280x1024 (5:4)", 1280, 1024)}) {
        s.expect_fit = false;
        list.push_back(s);
    }
    list.push_back(GameCrop("1920x1080 (16:9)", 1920, 1080));
    list.push_back(GameCrop("2560x1440 (16:9)", 2560, 1440));
    list.push_back(GameCrop("3840x2160 (16:9)", 3840, 2160));
    {
        Scenario s = GameCrop("1366x768 (crop < 4 rows)", 1366, 768);
        s.expect_fit = false;
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("TV video 640x368 cropped", 2560, 1080);
        s.luma[0] = 640; s.luma[1] = 368; s.chroma[0] = 320; s.chroma[1] = 184; s.expect_fit = false;
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("menu video 544x304 cropped", 2560, 1080);
        s.luma[0] = 544; s.luma[1] = 304; s.chroma[0] = 272; s.chroma[1] = 152; s.expect_fit = false;
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("padded width 2048x1088", 2560, 1080);
        s.luma[0] = 2048; s.chroma[0] = 1024; s.expect_fit = false;
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("chroma not half size", 2560, 1080);
        s.chroma[0] = 1920; s.chroma[1] = 1088; s.expect_fit = false;
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("V crop not centred", 2560, 1080);
        for (auto& c : s.uv) c[1] -= 0.05f;
        s.expect_fit = false;
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("U and V both cropped", 2560, 1080);
        s.uv[0][0] = s.uv[2][0] = 0.9f; s.uv[1][0] = s.uv[3][0] = 0.1f; s.expect_fit = false;
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("not a rectangle", 2560, 1080);
        s.uv[2][0] = 0.8f; s.expect_fit = false;
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("NaN coordinate", 2560, 1080);
        s.uv[1][1] = std::nanf(""); s.expect_fit = false;  // vertex 1 is in both triangles
        list.push_back(s);
    }
    {
        Scenario s = GameCrop("no textures bound", 2560, 1080);
        s.luma[0] = s.luma[1] = s.chroma[0] = s.chroma[1] = 0; s.expect_fit = false;
        list.push_back(s);
    }
    return list;
}

static std::vector<Word> ReadWords(const char* path) {
    std::ifstream f(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(f)), {});
    std::vector<Word> words(bytes.size() / 4);
    if (!words.empty()) std::memcpy(words.data(), bytes.data(), words.size() * 4);
    return words;
}
static std::string ReadText(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

int main(int argc, char** argv) {
    struct Named { std::string name; std::vector<Word> code; };
    std::vector<Named> modules = {
        {"SS rgb", MakeFilmShader("0xb03b3012", 57, Rgb)},
        {"SS bgr", MakeFilmShader("0xb03b3012", 57, Bgr)},
        {"FL rgb", MakeFilmShader("0x3c0d3fe8", 58, Rgb)},
    };
    const char* write_dir = nullptr;
    const char* source_dir = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--write") && i + 1 < argc) write_dir = argv[++i];
        else if (!std::strcmp(argv[i], "--source") && i + 1 < argc) source_dir = argv[++i];
        else {
            std::string name = argv[i];
            name = name.substr(name.find_last_of("/\\") + 1);
            modules.push_back({name, ReadWords(argv[i])});
        }
    }

    // Programs and the no-output permutation.
    CHECK(iss::film_fit::IsFilmProgram(iss::film_fit::ProgramOf(modules[0].code)));
    CHECK(iss::film_fit::IsFilmProgram(iss::film_fit::ProgramOf(modules[2].code)));
    CHECK(!iss::film_fit::IsFilmProgram(iss::film_fit::ProgramOf(MakeFilmShader("0x61465b", 57, Rgb))));
    CHECK(!iss::film_fit::IsFilmProgram(iss::film_fit::ProgramOf(MakeFilmShader("0xb03b30120", 57, Rgb))));
    {
        const char* why = nullptr;
        CHECK(!iss::film_fit::Patch(MakeFilmShader("0xb03b3012", 57, NoOutput), &why) && why);
        std::printf("no-output permutation: unchanged (%s)\n", why ? why : "?");
    }

    const auto scenarios = Scenarios();
    for (const auto& m : modules) {
        CHECK(m.code.size() > 5);
        if (m.code.size() <= 5) continue;
        const char* why = nullptr;
        const auto patched = iss::film_fit::Patch(m.code, &why);
        if (!patched) {
            std::printf("%s: not rewritten (%s)\n", m.name.c_str(), why ? why : "?");
            // Only a module without colour output may be left alone.
            CHECK(why && std::strstr(why, "colour"));
            continue;
        }
        // Deterministic and idempotent-safe: the rewritten module is not rewritten again.
        const char* why2 = nullptr;
        CHECK(!iss::film_fit::Patch(*patched, &why2));
        if (write_dir) {
            std::ofstream o(std::string(write_dir) + "/" + m.name + ".fit.spv", std::ios::binary);
            o.write(reinterpret_cast<const char*>(patched->data()), std::streamsize(patched->size() * 4));
            std::ofstream q(std::string(write_dir) + "/" + m.name + ".orig.spv", std::ios::binary);
            q.write(reinterpret_cast<const char*>(m.code.data()), std::streamsize(m.code.size() * 4));
        }
        std::printf("%s: %zu -> %zu words\n", m.name.c_str(), m.code.size(), patched->size());
        const Program original = Prepare(m.code), fitted = Prepare(*patched);
        for (const auto& s : scenarios) CheckScenario(original, fitted, s, m.name.c_str());
    }

    if (source_dir) {
        const std::string root = source_dir;
        const std::string salt = ReadText(root + "/gpu_v2/gpu/shader_salt.h");
        CHECK(salt.find("iss::film_fit::Apply(code, storage)") != std::string::npos);
        const std::string rast = ReadText(root + "/gpu_v2/gpu/overrides/vk_rasterizer.cpp");
        const size_t fill = rast.find("getenv(\"ISS_VIDEO_FILL\")");
        CHECK(fill != std::string::npos && rast.find("return value && value[0] == '1';", fill) < fill + 120);
    }
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
