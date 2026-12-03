// ISS_FILM_TRACE=1 (diagnosis, off by default): the geometry of every video draw, from both draw
// paths. A video draw is one with a known film pixel shader, or one that samples a planar video
// picture (an 8-bit luma plane plus a half-width chroma plane). Logs each distinct draw once (shaders,
// path, target, viewport, scissor, sampled planes and the first 8 vec4s of the vertex shader's
// buffers: for the film's passthrough shader those are 4 corner positions and 4 coordinates), and
// the number of film draws per path every 2 s. Reads guest memory only; changes nothing.
static bool IssFilmTraceEnabled() {
    static const bool on = [] {
        const char* value = std::getenv("ISS_FILM_TRACE");
        return value && value[0] == '1';
    }();
    return on;
}

static void IssFilmTrace(const GraphicsPipeline& pipeline, const AmdGpu::Regs& regs, const char* path) {
    const auto stages = pipeline.GetStages();
    const auto* vs = stages[u32(Shader::SwStage::Vertex)];
    const auto* ps = stages[u32(Shader::SwStage::Fragment)];
    if (!vs || !ps) return;
    const u32 ps_hash = u32(ps->pgm_hash);
    const bool film_shader = ps_hash == 0xb03b3012u || ps_hash == 0x3c0d3fe8u || ps_hash == 0x0061465bu ||
                             ps_hash == 0xd8eab7b5u;
    bool planar = false;
    if (ps->images.size() >= 2) {
        for (const auto& a : ps->images) {
            const auto luma = a.GetSharp(*ps);
            if (u32(luma.GetDataFmt()) != 1u || luma.width + 1u < 256u) continue;
            for (const auto& b : ps->images) {
                const auto chroma = b.GetSharp(*ps);
                const u32 fmt = u32(chroma.GetDataFmt());
                planar |= (fmt == 1u || fmt == 3u) && (chroma.width + 1u) * 2u == luma.width + 1u;
            }
        }
    }
    if (!film_shader && !planar) return;

    char line[3000];
    int used = 0;
    const auto add = [&](const char* format, auto... values) {
        if (used < int(sizeof(line)) - 1)
            used += std::snprintf(line + used, sizeof(line) - size_t(used), format, values...);
    };
    const auto& vp = regs.viewports[0];
    const auto& cb = regs.color_buffers[0];
    const auto* plan = runtime_native_plan();
    add("path=%s vs=%08x ps=%08x known=%d planar=%d prim=%u n=%u inst=%u", path, u32(vs->pgm_hash), ps_hash,
        int(film_shader), int(planar), u32(regs.primitive_type), u32(regs.num_indices),
        u32(regs.num_instances.NumInstances()));
    add(" target=%ux%u viewport=%.1f,%.1f %.1fx%.1f vte=%08x screen=%d,%d-%d,%d depth=%d blend=%d output=%ux%u",
        cb ? cb.Pitch() : 0u, cb ? cb.Height() : 0u, double(vp.xoffset - std::abs(vp.xscale)),
        double(vp.yoffset - std::abs(vp.yscale)), double(std::abs(vp.xscale) * 2.0f),
        double(std::abs(vp.yscale) * 2.0f), u32(regs.reg_array[0xA206]),
        int(regs.screen_scissor.top_left_x), int(regs.screen_scissor.top_left_y),
        int(regs.screen_scissor.bottom_right_x), int(regs.screen_scissor.bottom_right_y),
        int(regs.depth_control.depth_enable), int(regs.blend_control[0].enable),
        u32(plan->output_width), u32(plan->output_height));
    for (const auto& desc : ps->images) {
        const auto t = desc.GetSharp(*ps);
        add(" img=%ux%u/f%u.%u", u32(t.width + 1), u32(t.height + 1), u32(t.GetDataFmt()), u32(t.GetNumberFmt()));
    }
    u32 index = 0;
    for (const auto& desc : vs->buffers) {
        if (desc.IsSpecial()) continue;
        const auto sharp = desc.GetSharp(*vs);
        const u64 size = sharp.GetSize();
        add(" vbuf%u=%llu/%u:", index++, (unsigned long long)size, u32(sharp.GetStride()));
        if (!sharp.base_address || size < 16 || size > 0x10000) continue;
        float values[32] = {};
        const u64 bytes = std::min<u64>(size, sizeof(values));
        std::memcpy(values, reinterpret_cast<const void*>(u64(sharp.base_address)), size_t(bytes));
        for (u32 i = 0; i + 3 < u32(bytes / 4); i += 4)
            add("(%.5g,%.5g,%.5g,%.5g)", double(values[i]), double(values[i + 1]), double(values[i + 2]),
                double(values[i + 3]));
    }

    static std::mutex lock;
    static std::unordered_set<std::string> seen;
    static const auto start = std::chrono::steady_clock::now();
    static u64 count_cp = 0, count_native = 0;
    static double next_counts = 2.0;
    std::lock_guard guard{lock};
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (film_shader) ++(path[0] == 'n' ? count_native : count_cp);
    if (seen.size() < 600 && seen.insert(line).second)
        std::fprintf(stderr, "FILM_TRACE t=%.2f %s\n", t, line);
    if (t >= next_counts && (count_cp || count_native)) {
        next_counts = t + 2.0;
        std::fprintf(stderr, "FILM_TRACE counts t=%.1f cp=%llu native=%llu\n", t,
                     (unsigned long long)count_cp, (unsigned long long)count_native);
    }
}
