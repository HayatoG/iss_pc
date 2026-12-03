// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
// Story films on a screen that is not 16:9 (2026-12-01). The films are 16:9 1920x1080 pictures,
// decoded into a 1920x1088 luma plane and a 960x544 chroma plane, drawn by one full-screen quad
// whose texture coordinates the game crops: U 0..1, V trimmed to the middle (16/9)/(screen shape)
// of the 1080 picture rows (a "cover" fit: on 3440x1440 V is 0.12791..0.86568, the top and bottom
// of every film are lost). The pixel shaders b03b3012 (Second Son) and 3c0d3fe8 (First Light)
// interpolate those coordinates themselves (per-vertex inputs and barycentrics), sample both planes
// with one coordinate and convert YUV to RGB.
//
// This module rewrites the recompiled SPIR-V of those two programs only, when the module is
// created. The shader then checks the draw's own data, identically for every pixel of both
// triangles (flat per-vertex values and the bound textures):
//   - the triangle's three vertex coordinates are corners of one U x V rectangle (within 2^-16),
//   - the two planes are a W x H luma and a W/2 x H/2 chroma plane with W >= 1280, W a multiple
//     of 16 and H = the 16:9 picture height W*9/16 rounded up to 16 rows (1920 -> 1080 -> 1088),
//   - and U is 0..1 (within 2^-16) and V is a crop centred on the picture centre (2 rows), at
//     least 4 rows shorter than the picture and longer than a quarter of it (screens wider than
//     16:9, the observed layout). Screens narrower than 16:9 are left as the game draws them: its
//     film layout there has not been observed.
// When they hold, the complete picture is shown with its own proportions, centred, and the rest
// of the quad is black (0,0,0 with the original alpha 1). The new coordinates are clamped half a
// texel inside the picture of each plane, so padding rows 1080..1087 (540..543 in chroma) and the
// texture edges never contribute. When they do not hold the shader computes exactly what it
// computed before: the original coordinate and colour values are selected, bit for bit.
// The original instructions are kept (the low bit cleared from U, the colour conversion and the
// brightness factor); only the sample coordinates and the three colour stores are redirected.
//
// Caches: the port's caches store the recompiler's words; this runs where the module is handed to
// the driver (iss::shader_salt::Apply, every guest module creation). The driver's pipeline cache
// is keyed by the module contents. ISS_FILM_FIT=0 turns the rewrite off (A/B).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace iss::film_fit {
using Word = std::uint32_t;

/// The film programs (OpString "0x<pgm_hash>" written by the recompiler).
inline bool IsFilmProgram(std::string_view program) {
    return program == "0xb03b3012" || program == "0x3c0d3fe8";
}

/// The program a module names: its first OpString beginning with "0x" before the functions.
inline std::string_view ProgramOf(std::span<const Word> code) {
    for (size_t i = 5; i < code.size();) {
        const Word count = code[i] >> 16, opcode = code[i] & 0xFFFF;
        if (count == 0 || i + count > code.size()) return {};
        if (opcode == 7 && count >= 3) {
            const char* text = reinterpret_cast<const char*>(&code[i + 2]);
            const std::string_view literal(text, strnlen(text, (count - 2) * sizeof(Word)));
            if (literal.substr(0, 2) == "0x") return literal;
        } else if (opcode == 54) {
            return {};
        }
        i += count;
    }
    return {};
}

namespace detail {
enum : Word {
    OpString = 7, OpExtInstImport = 11, OpExtInst = 12, OpEntryPoint = 15, OpCapability = 17,
    OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypeImage = 25,
    OpTypeArray = 28, OpTypePointer = 32, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56,
    OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpDecorate = 71,
    OpCompositeConstruct = 80, OpCompositeExtract = 81, OpSampledImage = 86,
    OpImageSampleImplicitLod = 87, OpImageQuerySizeLod = 103, OpConvertSToF = 111, OpBitcast = 124,
    OpIAdd = 128, OpFAdd = 129, OpFSub = 131, OpIMul = 132, OpFMul = 133, OpFDiv = 136,
    OpLogicalOr = 166, OpLogicalAnd = 167, OpSelect = 169, OpIEqual = 170, OpSGreaterThan = 173,
    OpSGreaterThanEqual = 175, OpFOrdEqual = 180, OpFOrdLessThan = 184, OpFOrdGreaterThan = 186,
    OpFOrdLessThanEqual = 188, OpFOrdGreaterThanEqual = 190, OpShiftRightArithmetic = 195,
    OpBitwiseAnd = 199, OpLabel = 248,
};
enum : Word { CapImageQuery = 50, DecLocation = 30, DecPerVertexKHR = 5285 };
enum : Word { ScUniformConstant = 0, ScInput = 1, ScOutput = 3 };
enum : Word { GlslFAbs = 4, GlslFMin = 37, GlslFMax = 40, GlslFClamp = 43 };

inline Word FloatBits(float f) {
    Word w;
    std::memcpy(&w, &f, sizeof(w));
    return w;
}
} // namespace detail

/// The rewritten module, or nothing (with the reason) when the module is not the expected shape.
/// Pure: no environment, no logging. Used by Apply and by port/tests/test_film_fit.cpp.
inline std::optional<std::vector<Word>> Patch(std::span<const Word> code, const char** why = nullptr) {
    using namespace detail;
    const auto fail = [&](const char* reason) -> std::optional<std::vector<Word>> {
        if (why) *why = reason;
        return std::nullopt;
    };
    if (code.size() < 5 || code[0] != 0x07230203u) return fail("not SPIR-V");
    struct Inst { size_t at; Word count, opcode; };
    std::vector<Inst> insts;
    for (size_t i = 5; i < code.size();) {
        const Word count = code[i] >> 16, opcode = code[i] & 0xFFFF;
        if (count == 0 || i + count > code.size()) return fail("malformed module");
        insts.push_back({i, count, opcode});
        i += count;
    }
    const auto w = [&](const Inst& in, Word k) { return code[in.at + k]; };

    // Module-level facts.
    Word t_bool = 0, t_f32 = 0, t_i32 = 0, t_u32 = 0, t_v2f = 0, t_v2i = 0, t_ptr_in_f32 = 0;
    Word glsl = 0;
    bool has_image_query = false;
    size_t last_capability = SIZE_MAX, first_function = SIZE_MAX, function_end = SIZE_MAX;
    int entry_points = 0, fragment_entries = 0, functions = 0;
    struct Pointer { Word storage, pointee; };
    struct Image { Word sampled_type, dim, depth, arrayed, ms, sampled; };
    struct Var { Word type, storage; };
    std::map<Word, Pointer> pointers;
    std::map<Word, Image> images;
    std::map<Word, std::pair<Word, Word>> arrays;      // id -> element, length id
    std::map<Word, std::pair<Word, Word>> vectors;     // id -> component, count
    std::map<Word, std::pair<Word, Word>> constants;   // id -> type, value (32-bit)
    std::map<Word, Var> vars;
    std::map<Word, Word> locations;
    std::map<Word, bool> per_vertex;
    for (size_t n = 0; n < insts.size(); ++n) {
        const Inst& in = insts[n];
        switch (in.opcode) {
        case OpCapability:
            last_capability = n;
            if (in.count == 2 && w(in, 1) == CapImageQuery) has_image_query = true;
            break;
        case OpExtInstImport:
            if (in.count >= 3 && std::string_view(reinterpret_cast<const char*>(&code[in.at + 2]),
                                                  strnlen(reinterpret_cast<const char*>(&code[in.at + 2]),
                                                          (in.count - 2) * sizeof(Word))) == "GLSL.std.450")
                glsl = w(in, 1);
            break;
        case OpEntryPoint:
            ++entry_points;
            if (in.count >= 3 && w(in, 1) == 4) ++fragment_entries;
            break;
        case OpTypeBool: if (in.count == 2) t_bool = w(in, 1); break;
        case OpTypeFloat: if (in.count == 3 && w(in, 2) == 32) t_f32 = w(in, 1); break;
        case OpTypeInt:
            if (in.count == 4 && w(in, 2) == 32) (w(in, 3) ? t_i32 : t_u32) = w(in, 1);
            break;
        case OpTypeVector: if (in.count == 4) vectors[w(in, 1)] = {w(in, 2), w(in, 3)}; break;
        case OpTypeImage:
            if (in.count >= 9) images[w(in, 1)] = {w(in, 2), w(in, 3), w(in, 4), w(in, 5), w(in, 6), w(in, 7)};
            break;
        case OpTypeArray: if (in.count == 4) arrays[w(in, 1)] = {w(in, 2), w(in, 3)}; break;
        case OpTypePointer: if (in.count == 4) pointers[w(in, 1)] = {w(in, 2), w(in, 3)}; break;
        case OpConstant: if (in.count == 4) constants[w(in, 2)] = {w(in, 1), w(in, 3)}; break;
        case OpVariable: if (in.count >= 4) vars[w(in, 2)] = {w(in, 1), w(in, 3)}; break;
        case OpDecorate:
            if (in.count == 4 && w(in, 2) == DecLocation) locations[w(in, 1)] = w(in, 3);
            if (in.count == 3 && w(in, 2) == DecPerVertexKHR) per_vertex[w(in, 1)] = true;
            break;
        case OpFunction:
            ++functions;
            if (first_function == SIZE_MAX) first_function = n;
            break;
        case OpFunctionEnd: function_end = n; break;
        default: break;
        }
    }
    for (const auto& [id, v] : vectors) {
        if (v.second == 2 && v.first == t_f32 && t_f32) t_v2f = id;
        if (v.second == 2 && v.first == t_i32 && t_i32) t_v2i = id;
    }
    for (const auto& [id, p] : pointers)
        if (p.storage == ScInput && p.pointee == t_f32 && t_f32) t_ptr_in_f32 = id;
    if (entry_points != 1 || fragment_entries != 1 || functions != 1 || function_end == SIZE_MAX)
        return fail("not a single-function fragment shader");
    if (!t_f32) return fail("no float type");
    const auto const_value = [&](Word id, Word& value) {
        const auto it = constants.find(id);
        if (it == constants.end() || (it->second.first != t_u32 && it->second.first != t_i32)) return false;
        value = it->second.second;
        return true;
    };

    // The per-vertex coordinates: Input, PerVertexKHR, array of 3 vec4 f32.
    Word per_vertex_var = 0;
    for (const auto& [id, v] : vars) {
        if (v.storage != ScInput || !per_vertex.count(id)) continue;
        const auto p = pointers.find(v.type);
        if (p == pointers.end()) continue;
        const auto a = arrays.find(p->second.pointee);
        Word length = 0;
        if (a == arrays.end() || !const_value(a->second.second, length) || length != 3) continue;
        const auto e = vectors.find(a->second.first);
        if (e == vectors.end() || e->second.first != t_f32 || e->second.second != 4) continue;
        if (per_vertex_var) return fail("several per-vertex inputs");
        per_vertex_var = id;
    }
    if (!per_vertex_var) return fail("no per-vertex coordinate input");

    // The colour output: Output, Location 0, vec4 f32; exactly one.
    Word output_var = 0;
    for (const auto& [id, v] : vars) {
        if (v.storage != ScOutput) continue;
        const auto p = pointers.find(v.type);
        if (p == pointers.end()) continue;
        const auto e = vectors.find(p->second.pointee);
        if (e == vectors.end() || e->second.first != t_f32 || e->second.second != 4) continue;
        if (output_var) return fail("several colour outputs");
        output_var = id;
    }
    if (!output_var) return fail("no colour output");
    if (const auto l = locations.find(output_var); l == locations.end() || l->second != 0)
        return fail("colour output not at location 0");
    if (!t_v2f || !glsl) return fail("expected types missing");

    // The function body: definitions, blocks, the two samples and the colour stores.
    std::map<Word, size_t> def;  // result id -> instruction index (the opcodes looked at below)
    std::vector<int> block(insts.size(), -1);
    int current_block = -1;
    std::vector<size_t> samples;
    size_t stores[4] = {SIZE_MAX, SIZE_MAX, SIZE_MAX, SIZE_MAX};
    for (size_t n = first_function; n <= function_end; ++n) {
        const Inst& in = insts[n];
        if (in.opcode == OpLabel) ++current_block;
        block[n] = current_block;
        switch (in.opcode) {
        case OpLoad: case OpAccessChain: case OpSampledImage: case OpCompositeConstruct:
            if (in.count >= 3) def[w(in, 2)] = n;
            break;
        case OpImageSampleImplicitLod:
            samples.push_back(n);
            break;
        case OpStore: {
            if (in.count < 3) break;
            const Word pointer = w(in, 1);
            if (pointer == output_var) return fail("whole-vector colour store");
            const auto d = def.find(pointer);
            if (d == def.end() || insts[d->second].opcode != OpAccessChain) break;
            const Inst& chain = insts[d->second];
            if (w(chain, 3) != output_var) break;
            Word component = 0;
            if (chain.count != 5 || !const_value(w(chain, 4), component) || component > 3)
                return fail("unexpected colour store");
            if (stores[component] != SIZE_MAX) return fail("colour component stored twice");
            stores[component] = n;
            break;
        }
        default: break;
        }
    }
    for (const size_t s : stores)
        if (s == SIZE_MAX) return fail("colour components not all stored");
    if (samples.size() != 2) return fail("not exactly two samples");

    struct Sample { size_t n; Word image_var, image_type, coord, x, y; };
    Sample sample[2];
    for (int k = 0; k < 2; ++k) {
        const Inst& in = insts[samples[k]];
        // OpImageSampleImplicitLod %vec4 %r %sampled_image %coord [None]
        if (!(in.count == 5 || (in.count == 6 && w(in, 5) == 0))) return fail("sample with image operands");
        const auto si = def.find(w(in, 3));
        if (si == def.end() || insts[si->second].opcode != OpSampledImage) return fail("sample source");
        const auto load = def.find(w(insts[si->second], 3));
        if (load == def.end() || insts[load->second].opcode != OpLoad) return fail("image load");
        const Word image_var = w(insts[load->second], 3);
        const auto v = vars.find(image_var);
        if (v == vars.end() || v->second.storage != ScUniformConstant) return fail("image variable");
        const auto p = pointers.find(v->second.type);
        if (p == pointers.end()) return fail("image pointer");
        const auto img = images.find(p->second.pointee);
        if (img == images.end()) return fail("image type");
        const Image& im = img->second;
        if (im.sampled_type != t_f32 || im.dim != 1 || im.depth == 1 || im.arrayed || im.ms || im.sampled != 1)
            return fail("not a sampled 2D float image");
        const auto c = def.find(w(in, 4));
        if (c == def.end() || insts[c->second].opcode != OpCompositeConstruct) return fail("coordinate");
        const Inst& cc = insts[c->second];
        if (cc.count != 5 || w(cc, 1) != t_v2f) return fail("coordinate shape");
        sample[k] = {samples[k], image_var, p->second.pointee, w(in, 4), w(cc, 3), w(cc, 4)};
        if (block[samples[k]] != block[samples[0]] || block[c->second] != block[samples[0]])
            return fail("samples in different blocks");
    }
    if (sample[0].image_var == sample[1].image_var) return fail("both samples read one image");
    if (sample[0].x != sample[1].x || sample[0].y != sample[1].y) return fail("samples use different coordinates");
    for (const size_t s : stores)
        if (block[s] != block[samples[0]] || s < samples[0]) return fail("colour stores before the samples");

    // ---- Emission.
    Word next = code[3];
    std::vector<Word> globals, pre;
    std::map<size_t, std::vector<Word>> before;  // instruction index -> words inserted before it
    const auto emit = [](std::vector<Word>& out, Word opcode, std::initializer_list<Word> ops) {
        out.push_back(Word((ops.size() + 1) << 16) | opcode);
        out.insert(out.end(), ops);
    };
    // Missing types (the recompiler declares all of them; kept for robustness).
    if (!t_bool) { t_bool = next++; emit(globals, OpTypeBool, {t_bool}); }
    if (!t_i32) { t_i32 = next++; emit(globals, OpTypeInt, {t_i32, 32, 1}); }
    if (!t_u32) { t_u32 = next++; emit(globals, OpTypeInt, {t_u32, 32, 0}); }
    if (!t_v2i) {
        for (const auto& [id, v] : vectors)
            if (v.second == 2 && v.first == t_i32) t_v2i = id;
        if (!t_v2i) { t_v2i = next++; emit(globals, OpTypeVector, {t_v2i, t_i32, 2}); }
    }
    if (!t_ptr_in_f32) { t_ptr_in_f32 = next++; emit(globals, OpTypePointer, {t_ptr_in_f32, ScInput, t_f32}); }
    std::map<std::pair<Word, Word>, Word> const_ids;
    const auto constant = [&](Word type, Word bits) {
        auto [it, fresh] = const_ids.try_emplace({type, bits}, 0);
        if (fresh) { it->second = next++; emit(globals, OpConstant, {type, it->second, bits}); }
        return it->second;
    };
    const auto cf = [&](float f) { return constant(t_f32, FloatBits(f)); };
    const auto ci = [&](std::int32_t i) { return constant(t_i32, Word(i)); };
    const auto cu = [&](Word u) { return constant(t_u32, u); };
    const auto op = [&](Word opcode, Word type, std::initializer_list<Word> ops) {
        const Word id = next++;
        pre.push_back(Word((ops.size() + 3) << 16) | opcode);
        pre.push_back(type);
        pre.push_back(id);
        pre.insert(pre.end(), ops);
        return id;
    };
    const auto ext = [&](Word type, Word instruction, std::initializer_list<Word> ops) {
        const Word id = next++;
        pre.push_back(Word((ops.size() + 5) << 16) | OpExtInst);
        pre.push_back(type);
        pre.push_back(id);
        pre.push_back(glsl);
        pre.push_back(instruction);
        pre.insert(pre.end(), ops);
        return id;
    };
    const auto all = [&](std::initializer_list<Word> conditions) {
        Word acc = 0;
        for (const Word c : conditions) acc = acc ? op(OpLogicalAnd, t_bool, {acc, c}) : c;
        return acc;
    };
    const auto min_f = [&](Word a, Word b) { return ext(t_f32, GlslFMin, {a, b}); };
    const auto max_f = [&](Word a, Word b) { return ext(t_f32, GlslFMax, {a, b}); };
    const auto fabs_ = [&](Word a) { return ext(t_f32, GlslFAbs, {a}); };
    const auto add_f = [&](Word a, Word b) { return op(OpFAdd, t_f32, {a, b}); };
    const auto sub_f = [&](Word a, Word b) { return op(OpFSub, t_f32, {a, b}); };
    const auto mul_f = [&](Word a, Word b) { return op(OpFMul, t_f32, {a, b}); };
    const auto div_f = [&](Word a, Word b) { return op(OpFDiv, t_f32, {a, b}); };
    const auto lt = [&](Word a, Word b) { return op(OpFOrdLessThan, t_bool, {a, b}); };
    const auto gt = [&](Word a, Word b) { return op(OpFOrdGreaterThan, t_bool, {a, b}); };
    const auto le = [&](Word a, Word b) { return op(OpFOrdLessThanEqual, t_bool, {a, b}); };
    const auto ge = [&](Word a, Word b) { return op(OpFOrdGreaterThanEqual, t_bool, {a, b}); };
    const auto either = [&](Word a, Word b) { return op(OpLogicalOr, t_bool, {a, b}); };

    // The triangle's three vertex coordinates (flat: equal for all its pixels).
    Word u[3], v[3];
    for (Word k = 0; k < 3; ++k) {
        u[k] = op(OpLoad, t_f32, {op(OpAccessChain, t_ptr_in_f32, {per_vertex_var, cu(k), cu(0)})});
        v[k] = op(OpLoad, t_f32, {op(OpAccessChain, t_ptr_in_f32, {per_vertex_var, cu(k), cu(1)})});
    }
    const Word umin = min_f(min_f(u[0], u[1]), u[2]), umax = max_f(max_f(u[0], u[1]), u[2]);
    const Word vmin = min_f(min_f(v[0], v[1]), v[2]), vmax = max_f(max_f(v[0], v[1]), v[2]);
    // "Equal" for coordinates the game writes: within 2^-16 (a few hundredths of a texel).
    const auto close_to = [&](Word a, Word b) { return le(fabs_(sub_f(a, b)), cf(1.0f / 65536.0f)); };
    Word corner[3];
    for (int k = 0; k < 3; ++k)
        corner[k] = all({either(close_to(u[k], umin), close_to(u[k], umax)),
                         either(close_to(v[k], vmin), close_to(v[k], vmax))});
    const Word rect = all({corner[0], corner[1], corner[2]});

    // The planes: the wider one is the luma plane, the other must be exactly half of it.
    Word size_w[2], size_h[2];
    for (int k = 0; k < 2; ++k) {
        const Word image = op(OpLoad, sample[k].image_type, {sample[k].image_var});
        const Word size = op(OpImageQuerySizeLod, t_v2i, {image, ci(0)});
        size_w[k] = op(OpCompositeExtract, t_i32, {size, 0});
        size_h[k] = op(OpCompositeExtract, t_i32, {size, 1});
    }
    const Word first_big = op(OpSGreaterThan, t_bool, {size_w[0], size_w[1]});
    const Word big_w = op(OpSelect, t_i32, {first_big, size_w[0], size_w[1]});
    const Word big_h = op(OpSelect, t_i32, {first_big, size_h[0], size_h[1]});
    const Word small_w = op(OpSelect, t_i32, {first_big, size_w[1], size_w[0]});
    const Word small_h = op(OpSelect, t_i32, {first_big, size_h[1], size_h[0]});
    const Word picture_h = op(OpIMul, t_i32, {op(OpShiftRightArithmetic, t_i32, {big_w, ci(4)}), ci(9)});
    const Word padded_h = op(OpBitwiseAnd, t_i32, {op(OpIAdd, t_i32, {picture_h, ci(15)}), ci(-16)});
    const Word planes_ok = all({
        op(OpSGreaterThanEqual, t_bool, {big_w, ci(1280)}),
        op(OpIEqual, t_bool, {op(OpBitwiseAnd, t_i32, {big_w, ci(15)}), ci(0)}),
        op(OpIEqual, t_bool, {big_h, padded_h}),
        op(OpIEqual, t_bool, {op(OpIAdd, t_i32, {small_w, small_w}), big_w}),
        op(OpIEqual, t_bool, {op(OpIAdd, t_i32, {small_h, small_h}), big_h}),
    });
    const Word hf_tex = op(OpConvertSToF, t_f32, {big_h});
    const Word hf_pic = op(OpConvertSToF, t_f32, {picture_h});
    const Word full_v = div_f(hf_pic, hf_tex);          // 1080/1088: the picture rows in V
    const Word tol_v = div_f(cf(2.0f), hf_tex);          // 2 rows
    const Word span_u = sub_f(umax, umin), span_v = sub_f(vmax, vmin);
    // Wider than 16:9: U 0..1 (within 2^-16), V a centred crop of the picture rows.
    const Word wide = all({
        close_to(umin, cf(0.0f)), close_to(umax, cf(1.0f)),
        ge(vmin, sub_f(cf(0.0f), tol_v)), le(vmax, add_f(full_v, tol_v)),
        le(fabs_(sub_f(add_f(vmin, vmax), full_v)), add_f(tol_v, tol_v)),
        lt(span_v, sub_f(full_v, add_f(tol_v, tol_v))), gt(span_v, mul_f(full_v, cf(0.25f))),
    });
    const Word fit = all({rect, planes_ok, wide});

    // Contain fit. r = picture shape / shown shape = (span_v * H) / (span_u * picture_h)
    // (the picture is W wide = U 0..1). Picture size on the quad: min(1, r) x min(1, 1/r).
    const Word r = div_f(mul_f(span_v, hf_tex), mul_f(span_u, hf_pic));
    const Word fit_w = min_f(cf(1.0f), r), fit_h = min_f(cf(1.0f), div_f(cf(1.0f), r));
    const Word x = sample[0].x, y = sample[0].y;
    const Word sx = div_f(sub_f(x, umin), span_u), sy = div_f(sub_f(y, vmin), span_v);
    const Word px = add_f(div_f(sub_f(sx, cf(0.5f)), fit_w), cf(0.5f));
    const Word py = add_f(div_f(sub_f(sy, cf(0.5f)), fit_h), cf(0.5f));
    const Word outside = either(either(lt(px, cf(0.0f)), gt(px, cf(1.0f))),
                                either(lt(py, cf(0.0f)), gt(py, cf(1.0f))));
    const Word black = all({fit, outside});
    const Word pv = mul_f(py, full_v);
    Word new_coord[2];
    for (int k = 0; k < 2; ++k) {
        // Half a texel inside this plane's picture: no padding rows, no edge clamp.
        const Word pw = op(OpConvertSToF, t_f32, {size_w[k]});
        const Word ph = op(OpConvertSToF, t_f32, {size_h[k]});
        const Word lo_u = div_f(cf(0.5f), pw), lo_v = div_f(cf(0.5f), ph);
        const Word cu_ = ext(t_f32, GlslFClamp, {px, lo_u, sub_f(cf(1.0f), lo_u)});
        const Word cv_ = ext(t_f32, GlslFClamp, {pv, lo_v, sub_f(full_v, lo_v)});
        // The original clears the low bit of U before sampling; so does the new U.
        const Word bits = op(OpBitwiseAnd, t_u32, {op(OpBitcast, t_u32, {cu_}), cu(0xFFFFFFFEu)});
        const Word nu = op(OpBitcast, t_f32, {bits});
        new_coord[k] = op(OpCompositeConstruct, t_v2f,
                          {op(OpSelect, t_f32, {fit, nu, x}), op(OpSelect, t_f32, {fit, cv_, y})});
    }
    // Colour: black outside the picture (components 0..2; alpha keeps its original store).
    const Word zero = cf(0.0f);
    std::map<size_t, Word> store_value;
    for (Word c = 0; c < 3; ++c) {
        const Inst& st = insts[stores[c]];
        const Word id = next++;
        auto& words = before[stores[c]];
        emit(words, OpSelect, {t_f32, id, black, zero, w(st, 2)});
        store_value[stores[c]] = id;
    }

    // ---- Assembly.
    std::vector<Word> out;
    out.reserve(code.size() + globals.size() + pre.size() + 64);
    out.insert(out.end(), code.begin(), code.begin() + 5);
    out[3] = next;
    for (size_t n = 0; n < insts.size(); ++n) {
        const Inst& in = insts[n];
        if (n == first_function) out.insert(out.end(), globals.begin(), globals.end());
        if (n == samples[0]) out.insert(out.end(), pre.begin(), pre.end());
        if (const auto b = before.find(n); b != before.end()) out.insert(out.end(), b->second.begin(), b->second.end());
        const size_t at = out.size();
        out.insert(out.end(), code.begin() + in.at, code.begin() + in.at + in.count);
        if (n == samples[0]) out[at + 4] = new_coord[0];
        if (n == samples[1]) out[at + 4] = new_coord[1];
        if (const auto s = store_value.find(n); s != store_value.end()) out[at + 2] = s->second;
        if (n == last_capability && !has_image_query) {
            out.push_back((2u << 16) | OpCapability);
            out.push_back(CapImageQuery);
        }
    }
    if (why) *why = nullptr;
    return out;
}

/// ISS_FILM_FIT=0 turns the rewrite off; on by default.
inline bool Enabled() {
    static const bool on = [] {
        const char* value = std::getenv("ISS_FILM_FIT");
        return !(value && value[0] == '0');
    }();
    return on;
}

/// `code`, or the rewritten film shader kept in `storage`.
inline std::span<const Word> Apply(std::span<const Word> code, std::vector<Word>& storage) {
    if (!Enabled() || code.size() < 5) return code;
    const std::string_view program = ProgramOf(code);
    if (!IsFilmProgram(program)) return code;
    const char* why = nullptr;
    auto patched = Patch(code, &why);
    if (!patched) {
        std::fprintf(stderr, "ISS_FILM_FIT %.*s: %s, module unchanged\n", int(program.size()),
                     program.data(), why ? why : "?");
        return code;
    }
    std::fprintf(stderr, "ISS_FILM_FIT %.*s: film fit added (%zu -> %zu words)\n",
                 int(program.size()), program.data(), code.size(), patched->size());
    storage = std::move(*patched);
    return storage;
}
} // namespace iss::film_fit
