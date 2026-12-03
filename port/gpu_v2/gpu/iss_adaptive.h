#pragma once
// ADAPTIVE-RENDERER, step 1 (2026-11-29): which memory fixes a run can use, decided from the
// selected rendering path and what the device supports, not from the switches alone. Never from the
// GPU's vendor, model or age (the one vendor input is the existing AMD native passes mode).
// Pure functions: tests/iss_adaptive_test.cpp covers the combinations.

namespace iss::adaptive {

struct Inputs {
    bool unblock_requested = true;    ///< ISS_NATIVE_PASSES_SEGMENT_UNBLOCK
    bool prefault_requested = true;   ///< ISS_NATIVE_COMPUTE_PREFAULT
    bool lean_heap_requested = true;  ///< ISS_TABLE_LEAN_HEAP
    bool lean_lighting = true;        ///< ISS_TABLE_LEAN
    bool native_passes = true;        ///< ISS_NATIVE_PASSES
    bool native_materials = true;     ///< ISS_NATIVE_MATERIALS
    bool submit_mode = true;          ///< ISS_NATIVE_PASSES_SUBMIT
    bool native_compute = true;       ///< ISS_NATIVE_COMPUTE
    bool unified_memory = false;      ///< ISS_UNIFIED_MEMORY
    bool compute_queue = false;       ///< a separate compute queue is going to be used
    bool dynamic_vertex_input = true; ///< VK_EXT_vertex_input_dynamic_state
    bool baked_vertex_input = false;  ///< ISS_AMD_NATIVE_PASSES_COMPAT on an AMD device
};

struct State {
    bool effective;
    const char* reason;
};

struct Result {
    State unblock;
    State prefault;
    State lean_heap;
};

/// Native graphics segments run only with one of these. The ranges native compute missed are made
/// resident by the next native graphics segment (Rasterizer::NativePassExecute), so without them
/// the compute prefault never happens.
constexpr bool GraphicsSegmentsSupported(bool dynamic_vertex_input, bool baked_vertex_input) {
    return dynamic_vertex_input || baked_vertex_input;
}

constexpr bool NativeComputeActive(const Inputs& in) {
    return in.native_passes && in.native_materials && in.submit_mode && in.native_compute;
}

constexpr State ResolveUnblock(const Inputs& in) {
    if (!in.unblock_requested) return {false, "off: ISS_NATIVE_PASSES_SEGMENT_UNBLOCK=0"};
    if (!in.native_passes) return {false, "not needed: native passes are off"};
    return {true, "on"};
}

constexpr State ResolvePrefault(const Inputs& in) {
    if (!in.prefault_requested) return {false, "off: ISS_NATIVE_COMPUTE_PREFAULT=0"};
    if (!in.native_passes) return {false, "not needed: native passes are off"};
    if (!NativeComputeActive(in)) return {false, "not needed: native compute is off"};
    if (in.compute_queue)
        return {false, "unavailable: native segments do not run with a separate compute queue"};
    if (!GraphicsSegmentsSupported(in.dynamic_vertex_input, in.baked_vertex_input))
        return {false, "unavailable: without VK_EXT_vertex_input_dynamic_state the native graphics "
                       "segments, which make the missed ranges resident, are rejected"};
    return {true, "on"};
}

constexpr State ResolveLeanHeap(const Inputs& in) {
    if (!in.lean_heap_requested) return {false, "off: ISS_TABLE_LEAN_HEAP=0"};
    if (!in.lean_lighting) return {false, "off: ISS_TABLE_LEAN=0"};
    if (!in.prefault_requested)
        return {false, "off: it needs the native compute prefault, and ISS_NATIVE_COMPUTE_PREFAULT=0"};
    if (in.unified_memory) return {false, "off: not validated with unified memory"};
    // Validated without native passes (2026-11-29): no native compute, so nothing to prefault.
    if (!in.native_passes) return {true, "on: native passes are off, no prefault needed"};
    if (!NativeComputeActive(in))
        return {false, "off: not validated with native passes on and native compute off"};
    if (!ResolvePrefault(in).effective)
        return {false, "off: it needs the native compute prefault, which cannot run here"};
    return {true, "on"};
}

constexpr Result Resolve(const Inputs& in) {
    return {ResolveUnblock(in), ResolvePrefault(in), ResolveLeanHeap(in)};
}

} // namespace iss::adaptive
