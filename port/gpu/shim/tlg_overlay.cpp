#include "../../src/iss_gameplay.h"
extern "C" const char *runtime_power_wheel_diagnostic_reason(void);
#ifdef TLG_RENDERER_V2
// Renderer v2 build has no perf trace (gpu/shim/tlg_perf_trace.cpp).
namespace TlgPerf {
inline bool Enabled() { return false; }
inline bool Mark(unsigned) { return false; }
} // namespace TlgPerf
#else
#include "tlg_perf_trace.h"
#endif
// SPDX-License-Identifier: GPL-2.0-or-later
#include "tlg_overlay.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

#include <SDL3/SDL.h>
#include "tlg_settings.h"
#include "tlg_quality.h"
#include "tlg_orbs.h"
#include "tlg_actors.h"
#include "tlg_graphics.h"
#include "tlg_perf_stats.h"
#include "tlg_toggles.h"
#include "../../src/actor_hook.h"

extern TlgActorSlot tlg_actor_slots[2];
extern "C" void runtime_restart(void); // src/probe.c: starts run.py again, ends this process
#include "common/elf_info.h"
#ifndef TLG_RENDERER_V2
#include "common/backports.h"
#include "shader_recompiler/recompiler_toggles.h"
#endif
#include "imgui.h"
#include "overlay_design.h"
#include "smoke_dash_menu.h"
#include "shader_loading.h"
#ifdef TLG_RENDERER_V2
#include "overlay_mods.h"
#endif
#include "tlg_overlay_scale.h"
#ifdef TLG_RENDERER_V2
#include "../../src/iss_native_resolution.h"
#include "../../src/iss_native_live.h"
#include "../../src/iss_power_wheel.h"
#include "tlg_power_art.h"
#include "tlg_trophies.h"
extern void TlgKarmaMenu();
#endif
#include "imgui_internal.h" // RegisterUserTexture (save pictures)
#include "imgui_impl_vulkan.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"
#ifndef TLG_RENDERER_V2
#include "video_core/renderer_vulkan/vk_frame_capture.h"
#endif

// DejaVu Sans (Cyrillic), embedded (third_party/fonts, Bitstream Vera license).
#ifdef _WIN32
asm(".section .rdata,\"dr\"\n"
    ".balign 16\n"
    ".global tlg_font_ttf\n"
    "tlg_font_ttf:\n"
    ".incbin \"" TLG_FONT_PATH "\"\n"
    ".global tlg_font_ttf_end\n"
    "tlg_font_ttf_end:\n"
    ".text\n");
#else
asm(".section .rodata\n"
    ".balign 16\n"
    ".hidden tlg_font_ttf\n"
    ".global tlg_font_ttf\n"
    "tlg_font_ttf:\n"
    ".incbin \"" TLG_FONT_PATH "\"\n"
    ".hidden tlg_font_ttf_end\n"
    ".global tlg_font_ttf_end\n"
    "tlg_font_ttf_end:\n"
    ".previous\n");
#endif
extern "C" const unsigned char tlg_font_ttf[];
extern "C" const unsigned char tlg_font_ttf_end[];

namespace TlgOverlay {
namespace {
// This overlay's own ImGui context: renderer v2's presenter composes the game image with ImGui
// in its own context, so each entry point here makes this one current and restores the other.
ImGuiContext* overlay_context = nullptr;
#ifdef TLG_RENDERER_V2
struct ContextScope {
    ImGuiContext* previous = ImGui::GetCurrentContext();
    ContextScope() {
        if (overlay_context) ImGui::SetCurrentContext(overlay_context);
    }
    ~ContextScope() {
        ImGui::SetCurrentContext(previous);
    }
};
#else
struct ContextScope {}; // this port's renderer: the overlay's context is the only one
#endif
} // namespace

namespace {

std::mutex imgui_mutex; // the ImGui context: window thread (input) and present thread
bool initialized = false;
std::atomic<bool> menu_open{false};
bool r3_down = false, l2_down = false;
ImFont* loading_title_font=nullptr;
std::atomic<bool> loading{false};
std::atomic<u32> loading_done{0}, loading_total{0};
std::atomic<bool> loading_compile{false}; // first-run shader compilation (SetLoadingCompile)
std::chrono::steady_clock::time_point loading_compile_started{};
std::atomic<u32> background_done{0}, background_total{0};
bool dirty = false; // settings changed while open: saved on close
int requested_tab = -1; // switch on the next frame (L1/R1, Q/E, menu opened)
// The game's text dialog (SetTextEntry), guarded by imgui_mutex.
bool text_entry_active = false;
std::string text_entry_prompt, text_entry_text;
// The game's save dialogs (sceSaveDataDialog): the list, a message the player answers
// (overwrite?, no space...), the "Saving..." panel and the "Game saved" toast. The save's text
// comes from the game; every other word is the port's, in the menu language. Guarded by
// imgui_mutex; the game's thread polls the atomics.
using SaveClock = std::chrono::steady_clock;
std::atomic<bool> choice_active{false};  // the list
std::atomic<int> choice_result{-1};      // -1 open, -2 cancelled, else the chosen index
std::atomic<bool> message_active{false};
std::atomic<int> message_result{-1};     // -1 open, 1 yes/OK, 2 no/cancel
int save_kind = 1;                       // 1 save, 2 load, 3 delete
std::vector<SaveRow> save_rows;
int choice_index = 0, choice_first = 0;  // selected row, first row shown (the list scrolls)
int message_code = 0, message_buttons = 0, message_focus = 1; // focus: 0 no/cancel, 1 yes/OK
u64 message_value = 0;
std::string message_text;
bool message_has_entry = false;
SaveRow message_entry;
bool progress_on = false;
int progress_kind = 1, progress_percent = -1;
std::string progress_text;
SaveClock::time_point progress_since{}, progress_until{}; // until: a panel shown for a moment
SaveClock::time_point toast_since{}, toast_until{};
int toast_kind = 0;
// The mouse (display pixels) and the last frame's rectangles: the rows, the message's buttons.
ImVec2 save_mouse{-1.0f, -1.0f};
std::vector<ImRect> save_row_rects;
ImRect save_button_rects[2];
// Save pictures: decoded on the game's thread, made textures on the present thread (null =
// none). Closed dialogs' textures wait in choice_retired until the backend has destroyed them.
std::vector<TlgPng::Image> choice_pictures;
std::vector<ImTextureData*> choice_textures, choice_retired;
std::atomic<bool> choice_retiring{false};
float base_scale = 1.0f;
ImGuiStyle base_overlay_style;

// Present rate for the FPS counter.
std::chrono::steady_clock::time_point last_present{};
float frame_ms_avg = 0.0f;

// Benchmark panel (scripts/benchmark; the runtime reports its progress with SetBench). Frame
// times are kept from the moment the benchmark starts, for live average, minimum and 1% low.
struct Bench {
    std::atomic<int> state{0}; // 0 off, 1 running, 2 finished
    std::atomic<float> progress{0.0f};
    std::mutex mutex;           // scene, title
    std::string scene, title = "Benchmark";
    std::vector<float> frames;  // present thread only
    float history[300] = {};    // last frame times, for the graph (present thread only)
    unsigned head = 0;
    float avg = 0.0f, low1 = 0.0f, low01 = 0.0f, worst = 0.0f;
    std::uint64_t last_draws = 0;
    float draws = 0.0f;         // per frame, smoothed
    std::chrono::steady_clock::time_point started{};
};
Bench bench;

void SetOpen(bool value) {
    if (menu_open.exchange(value) == value) {
        return;
    }
    overlay_context->IO.MouseDrawCursor = value;
    if (value) {
        requested_tab = TlgSettings::Get().menu_tab;
    }
    if (!value && dirty) {
        dirty = false;
        TlgSettings::Save();
    }
}

ImGuiKey KeyFromSdl(SDL_Keycode key) {
    switch (key) {
    case SDLK_TAB: return ImGuiKey_Tab;
    case SDLK_LEFT: return ImGuiKey_LeftArrow;
    case SDLK_RIGHT: return ImGuiKey_RightArrow;
    case SDLK_UP: return ImGuiKey_UpArrow;
    case SDLK_DOWN: return ImGuiKey_DownArrow;
    case SDLK_PAGEUP: return ImGuiKey_PageUp;
    case SDLK_PAGEDOWN: return ImGuiKey_PageDown;
    case SDLK_HOME: return ImGuiKey_Home;
    case SDLK_END: return ImGuiKey_End;
    case SDLK_DELETE: return ImGuiKey_Delete;
    case SDLK_BACKSPACE: return ImGuiKey_Backspace;
    case SDLK_SPACE: return ImGuiKey_Space;
    case SDLK_RETURN: return ImGuiKey_Enter;
    case SDLK_KP_ENTER: return ImGuiKey_KeypadEnter;
    case SDLK_ESCAPE: return ImGuiKey_Escape;
    case SDLK_Q: return ImGuiKey_Q;
    case SDLK_E: return ImGuiKey_E;
    case SDLK_LCTRL: return ImGuiKey_LeftCtrl;
    case SDLK_RCTRL: return ImGuiKey_RightCtrl;
    case SDLK_LSHIFT: return ImGuiKey_LeftShift;
    case SDLK_RSHIFT: return ImGuiKey_RightShift;
    case SDLK_LALT: return ImGuiKey_LeftAlt;
    case SDLK_RALT: return ImGuiKey_RightAlt;
    default: return ImGuiKey_None;
    }
}

ImGuiKey KeyFromGamepad(u8 button) {
    switch (button) {
    case SDL_GAMEPAD_BUTTON_SOUTH: return ImGuiKey_GamepadFaceDown;
    case SDL_GAMEPAD_BUTTON_EAST: return ImGuiKey_GamepadFaceRight;
    case SDL_GAMEPAD_BUTTON_WEST: return ImGuiKey_GamepadFaceLeft;
    case SDL_GAMEPAD_BUTTON_NORTH: return ImGuiKey_GamepadFaceUp;
    case SDL_GAMEPAD_BUTTON_DPAD_UP: return ImGuiKey_GamepadDpadUp;
    case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return ImGuiKey_GamepadDpadDown;
    case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return ImGuiKey_GamepadDpadLeft;
    case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return ImGuiKey_GamepadDpadRight;
    case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: return ImGuiKey_GamepadL1;
    case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: return ImGuiKey_GamepadR1;
    case SDL_GAMEPAD_BUTTON_START: return ImGuiKey_GamepadStart;
    case SDL_GAMEPAD_BUTTON_BACK: return ImGuiKey_GamepadBack;
    default: return ImGuiKey_None;
    }
}

float PixelDensity(SDL_WindowID id) {
    SDL_Window* window = SDL_GetWindowFromID(id);
    const float density = window ? SDL_GetWindowPixelDensity(window) : 1.0f;
    return density > 0.0f ? density : 1.0f;
}

// Marks the settings dirty when a widget changed them.
template <typename T>
void Store(std::atomic<T>& target, T value, bool changed) {
    if (changed) {
        target = value;
        dirty = true;
    }
}

void Checkbox(const char* label, std::atomic<bool>& value) {
    bool v = value;
    const bool changed = ImGui::Checkbox(label, &v);
    Store(value, v, changed);
}

// A combo over `count` labels storing an index or a value from `values`.
void Choice(const char* label, std::atomic<int>& target, const char* const* labels, const int* values,
            int count) {
    int current = 0;
    for (int i = 0; i < count; ++i) {
        if ((values ? values[i] : i) == target.load()) current = i;
    }
    if (ImGui::Combo(label, &current, labels, count)) {
        Store(target, values ? values[current] : current, true);
    }
}

// Controller button names in the help text follow TLG_GLYPHS=xbox|nintendo (upstream 9155cdc;
// a port's runner can pick it from `tlg-probe --gamepad`); unset is PlayStation. Read once: the
// environment is fixed for a run.
static const char* PadText(const char* playstation, const char* xbox, const char* nintendo) {
    static const char* style = std::getenv("TLG_GLYPHS");
    if (!style) return playstation;
    return !std::strcmp(style, "xbox") ? xbox : !std::strcmp(style, "nintendo") ? nintendo : playstation;
}

// The note for the item under the mouse or the gamepad/keyboard focus, shown in the footer.
const char* footer_help = nullptr;

void Help(const char* text) {
    if (text && (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) || ImGui::IsItemFocused())) {
        footer_help = text;
    }
}

// Two-column rows: the name on the left, the control on the right.
bool BeginRows(const char* id) {
    if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        return false;
    }
    ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.52f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.48f);
    return true;
}

void Row(const char* label) {
    ImGui::TableNextRow(ImGuiTableRowFlags_None, ImGui::GetFrameHeight() + ImGui::GetStyle().CellPadding.y * 2);
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextWrapped("%s", label);
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::PushID(label);
}

void CheckRow(const char* label, std::atomic<bool>& value, const char* help = nullptr) {
    Row(label);
    Checkbox("##value", value);
    Help(help);
    ImGui::PopID();
}

void ChoiceRow(const char* label, std::atomic<int>& target, const char* const* labels, const int* values,
               int count, const char* help = nullptr) {
    Row(label);
    Choice("##value", target, labels, values, count);
    Help(help);
    ImGui::PopID();
}

// A 0.1x to 100x multiplier with a 1x button.
void MultiplierRow(const char* label, std::atomic<float>& value, const char* help) {
    Row(label);
    const ImGuiStyle& style = ImGui::GetStyle();
    ImGui::SetNextItemWidth(-(ImGui::CalcTextSize("1x").x + style.FramePadding.x * 2 + style.ItemSpacing.x));
    float v = value;
    if (ImGui::SliderFloat("##value", &v, 0.1f, 100.0f, "%.2fx",
                           ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
        value = TlgOrbs::ClampMultiplier(v);
        dirty = true;
    }
    Help(help);
    ImGui::SameLine();
    if (ImGui::SmallButton("1x")) {
        value = 1.0f;
        dirty = true;
    }
    Help(help);
    ImGui::PopID();
}

void FloatRow(const char* label, std::atomic<float>& value, float lo, float hi, const char* format, const char* help,
              ImGuiSliderFlags flags = 0) {
    Row(label);
    float v = value;
    if (ImGui::SliderFloat("##value", &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp | flags)) {
        Store(value, std::clamp(v, lo, hi), true);
    }
    Help(help);
    ImGui::PopID();
}

void InfoRow(const char* label, const char* text) {
    Row(label);
    OverlayDesign::Hint(text);
    ImGui::PopID();
}

void SliderRow(const char* label, std::atomic<int>& value, int lo, int hi, const char* format, const char* help) {
    Row(label);
    int v = value;
    if (ImGui::SliderInt("##value", &v, lo, hi, format, ImGuiSliderFlags_AlwaysClamp)) {
        Store(value, std::clamp(v, lo, hi), true);
    }
    Help(help);
    ImGui::PopID();
}

const char* UpscalerLabel(int upscaler) {
    switch (upscaler) {
    case TlgSettings::UpscalerFsr3: return "FSR 3.1";
    case TlgSettings::UpscalerFsr4: return "FSR 4";
    case TlgSettings::UpscalerFsr411: return "FSR 4.1.1";
    case TlgSettings::UpscalerTaa: return "TAA";
    case TlgSettings::UpscalerDlss: return "DLSS";
    default: return "";
    }
}


// tlg: menu language. TLG_UI_LANG=pt_BR or en_US; otherwise the system locale (LANG/LC_*):
// Portuguese when it starts with "pt", English otherwise.
bool UiPortuguese() {
    static const bool pt = [] {
        for (const char* name : {"TLG_UI_LANG", "LC_MESSAGES", "LANG"}) {
            if (const char* v = std::getenv(name); v && *v) return v[0] == 'p' && v[1] == 't';
        }
        return false;
    }();
    return pt;
}
const char* TL(const char* en, const char* pt) { return UiPortuguese() ? pt : en; }
const Vulkan::Instance* overlay_instance = nullptr; // for the overlay's measurements

// The performance overlay's text with the current settings (also the menu's preview).
std::string OverlayText() {
    namespace P = TlgPerfStats;
    const auto& s = TlgSettings::Get();
    const unsigned items = s.overlay_items;
    if ((items & (P::Gpu | P::Cpu | P::Ram | P::Vram)) && overlay_instance) {
        P::Start(*overlay_instance);
    }
    P::Sample sample = P::Latest();
    sample.fps = frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f;
    sample.frame_ms = frame_ms_avg;
    sample.upscaler = UpscalerLabel(s.upscaler);
#ifdef TLG_RENDERER_V2
    // inFAMOUS: the upscaler is one of its own settings (the legacy field above is the other port's).
    if (s.iss_temporal) {
        sample.upscaler = s.iss_temporal_backend == 1 ? "DLSS" : "FSR 3.1";
    } else if (s.fsr1) {
        sample.upscaler = "FSR 1";
    }
#endif
    return P::Format(sample, items, s.overlay_layout == 0);
}

constexpr const char* Unsupported = "Unavailable: game version or code signature mismatch.";


// Display mode row, shared with the Native rendering tab.
void DisplayModeRow() {
    namespace G = TlgGraphics;
    auto& s = TlgSettings::Get();
#ifdef TLG_RENDERER_V2
    static const char* const modes[] = {"Windowed", "Borderless window", "Fullscreen (borderless)"};
#else
    static const char* const modes[] = {TL("Windowed", "Janela"), TL("Borderless window", "Janela sem borda"), TL("Fullscreen", "Tela cheia")};
#endif
    ChoiceRow(TL("Display mode", "Modo de exibição"), s.display_mode, G::DisplayModeCount == 3 ? modes : G::DisplayModeNames.data(),
              nullptr, G::SupportedDisplayModeCount, TL("Windowed or borderless. Alt+Enter switches between them.", "Janela ou sem borda. Alt+Enter alterna entre elas."));
}

void ImageTab() {
    namespace G = TlgGraphics;
    auto& s = TlgSettings::Get();
    OverlayDesign::Section(TL("Display", "Tela"));
    if (BeginRows("##display")) {
        static const char* const modes[] = {TL("Windowed", "Janela"), TL("Borderless window", "Janela sem borda"), TL("Fullscreen", "Tela cheia")};
        ChoiceRow(TL("Display mode", "Modo de exibição"), s.display_mode, G::DisplayModeCount == 3 ? modes : G::DisplayModeNames.data(),
                  nullptr, G::SupportedDisplayModeCount, TL("Windowed or borderless. Alt+Enter switches between them.", "Janela ou sem borda. Alt+Enter alterna entre elas."));
        CheckRow("VSync", s.vsync, TL("Waits for the monitor: no tearing, a little more input delay.", "Espera o monitor: sem tearing, um pouco mais de atraso de entrada."));
#ifdef TLG_RENDERER_V2
        CheckRow(TL("Adaptive VSync (weaker PCs)", "VSync adaptativo (PCs mais fracos)"), s.vsync_relaxed,
                 TL("For PCs running near 30 or 60 FPS: a late frame is shown at once (may tear a little) instead of waiting a whole extra refresh, so the frame rate stops dropping in steps (30 -> 20 -> 15). Applies right away. Has no effect if your display does not offer it.",
                    "Para PCs perto de 30 ou 60 FPS: um quadro atrasado aparece na hora (pode ter um pouco de tearing) em vez de esperar mais uma atualização inteira, e o FPS para de cair em degraus (30 -> 20 -> 15). Vale na hora. Sem efeito se a tela não oferecer."));
        CheckRow(TL("HDR boost", "Reforço do HDR"), s.hdr_boost,
                 TL("Only while the game is in HDR: brightens the game's dark and middle tones, leaving very bright parts as they are. Off shows the game's own HDR picture. Applies right away.",
                    "Só com o jogo em HDR: clareia os tons escuros e médios do jogo, deixando as partes muito claras como estão. Desligado mostra a imagem HDR do próprio jogo. Vale na hora."));
        if (s.hdr_boost)
            SliderRow(TL("HDR boost strength", "Intensidade do reforço do HDR"), s.hdr_boost_strength, 110, 300, "%d%%",
                      TL("How much brighter dark and middle tones get (150% = one and a half times).",
                         "Quanto os tons escuros e médios clareiam (150% = uma vez e meia)."));
#endif
        ImGui::EndTable();
    }
    const int iw = s.image_width, ih = s.image_height, ww = s.window_width, wh = s.window_height;
    const bool upscaling = iw < ww && ih < wh;
    const bool downscaling = iw > ww || ih > wh;
    const bool rcas_blocked = s.rcas && !s.rcas_applied;
    // tlg: only spatial filters on the final image. The temporal upscalers (FSR 3/4, TAA, DLSS) were
    // built for GoW3's pipeline and make TLG's image shake, so they are not offered here.
    OverlayDesign::Section(TL("Scaling and sharpening", "Escala e nitidez"));
    if (BeginRows("##scaling")) {
#ifdef TLG_RENDERER_V2
        // One selector for every upscaler: the spatial FSR 1 on the final image, or one temporal upscaler
        // (FSR 3.1 / DLSS) that replaces the game's anti-aliasing. Off keeps the game as it is.
        static const char* const upscaler_names[] = {TL("Off", "Desligado"), TL("FSR 1 (spatial)", "FSR 1 (espacial)"),
                                                     "FSR 3.1 (temporal)", "NVIDIA DLSS (temporal)"};
        static std::atomic<int> upscaler_choice{0};
        const int current = s.iss_temporal ? (s.iss_temporal_backend == 1 ? 3 : 2) : (s.fsr1 ? 1 : 0);
        upscaler_choice = current;
        ChoiceRow(TL("Upscaler (temporal ones: next start)", "Upscaler (os temporais: próxima partida)"), upscaler_choice, upscaler_names, nullptr, 4,
                  TL("FSR 1 enlarges the image on the final frame (no shimmer). FSR 3.1 and DLSS replace the game's anti-aliasing and rebuild the image from several frames; "
                     "DLSS needs a GeForce RTX card, nvngx_dlss.dll and the tlg_dlss.dll bridge (the launcher's Graphics screen shows what is missing), without them FSR 3.1 is used.",
                     "O FSR 1 amplia a imagem do quadro final (sem tremor). FSR 3.1 e DLSS trocam o anti-aliasing do jogo e reconstroem a imagem a partir de vários quadros; "
                     "o DLSS precisa de uma GeForce RTX, do nvngx_dlss.dll e da ponte tlg_dlss.dll (a tela Gráficos do launcher mostra o que falta), sem eles usa-se o FSR 3.1."));
        if (upscaler_choice != current) {
            const int pick = upscaler_choice;
            s.fsr1 = pick == 1;
            s.iss_temporal = pick >= 2;
            if (pick >= 2) s.iss_temporal_backend = pick == 3 ? 1 : 0;
            if (pick >= 2 && s.iss_native_output == 0) s.iss_native_output = 1; // the mode row needs an output resolution
            dirty = true;
        }
#else
        CheckRow(TL("Upscale with FSR 1", "Ampliar com FSR 1"), s.fsr1,
                 TL("Enlarges the game image when it is smaller than the window (spatial filter, no shimmer).", "Amplia a imagem do jogo quando ela é menor que a janela (filtro espacial, sem tremor)."));
#endif
        ImGui::BeginDisabled(rcas_blocked);
        CheckRow(TL("Sharpening (RCAS)", "Nitidez (RCAS)"), s.rcas,
                 rcas_blocked && downscaling ? TL("No effect: the game's image is larger than the window.", "Sem efeito: a imagem do jogo é maior que a janela.")
                 : rcas_blocked              ? TL("Needs FSR 1: the game's image is smaller than the window.", "Precisa do FSR 1: a imagem do jogo é menor que a janela.")
                                             : TL("Sharpens the final image.", "Deixa a imagem final mais nítida."));
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!s.rcas || rcas_blocked);
        SliderRow(TL("Sharpening strength", "Intensidade da nitidez"), s.rcas_strength, 0, 100, "%d%%", TL("How strong the sharpening is.", "Quão forte é a nitidez."));
        ImGui::EndDisabled();
#ifdef TLG_RENDERER_V2
        static const char* const temporal_labels[] = {TL("Native (anti-aliasing, resolution below)", "Nativo (anti-aliasing, resolução abaixo)"),
                                                      TL("Quality (1.5x)", "Qualidade (1,5x)"), TL("Balanced (1.7x)", "Equilibrado (1,7x)"),
                                                      TL("Performance (2x)", "Desempenho (2x)"), TL("Ultra performance (3x)", "Desempenho máximo (3x)")};
        ImGui::BeginDisabled(!s.iss_temporal || s.iss_native_output == 0);
        ChoiceRow(TL("Temporal upscaler: mode (next start)", "Upscaler temporal: modo (próxima partida)"), s.iss_temporal_mode, temporal_labels, nullptr, 5,
                  s.iss_native_output == 0 ? TL("Needs an output resolution in the Native rendering tab.", "Precisa de uma resolução de saída na aba Renderização nativa.")
                                           : TL("The game draws at the output size divided by this ratio and FSR 3.1 rebuilds the output image. Native keeps the internal resolution chosen in the Native rendering tab.",
                                                "O jogo desenha no tamanho da saída dividido por essa razão e o FSR 3.1 reconstrói a imagem de saída. Nativo mantém a resolução interna escolhida na aba Renderização nativa."));
        ImGui::EndDisabled();
#endif
        ImGui::EndTable();
    }
    OverlayDesign::Section(TL("Draw distance and detail", "Distância de visão e detalhe"));
    if (BeginRows("##view")) {
        ImGui::BeginDisabled(!s.view_supported);
        FloatRow(TL("LOD distance", "Distância do LOD"), s.lod_scale, 0.25f, 4.0f, "%.2fx",
                 s.view_supported ? TL("How far objects keep their detailed models (every LOD band). Above 1x costs CPU and GPU; "
                                       "the game still lowers it on its own in heavy scenes.",
                                       "Até onde os objetos mantêm os modelos detalhados (todas as faixas de LOD). Acima de 1x pesa na CPU e na GPU; "
                                       "o jogo ainda reduz sozinho em cenas pesadas.")
                                  : TL(Unsupported, "Indisponível: versão do jogo ou assinatura do código diferente."));
        FloatRow(TL("Regions' LOD_ADJUST", "LOD_ADJUST das regiões"), s.region_lod, 0.0f, 1.0f, "%.2f",
                 TL("How much the map regions' own LOD changes count: 1 as in the game, 0 ignored.",
                    "Quanto contam as mudanças de LOD das regiões do mapa: 1 como no jogo, 0 ignoradas."));
        FloatRow(TL("Regions' FADE_DISTANCE", "FADE_DISTANCE das regiões"), s.region_fade, 0.25f, 4.0f, "%.2fx",
                 TL("Distance over which a region's lighting, haze and LOD settings blend in (multiplier).",
                    "Distância em que a luz, a névoa e o LOD de uma região se misturam ao entrar nela (multiplicador)."));
        FloatRow(TL("Near clip (NEAR_CLIP)", "Plano próximo (NEAR_CLIP)"), s.near_clip, 1.0f, 100.0f, "%.1f",
                 TL("Default near plane of the cameras (the game uses 10). Lower shows objects closer to the camera, "
                    "higher reduces depth flicker far away. Applies to the next camera (load, cutscene).",
                    "Plano próximo padrão das câmeras (o jogo usa 10). Menor mostra objetos mais perto da câmera, "
                    "maior reduz o tremido de profundidade ao longe. Vale na próxima câmera (carregamento, cena)."));
        FloatRow(TL("Far clip (FAR_CLIP)", "Plano distante (FAR_CLIP)"), s.far_clip, 1000.0f, 1.0e7f, "%.0f",
                 TL("Default far plane of the cameras (the game uses 10000000, unlimited). Lower cuts the view; "
                    "applies to the next camera.",
                    "Plano distante padrão das câmeras (o jogo usa 10000000, sem limite). Menor corta a visão; "
                    "vale na próxima câmera."),
                 ImGuiSliderFlags_Logarithmic);
        static const char* const cull_labels[] = {TL("The game's own", "Do jogo"), TL("Never drop objects", "Nunca descartar objetos"),
                                                  TL("Performance (drop from level 11)", "Desempenho (descarta a partir do nível 11)")};
        ChoiceRow(TL("Dynamic quality: dropped objects", "Qualidade dinâmica: objetos descartados"), s.dyn_cull, cull_labels, nullptr, 3,
                  s.view_supported ? TL("In heavy scenes the game raises a quality level on its own and, at levels 15 to 20, skips a share of "
                                        "objects and particles at random. Performance starts skipping earlier: smoother, less detail.",
                                        "Em cenas pesadas o jogo sobe um nível de qualidade sozinho e, nos níveis 15 a 20, pula uma parte dos "
                                        "objetos e partículas ao acaso. Desempenho começa a pular antes: mais fluido, menos detalhe.")
                                   : TL(Unsupported, "Indisponível: versão do jogo ou assinatura do código diferente."));
        static const char* const target_labels[] = {TL("Off", "Desligado"), "30 FPS", "45 FPS", "60 FPS"};
        static const int target_values[] = {0, 30, 45, 60};
        ChoiceRow(TL("Automatic quality: target frame rate", "Qualidade automática: taxa de quadros alvo"), s.quality_target_fps,
                  target_labels, target_values, 4,
                  s.view_supported ? TL("Raises the minimum quality level while the frame rate stays under the target and gives it back when "
                                        "there is room to spare (menus and loading are ignored). The minimum below still applies.",
                                        "Sobe o nível mínimo de qualidade enquanto a taxa de quadros fica abaixo do alvo e devolve quando "
                                        "há folga (menus e carregamentos são ignorados). O mínimo abaixo continua valendo.")
                                   : TL(Unsupported, "Indisponível: versão do jogo ou assinatura do código diferente."));
        SliderRow(TL("Minimum dynamic quality level", "Nível mínimo da qualidade dinâmica"), s.quality_floor, 0,
                  TlgQuality::MaxLevel, "%d", // capped at 12 on 2026-11-23: higher levels unload textures for minutes
                  s.view_supported ? TL("The game steps its quality level (0 best, 12 lightest here: shorter LOD, fewer shadow cascades, fewer "
                                        "objects) up in heavy scenes and back down in light ones. Raising the minimum keeps the "
                                        "lighter levels: more FPS on weak hardware, less detail.",
                                        "O jogo sobe o nível de qualidade (0 melhor, 12 o mais leve aqui: LOD mais curto, menos cascatas de sombra, "
                                        "menos objetos) em cenas pesadas e desce nas leves. Subir o mínimo mantém os níveis mais leves: "
                                        "mais FPS em máquina fraca, menos detalhe.")
                                   : TL(Unsupported, "Indisponível: versão do jogo ou assinatura do código diferente."));
        SliderRow(TL("Draw list budget (next start)", "Orçamento das listas de draw (próximo início)"), s.draw_budget, 10, 100, "%d%%",
                  TL("Share of the game's 24 MB / 10 MB frame command lists. Lower makes the game cut LOD, shadows and detail sooner "
                     "in heavy scenes. Read at start: set it in the launcher or in tlg.ini and restart.",
                     "Parte das listas de comandos de 24 MB / 10 MB do quadro. Menor faz o jogo reduzir LOD, sombras e detalhe mais cedo "
                     "em cenas pesadas. Lido na partida: ajuste no launcher ou no tlg.ini e reinicie."));
        ImGui::EndDisabled();
        FloatRow(TL("Texture LOD bias (MipLodBias)", "Bias de LOD das texturas (MipLodBias)"), s.mip_lod_bias, -3.0f, 3.0f,
                 "%+.2f",
                 TL("Negative: sharper textures at a distance (more shimmer, a little more GPU). Positive: blurrier.",
                    "Negativo: texturas mais nítidas ao longe (mais cintilação, um pouco mais de GPU). Positivo: mais borradas."));
        Row(TL("Restore the game's values", "Voltar aos valores do jogo"));
        if (ImGui::SmallButton(TL("Restore", "Restaurar"))) {
            s.lod_scale = 1.0f;
            s.region_lod = 1.0f;
            s.region_fade = 1.0f;
            s.near_clip = 10.0f;
            s.far_clip = 1.0e7f;
            s.mip_lod_bias = 0.0f;
            s.dyn_cull = 0;
            s.draw_budget = 100;
            s.quality_floor = 1;
            s.quality_target_fps = 0;
            const float bands[6] = {400.0f, 750.0f, 1500.0f, 3500.0f, 6000.0f, 15000.0f};
            for (int b = 0; b < 6; ++b) s.lod_bands[b] = bands[b];
            dirty = true;
        }
        ImGui::PopID();
        ImGui::EndTable();
    }
    OverlayDesign::Section(TL("Information", "Informações"));
    if (BeginRows("##image_info")) {
        char text[96];
        std::snprintf(text, sizeof(text), "%d x %d", iw, ih);
        InfoRow(TL("Game image", "Imagem do jogo"), text);
        std::snprintf(text, sizeof(text), "%d x %d", ww, wh);
        InfoRow(TL("Windowed", "Janela"), text);
        InfoRow("FSR 1", !s.fsr1 ? TL("off", "desligado") : upscaling ? TL("active", "ativo") : TL("no effect (image not smaller than window)", "sem efeito (imagem não é menor que a janela)"));
        InfoRow(TL("Sharpening", "Nitidez"), s.rcas_applied ? TL("applied", "aplicada") : TL("not applied", "não aplicada"));
        ImGui::EndTable();
    }
}

void FixesSection();

void PerformanceTab() {
    if (TlgPerf::Enabled()) {
        OverlayDesign::Section(TL("Performance capture", "Captura de desempenho"));
        static int category = 0;
        const char* labels[] = {TL("Absorb smoke", "Absorver fumaça"), TL("Use power", "Usar poder"),
                                TL("Movement", "Movimentação"), TL("Other", "Outro")};
        ImGui::Combo(TL("Event", "Evento"), &category, labels, 4);
        if (ImGui::Button(TL("Mark performance event", "Marcar evento de desempenho"))) {
            const bool accepted = TlgPerf::Mark(static_cast<unsigned>(category + 1));
            TlgOverlay::Notice(accepted ? TL("Event marked", "Evento marcado") :
                                          TL("Capture queue full", "Fila de captura cheia"), 2.0f);
        }
    }
    namespace G = TlgGraphics;
    auto& s = TlgSettings::Get();
    // tlg: GoW3's render-resolution and engine-frame-rate patches and the readback shortcuts are not
    // offered: they do not apply to TLG, and the readback ones crash it (it needs precise readbacks).
    OverlayDesign::Section(TL("Live", "Em tempo real"));
    if (BeginRows("##live")) {
        static const char* const fps_labels[] = {"30", "60", "120", "240", TL("Unlimited", "Sem limite")};
        static_assert(sizeof(fps_labels) / sizeof(fps_labels[0]) == G::FpsLimits.size(),
                      "Every FPS limit must have a matching dropdown label");
        ChoiceRow(TL("Frame rate limit", "Limite de FPS"), s.fps_limit, fps_labels, G::FpsLimits.data(), int(G::FpsLimits.size()),
                  TL("Caps the frame rate with evenly spaced frames. 60 gives the steadiest pacing in big fights.", "Limita o FPS com quadros espaçados por igual. 60 dá o ritmo mais estável em lutas grandes."));
        static const char* const queued_labels[] = {TL("1 (lowest latency)", "1 (menor atraso)"), "2", TL("Unlimited", "Sem limite")};
        ChoiceRow(TL("Frames queued", "Quadros na fila"), s.frames_queued, queued_labels, G::FramesQueued.data(),
                  int(G::FramesQueued.size()), TL("More frames queued: steadier FPS, slower response to input.", "Mais quadros na fila: FPS mais estável, resposta mais lenta."));
        CheckRow(TL("Compile new shaders in the background", "Compilar shaders novos em segundo plano"), s.async_shaders,
                 TL("Fewer stutters in new areas; an object or effect may appear a moment later.", "Menos engasgos em áreas novas; um objeto ou efeito pode aparecer um instante depois."));
        ImGui::EndTable();
    }
    FixesSection();
}


// tlg: the fixes (common/backports.h) and the A/B switches. Live ones change at once; the others
// are only recorded in tlg.ini (bpNN=0/1, wqm=0/1, ...) and apply on the next start, when the
// launcher turns the keys into TLG_BPnn / TLG_<NAME>. The table is iterated, so a reordered
// backports.h still lists every entry.
#ifdef TLG_RENDERER_V2
// Renderer v2 has its own fixes and switches (ISS_* variables): none of this port's.
void FixesSection() {
    // Renderer-specific fixes have no controls here; don't add a redundant note.
}
#else
void FixesSection() {
    namespace B = Common::Backports;
    auto& s = TlgSettings::Get();
    OverlayDesign::Section(TL("Fixes", "Correções"));
    ImGui::TextDisabled("%s", TL("Marked (next start) are saved now and apply the next time the game starts.",
                                 "As marcadas (próxima partida) são gravadas agora e valem na próxima vez que o jogo abrir."));
    const ImVec4 amber(0.85f, 0.72f, 0.45f, 1.0f);
    if (ImGui::BeginTable("##fixes", 4, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 0.50f);
        ImGui::TableSetupColumn("on", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("hits", ImGuiTableColumnFlags_WidthStretch, 0.14f);
        ImGui::TableSetupColumn("source", ImGuiTableColumnFlags_WidthStretch, 0.36f);
        for (std::size_t i = 0; i < B::kEntries.size(); ++i) {
            const B::Entry& e = B::kEntries[i];
            const B::Id id = static_cast<B::Id>(i);
            const bool live = B::IsLive(id);
            const bool running = B::On(id);
            const int pref = i < std::size_t(TlgSettings::kBackportPrefs) ? s.backport_pref[i].load() : -1;
            bool shown = live || pref < 0 ? running : pref != 0;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("%s  %s", e.id, e.what);
            ImGui::TableNextColumn();
            ImGui::PushID(e.id);
            if (ImGui::Checkbox("##on", &shown)) {
                if (live) {
                    B::SetLive(id, shown);
                }
                if (i < std::size_t(TlgSettings::kBackportPrefs)) {
                    s.backport_pref[i] = shown ? 1 : 0;
                    dirty = true;
                }
            }
            Help(live ? TL("Applies at once.", "Vale na hora.")
                      : TL("Applies on next start.", "Vale na próxima partida."));
            ImGui::PopID();
            if (!live) {
                ImGui::SameLine();
                const bool differs = shown != running;
                ImGui::TextColored(differs ? amber : ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled), "%s",
                                   TL("(next start)", "(próxima partida)"));
            }
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%llu", static_cast<unsigned long long>(B::Hits(id)));
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", e.source);
        }
        ImGui::EndTable();
    }

    // A/B switches read once at start (recompiler or device creation): next start only.
    OverlayDesign::Section(TL("A/B switches (next start)", "Chaves A/B (próxima partida)"));
    struct Extra { const char* name; bool (*current)(); };
    static const Extra extras[] = {
        {"WQM", Shader::Toggles::WholeQuadMode},
        {"LDS_SMALL", Shader::Toggles::SmallGroupLdsBarriers},
        {"LDS_MULTI", Shader::Toggles::MultiWaveLdsBarriers},
        {"LDS_READLANE", Shader::Toggles::LdsUniformReadLane},
        {"LANE_DIVERGENCE", Shader::Toggles::LaneDivergence},
        {"RFL_ALL", Shader::Toggles::ReadFirstLaneAll},
        {"BLOCK1D", nullptr},
        {"BC_TINY", nullptr},
        {"NO_MSAA", nullptr},
        {"DYNAMIC_STRIDE", Shader::Toggles::DynamicBufferStride},
    };
    static_assert(sizeof(extras) / sizeof(extras[0]) == TlgSettings::kExtraPrefs);
    if (BeginRows("##extras")) {
        static const char* const choices[] = {TL("Default", "Padrão"), TL("Off", "Desligado"), TL("On", "Ligado")};
        static const int values[] = {-1, 0, 1};
        for (int e = 0; e < TlgSettings::kExtraPrefs; ++e) {
            char label[64];
            std::snprintf(label, sizeof(label), "%s%s", extras[e].name,
                          extras[e].current ? (extras[e].current() ? TL("  (running: on)", "  (rodando: ligado)")
                                                                    : TL("  (running: off)", "  (rodando: desligado)"))
                                            : "");
            ChoiceRow(label, s.extra_pref[e], choices, values, 3,
                      TL("Read once at start; saved in tlg.ini and applied on the next start.",
                         "Lida uma vez ao iniciar; gravada no tlg.ini e aplicada na próxima partida."));
        }
        ImGui::EndTable();
    }
}
#endif

void OpenGuide(); // the graffiti guide (below, with the save dialogs)

// ---- Keyboard & mouse bindings window (2026-11-06; like shadPS4's mapping dialog) -------------------
// Every PS4 control, the stick directions included, bound to a key or mouse button. Click a control,
// then press the key / click the mouse button / scroll the wheel (HandleEvent takes it before the menu).
// Saved in tlg.ini key_binds (only what differs from the defaults) and applied at once
// (src/runtime_pad.c runtime_pad_set_key_binds). imgui_mutex guards this state.
extern "C" int runtime_pad_set_key_binds(const char* spec);
extern "C" int runtime_pad_key_binding(const char* control, int which, char* out, size_t size);
struct BindControl { const char* id; const char* en; const char* pt; const char* tag; };
static const BindControl kBindControls[] = {
    {"ls_up", "Move forward", "Andar para frente", "Move F"}, {"ls_down", "Move back", "Andar para trás", "Move B"},
    {"ls_left", "Move left", "Andar para a esquerda", "Move L"}, {"ls_right", "Move right", "Andar para a direita", "Move R"},
    {"up", "D-pad up", "Direcional cima", "D-Up"}, {"down", "D-pad down", "Direcional baixo", "D-Down"},
    {"left", "D-pad left", "Direcional esquerda", "D-Left"}, {"right", "D-pad right", "Direcional direita", "D-Right"},
    {"l1", "L1", "L1", "L1"}, {"l2", "L2 (aim)", "L2 (mirar)", "L2"}, {"l3", "L3", "L3", "L3"},
    {"options", "Options", "Options", "Options"},
    {"touchpad_left", "Touchpad left (photo mode)", "Touchpad esquerdo (modo foto)", "Photo"},
    {"touchpad_right", "Touchpad right (pause menu)", "Touchpad direito (menu de pausa)", "Pause"},
    {"triangle", "Triangle", "Triângulo", "Tri"}, {"circle", "Circle", "Círculo", "Circle"},
    {"cross", "Cross", "X", "Cross"}, {"square", "Square", "Quadrado", "Square"},
    {"r1", "R1", "R1", "R1"}, {"r2", "R2 (use power)", "R2 (usar poder)", "R2"}, {"r3", "R3", "R3", "R3"},
    {"rs_up", "Camera up", "Câmera para cima", "Cam U"}, {"rs_down", "Camera down", "Câmera para baixo", "Cam D"},
    {"rs_left", "Camera left", "Câmera para a esquerda", "Cam L"}, {"rs_right", "Camera right", "Câmera para a direita", "Cam R"},
};
constexpr int kBindCount = int(sizeof(kBindControls) / sizeof(*kBindControls));
// The power wheel's keyboard shortcuts (tlg.ini iss_power_key_*; keyboard keys only, src/runtime_pad.c
// power_switch_input reads them from the keyboard state). Captured as binds_capture kBindCount + i.
struct PowerKey { const char* en; const char* pt; const char* tag; };
static const PowerKey kPowerKeys[4] = {{"Smoke", "Fumaça", "Smoke"}, {"Neon", "Neon", "Neon"},
                                       {"Video", "Vídeo", "Video"}, {"Concrete", "Concreto", "Concr"}};
static bool binds_open = false;
static int binds_capture = -1;          // control waiting for a key, -1 none; >= kBindCount: a power key
static const char* binds_problem = "";
// Keys nothing in this window can take: F1 (the menu), Esc (release the mouse / cancel), F10 (overlay),
// and T / G / Y (the graffiti sensor, read straight from the keyboard).
static bool ReservedKey(SDL_Scancode code) {
    return code == SDL_SCANCODE_F1 || code == SDL_SCANCODE_ESCAPE || code == SDL_SCANCODE_F10 ||
           code == SDL_SCANCODE_F9 || code == SDL_SCANCODE_F11 || // the port's own shortcuts
           code == SDL_SCANCODE_T || code == SDL_SCANCODE_G || code == SDL_SCANCODE_Y;
}
static bool ReservedName(const std::string& name) {
    const SDL_Scancode code = SDL_GetScancodeFromName(name.c_str());
    return code != SDL_SCANCODE_UNKNOWN && ReservedKey(code);
}

static std::string BindingOf(int control, int which) {
    char text[256];
    return runtime_pad_key_binding(kBindControls[control].id, which, text, sizeof(text)) >= 0 ? std::string(text) : std::string();
}
// Saves and applies: `control` becomes `name` ("" = no key), the others keep theirs; only the controls
// that differ from their default are written.
static void SetBinding(int control, const std::string& name) {
    std::string spec;
    for (int i = 0; i < kBindCount; ++i) {
        const std::string want = i == control ? name : BindingOf(i, 0);
        if (want == BindingOf(i, 1)) continue;
        if (!spec.empty()) spec += ',';
        spec += std::string(kBindControls[i].id) + "=" + (want.empty() ? "none" : want);
    }
    TlgSettings::SetKeyBinds(spec);
    TlgSettings::Save();
    runtime_pad_set_key_binds(spec.c_str());
}
static void ResetBindings() {
    TlgSettings::SetKeyBinds("");
    TlgSettings::Save();
    runtime_pad_set_key_binds("");
}
// HandleEvent, imgui_mutex held: the key or mouse button for the control being bound.
static bool BindingCaptureEvent(const SDL_Event& event) {
    if (binds_capture < 0) return false;
    std::string name;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
        if (event.key.repeat) return true;
        const SDL_Scancode code = event.key.scancode;
        if (code == SDL_SCANCODE_ESCAPE) { binds_capture = -1; binds_problem = ""; return true; }
        if (ReservedKey(code)) {
            binds_problem = TL("F1 (menu), Esc, F9-F11 and T / G / Y (graffiti) are reserved; choose another key.",
                               "F1 (menu), Esc, F9-F11 e T / G / Y (grafite) são reservadas; escolha outra tecla.");
            return true;
        }
        if (binds_capture >= kBindCount) { // a power wheel shortcut: a keyboard key, not used by another one
            auto& s = TlgSettings::Get();
            const int index = binds_capture - kBindCount;
            for (int j = 0; j < 4; ++j) {
                if (j != index && s.iss_power_keys[j] == int(code)) {
                    binds_problem = TL("Another power already uses that key.", "Outro poder já usa essa tecla.");
                    return true;
                }
            }
            s.iss_power_keys[index] = int(code);
            TlgSettings::Save();
            binds_capture = -1;
            binds_problem = "";
            return true;
        }
        const char* n = SDL_GetScancodeName(code);
        name = n ? n : "";
        break;
    }
    case SDL_EVENT_KEY_UP: case SDL_EVENT_MOUSE_BUTTON_UP: case SDL_EVENT_TEXT_INPUT: return true;
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        static const char* const names[] = {"", "Mouse Left", "Mouse Middle", "Mouse Right", "Mouse X1", "Mouse X2"};
        if (event.button.button >= 1 && event.button.button <= 5) name = names[event.button.button];
        break;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        name = event.wheel.y > 0 ? "Wheel Up" : event.wheel.y < 0 ? "Wheel Down"
             : event.wheel.x > 0 ? "Wheel Right" : event.wheel.x < 0 ? "Wheel Left" : "";
        break;
    default: return false;
    }
    if (binds_capture >= kBindCount) { // mouse or wheel for a power key
        binds_problem = TL("The power wheel shortcuts take keyboard keys only.", "Os atalhos da roda de poderes aceitam só teclas.");
        return true;
    }
    if (name.empty() || name.find_first_of(",=|") != std::string::npos) {
        binds_problem = TL("That key cannot be used for a binding; choose another.",
                           "Essa tecla não pode ser usada; escolha outra.");
        return true;
    }
    SetBinding(binds_capture, name);
    binds_capture = -1;
    binds_problem = "";
    return true;
}

// The keyboard and mouse drawn with every key in use labelled.
static void DrawBindingsKeyboard(const std::string (&current)[kBindCount]) {
    // key name (lower case) -> the tags of the controls it is bound to
    std::vector<std::pair<std::string, std::string>> uses;
    auto lower = [](std::string t) { for (auto& c : t) c = char(std::tolower(static_cast<unsigned char>(c))); return t; };
    {   // the power wheel shortcuts are keys in use too
        auto& s = TlgSettings::Get();
        for (int p = 0; p < 4; ++p) {
            const char* n = SDL_GetScancodeName(SDL_Scancode(s.iss_power_keys[p].load()));
            if (n && *n) uses.emplace_back(lower(n), kPowerKeys[p].tag);
        }
    }
    for (int i = 0; i < kBindCount; ++i) {
        size_t start = 0;
        const std::string& b = current[i];
        while (start <= b.size() && !b.empty()) {
            const size_t bar = b.find('|', start);
            const std::string one = lower(b.substr(start, bar == std::string::npos ? std::string::npos : bar - start));
            bool merged = false;
            for (auto& u : uses) if (u.first == one) { u.second += std::string("/") + kBindControls[i].tag; merged = true; }
            if (!merged) uses.emplace_back(one, kBindControls[i].tag);
            if (bar == std::string::npos) break;
            start = bar + 1;
        }
    }
    auto use_of = [&](const char* key_name) -> const std::string* {
        const std::string k = lower(key_name);
        for (auto& u : uses) if (u.first == k) return &u.second;
        return nullptr;
    };
    struct Key { const char* label; const char* name; float x, y, w; };
    std::vector<Key> keys;
    auto row = [&](float y, float x, std::initializer_list<std::tuple<const char*, const char*, float>> items) {
        for (const auto& [label, name, w] : items) { keys.push_back({label, name, x, y, w}); x += w; }
    };
    row(0, 0, {{"Esc", "Escape", 1}}); row(0, 2, {{"F1", "F1", 1}, {"F2", "F2", 1}, {"F3", "F3", 1}, {"F4", "F4", 1}});
    row(0, 6.5f, {{"F5", "F5", 1}, {"F6", "F6", 1}, {"F7", "F7", 1}, {"F8", "F8", 1}});
    row(0, 11, {{"F9", "F9", 1}, {"F10", "F10", 1}, {"F11", "F11", 1}, {"F12", "F12", 1}});
    row(1.25f, 0, {{"`", "`", 1}, {"1", "1", 1}, {"2", "2", 1}, {"3", "3", 1}, {"4", "4", 1}, {"5", "5", 1}, {"6", "6", 1},
                   {"7", "7", 1}, {"8", "8", 1}, {"9", "9", 1}, {"0", "0", 1}, {"-", "-", 1}, {"=", "=", 1}, {"Backspace", "Backspace", 2}});
    row(2.25f, 0, {{"Tab", "Tab", 1.5f}, {"Q", "Q", 1}, {"W", "W", 1}, {"E", "E", 1}, {"R", "R", 1}, {"T", "T", 1}, {"Y", "Y", 1},
                   {"U", "U", 1}, {"I", "I", 1}, {"O", "O", 1}, {"P", "P", 1}, {"[", "[", 1}, {"]", "]", 1}, {"\\", "\\", 1.5f}});
    row(3.25f, 0, {{"Caps", "CapsLock", 1.75f}, {"A", "A", 1}, {"S", "S", 1}, {"D", "D", 1}, {"F", "F", 1}, {"G", "G", 1}, {"H", "H", 1},
                   {"J", "J", 1}, {"K", "K", 1}, {"L", "L", 1}, {";", ";", 1}, {"'", "'", 1}, {"Enter", "Return", 2.25f}});
    row(4.25f, 0, {{"Shift", "Left Shift", 2.25f}, {"Z", "Z", 1}, {"X", "X", 1}, {"C", "C", 1}, {"V", "V", 1}, {"B", "B", 1}, {"N", "N", 1},
                   {"M", "M", 1}, {",", ",", 1}, {".", ".", 1}, {"/", "/", 1}, {"Shift", "Right Shift", 2.75f}});
    row(5.25f, 0, {{"Ctrl", "Left Ctrl", 1.25f}, {"Win", "Left GUI", 1.25f}, {"Alt", "Left Alt", 1.25f}, {"Space", "Space", 6.25f},
                   {"Alt", "Right Alt", 1.25f}, {"Win", "Right GUI", 1.25f}, {"Menu", "Menu", 1.25f}, {"Ctrl", "Right Ctrl", 1.25f}});
    row(1.25f, 15.25f, {{"Ins", "Insert", 1}, {"Home", "Home", 1}, {"PgUp", "PageUp", 1}});
    row(2.25f, 15.25f, {{"Del", "Delete", 1}, {"End", "End", 1}, {"PgDn", "PageDown", 1}});
    row(4.25f, 16.25f, {{"Up", "Up", 1}});
    row(5.25f, 15.25f, {{"Left", "Left", 1}, {"Down", "Down", 1}, {"Right", "Right", 1}});
    // Sized to the window: the keyboard (22.5 units with the mouse beside it) fills the width.
    const float avail = ImGui::GetContentRegionAvail().x;
    const float u = std::floor(std::clamp(avail / 25.5f, ImGui::GetFontSize() * 2.4f, ImGui::GetFontSize() * 3.6f));
    const float gap = std::max(3.0f, u * 0.10f);
    const ImVec2 o(ImGui::GetCursorScreenPos().x + std::max(0.0f, (avail - 25.0f * u) * 0.5f), ImGui::GetCursorScreenPos().y + u * 0.15f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFont* font = ImGui::GetFont();
    const float small = ImGui::GetFontSize() * 0.74f;
    const ImU32 idle = IM_COL32(22, 24, 28, 255), idle_edge = IM_COL32(58, 62, 70, 255),
                bound = IM_COL32(28, 110, 66, 255), bound_edge = IM_COL32(53, 208, 127, 255),
                clash = IM_COL32(120, 82, 20, 255), clash_edge = IM_COL32(235, 170, 60, 255),
                label = IM_COL32(150, 156, 168, 255), label_on = IM_COL32(235, 255, 242, 255);
    auto box = [&](float x, float y, float w, float h, const char* name, const std::string* use, float rounding) {
        const ImVec2 a(o.x + x * u, o.y + y * u), b(o.x + (x + w) * u - gap, o.y + (y + h) * u - gap);
        const bool twice = use && use->find('/') != std::string::npos;
        dl->AddRectFilled(a, b, use ? (twice ? clash : bound) : idle, rounding);
        dl->AddRect(a, b, use ? (twice ? clash_edge : bound_edge) : idle_edge, rounding, 0, use ? 1.5f : 1.0f);
        const float pad = std::max(4.0f, u * 0.10f);
        dl->PushClipRect(a, b, true);
        dl->AddText(font, small, ImVec2(a.x + pad, a.y + pad * 0.6f), use ? label_on : label, name);
        if (use) dl->AddText(font, small, ImVec2(a.x + pad, b.y - small - pad * 0.6f), IM_COL32(255, 255, 255, 255), use->c_str());
        dl->PopClipRect();
    };
    for (const auto& k : keys) box(k.x, k.y, k.w, 1, k.label, use_of(k.name), u * 0.12f);
    // Mouse beside the keyboard: left / wheel / right on top, the wheel's sides and the thumb buttons.
    const float mx = 20.5f, my = 1.25f;
    dl->AddRectFilled(ImVec2(o.x + mx * u, o.y + my * u), ImVec2(o.x + (mx + 3.0f) * u - gap, o.y + (my + 5.0f) * u - gap),
                      IM_COL32(16, 17, 20, 255), u * 1.1f);
    dl->AddRect(ImVec2(o.x + mx * u, o.y + my * u), ImVec2(o.x + (mx + 3.0f) * u - gap, o.y + (my + 5.0f) * u - gap),
                idle_edge, u * 1.1f);
    box(mx, my, 1.25f, 2.0f, "L", use_of("Mouse Left"), u * 0.35f);
    box(mx + 1.75f, my, 1.25f, 2.0f, "R", use_of("Mouse Right"), u * 0.35f);
    box(mx + 1.25f, my, 0.5f + gap / u, 0.65f, "", use_of("Wheel Up"), u * 0.12f);
    box(mx + 1.25f, my + 0.67f, 0.5f + gap / u, 0.66f, "M", use_of("Mouse Middle"), u * 0.12f);
    box(mx + 1.25f, my + 1.35f, 0.5f + gap / u, 0.65f, "", use_of("Wheel Down"), u * 0.12f);
    box(mx - 1.35f, my + 2.4f, 1.2f, 0.85f, "X2", use_of("Mouse X2"), u * 0.12f);
    box(mx - 1.35f, my + 3.35f, 1.2f, 0.85f, "X1", use_of("Mouse X1"), u * 0.12f);
    box(mx + 0.4f, my + 2.6f, 2.2f, 0.75f, "Wheel L", use_of("Wheel Left"), u * 0.12f);
    box(mx + 0.4f, my + 3.45f, 2.2f, 0.75f, "Wheel R", use_of("Wheel Right"), u * 0.12f);
    ImGui::Dummy(ImVec2(avail, 6.6f * u));
}

void BindingsWindow() {
    const float fs = ImGui::GetFontSize();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + vp->WorkSize.x * 0.5f, vp->WorkPos.y + vp->WorkSize.y * 0.5f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(vp->WorkSize.x * 0.92f, fs * 86.0f), std::min(vp->WorkSize.y * 0.92f, fs * 54.0f)),
                             ImGuiCond_Appearing);
    // Black window, dark controls, green for what is selected (the launcher's green, #35d07f).
    const ImVec4 black(0.02f, 0.02f, 0.025f, 0.98f), panel(0.07f, 0.075f, 0.085f, 1.0f), panel_hi(0.12f, 0.13f, 0.145f, 1.0f),
                 green(0.208f, 0.816f, 0.498f, 1.0f), green_dim(0.11f, 0.43f, 0.26f, 1.0f), muted(0.62f, 0.64f, 0.69f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, black);
    ImGui::PushStyleColor(ImGuiCol_TitleBg, black);
    ImGui::PushStyleColor(ImGuiCol_TitleBgActive, ImVec4(0.04f, 0.045f, 0.05f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.18f, 0.19f, 0.21f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Separator, ImVec4(0.18f, 0.19f, 0.21f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, panel);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, panel_hi);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, green_dim);
    ImGui::PushStyleColor(ImGuiCol_TableRowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(fs * 1.6f, fs * 1.3f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(fs * 0.7f, fs * 0.55f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(fs * 0.7f, fs * 0.38f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, fs * 0.3f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, fs * 0.45f);
    ImGui::PushStyleVar(ImGuiStyleVar_SeparatorTextPadding, ImVec2(0.0f, fs * 0.35f));
    bool open = binds_open;
    const bool visible = ImGui::Begin(TL("Keyboard & mouse bindings###binds", "Teclado e mouse###binds"), &open, ImGuiWindowFlags_NoCollapse);
    if (visible) {
        std::string current[kBindCount];
        for (int i = 0; i < kBindCount; ++i) current[i] = BindingOf(i, 0);
        ImGui::PushStyleColor(ImGuiCol_Text, binds_capture >= 0 ? green : muted);
        ImGui::TextWrapped("%s", binds_capture >= 0
            ? TL("Press a key, click a mouse button or scroll the wheel for the green control. Esc cancels.",
                 "Aperte uma tecla, clique um botão do mouse ou gire a roda para o controle verde. Esc cancela.")
            : TL("Click a control, then press the key or mouse button you want for it. Changes apply at once and are saved.",
                 "Clique um controle e aperte a tecla ou o botão do mouse que quiser. Vale na hora e fica salvo."));
        ImGui::PopStyleColor();
        if (*binds_problem) ImGui::TextColored(ImVec4(1.0f, 0.68f, 0.32f, 1.0f), "%s", binds_problem);
        ImGui::Dummy(ImVec2(0, fs * 0.4f));
        // One control: its name, then its key on a wide button and a small remove button, in table columns.
        auto control = [&](int i) {
            ImGui::PushID(i);
            ImGui::TableNextRow(0, fs * 2.0f);
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(TL(kBindControls[i].en, kBindControls[i].pt));
            ImGui::TableNextColumn();
            const bool waiting = binds_capture == i;
            if (waiting) {
                ImGui::PushStyleColor(ImGuiCol_Button, green);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, green);
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.02f, 0.06f, 0.03f, 1.0f));
            }
            const std::string shown = waiting ? std::string(TL("Press a key...", "Aperte uma tecla..."))
                                      : current[i].empty() ? std::string(TL("(none)", "(nenhuma)")) : current[i];
            if (ImGui::Button((shown + "###b").c_str(), ImVec2(-FLT_MIN, 0))) {
                binds_capture = waiting ? -1 : i;
                binds_problem = "";
            }
            if (waiting) ImGui::PopStyleColor(3);
            ImGui::TableNextColumn();
            if (ImGui::Button("x###x", ImVec2(-FLT_MIN, 0))) { SetBinding(i, ""); if (binds_capture == i) binds_capture = -1; }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", TL("Remove the key from this control", "Tira a tecla deste controle"));
            ImGui::PopID();
        };
        auto group = [&](const char* title, int first, int count) {
            ImGui::PushStyleColor(ImGuiCol_Text, green);
            OverlayDesign::Section(title);
            ImGui::PopStyleColor();
            if (ImGui::BeginTable(title, 3, ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthStretch, 1.05f);
                ImGui::TableSetupColumn("x", ImGuiTableColumnFlags_WidthFixed, fs * 1.9f);
                for (int i = first; i < first + count; ++i) control(i);
                ImGui::EndTable();
            }
            ImGui::Dummy(ImVec2(0, fs * 0.5f));
        };
        if (ImGui::BeginTable("##bindcols", 3, ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_PadOuterX,
                              ImVec2(0, 0), 0.0f)) {
            ImGui::TableSetupColumn("left");
            ImGui::TableSetupColumn("middle");
            ImGui::TableSetupColumn("right");
            ImGui::TableNextColumn();
            group(TL("Left stick (move)", "Analógico esquerdo (andar)"), 0, 4);
            group(TL("D-pad", "Direcional"), 4, 4);
            group(TL("Left buttons", "Botões da esquerda"), 8, 3);
            ImGui::TableNextColumn();
            group(TL("Menus", "Menus"), 11, 3);
            // The power wheel shortcuts (keyboard keys; tlg.ini iss_power_key_*).
            ImGui::PushStyleColor(ImGuiCol_Text, green);
            OverlayDesign::Section(TL("Power wheel", "Roda de poderes"));
            ImGui::PopStyleColor();
            if (ImGui::BeginTable("##powerkeys", 2, ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthStretch, 1.05f);
                auto& s = TlgSettings::Get();
                for (int p = 0; p < 4; ++p) {
                    ImGui::PushID(100 + p);
                    ImGui::TableNextRow(0, fs * 2.0f);
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(TL(kPowerKeys[p].en, kPowerKeys[p].pt));
                    ImGui::TableNextColumn();
                    const bool waiting = binds_capture == kBindCount + p;
                    if (waiting) {
                        ImGui::PushStyleColor(ImGuiCol_Button, green);
                        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, green);
                        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.02f, 0.06f, 0.03f, 1.0f));
                    }
                    const char* key = SDL_GetScancodeName(SDL_Scancode(s.iss_power_keys[p].load()));
                    const std::string shown = waiting ? std::string(TL("Press a key...", "Aperte uma tecla..."))
                                              : key && *key ? std::string(key) : std::string(TL("(none)", "(nenhuma)"));
                    if (ImGui::Button((shown + "###p").c_str(), ImVec2(-FLT_MIN, 0))) {
                        binds_capture = waiting ? -1 : kBindCount + p;
                        binds_problem = "";
                    }
                    if (waiting) ImGui::PopStyleColor(3);
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::TextColored(muted, "%s", TL("Keyboard keys; hold D-pad Down for the wheel itself.",
                                               "Teclas do teclado; segure Direcional baixo para a roda."));
            ImGui::Dummy(ImVec2(0, fs * 0.5f));
            ImGui::PushStyleColor(ImGuiCol_Text, green);
            OverlayDesign::Section(TL("Not changed here", "Não mudam aqui"));
            ImGui::PopStyleColor();
            ImGui::PushStyleColor(ImGuiCol_Text, muted);
            const char* fixed[][2] = {
                {"F1", TL("this menu", "este menu")}, {"Esc", TL("release the mouse", "soltar o mouse")}, {"F10", "overlay"},
                {"T / G / Y", TL("graffiti sensor", "sensor do grafite")},
                {TL("Mouse movement", "Movimento do mouse"), TL("camera", "câmera")},
                {TL("Left Ctrl / Mouse X1", "Ctrl esq. / Mouse X1"), TL("touchpad mode (hold)", "modo touchpad (segurar)")}};
            if (ImGui::BeginTable("##fixed", 2, ImGuiTableFlags_SizingFixedFit)) {
                // A fixed first column wide enough for its longest entry, so the two never overlap.
                float first = 0.0f;
                for (const auto& row : fixed) first = std::max(first, ImGui::CalcTextSize(row[0]).x);
                ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthFixed, first + fs * 1.2f);
                ImGui::TableSetupColumn("what", ImGuiTableColumnFlags_WidthStretch);
                for (const auto& row : fixed) {
                    ImGui::TableNextRow(0, fs * 1.5f);
                    ImGui::TableNextColumn(); ImGui::TextUnformatted(row[0]);
                    ImGui::TableNextColumn(); ImGui::TextWrapped("%s", row[1]);
                }
                ImGui::EndTable();
            }
            ImGui::PopStyleColor();
            ImGui::TableNextColumn();
            group(TL("Face buttons", "Botões de ação"), 14, 4);
            group(TL("Right buttons", "Botões da direita"), 18, 3);
            group(TL("Right stick (camera)", "Analógico direito (câmera)"), 21, 4);
            ImGui::EndTable();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, green);
        OverlayDesign::Section(TL("Your layout", "Seu layout"));
        ImGui::PopStyleColor();
        ImGui::TextColored(muted, "%s", TL("Green: a key in use, with what it does. Amber: one key used for two controls.",
                                           "Verde: tecla em uso, com o que ela faz. Âmbar: uma tecla usada em dois controles."));
        DrawBindingsKeyboard(current);
        ImGui::Dummy(ImVec2(0, fs * 0.4f));
        const float bw = fs * 10.0f;
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - bw * 2.0f - fs * 0.7f));
        if (ImGui::Button(TL("Reset to defaults", "Voltar ao padrão"), ImVec2(bw, 0))) {
            ResetBindings();
            auto& s = TlgSettings::Get();
            const int defaults[4] = {SDL_SCANCODE_F5, SDL_SCANCODE_F6, SDL_SCANCODE_F7, SDL_SCANCODE_F8};
            for (int p = 0; p < 4; ++p) s.iss_power_keys[p] = defaults[p];
            TlgSettings::Save();
            binds_capture = -1;
            binds_problem = "";
        }
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, green_dim);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.15f, 0.55f, 0.33f, 1.0f));
        if (ImGui::Button(TL("Done", "Pronto"), ImVec2(bw, 0))) { open = false; }
        ImGui::PopStyleColor(2);
    }
    ImGui::End();
    ImGui::PopStyleVar(6);
    ImGui::PopStyleColor(9);
    binds_open = open;
    if (!open) binds_capture = -1;
}

extern "C" int runtime_mouse_aim_installed(void);
void ControlsTab() {
#ifndef TLG_RENDERER_V2
    // Classic has no Mods page; expose the same built-in control in Controls.
#ifdef TLG_OVERLAY_PREVIEW
    if(!std::getenv("OVERLAY_PREVIEW_FIRST_LIGHT"))SmokeDashMenu::Draw(UiPortuguese());
#else
    const auto& smoke_serial=Common::ElfInfo::Instance().GameSerial();
    if(smoke_serial=="CUSA00223"||smoke_serial=="CUSA00004")SmokeDashMenu::Draw(UiPortuguese());
#endif
#endif
    auto& s = TlgSettings::Get();
    {
        OverlayDesign::Section(TL("Controller speaker","Alto-falante do controle"));
        bool speaker=s.iss_pad_speaker;
        if(ImGui::Checkbox(TL("Play controller-speaker sounds","Tocar sons do alto-falante do controle"),&speaker)){
            s.iss_pad_speaker=speaker;TlgSettings::Save();
        }
        Help(TL("Mutes controller-speaker effects only. Game audio and the lightbar are unchanged.", "Silencia apenas os efeitos do alto-falante do controle. O áudio do jogo e a barra de luz continuam."));
    }
#ifdef TLG_RENDERER_V2
    IssPowerWheelStatus power_status{};runtime_power_wheel_status(&power_status);
#ifdef TLG_OVERLAY_PREVIEW
    power_status.supported=1;power_status.ready=1;power_status.unlocked_mask=15;
#endif
#ifdef TLG_OVERLAY_PREVIEW
    const bool power_first_light=std::getenv("OVERLAY_PREVIEW_FIRST_LIGHT")!=nullptr;
#else
    const bool power_first_light=Common::ElfInfo::Instance().GameSerial()=="CUSA00575";
#endif
    // First Light has no Power Wheel: no section at all there (not a compatibility failure).
    if(!power_status.supported&&!power_first_light){
        OverlayDesign::Section(TL("Power switching", "Troca de poderes"));
        ImGui::TextWrapped("Unavailable: %s",*runtime_gameplay_problem()?runtime_gameplay_problem():runtime_power_wheel_diagnostic_reason());
    }
    if(power_status.supported){
        if(*runtime_gameplay_problem())ImGui::TextWrapped("Power switching: %s",runtime_gameplay_problem());
        else if(power_status.error)ImGui::Text("Power switching transaction error: %d. Reload the save to recover.",power_status.error);
        else if(!power_status.ready)ImGui::TextUnformatted("Power switching: waiting for validated player resources.");
        OverlayDesign::Section(TL("Power switching", "Troca de poderes"));
        OverlayDesign::Hint(TL("Only unlocked powers. Switching preserves your remaining energy and missiles.", "Apenas poderes desbloqueados. A troca preserva sua energia e seus mísseis restantes."));
        static const char *names[]={"Smoke","Neon","Video","Concrete"};
        bool power_enabled=s.iss_power_switch_enabled;
        if(ImGui::Checkbox("Enable quick power switching",&power_enabled)){
            s.iss_power_switch_enabled=power_enabled;TlgSettings::Save();
            if(!power_enabled)runtime_power_wheel_request(-1);
        }
        bool instant=s.iss_power_instant;
        if(ImGui::Checkbox("Switch immediately on stick direction",&instant)){
            s.iss_power_instant=instant;runtime_power_wheel_request(-1);TlgSettings::Save();
        }
        Help(instant ? "Hold D-pad Down and flick the right stick to switch. Keep holding for the wheel; release to confirm." : "Hold D-pad Down, choose with the right stick, then release. Center the stick briefly to cancel.");
        float wheel_glow=s.iss_power_glow;
        if(ImGui::SliderFloat("Wheel glow",&wheel_glow,0.5f,3.0f,"%.2fx")){
            s.iss_power_glow=wheel_glow;
        }
        if(ImGui::IsItemDeactivatedAfterEdit())TlgSettings::Save();
        Help("With the wheel open, use the right stick, arrow keys or mouse. Hold your D-pad Down binding (default K) to open it.");
        for(int i=0;i<4;i++){
            if(i)ImGui::SameLine();
            ImGui::BeginDisabled(!power_enabled||!power_status.ready||!(power_status.unlocked_mask&(1<<i)));
            if(ImGui::Button(names[i]))runtime_power_wheel_request(i);
            ImGui::EndDisabled();
        }
        // The shortcut keys are set in the Keyboard & mouse bindings window (Power wheel group).
        ImGui::Text("Shortcut keys: %s / %s / %s / %s",SDL_GetScancodeName(SDL_Scancode(s.iss_power_keys[0].load())),
            SDL_GetScancodeName(SDL_Scancode(s.iss_power_keys[1].load())),SDL_GetScancodeName(SDL_Scancode(s.iss_power_keys[2].load())),
            SDL_GetScancodeName(SDL_Scancode(s.iss_power_keys[3].load())));
        if(power_status.error)ImGui::Text("Switching stopped after verification error %d. Reload the copied save.",power_status.error);
        else if(power_status.pending)ImGui::TextUnformatted("Switch queued for gameplay.");
    }
#endif
    // Mouse (src/runtime_pad.c): the camera settings apply at once. The buttons and the touchpad
    // mode are fixed unless TLG_KEY_MAP / TLG_MOUSE_PAD_* (or tlg.ini key_map) change them.
    OverlayDesign::Section(TL("Keyboard & mouse bindings", "Teclado e mouse"));
    if (ImGui::Button(TL("Change keyboard & mouse bindings...", "Mudar teclas e botões do mouse..."))) {
        binds_open = true;
        binds_capture = -1;
        binds_problem = "";
    }
    Help(TL("Shows a keyboard and mouse with every control; click one and press the key or button you want.",
            "Mostra um teclado e um mouse com cada controle; clique um e aperte a tecla ou o botão que quiser."));
    OverlayDesign::Section(TL("Mouse", "Mouse"));
    if (BeginRows("##mouse")) {
        CheckRow(TL("Mouse turns the camera", "Mouse gira a câmera"), s.mouse_enabled,
                 TL("The game window takes the mouse while it has focus. Esc releases it; a click in the window takes it back.",
                    "A janela do jogo prende o mouse enquanto tem o foco. Esc solta; um clique na janela prende de novo."));
        ImGui::BeginDisabled(!s.mouse_enabled);
        FloatRow(TL("Sensitivity", "Sensibilidade"), s.mouse_sensitivity, 0.1f, 5.0f, "%.2f",
                 TL("How far the camera turns for the same mouse movement.", "Quanto a câmera gira para o mesmo movimento do mouse."));
        CheckRow(TL("Invert Y axis", "Inverter eixo Y"), s.mouse_invert_y,
                 TL("Moving the mouse forward looks down.", "Empurrar o mouse para frente olha para baixo."));
        const bool direct_mouse=runtime_mouse_aim_installed()!=0;
        InfoRow(TL("Camera input", "Entrada da câmera"),direct_mouse?"Direct mouse":"Direct mouse unavailable - see run log");
        ImGui::EndDisabled();
        const char* env = std::getenv("TLG_KEY_MAP");
        const std::string remap = env && env[0] ? std::string(env) : s.key_map;
        if (!remap.empty()) {
            InfoRow(TL("Remapped", "Remapeado"), remap.c_str());
        }
        ImGui::EndTable();
    }
    if (ImGui::CollapsingHeader(TL("Mouse and touchpad shortcuts", "Atalhos do mouse e touchpad"))) {
        OverlayDesign::Hint(TL("Mouse buttons: R2 / L2 / R3. Hold Left Ctrl or Mouse X1 for touchpad mode. Esc releases the mouse.", "Botões do mouse: R2 / L2 / R3. Segure Ctrl esquerdo ou Mouse X1 para o modo touchpad. Esc solta o mouse."));
    }
    OverlayDesign::Section(TL("Controller", "Controle"));
    if (BeginRows("##controller")) {
        CheckRow(TL("Vibration", "Vibração"), s.rumble,
                 TL("The controller vibrates with the game. Turn it off if you do not want vibration or if it makes the controller misbehave.",
                    "O controle vibra com o jogo. Desligue se não quiser vibração ou se ela fizer o controle se comportar mal."));
        ImGui::EndTable();
    }
    OverlayDesign::Section(TL("Sensor mode (graffiti)", "Modo sensor (grafite)"));
    if (BeginRows("##sensor")) {
        SliderRow(TL("Graffiti aiming speed", "Velocidade da mira do grafite"), s.sensor_aim, 25, 200, "%d%%",
                  TL("How fast the stick moves the graffiti cursor in sensor mode (100% = default).",
                     "Quão rápido o analógico move o cursor do grafite no modo sensor (100% = padrão)."));
        ImGui::EndTable();
    }
    if (ImGui::Button(TL("How to do the graffiti without a gyro", "Como fazer o grafite sem giroscópio"))) {
        SetOpen(false);
        OpenGuide();
    }
    Help(TL("Shows the steps again (the same screen as the first time).",
            "Mostra os passos de novo (a mesma tela da primeira vez)."));
}

void OverlayTab() {
    namespace P = TlgPerfStats;
    auto& s = TlgSettings::Get();
    if (BeginRows("##overlay_on")) {
        CheckRow(TL("Show overlay (F10)", "Mostrar overlay (F10)"), s.show_fps, TL("The performance overlay in a corner of the screen.", "O overlay de desempenho num canto da tela."));
        ImGui::EndTable();
    }
    ImGui::BeginDisabled(!s.show_fps);
    OverlayDesign::Section(TL("What to show", "O que mostrar"));
    if (ImGui::BeginTable("##overlay_items", 2, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableNextColumn();
        static const char* const names[] = {"FPS", TL("Frametime", "Tempo de quadro"), "Upscaler", TL("GPU (name and use)", "GPU (nome e uso)"), TL("CPU (game)", "CPU (jogo)"),
                                            TL("RAM (game / total)", "RAM (jogo / total)"), TL("VRAM (used / available)", "VRAM (usada / disponível)")};
        for (unsigned item = 0; item < 7; ++item) {
            const unsigned bit = 1u << item;
            bool on = (s.overlay_items & bit) != 0;
            if (ImGui::Checkbox(names[item], &on)) {
                s.overlay_items = on ? (s.overlay_items | bit) : (s.overlay_items & ~bit);
                dirty = true;
            }
        }
        ImGui::TableNextColumn();
        ImGui::TextDisabled(TL("Preview", "Prévia"));
        ImGui::BeginChild("##preview", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);
        ImGui::SetWindowFontScale(s.overlay_scale / 100.0f);
        const std::string text = OverlayText();
        ImGui::TextUnformatted(text.empty() ? TL("(nothing selected)", "(nada selecionado)") : text.c_str());
        ImGui::SetWindowFontScale(1.0f);
        ImGui::EndChild();
        ImGui::EndTable();
    }
    OverlayDesign::Section(TL("Appearance", "Aparência"));
    if (BeginRows("##appearance")) {
        SliderRow(TL("Font size", "Tamanho da fonte"), s.overlay_scale, 50, 300, "%d%%", TL("Size of the overlay text.", "Tamanho do texto do overlay."));
        static const char* const corners[] = {TL("Top left", "Superior esquerdo"), TL("Top right", "Superior direito"), TL("Bottom left", "Inferior esquerdo"), TL("Bottom right", "Inferior direito")};
        ChoiceRow(TL("Corner", "Canto"), s.overlay_corner, corners, nullptr, 4, TL("Where the overlay sits.", "Onde o overlay fica."));
        SliderRow(TL("Background opacity", "Opacidade do fundo"), s.overlay_opacity, 0, 100, "%d%%", TL("0% is no background.", "0% é sem fundo."));
        static const char* const layouts[] = {TL("One line", "Uma linha"), TL("One item per line", "Um item por linha")};
        ChoiceRow(TL("Layout", "Disposição"), s.overlay_layout, layouts, nullptr, 2, TL("Items side by side or stacked.", "Itens lado a lado ou empilhados."));
        ImGui::EndTable();
    }
    ImGui::EndDisabled();
    OverlayDesign::Section(TL("About", "Sobre"));
    if (BeginRows("##about")) {
        const auto& elf = Common::ElfInfo::Instance();
        char text[160];
#ifdef TLG_OVERLAY_PREVIEW
        std::snprintf(text, sizeof(text), "%s", std::getenv("OVERLAY_PREVIEW_FIRST_LIGHT") ? "CUSA00575 v1.04" : "CUSA00223 v1.07");
#else
        std::snprintf(text, sizeof(text), "%.*s v%.*s", int(elf.GameSerial().size()), elf.GameSerial().data(),
                      int(elf.AppVer().size()), elf.AppVer().data());
#endif
        InfoRow(TL("Game", "Jogo"), text);
        const u32 total = background_total;
        if (total) {
            std::snprintf(text, sizeof(text), TL("loading %u%%", "carregando %u%%"), u32(u64(background_done) * 100 / total));
        } else {
            std::snprintf(text, sizeof(text), TL("ready", "pronto"));
        }
        InfoRow(TL("Shader cache", "Cache de shaders"), text);
        ImGui::EndTable();
    }
}

// Startup options changed since this launch (applied by "Apply and restart").
int RestartChanges() {
    const auto& s = TlgSettings::Get();
    return (s.render_resolution != s.startup_render_resolution) + (s.engine_fps != s.startup_engine_fps) +
           (s.deferred_readback != s.startup_deferred_readback) + (s.stale_readback != s.startup_stale_readback);
}

#ifdef TLG_RENDERER_V2
void NativeRenderingTab() {
    auto& s=TlgSettings::Get();
    if(const char* test=std::getenv("ISS_NATIVE_LIVE_REBUILD_TEST");test&&!std::strcmp(test,"1")){
        ImGui::TextWrapped("Diagnostic: rebuild at the CURRENT resolution using the game's own path. This does not apply a new resolution.");
        int state=runtime_native_live_rebuild_state();ImGui::BeginDisabled(state==1||state==2);
        if(ImGui::Button("Test current-resolution rebuild"))runtime_native_live_rebuild_request();
        ImGui::EndDisabled();ImGui::Text("Rebuild check: %s",state==3?"verified":state==2?"rebuilding":state==1?"queued":state<0?"not confirmed":"not run");
    }
    const bool live_native=runtime_native_live_enabled()!=0;
    OverlayDesign::Section(TL("Resolution", "Resolução"));
    OverlayDesign::Hint(live_native ? TL("Supported sizes apply live. Larger allocations need a restart.", "Tamanhos compatíveis são aplicados ao vivo. Alocações maiores exigem reiniciar.") : TL("Resolution changes apply on the next launch.", "Alterações de resolução valem na próxima partida."));
    const char* outputs[]={TL("Off (original game)","Desligado (jogo original)"),"1080p  1920 x 1080","1440p  2560 x 1440",
        "3440 x 1440 (21:9)","4K  3840 x 2160","5120 x 1440 (32:9)","2560 x 1080 (21:9)","3840 x 1080 (32:9)"};
    int output=s.iss_native_output, percent=s.iss_native_percent;
    bool edges=s.iss_native_hud_edges;
    // Output first; the internal resolution is a scene height (iss_native_pick in
    // iss_native_resolution.h, the same arithmetic as the launchers), stored as the percent the game reads.
    bool native_commit=false;
    int step=-1;
    if (BeginRows("##native_resolution")) {
    Row(TL("Output","Saída"));
    if(ImGui::Combo("##value",&output,outputs,ISS_NATIVE_PRESETS)){native_commit=true;
        s.iss_native_percent=percent=iss_native_retarget(s.iss_native_output,percent,output);
        s.iss_native_output=output;dirty=true;
    }
    ImGui::PopID();
    step=output?iss_native_step_for_percent(output,percent):-1;
    char preview[96];
    if(!output)std::snprintf(preview,sizeof(preview),"-");
    else if(step>=0)std::snprintf(preview,sizeof(preview),"%up",iss_native_step_heights[step]);
    else std::snprintf(preview,sizeof(preview),TL("Custom (%d%%)","Personalizada (%d%%)"),percent);
    Row(TL("Internal resolution","Resolução interna"));
    ImGui::BeginDisabled(!output);
    if(ImGui::BeginCombo("##value",preview)){
        for(int i=0;i<ISS_NATIVE_STEPS;i++){
            IssNativePick pick;const int status=iss_native_pick(output,iss_native_step_heights[i],&pick);
            char label[128];
            if(status==ISS_NATIVE_PICK_OK)
                std::snprintf(label,sizeof(label),pick.error?TL("%up  about %u x %u (%d%%)","%up  cerca de %u x %u (%d%%)"):"%up  %u x %u (%d%%)",
                              iss_native_step_heights[i],pick.width,pick.height,pick.percent);
            else if(status==ISS_NATIVE_PICK_BUDGET)
                std::snprintf(label,sizeof(label),TL("%up  over the 4K limit","%up  acima do limite de 4K"),iss_native_step_heights[i]);
            else std::snprintf(label,sizeof(label),TL("%up  out of range for this output","%up  fora do alcance desta saída"),iss_native_step_heights[i]);
            ImGui::BeginDisabled(status!=ISS_NATIVE_PICK_OK);
            if(ImGui::Selectable(label,i==step)){s.iss_native_percent=percent=pick.percent;dirty=true;native_commit=true;}
            ImGui::EndDisabled();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    Row(TL("Custom scale","Escala personalizada"));
    if(ImGui::SliderInt("##value",&percent,25,200,"%d%%")){s.iss_native_percent=percent;dirty=true;}
    if(ImGui::IsItemDeactivatedAfterEdit())native_commit=true;
    ImGui::PopID();
    Row(TL("Place HUD at screen edges", "HUD nas bordas da tela"));
    if(ImGui::Checkbox("##value",&edges)){s.iss_native_hud_edges=edges;dirty=true;native_commit=true;}
    ImGui::PopID();
    ImGui::EndTable();
    }
    // Native choices can apply while the overlay stays open. Persist committed edits now: closing the
    // game directly need not pass through SetOpen(false). Slider drags still write only once, on release.
    if(native_commit)TlgSettings::Save();
    if(live_native&&native_commit)
        runtime_native_live_request_config({output,percent,int(edges),s.iss_native_ui_16_9.load(),0});
    if(live_native)ImGui::TextWrapped("%s",runtime_native_live_reason());
    IssNativePlan requested{};
    const bool requested_valid=output && iss_native_plan({output,percent,int(edges),s.iss_native_ui_16_9.load(),0},&requested);
    if(!output)ImGui::TextWrapped("%s",TL("Original game rendering. Pick an output to render natively.","Renderização do jogo original. Escolha uma saída para renderizar nativamente."));
    else if(requested_valid){
        ImGui::TextWrapped(TL("Selected: %u x %u scene · %u x %u output · %d%%", "Selecionado: cena %u x %u · saída %u x %u · %d%%"),
                    requested.width,requested.height,requested.output_width,requested.output_height,percent);
        if(step>=0){
            IssNativePick pick;iss_native_pick(output,iss_native_step_heights[step],&pick);
            if(pick.error){
                ImGui::TextWrapped(TL("Not exact: %up is not a whole percent of this output (%+d px). It is exact on:","Não é exato: %up não é um percentual inteiro desta saída (%+d px). É exato em:"),
                                   iss_native_step_heights[step],int(pick.error));
                for(int other=1;other<ISS_NATIVE_PRESETS;other++){
                    IssNativePick exact;
                    if(other!=output&&iss_native_pick(other,iss_native_step_heights[step],&exact)==ISS_NATIVE_PICK_OK&&!exact.error)
                        ImGui::BulletText("%s  %d%%",outputs[other],exact.percent);
                }
            }
        }
    }else ImGui::TextWrapped("%s",TL("This scale is over the 4K pixel limit: the game would refuse it at startup and run unchanged. Pick a lower internal resolution.",
        "Esta escala passa do limite de pixels de 4K: o jogo a recusaria na partida e abriria sem mudança. Escolha uma resolução interna menor."));
    OverlayDesign::Section(TL("Status", "Estado"));
    if (runtime_native_status() != 1) ImGui::TextWrapped("%s",runtime_native_reason());
    const int exclusive=s.exclusive_status;
    if(const char* problem=s.exclusive_problem.load())ImGui::TextWrapped("%s",problem);
    if(runtime_native_status()==1){
        const auto* p=runtime_native_plan();
        ImGui::Text("Active scene: %u x %u (%d%%)",p->width,p->height,p->percent);
        if(live_native && requested_valid && (p->width!=requested.width || p->height!=requested.height)){
            const int phase=runtime_native_live_rebuild_state();
            ImGui::TextColored(ImVec4(1.0f,0.75f,0.25f,1.0f),"%s",
                phase==1||phase==2 ? "Selected size is waiting for its live rebuild." :
                "Selected size is NOT active. Saved for next launch; restart required or choose a supported size.");
        }
    }
    OverlayDesign::Section(TL("Display", "Tela"));
    if (BeginRows("native_display")) { DisplayModeRow(); ImGui::EndTable(); }
    if (ImGui::CollapsingHeader(TL("Technical details and help", "Detalhes técnicos e ajuda"))) {
    OverlayDesign::Hint(TL("Output is the displayed size; internal resolution controls 3D detail and performance. Wider outputs retain the vertical field of view. Disable external resolution patches.", "A saída define o tamanho exibido; a resolução interna controla os detalhes 3D e o desempenho. Saídas largas mantêm o campo de visão vertical. Desative patches de resolução externos."));
    ImGui::TextWrapped("Presentation: %s",exclusive==2?"acquired":exclusive==1?"waiting for driver / focus":exclusive<0?"unavailable":"standard");
    uint32_t capacity_w{},capacity_h{},capacity_lights{};
    if(live_native && runtime_native_live_capacity(&capacity_w,&capacity_h,&capacity_lights))
        ImGui::TextWrapped("Startup allocation: %u x %u, %u lighting entries. Exceeding either dimension or the lighting budget requires restarting.",capacity_w,capacity_h,capacity_lights);
    ImGui::TextWrapped("Presented image: %d x %d · window: %d x %d",s.image_width.load(),s.image_height.load(),s.window_width.load(),s.window_height.load());
    }
}
#endif
#ifdef TLG_RENDERER_V2
void PowerWheel(){
    int open,choice;runtime_power_wheel_visual_status(&open,&choice);
    IssPowerWheelStatus status{};runtime_power_wheel_status(&status);
    if(!open||!status.ready||!TlgSettings::Get().iss_power_switch_enabled)return;
    const auto *v=ImGui::GetMainViewport();
    const ImVec2 center(v->Pos.x+v->Size.x*0.5f,v->Pos.y+v->Size.y*0.5f);
    auto *draw=ImGui::GetForegroundDrawList();
    const float side=std::min(450.0f*base_scale,std::min(v->Size.x,v->Size.y)*0.65f);
    if(choice>=0&&!(status.unlocked_mask&(1<<choice)))choice=-1;
    TlgPowerArt::Draw(draw,center,side,choice,ImGui::GetIO().DeltaTime,ImGui::GetTime(),TlgSettings::Get().iss_power_glow);
    const char *hint=choice<0?"Center: cancel":(status.unlocked_mask&(1<<choice))?"Release to switch":"Locked";
    ImVec2 text=ImGui::CalcTextSize(hint);
    draw->AddText(ImVec2(center.x-text.x/2,center.y+side*0.51f),IM_COL32_WHITE,hint);
}
#endif
void Menu() {
    auto& s = TlgSettings::Get();
    OverlayDesign::MenuStyle polished(base_scale);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    static ImVec2 previous_size{};
    static float previous_scale = 0;
    const bool resized = previous_size.x != viewport->WorkSize.x || previous_size.y != viewport->WorkSize.y || previous_scale != base_scale;
    previous_size = viewport->WorkSize; previous_scale = base_scale;
    const ImGuiCond layout = resized ? ImGuiCond_Always : ImGuiCond_Appearing;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * .5f, viewport->WorkPos.y + viewport->WorkSize.y * .5f), layout, ImVec2(.5f, .5f));
    ImGui::SetNextWindowSize(ImVec2(std::min(1040.f * base_scale, viewport->WorkSize.x * .95f), std::min(760.f * base_scale, viewport->WorkSize.y * .92f)), layout);
    bool keep_open = true;
    const char* heading = TL("Game settings###game_settings", "Configurações do jogo###game_settings");
    if (!ImGui::Begin(heading, &keep_open, ImGuiWindowFlags_NoCollapse)) { ImGui::End(); return; }
#ifdef TLG_RENDERER_V2
    constexpr int TabCount = 8;
#else
    constexpr int TabCount = 4;
#endif
    static const char* const tabs[TabCount] = {"Overlay", TL("Image", "Imagem"), TL("Performance", "Desempenho"), TL("Controls", "Controles")
#ifdef TLG_RENDERER_V2
        , "Karma", TL("Rendering", "Renderização"), TL("Trophies", "Troféus"), "Mods"
#endif
    };
    const ImGuiIO& io = ImGui::GetIO();
    if (!io.WantTextInput) {
        const int step = ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false) ? 1 :
                         ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false) ? -1 : 0;
        if (step) requested_tab = (s.menu_tab + step + TabCount) % TabCount;
    }
    if (requested_tab >= 0) { s.menu_tab = std::clamp(requested_tab, 0, TabCount - 1); dirty = true; requested_tab = -1; }
    const float footer = ImGui::GetFrameHeightWithSpacing() + 58.f * base_scale;
    const float body_height = std::max(ImGui::GetFrameHeight() * 3, ImGui::GetContentRegionAvail().y - footer);
    const float nav_width = std::min(184.f * base_scale, ImGui::GetContentRegionAvail().x * .25f);
    if (ImGui::BeginChild("##settings_navigation", ImVec2(nav_width, body_height), ImGuiChildFlags_Borders)) {
        OverlayDesign::Hint(TL("SETTINGS", "CONFIGURAÇÕES"));
        ImGui::Spacing();
        for (int tab = 0; tab < TabCount; ++tab) {
            ImGui::PushID(tab);
            if (ImGui::Selectable(tabs[tab], s.menu_tab == tab, ImGuiSelectableFlags_None, ImVec2(0, ImGui::GetFrameHeight() + 4.f * base_scale))) { s.menu_tab = tab; dirty = true; }
            ImGui::PopID();
        }
    }
    ImGui::EndChild(); ImGui::SameLine();
    footer_help = nullptr;
    const int tab = std::clamp(s.menu_tab.load(), 0, TabCount - 1);
    ImGui::PushID(tab);
    if (ImGui::BeginChild("##settings_content", ImVec2(0, body_height), ImGuiChildFlags_Borders)) {
        ImGui::SetWindowFontScale(1.2f);
        ImGui::TextColored(ImVec4(.68f, .85f, 1.f, 1.f), "%s", tabs[tab]);
        ImGui::SetWindowFontScale(1.f);
        ImGui::Spacing();
        switch (tab) {
        case 1: ImageTab(); break;
        case 2: PerformanceTab(); break;
        case 3: ControlsTab(); break;
#ifdef TLG_RENDERER_V2
        case 4: TlgKarmaMenu(); break;
        case 5: NativeRenderingTab(); break;
        case 6: TlgTrophiesMenu(); break;
        case 7:
#ifdef TLG_OVERLAY_PREVIEW
            OverlayMods::Draw(std::getenv("OVERLAY_PREVIEW_FIRST_LIGHT")?"first_light":"second_son",UiPortuguese());
#else
            OverlayMods::Draw(Common::ElfInfo::Instance().GameSerial()=="CUSA00575"?"first_light":"second_son",UiPortuguese());
#endif
            break;
#endif
        default: OverlayTab(); break;
        }
    }
    ImGui::EndChild();
    ImGui::PopID();
    if (ImGui::BeginChild("##setting_help", ImVec2(0, 52.f * base_scale), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar)) {
        OverlayDesign::Hint(footer_help ? footer_help : TL("Hover or focus a setting for help. Q / E or shoulder buttons switch pages.", "Passe o mouse ou selecione uma opção para ajuda. Q / E ou os botões superiores trocam de página."));
        if (footer_help && ImGui::IsWindowHovered()) ImGui::SetTooltip("%s", footer_help);
    }
    ImGui::EndChild();
    if (const int changes = RestartChanges()) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImVec4(1.f, .77f, .40f, 1.f), TL("%d pending · restart loses unsaved progress", "%d pendentes · reiniciar perde o progresso não salvo"), changes);
        ImGui::SameLine(); ImGui::BeginDisabled(!std::getenv("TLG_RESTART_COMMAND"));
        if (ImGui::Button(TL("Apply and restart", "Aplicar e reiniciar"))) { s.restart_unconfirmed = true; TlgSettings::Save(); runtime_restart(); }
        ImGui::EndDisabled(); ImGui::SameLine();
    } else {
        ImGui::AlignTextToFramePadding(); OverlayDesign::Hint(TL("Settings are saved automatically.", "As configurações são salvas automaticamente.")); ImGui::SameLine();
    }
    const float close_width = ImGui::CalcTextSize(TL("Close", "Fechar")).x + ImGui::GetStyle().FramePadding.x * 2;
    if (ImGui::GetContentRegionAvail().x > close_width) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - close_width);
    if (ImGui::Button(TL("Close", "Fechar"))) keep_open = false;
    ImGui::End();
    if (!keep_open) SetOpen(false);
}


#ifdef TLG_OVERLAY_PREVIEW
extern "C" void iss_overlay_preview_draw(int tab) {
    base_scale = 1.f;
    if (tab >= 0) TlgSettings::Get().menu_tab = tab;
    requested_tab = -1;
    Menu();
}
extern "C" int iss_overlay_preview_tab() { return TlgSettings::Get().menu_tab; }
#endif

// Enemy health bar from the damage hook's records (tlg_actors.cpp).
// Only the copied values are read, never the game's memory: an actor may be gone by now.
void HealthDisplay() {
    struct Seen {
        uint32_t seq = 0;
        std::chrono::steady_clock::time_point at{};
    };
    static Seen seen[2];
    const auto& s = TlgSettings::Get();
    if (!s.actor_watch_supported.load()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    TlgActorSlot slot[2];
    for (int i = 0; i < 2; ++i) {
        std::memcpy(&slot[i], const_cast<const TlgActorSlot*>(&tlg_actor_slots[i]), sizeof(slot[i]));
        if (slot[i].seq != seen[i].seq) {
            seen[i] = {slot[i].seq, now};
        }
    }
    const auto recent = [&](int i, int seconds) {
        return seen[i].seq != 0 && now - seen[i].at < std::chrono::seconds(seconds);
    };
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const float scale = base_scale;
    if (s.enemy_health_bar && recent(1, 4) && TlgActors::Valid(slot[1].health, slot[1].max_health)) {
        // Minimal: a thin green bar centered on the screen's top edge; it shrinks toward the center
        // so it stays symmetric, with the health in numbers below.
        const ImVec2 display = ImGui::GetIO().DisplaySize;
        const float width = 260.0f * scale, height = 5.0f * scale, center = display.x * 0.5f;
        const float top = 36.0f * scale;
        const float fraction = TlgActors::Fraction(slot[1].health, slot[1].max_health);
        draw->AddRectFilled(ImVec2(center - width * 0.5f - scale, top - scale),
                            ImVec2(center + width * 0.5f + scale, top + height + scale),
                            IM_COL32(0, 0, 0, 140), 2 * scale);
        const float half = width * 0.5f * fraction;
        draw->AddRectFilled(ImVec2(center - half, top), ImVec2(center + half, top + height),
                            IM_COL32(70, 190, 80, 220), 2 * scale);
        char text[48];
        std::snprintf(text, sizeof(text), "%.0f / %.0f", std::ceil(slot[1].health), slot[1].max_health);
        const float font = ImGui::GetFontSize() * 0.9f;
        const ImVec2 size = ImGui::GetFont()->CalcTextSizeA(font, FLT_MAX, 0.0f, text);
        const ImVec2 at{center - size.x * 0.5f, top + height + 4.0f * scale};
        draw->AddText(ImGui::GetFont(), font, ImVec2(at.x + scale, at.y + scale), IM_COL32(0, 0, 0, 160), text);
        draw->AddText(ImGui::GetFont(), font, at, IM_COL32(225, 235, 220, 220), text);
    }
}

// The game's text dialog: what is typed, and how to finish (keyboard or controller).
void TextEntryBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y * 0.42f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(viewport->WorkSize.x * 0.32f, 0.0f),
                                        ImVec2(viewport->WorkSize.x * 0.8f, FLT_MAX));
    ImGui::SetNextWindowBgAlpha(0.92f);
    ImGui::Begin("##text_entry", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextColored(ImVec4(0.85f, 0.72f, 0.45f, 1.0f), "%s", text_entry_prompt.c_str());
    ImGui::Separator();
    ImGui::SetWindowFontScale(1.4f);
    ImGui::Text("%s_", text_entry_text.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::Separator();
    ImGui::TextDisabled("Keyboard: type, Backspace to erase, Enter = OK, Esc = cancel");
    ImGui::TextDisabled("%s", TL(PadText("Controller: Cross (A) = OK, Circle (B) = cancel", "Controller: A = OK, B = cancel", "Controller: B = OK, A = cancel"),
                                 PadText("Controle: Xis (A) = OK, Círculo (B) = cancelar", "Controle: A = OK, B = cancelar", "Controle: B = OK, A = cancelar")));
    ImGui::End();
}

// ---- Save dialogs: drawing. The layout is in design pixels of a 1280x720 screen, times k. ----
constexpr u32 kSaveAccent = 0x5aa9ff, kSaveText = 0xeef2f8, kSaveMuted = 0xaab5c7, kSaveDim = 0x8b97ab,
              kSavePanel = 0x141923, kSaveLine = 0x263042, kSaveCard = 0x161c28, kSaveCardOn = 0x1f2a3d,
              kSaveThumb = 0x1d2433, kSaveBorder = 0x2b3445, kSaveKnob = 0x3a4659, kSaveWarn = 0xf0a43a,
              kSaveOk = 0x4fd1a5;

ImU32 SaveColor(u32 rgb, float alpha = 1.0f) {
    return IM_COL32(rgb >> 16, (rgb >> 8) & 255, rgb & 255, int(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
}

struct SavePainter {
    ImDrawList* dl;
    ImFont* font;
    float k;
    ImVec2 at; // the panel's top-left corner, in display pixels

    ImVec2 P(float x, float y) const { return ImVec2(at.x + x * k, at.y + y * k); }
    float Width(float size, const std::string& text) const {
        return font->CalcTextSizeA(size * k, FLT_MAX, 0.0f, text.c_str()).x / k;
    }
    // The text cut with "..." to fit `width` design pixels.
    std::string Fit(float size, const std::string& text, float width) const {
        if (Width(size, text) <= width) return text;
        std::string cut = text;
        while (!cut.empty()) {
            while (!cut.empty() && (u8(cut.back()) & 0xc0) == 0x80) cut.pop_back(); // UTF-8 tail
            if (!cut.empty()) cut.pop_back();
            if (Width(size, cut + "...") <= width) return cut + "...";
        }
        return "...";
    }
    // Text at (x, y) design pixels; bold is drawn twice, a hair apart (one embedded face).
    void Text(float x, float y, float size, u32 rgb, const std::string& text, bool bold = false,
              float alpha = 1.0f, float wrap = 0.0f) const {
        const ImU32 col = SaveColor(rgb, alpha);
        dl->AddText(font, size * k, P(x, y), col, text.c_str(), nullptr, wrap * k);
        if (bold) dl->AddText(font, size * k, P(x + 0.55f, y), col, text.c_str(), nullptr, wrap * k);
    }
    void TextRight(float right, float y, float size, u32 rgb, const std::string& text, bool bold = false) const {
        Text(right - Width(size, text), y, size, rgb, text, bold);
    }
    void Box(float x0, float y0, float x1, float y1, u32 fill, float rounding, float alpha = 1.0f) const {
        dl->AddRectFilled(P(x0, y0), P(x1, y1), SaveColor(fill, alpha), rounding * k);
    }
    void Frame(float x0, float y0, float x1, float y1, u32 rgb, float rounding, float thickness,
               float alpha = 1.0f) const {
        dl->AddRect(P(x0, y0), P(x1, y1), SaveColor(rgb, alpha), rounding * k, 0, thickness * k);
    }
    void Line(float x0, float y0, float x1, float y1, u32 rgb, float thickness, float alpha = 1.0f) const {
        dl->AddLine(P(x0, y0), P(x1, y1), SaveColor(rgb, alpha), thickness * k);
    }
    // A controller button: 0 confirm (bottom face button), 1 back (right one), centred at (x, y):
    // Cross / Circle, or the letters of TLG_GLYPHS=xbox (A / B) and nintendo (B / A).
    void Button(float x, float y, int which) const {
        const ImVec2 c = P(x, y);
        dl->AddCircleFilled(c, 11.0f * k, SaveColor(kSaveThumb));
        dl->AddCircle(c, 11.0f * k, SaveColor(kSaveKnob), 0, 1.0f * k);
        if (const char* letter = PadText(nullptr, which == 0 ? "A" : "B", which == 0 ? "B" : "A")) {
            const u32 rgb = which == 0 ? kSaveOk : 0xff8a8a;
            Text(x - Width(13.0f, letter) / 2, y - 8.0f, 13.0f, rgb, letter, true);
            return;
        }
        if (which == 0) {
            Line(x - 4, y - 4, x + 4, y + 4, 0x8fb6ff, 2.0f);
            Line(x + 4, y - 4, x - 4, y + 4, 0x8fb6ff, 2.0f);
        } else {
            dl->AddCircle(c, 5.0f * k, SaveColor(0xff8a8a), 0, 2.0f * k);
        }
    }
    // The panel itself: shadow, fill, border; then the discreet credit under its right corner.
    void Panel(float w, float h) const {
        dl->AddRectFilled(P(0, 18), P(w, h + 18), SaveColor(0x000000, 0.35f), 18.0f * k);
        Box(0, 0, w, h, kSavePanel, 18.0f, 0.97f);
        Frame(0, 0, w, h, kSaveBorder, 18.0f, 1.0f);
        const std::string credit = "@hayatog-dev";
        Text(w - 6.0f - Width(11.0f, credit), h + 10.0f, 11.0f, 0x4a5568, credit);
    }
    // A save's picture (16:9) or a placeholder; `is_new` draws the dashed "+" slot.
    void Picture(float x, float y, float w, float h, ImTextureData* tex, bool is_new) const {
        if (tex) {
            dl->AddImageRounded(tex->GetTexRef(), P(x, y), P(x + w, y + h), ImVec2(0, 0), ImVec2(1, 1),
                                IM_COL32_WHITE, 10.0f * k);
            Frame(x, y, x + w, y + h, 0x323d52, 10.0f, 1.0f);
            return;
        }
        if (is_new) {
            for (float t = 0; t < 1.0f; t += 0.1f) { // dashes around the slot
                Line(x + w * t, y, x + w * (t + 0.05f), y, kSaveKnob, 2.0f);
                Line(x + w * t, y + h, x + w * (t + 0.05f), y + h, kSaveKnob, 2.0f);
            }
            for (float t = 0; t < 1.0f; t += 0.18f) {
                Line(x, y + h * t, x, y + h * (t + 0.09f), kSaveKnob, 2.0f);
                Line(x + w, y + h * t, x + w, y + h * (t + 0.09f), kSaveKnob, 2.0f);
            }
            Line(x + w / 2, y + h / 2 - 11, x + w / 2, y + h / 2 + 11, kSaveDim, 2.0f);
            Line(x + w / 2 - 11, y + h / 2, x + w / 2 + 11, y + h / 2, kSaveDim, 2.0f);
            return;
        }
        Box(x, y, x + w, y + h, kSaveThumb, 10.0f);
        Frame(x, y, x + w, y + h, 0x323d52, 10.0f, 1.0f);
    }
};

SavePainter SavePainterFor(float w, float h) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // 720p design scaled to the display, kept inside the screen on narrow windows.
    const float k = std::min(viewport->WorkSize.y / 720.0f, viewport->WorkSize.x * 0.94f / w);
    SavePainter p{ImGui::GetForegroundDrawList(), ImGui::GetFont(), k, {}};
    p.at = ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x - w * k) * 0.5f,
                  viewport->WorkPos.y + (viewport->WorkSize.y - h * k) * 0.5f);
    return p;
}

void SaveBackdrop(float alpha) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::GetForegroundDrawList()->AddRectFilled(
        viewport->WorkPos, ImVec2(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y),
        SaveColor(0x05070c, alpha));
}

std::string SaveWhen(s64 mtime) {
    if (mtime <= 0) return {};
    const time_t t = time_t(mtime);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char out[64];
    if (UiPortuguese()) {
        std::snprintf(out, sizeof(out), "%02d/%02d/%04d · %02d:%02d", tm.tm_mday, tm.tm_mon + 1,
                      tm.tm_year + 1900, tm.tm_hour, tm.tm_min);
    } else {
        static const char* const months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        const int hour = tm.tm_hour % 12 ? tm.tm_hour % 12 : 12;
        std::snprintf(out, sizeof(out), "%s %d, %d · %d:%02d %s", months[tm.tm_mon % 12], tm.tm_mday,
                      tm.tm_year + 1900, hour, tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
    }
    return out;
}

std::string SaveAgo(s64 mtime) {
    const s64 seconds = s64(std::time(nullptr)) - mtime;
    if (mtime <= 0 || seconds < 0) return {};
    const bool pt = UiPortuguese();
    char out[64];
    if (seconds < 60) return pt ? "agora mesmo" : "just now";
    if (seconds < 3600) {
        const int m = int(seconds / 60);
        std::snprintf(out, sizeof(out), pt ? (m == 1 ? "há %d minuto" : "há %d minutos")
                                           : (m == 1 ? "%d minute ago" : "%d minutes ago"), m);
    } else if (seconds < 86400) {
        const int h = int(seconds / 3600);
        std::snprintf(out, sizeof(out), pt ? (h == 1 ? "há %d hora" : "há %d horas")
                                           : (h == 1 ? "%d hour ago" : "%d hours ago"), h);
    } else {
        const int d = int(seconds / 86400);
        if (d == 1) return pt ? "ontem" : "yesterday";
        std::snprintf(out, sizeof(out), pt ? "há %d dias" : "%d days ago", d);
    }
    return out;
}

std::string SaveSize(u64 bytes) {
    if (!bytes) return {};
    char out[32];
    if (bytes < 1024 * 1024) {
        std::snprintf(out, sizeof(out), "%llu KB", (unsigned long long)((bytes + 1023) / 1024));
    } else {
        std::snprintf(out, sizeof(out), "%.1f MB", double(bytes) / (1024.0 * 1024.0));
        if (UiPortuguese()) {
            for (char* c = out; *c; ++c) if (*c == '.') *c = ',';
        }
    }
    return out;
}

const char* SaveTitle(int kind) {
    return kind == 2 ? TL("Load game", "Carregar jogo") : kind == 3 ? TL("Delete save", "Excluir save")
                                                         : TL("Save game", "Salvar jogo");
}

ImTextureData* SaveTexture(size_t i) {
    return i < choice_textures.size() ? choice_textures[i] : nullptr;
}

// One save as a card: picture, the game's title and text, when it was saved.
void SaveCard(const SavePainter& p, float x0, float y0, float x1, const SaveRow& row, ImTextureData* tex,
              bool selected, float picture_w) {
    const float picture_h = picture_w * 9.0f / 16.0f, h = picture_h + 24.0f;
    if (selected) {
        p.Frame(x0 - 3, y0 - 3, x1 + 3, y0 + h + 3, kSaveAccent, 16.0f, 4.0f, 0.12f);
        p.Box(x0, y0, x1, y0 + h, kSaveCardOn, 14.0f);
        p.Frame(x0, y0, x1, y0 + h, kSaveAccent, 14.0f, 2.0f);
    } else {
        p.Box(x0, y0, x1, y0 + h, kSaveCard, 14.0f);
    }
    p.Picture(x0 + 16, y0 + 12, picture_w, picture_h, tex, row.is_new);
    const float text_x = x0 + 16 + picture_w + 18;
    std::string when, ago;
    if (row.is_new) {
        p.Text(text_x, y0 + h / 2 - 20, 17.0f, kSaveText, TL("New save", "Novo save"), true);
        p.Text(text_x, y0 + h / 2 + 4, 13.5f, kSaveMuted, TL("Create a new save", "Criar um save novo"));
        return;
    }
    when = SaveWhen(row.mtime);
    ago = SaveAgo(row.mtime);
    const std::string size = SaveSize(row.bytes);
    if (!size.empty()) ago = ago.empty() ? size : ago + " · " + size;
    const float right = x1 - 16;
    const float right_w = std::max(p.Width(14.0f, when), p.Width(12.5f, ago));
    const float text_w = right - text_x - (right_w > 0 ? right_w + 20 : 0);
    std::string line = row.subtitle;
    if (!row.detail.empty()) line = line.empty() ? row.detail : line + " · " + row.detail;
    for (char& c : line) if (c == '\n' || c == '\r') c = ' ';
    p.Text(text_x, y0 + h / 2 - 20, 17.0f, kSaveText, p.Fit(17.0f, row.title, text_w), true);
    p.Text(text_x, y0 + h / 2 + 4, 13.5f, kSaveMuted, p.Fit(13.5f, line, text_w));
    p.TextRight(right, y0 + h / 2 - 18, 14.0f, 0xdfe6f1, when, true);
    p.TextRight(right, y0 + h / 2 + 5, 12.5f, kSaveDim, ago);
}

void SaveListBox() {
    const int count = int(save_rows.size());
    const int shown = std::min(count, 4);
    const float w = 880, row_h = 96, gap = 10, header_h = 78, footer_h = 54, pad = 18;
    const float list_h = shown * row_h + std::max(shown - 1, 0) * gap + pad * 2;
    const float h = header_h + list_h + footer_h;
    SaveBackdrop(0.62f);
    SavePainter p = SavePainterFor(w, h);
    p.Panel(w, h);

    // Header: a floppy, the title, the game and the number of saves.
    const float ix = 28, iy = 25;
    p.Frame(ix, iy, ix + 26, iy + 26, kSaveAccent, 4.0f, 1.8f);
    p.Frame(ix + 6, iy, ix + 20, iy + 9, kSaveAccent, 1.0f, 1.8f);
    p.Frame(ix + 6, iy + 15, ix + 20, iy + 26, kSaveAccent, 1.0f, 1.8f);
    p.Text(70, 18, 24.0f, kSaveText, SaveTitle(save_kind), true);
    const int saves = count - int(std::count_if(save_rows.begin(), save_rows.end(), [](const SaveRow& r) { return r.is_new; }));
    char sub[160];
    const char* game = std::getenv("TLG_APP_NAME");
    std::snprintf(sub, sizeof(sub), "%s%s%d %s", game && *game ? game : "", game && *game ? " · " : "", saves,
                  saves == 1 ? "save" : "saves");
    p.Text(70, 48, 13.0f, kSaveDim, sub);
    p.Line(0, header_h, w, header_h, kSaveLine, 1.0f);

    // Rows, scrolled so the selected one is shown.
    if (choice_index < choice_first) choice_first = choice_index;
    if (choice_index >= choice_first + shown) choice_first = choice_index - shown + 1;
    choice_first = std::clamp(choice_first, 0, std::max(count - shown, 0));
    save_row_rects.assign(count, ImRect());
    for (int i = choice_first; i < choice_first + shown; ++i) {
        const float y = header_h + pad + (i - choice_first) * (row_h + gap);
        SaveCard(p, 20, y, w - 20, save_rows[i], SaveTexture(size_t(i)), i == choice_index, 128.0f);
        save_row_rects[i] = ImRect(p.P(20, y), p.P(w - 20, y + row_h));
    }
    if (count > shown) { // scroll bar
        const float track = list_h - pad * 2, y0 = header_h + pad;
        const float knob = track * shown / count, top = y0 + track * choice_first / count;
        p.Box(w - 11, y0, w - 8, y0 + track, kSaveLine, 2.0f);
        p.Box(w - 11, top, w - 8, top + knob, kSaveDim, 2.0f);
    }

    // Footer: what the buttons do.
    const float fy = header_h + list_h;
    p.Line(0, fy, w, fy, kSaveLine, 1.0f);
    const char* confirm = save_kind == 2 ? TL("Load", "Carregar") : save_kind == 3 ? TL("Delete", "Excluir")
                                                                                  : TL("Save here", "Salvar aqui");
    float x = 40;
    p.Button(x, fy + footer_h / 2, 0);
    p.Text(x + 18, fy + footer_h / 2 - 9, 13.5f, 0xb8c2d3, confirm);
    x += 18 + p.Width(13.5f, confirm) + 34;
    p.Button(x, fy + footer_h / 2, 1);
    p.Text(x + 18, fy + footer_h / 2 - 9, 13.5f, 0xb8c2d3, TL("Back", "Voltar"));
    p.TextRight(w - 28, fy + footer_h / 2 - 8, 12.5f, 0x7f8ba0,
                TL("Enter / click: choose · Esc / right click: back", "Enter / clique: escolher · Esc / botão direito: voltar"));
}

// The message's words for a system message type (sceSaveDataDialog), the game's own text or an
// error code. warn: drawn with the warning sign.
struct SaveMessageWords {
    std::string title, body;
    int buttons; // 0 OK, 1 yes/no, 3 OK/cancel
    bool warn;
};

SaveMessageWords SaveMessageFor(int kind, int code, u64 value, const std::string& text) {
    const bool pt = UiPortuguese();
    switch (code) {
    case 1:
        return {TL("No saved data", "Nenhum save encontrado"),
                TL("There is no saved data to load.", "Não há nenhum save para carregar."), 0, false};
    case 2:
        if (kind == 2) return {TL("Load this save?", "Carregar este save?"),
                               TL("Progress that was not saved will be lost.", "O progresso não salvo será perdido."), 1, false};
        if (kind == 3) return {TL("Delete this save?", "Excluir este save?"),
                               TL("This cannot be undone.", "Não dá para desfazer."), 1, true};
        return {TL("Save the game?", "Salvar o jogo?"), TL("A new save will be created.", "Um save novo será criado."), 1, false};
    case 3:
        return {TL("Overwrite this save?", "Sobrescrever este save?"),
                TL("The current progress will replace this save. This cannot be undone.",
                   "O progresso atual vai substituir este save. Não dá para desfazer."), 1, true};
    case 4:
    case 8:
        return {TL("Not enough space", "Sem espaço suficiente"),
                TL("Free some disk space and try again.", "Libere espaço no disco e tente de novo."), 0, true};
    case 6:
        return {TL("This save is damaged", "Este save está corrompido"),
                TL("It cannot be used.", "Não dá para usar este save."), 0, true};
    case 10:
        return {TL("A damaged save was found", "Um save corrompido foi encontrado"),
                TL("It was deleted.", "Ele foi excluído."), 0, true};
    case 11:
        return {TL("A damaged save was found", "Um save corrompido foi encontrado"),
                TL("A new save was created in its place.", "Um save novo foi criado no lugar."), 0, true};
    case 13:
        return {TL("A damaged save was found", "Um save corrompido foi encontrado"),
                TL("It was restored.", "Ele foi restaurado."), 0, true};
    case 14:
        return {TL("The saves are too large", "Os saves estão grandes demais"),
                TL("Delete some saves and try again.", "Exclua alguns saves e tente de novo."), 0, true};
    case 100:
        return {SaveTitle(kind), text, 0, false};
    case 101: {
        char body[96];
        std::snprintf(body, sizeof(body), pt ? "Código do erro: 0x%08X" : "Error code: 0x%08X", unsigned(value));
        return {TL("Save data error", "Erro nos dados salvos"), body, 0, true};
    }
    default:
        return {SaveTitle(kind), text, 0, false};
    }
}

void SaveMessageBox() {
    const SaveMessageWords words = SaveMessageFor(save_kind, message_code, message_value, message_text);
    const int buttons = message_buttons >= 0 ? message_buttons : words.buttons;
    const float w = 560, pad = 28, inner = w - pad * 2;
    // Height: title, the save's card, the wrapped text, the buttons.
    ImFont* font = ImGui::GetFont();
    const float k0 = std::min(ImGui::GetMainViewport()->WorkSize.y / 720.0f,
                              ImGui::GetMainViewport()->WorkSize.x * 0.94f / w);
    const float body_h = words.body.empty() ? 0.0f
        : font->CalcTextSizeA(14.5f * k0, FLT_MAX, inner * k0, words.body.c_str()).y / k0;
    const float card_h = message_has_entry ? 87.0f : 0.0f;
    float h = pad + 30 + 20 + (card_h ? card_h + 20 : 0) + (body_h ? body_h + 20 : 0) + 46 + pad;
    SaveBackdrop(0.72f);
    SavePainter p = SavePainterFor(w, h);
    p.Panel(w, h);

    float y = pad;
    if (words.warn) { // triangle
        const ImVec2 a = p.P(pad + 13, y + 2), b = p.P(pad + 26, y + 26), c = p.P(pad, y + 26);
        p.dl->AddTriangle(a, b, c, SaveColor(kSaveWarn), 2.0f * p.k);
        p.Line(pad + 13, y + 11, pad + 13, y + 18, kSaveWarn, 2.0f);
        p.dl->AddCircleFilled(p.P(pad + 13, y + 22), 1.4f * p.k, SaveColor(kSaveWarn));
    } else {
        p.dl->AddCircle(p.P(pad + 13, y + 14), 12.0f * p.k, SaveColor(kSaveAccent), 0, 2.0f * p.k);
        p.Text(pad + 8.5f, y + 4, 16.0f, kSaveAccent, "?", true);
    }
    p.Text(pad + 40, y + 1, 22.0f, kSaveText, p.Fit(22.0f, words.title, inner - 40), true);
    y += 30 + 20;
    if (message_has_entry) {
        p.Box(pad, y, w - pad, y + card_h, kSaveCard, 14.0f);
        p.Frame(pad, y, w - pad, y + card_h, kSaveBorder, 14.0f, 1.0f);
        p.Picture(pad + 14, y + 12, 112, 63, SaveTexture(0), message_entry.is_new);
        const float tx = pad + 14 + 112 + 16, tw = w - pad - 14 - tx;
        std::string line = message_entry.subtitle;
        if (!message_entry.detail.empty()) line = line.empty() ? message_entry.detail : line + " · " + message_entry.detail;
        for (char& c : line) if (c == '\n' || c == '\r') c = ' ';
        std::string when = SaveWhen(message_entry.mtime);
        const std::string ago = SaveAgo(message_entry.mtime);
        if (!when.empty() && !ago.empty()) when += " (" + ago + ")";
        p.Text(tx, y + 16, 16.0f, kSaveText,
               p.Fit(16.0f, message_entry.is_new ? std::string(TL("New save", "Novo save")) : message_entry.title, tw), true);
        p.Text(tx, y + 39, 13.0f, kSaveMuted, p.Fit(13.0f, line, tw));
        p.Text(tx, y + 59, 12.5f, kSaveDim, p.Fit(12.5f, when, tw));
        y += card_h + 20;
    }
    if (body_h) {
        p.Text(pad, y, 14.5f, 0xc3ccdb, words.body, false, 1.0f, inner);
        y += body_h + 20;
    }

    // Buttons, right-aligned: [no/cancel] [yes/OK]; the focused one is filled.
    const char* yes = buttons == 1 ? TL("Yes", "Sim") : "OK";
    const char* no = buttons == 1 ? TL("No", "Não") : TL("Cancel", "Cancelar");
    const bool two = buttons == 1 || buttons == 3;
    if (!two) message_focus = 1;
    float right = w - pad;
    save_button_rects[0] = save_button_rects[1] = ImRect();
    for (int b = 1; b >= (two ? 0 : 1); --b) {
        const char* label = b == 1 ? yes : no;
        const float bw = 22 + 20 + 10 + p.Width(15.0f, label) + 22, x0 = right - bw;
        const bool focused = b == message_focus;
        p.Box(x0, y, right, y + 46, focused ? kSaveAccent : kSaveCard, 12.0f);
        if (!focused) p.Frame(x0, y, right, y + 46, kSaveKnob, 12.0f, 1.0f);
        p.Button(x0 + 32, y + 23, b == 1 ? 0 : 1);
        p.Text(x0 + 52, y + 13, 15.0f, focused ? 0x0b0e14 : 0xdfe6f1, label, true);
        save_button_rects[b] = ImRect(p.P(x0, y), p.P(right, y + 46));
        right = x0 - 12;
    }
}

void SaveProgressBox(SaveClock::time_point now) {
    const float w = 520, h = 140;
    SaveBackdrop(0.45f);
    SavePainter p = SavePainterFor(w, h);
    p.Panel(w, h);
    // A spinning arc.
    const float t = std::chrono::duration<float>(now - progress_since).count();
    const ImVec2 c = p.P(28 + 13, 26 + 13);
    p.dl->PathArcTo(c, 11.0f * p.k, t * 6.0f, t * 6.0f + 4.4f, 24);
    p.dl->PathStroke(SaveColor(kSaveAccent), 0, 2.4f * p.k);
    const char* title = progress_kind == 2 ? TL("Loading...", "Carregando...")
                        : progress_kind == 3 ? TL("Deleting...", "Excluindo...")
                                             : TL("Saving...", "Salvando...");
    p.Text(66, 20, 21.0f, kSaveText, title, true);
    p.Text(66, 47, 13.0f, kSaveDim, TL("Do not close the game.", "Não feche o jogo."));
    const float bx0 = 28, bx1 = w - 28, by = 84;
    p.Box(bx0, by, bx1, by + 10, kSaveThumb, 5.0f);
    if (progress_percent >= 0) {
        const float f = std::clamp(progress_percent, 0, 100) / 100.0f;
        if (f > 0) p.Box(bx0, by, bx0 + (bx1 - bx0) * f, by + 10, kSaveAccent, 5.0f);
        char pct[16];
        std::snprintf(pct, sizeof(pct), "%d%%", std::clamp(progress_percent, 0, 100));
        p.TextRight(bx1, by + 20, 13.0f, 0xdfe6f1, pct, true);
    } else { // no figure: a segment sweeps the bar
        const float span = (bx1 - bx0) * 0.3f, phase = std::fmod(t * 0.8f, 1.0f);
        const float s0 = bx0 + (bx1 - bx0 + span) * phase - span;
        p.Box(std::max(s0, bx0), by, std::min(s0 + span, bx1), by + 10, kSaveAccent, 5.0f);
    }
    if (!progress_text.empty()) {
        std::string text = progress_text;
        for (char& ch : text) if (ch == '\n' || ch == '\r') ch = ' ';
        p.Text(bx0, by + 20, 13.0f, kSaveMuted, p.Fit(13.0f, text, bx1 - bx0 - 60));
    }
}

void SaveToastBox(SaveClock::time_point now) {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const char* text = toast_kind == 2 ? TL("Save loaded", "Save carregado")
                       : toast_kind == 3 ? TL("Save deleted", "Save excluído")
                                         : TL("Game saved", "Jogo salvo");
    const float in = std::chrono::duration<float>(now - toast_since).count();
    const float out = std::chrono::duration<float>(toast_until - now).count();
    const float alpha = std::clamp(std::min(in / 0.15f, out / 0.4f), 0.0f, 1.0f);
    const float k = viewport->WorkSize.y / 720.0f;
    SavePainter p{ImGui::GetForegroundDrawList(), ImGui::GetFont(), k, {}};
    const float w = 18 + 22 + 12 + p.Width(14.0f, text) + 20, h = 46;
    p.at = ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - (32 + w) * k,
                  viewport->WorkPos.y + viewport->WorkSize.y - (28 + h) * k);
    p.Box(0, 0, w, h, kSavePanel, 14.0f, 0.92f * alpha);
    p.Frame(0, 0, w, h, kSaveBorder, 14.0f, 1.0f, alpha);
    p.Line(18, 24, 24, 30, kSaveOk, 2.4f, alpha); // a check mark
    p.Line(24, 30, 36, 17, kSaveOk, 2.4f, alpha);
    p.Text(52, 14, 14.0f, kSaveText, text, true, alpha);
}

// ---- The graffiti guide: how to paint without a gyro (sensor mode). Shown in the middle of the
// screen the first time sensor mode is used, closed with its button; the menu's Controls tab
// opens it again. imgui_mutex guards it. ----
std::atomic<bool> guide_active{false};
ImRect guide_button_rect;

void GuideBox() {
    const bool pt = UiPortuguese();
    const char* sticks = PadText("L3+R3", "LS+RS", "LS+RS");
    const char* shake = PadText(pt ? "✕ (Xis)" : "✕ (cross)", "A", "B");
    const char* spray = PadText("R2", "RT", "ZR");
    char steps[4][200];
    std::snprintf(steps[0], sizeof(steps[0]), pt ? "Toque em %s juntos: liga o modo sensor e a lata já fica de lado."
                                                 : "Tap %s together: sensor mode turns on and the can is held sideways.", sticks);
    std::snprintf(steps[1], sizeof(steps[1]), pt ? "Segure %s para sacudir a lata." : "Hold %s to shake the can.", shake);
    std::snprintf(steps[2], sizeof(steps[2]), pt ? "Segure %s para pintar e mire com o analógico esquerdo (pouco inclinado vai devagar)."
                                                 : "Hold %s to spray and aim with the left stick (a small push is slow).", spray);
    std::snprintf(steps[3], sizeof(steps[3]), pt ? "Toque em %s de novo para voltar a andar." : "Tap %s again to walk again.", sticks);
    const char* keys = TL("Keyboard: hold T or G (can sideways), Y shakes, F sprays, the arrow keys aim.",
                          "Teclado: segure T ou G (lata de lado), Y sacode, F pinta, as setas miram.");
    const char* again = TL("The F1 menu, Controls tab, shows this again.",
                           "O menu F1, aba Controle, mostra isto de novo.");
    const float w = 640, pad = 30, inner = w - pad * 2, text_x = pad + 40;
    ImFont* font = ImGui::GetFont();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float k0 = std::min(viewport->WorkSize.y / 720.0f, viewport->WorkSize.x * 0.94f / w);
    auto height = [&](const char* text, float size, float width) {
        return font->CalcTextSizeA(size * k0, FLT_MAX, width * k0, text).y / k0;
    };
    float step_h[4], h = pad + 30 + 8 + 20 + 22;
    for (int i = 0; i < 4; ++i) {
        step_h[i] = std::max(28.0f, height(steps[i], 15.0f, inner - 40));
        h += step_h[i] + 12;
    }
    const float keys_h = height(keys, 13.0f, inner);
    h += 8 + keys_h + 22 + 46 + pad;
    SaveBackdrop(0.70f);
    SavePainter p = SavePainterFor(w, h);
    p.Panel(w, h);
    float y = pad;
    p.Text(pad, y, 23.0f, kSaveText, TL("Graffiti without a gyro", "Grafite sem giroscópio"), true);
    y += 30 + 8;
    p.Text(pad, y, 14.0f, kSaveMuted, TL("No motion sensor on your controller? Use sensor mode:",
                                         "Seu controle não tem sensor de movimento? Use o modo sensor:"));
    y += 20 + 22;
    for (int i = 0; i < 4; ++i) {
        const ImVec2 c = p.P(pad + 13, y + 11);
        p.dl->AddCircleFilled(c, 13.0f * p.k, SaveColor(kSaveCardOn));
        p.dl->AddCircle(c, 13.0f * p.k, SaveColor(kSaveAccent), 0, 1.5f * p.k);
        char number[4];
        std::snprintf(number, sizeof(number), "%d", i + 1);
        p.Text(pad + 13 - p.Width(14.0f, number) / 2, y + 2, 14.0f, kSaveAccent, number, true);
        p.Text(text_x, y + 1, 15.0f, kSaveText, steps[i], false, 1.0f, inner - 40);
        y += step_h[i] + 12;
    }
    y += 8;
    p.Text(pad, y, 13.0f, kSaveDim, keys, false, 1.0f, inner);
    y += keys_h + 22;
    p.Text(pad, y + 15, 12.5f, 0x6f7c92, again, false, 1.0f, inner - 180);
    const char* ok = TL("Got it", "Entendi");
    const float bw = 22 + 20 + 10 + p.Width(15.0f, ok) + 22, x0 = w - pad - bw;
    p.Box(x0, y, w - pad, y + 46, kSaveAccent, 12.0f);
    p.Button(x0 + 32, y + 23, 0);
    p.Text(x0 + 52, y + 13, 15.0f, 0x0b0e14, ok, true);
    guide_button_rect = ImRect(p.P(x0, y), p.P(w - pad, y + 46));
}

// imgui_mutex held.
void OpenGuide() {
    guide_button_rect = ImRect();
    guide_active = true;
    overlay_context->IO.MouseDrawCursor = true;
}

void CloseGuide() {
    guide_active = false;
    overlay_context->IO.MouseDrawCursor = menu_open;
    auto& s = TlgSettings::Get();
    if (!s.graffiti_guide_seen.exchange(true)) {
        TlgSettings::Save();
    }
}

// Present thread, imgui_mutex held, after NewFrame: whichever save dialog is up.
void SaveDialogs() {
    const auto now = SaveClock::now();
    if (guide_active) {
        GuideBox();
        return;
    }
    if (choice_active) {
        SaveListBox();
    } else if (message_active) {
        SaveMessageBox();
    } else if (progress_on || now < progress_until) {
        SaveProgressBox(now);
    }
    if (now < toast_until && !choice_active && !message_active) {
        SaveToastBox(now);
    }
}

ImTextureData* loading_art_texture=nullptr;
bool loading_art_attempted=false;
void UpdateLoadingArtwork() {
    if(!loading || loading_art_attempted)return;
    loading_art_attempted=true;
    const char*dir=std::getenv("ISS_GAME_DIR");if(!dir||!*dir)return;
    for(const char*name:{"pic1.png","pic0.png"}) {
        TlgPng::Image picture;
        const std::string path=std::string(dir)+"/sce_sys/"+name;
        if(!TlgPng::LoadRgba(path.c_str(),picture)||picture.rgba.empty())continue;
        loading_art_texture=IM_NEW(ImTextureData)();
        loading_art_texture->Create(ImTextureFormat_RGBA32,picture.width,picture.height);
        std::memcpy(loading_art_texture->GetPixels(),picture.rgba.data(),picture.rgba.size());
        ImGui::RegisterUserTexture(loading_art_texture);
        break;
    }
}
void LoadingScreen() {
    const double elapsed=std::chrono::duration<double>(std::chrono::steady_clock::now()-loading_compile_started).count();
#ifdef TLG_OVERLAY_PREVIEW
    const bool first_light=std::getenv("OVERLAY_PREVIEW_FIRST_LIGHT")!=nullptr;
#else
    const bool first_light=Common::ElfInfo::Instance().GameSerial()=="CUSA00575";
#endif
    ShaderLoading::Draw(loading_done.load(),loading_total.load(),loading_compile.load(),elapsed,UiPortuguese(),first_light,loading_title_font,loading_art_texture);
}
#ifdef TLG_OVERLAY_PREVIEW
extern "C" void iss_loading_preview_draw(int stage) {
    if(ImGui::GetIO().Fonts->Fonts.Size>1)loading_title_font=ImGui::GetIO().Fonts->Fonts[1];
    loading_total=stage==0?0:10000;
    loading_done=stage==0?0:stage==1?0:stage==2?3760:stage==3?9870:stage==4?7400:10000;
    loading_compile=stage>=1&&stage<=3;
    loading_compile_started=std::chrono::steady_clock::now()-std::chrono::seconds(94);
    LoadingScreen();
}
#endif
void FpsCounter() {
    const auto& s = TlgSettings::Get();
    const std::string text = OverlayText();
    if (text.empty()) {
        return;
    }
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    const int corner = s.overlay_corner;
    const bool right = corner == 1 || corner == 3, bottom = corner >= 2;
    ImGui::SetNextWindowPos(ImVec2(right ? viewport->WorkPos.x + viewport->WorkSize.x - pad : viewport->WorkPos.x + pad,
                                   bottom ? viewport->WorkPos.y + viewport->WorkSize.y - pad : viewport->WorkPos.y + pad),
                            ImGuiCond_Always, ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
    ImGui::SetNextWindowBgAlpha(s.overlay_opacity / 100.0f);
    ImGui::Begin("##fps", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(s.overlay_scale / 100.0f);
    ImGui::TextUnformatted(text.c_str());
    ImGui::End();
}

// Present thread: one more frame of the running benchmark.
void BenchFrame(float ms) {
    bench.history[bench.head++ % 300] = ms;
    bench.frames.push_back(ms);
    const std::uint64_t draws = TlgStats::draws.load(std::memory_order_relaxed);
    if (bench.last_draws) {
        bench.draws = bench.draws * 0.9f + float(draws - bench.last_draws) * 0.1f;
    }
    bench.last_draws = draws;
    // Average, worst and lows over the whole run so far, twice a second (a sort of a few
    // thousand floats).
    if (bench.frames.size() % 30 == 1) {
        std::vector<float> sorted = bench.frames;
        std::sort(sorted.begin(), sorted.end(), std::greater<float>());
        double total = 0.0;
        for (float f : sorted) total += f;
        const auto low = [&](double fraction) {
            const size_t n = std::max<size_t>(1, size_t(double(sorted.size()) * fraction));
            double sum = 0.0;
            for (size_t i = 0; i < n; ++i) sum += sorted[i];
            return float(1000.0 * double(n) / sum);
        };
        bench.avg = float(1000.0 * double(sorted.size()) / total);
        bench.low1 = low(0.01);
        bench.low01 = low(0.001);
        bench.worst = sorted.front();
    }
}

// The benchmark panel, bottom centre: scene and progress, live results and the frame time graph.
void BenchPanel() {
    const auto& s = TlgSettings::Get();
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    // Bottom centre: the performance overlay takes a top corner, the game's HUD the others.
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + viewport->WorkSize.y - 12.0f * base_scale),
                            ImGuiCond_Always, ImVec2(0.5f, 1.0f));
    ImGui::SetNextWindowBgAlpha(std::max(0.55f, s.overlay_opacity / 100.0f));
    ImGui::Begin("##bench", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetWindowFontScale(std::max(1.0f, s.overlay_scale / 100.0f));
    std::string title, scene;
    {
        std::scoped_lock lock{bench.mutex};
        title = bench.title;
        scene = bench.scene;
    }
    const int state = bench.state;
    const float width = 420.0f * base_scale;
    ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.25f, 1.0f), "%s", title.c_str());
    ImGui::SameLine();
    ImGui::TextDisabled("%s", state == 2 ? TL("finished", "concluído") : scene.c_str());
    const double seconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - bench.started).count();
    char label[64];
    std::snprintf(label, sizeof(label), "%.0f%%  %d:%02d", bench.progress * 100.0f, int(seconds) / 60,
                  int(seconds) % 60);
    ImGui::ProgressBar(std::clamp(bench.progress.load(), 0.0f, 1.0f), ImVec2(width, 0.0f), label);
    const float now_fps = frame_ms_avg > 0.0f ? 1000.0f / frame_ms_avg : 0.0f;
    ImGui::Text("FPS %.0f   %s %.1f   1%% low %.1f   0.1%% low %.1f", now_fps,
                TL("avg", "média"), bench.avg, bench.low1, bench.low01);
    ImGui::Text("%s %.1f ms   %s %.0f   %s %zu", TL("worst frame", "pior quadro"), bench.worst,
                TL("draws/frame", "draws/quadro"), bench.draws, TL("frames", "quadros"),
                bench.frames.size());
    // Frame time graph, oldest to newest, 0..50 ms (lines at 60 and 30 FPS).
    float graph[300];
    const unsigned n = std::min<unsigned>(bench.head, 300);
    for (unsigned i = 0; i < n; ++i) graph[i] = bench.history[(bench.head - n + i) % 300];
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const float height = 60.0f * base_scale;
    ImGui::PlotLines("##frametimes", graph, int(n), 0, nullptr, 0.0f, 50.0f, ImVec2(width, height));
    ImDrawList* list = ImGui::GetWindowDrawList();
    for (float line : {16.7f, 33.3f}) {
        const float y = at.y + height * (1.0f - line / 50.0f);
        list->AddLine(ImVec2(at.x, y), ImVec2(at.x + width, y), IM_COL32(255, 255, 255, 60));
    }
    ImGui::TextDisabled(TL("frame time, last 300 frames (lines: 60 and 30 FPS)",
                           "tempo de quadro, últimos 300 quadros (linhas: 60 e 30 FPS)"));
    ImGui::End();
}

std::string notice_text;
std::chrono::steady_clock::time_point notice_until;

void NoticeBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f,
                                   viewport->WorkPos.y + 40.0f * base_scale),
                            ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.75f);
    ImGui::Begin("##notice", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::SetWindowFontScale(1.3f);
    ImGui::TextUnformatted(notice_text.c_str());
    ImGui::End();
}

// The mouse's touchpad (touchpad mode): the pad as the game sees it and the finger on it.
std::atomic<bool> mouse_pad_on{false}, mouse_pad_touch{false}, mouse_pad_click{false};
std::atomic<float> mouse_pad_x{0.5f}, mouse_pad_y{0.5f};

void MousePadBox() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float w = 240.0f * base_scale, h = w * 942.0f / 1919.0f;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + 24.0f * base_scale,
                                   viewport->WorkPos.y + viewport->WorkSize.y - 24.0f * base_scale),
                            ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.45f);
    ImGui::SetNextWindowSize(ImVec2(w + 16.0f * base_scale, h + 16.0f * base_scale));
    ImGui::Begin("##mousepad", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    const ImVec2 origin = ImVec2(ImGui::GetWindowPos().x + 8.0f * base_scale, ImGui::GetWindowPos().y + 8.0f * base_scale);
    ImDrawList* list = ImGui::GetWindowDrawList();
    const bool click = mouse_pad_click, touch = mouse_pad_touch;
    list->AddRectFilled(origin, ImVec2(origin.x + w, origin.y + h), IM_COL32(20, 20, 20, 160), 6.0f * base_scale);
    list->AddRect(origin, ImVec2(origin.x + w, origin.y + h), click ? IM_COL32(255, 200, 60, 255) : IM_COL32(220, 220, 220, 200),
                  6.0f * base_scale, 0, 2.0f * base_scale);
    const ImVec2 finger(origin.x + std::clamp(mouse_pad_x.load(), 0.0f, 1.0f) * w,
                        origin.y + std::clamp(mouse_pad_y.load(), 0.0f, 1.0f) * h);
    const float r = 7.0f * base_scale;
    if (touch) {
        list->AddCircleFilled(finger, r, click ? IM_COL32(255, 200, 60, 255) : IM_COL32(80, 200, 255, 255));
    } else {
        list->AddCircle(finger, r, IM_COL32(255, 255, 255, 220), 0, 2.0f * base_scale);
    }
    ImGui::End();
}

void BackgroundLoading() {
    const u32 done = background_done, total = std::max(background_total.load(), 1u);
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float pad = 12.0f * base_scale;
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + pad,
                                   viewport->WorkPos.y + viewport->WorkSize.y - pad),
                            ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::SetNextWindowBgAlpha(0.35f);
    ImGui::Begin("##background_loading", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                     ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoFocusOnAppearing);
    ImGui::TextDisabled("Loading shader cache %u%%", u32(u64(done) * 100 / total));
    ImGui::End();
}

} // namespace

void Init(const Vulkan::Instance& instance, vk::Format format, u32 image_count) {
    std::scoped_lock lock{imgui_mutex};
    if (initialized) {
        return;
    }
    IMGUI_CHECKVERSION();
    ImGuiContext* const previous_context = ImGui::GetCurrentContext();
    overlay_context = ImGui::CreateContext();
    ImGui::SetCurrentContext(overlay_context);
#ifdef TLG_RENDERER_V2
    // The renderer's own context stays current for its presenter.
    struct Restore { ImGuiContext* c; ~Restore() { ImGui::SetCurrentContext(c); } } restore{previous_context};
#else
    (void)previous_context;
#endif
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // window positions are not kept
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    io.BackendPlatformName = "tlg";

    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.GrabRounding = 4.0f;
    style.Colors[ImGuiCol_WindowBg].w = 0.92f;
    base_overlay_style=style;

    ImFontConfig font_config;
    font_config.FontDataOwnedByAtlas = false;
    io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(tlg_font_ttf),
                                   int(tlg_font_ttf_end - tlg_font_ttf), 18.0f, &font_config);
    loading_title_font=io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(tlg_font_ttf),int(tlg_font_ttf_end-tlg_font_ttf),54.f,&font_config);

    const vk::Instance vk_instance = instance.GetInstance();
    ImGui_ImplVulkan_LoadFunctions(
        instance.ApiVersion(),
        [](const char* name, void* user) {
            return VULKAN_HPP_DEFAULT_DISPATCHER.vkGetInstanceProcAddr(
                *static_cast<const vk::Instance*>(user), name);
        },
        const_cast<vk::Instance*>(&vk_instance));

    const VkFormat color_format = static_cast<VkFormat>(format);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = instance.ApiVersion();
    info.Instance = vk_instance;
    info.PhysicalDevice = instance.GetPhysicalDevice();
    info.Device = instance.GetDevice();
    info.QueueFamily = instance.GetGraphicsQueueFamilyIndex();
    info.Queue = instance.GetGraphicsQueue();
    // Font atlas plus the save list pictures (up to 33, and a closed list's until freed).
    info.DescriptorPoolSize = 128;
    info.MinImageCount = std::max(image_count, 2u);
    info.ImageCount = std::max(image_count, 2u);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &color_format,
    };
    if (!ImGui_ImplVulkan_Init(&info)) {
        std::printf("Overlay: ImGui Vulkan backend init failed\n");
        ImGui::DestroyContext();
        return;
    }
    overlay_instance = &instance;
    initialized = true;
    std::printf("Overlay: menu ready (F1 or R3+L2)\n");
}

void UpdateTextInput(SDL_Window* window) {
    if (!overlay_context) return; // before Init
    bool want = false;
    {
        std::scoped_lock lock{imgui_mutex};
        want = initialized && menu_open && overlay_context->IO.WantTextInput;
    }
    if (want != SDL_TextInputActive(window)) {
        if (want) {
            SDL_StartTextInput(window);
        } else {
            SDL_StopTextInput(window);
        }
    }
}

// imgui_mutex held. The backend frees a texture some frames after its last use.
void RetireChoiceTextures() {
    for (ImTextureData* tex : choice_textures) {
        if (tex) {
            tex->WantDestroyNextFrame = true;
            choice_retired.push_back(tex);
        }
    }
    choice_textures.clear();
    choice_pictures.clear();
    choice_retiring = !choice_retired.empty();
}

// imgui_mutex held, before NewFrame: new pictures become textures, destroyed ones are freed.
void UpdateChoiceTextures() {
    if (!choice_pictures.empty()) {
        choice_textures.assign(choice_pictures.size(), nullptr);
        for (size_t i = 0; i < choice_pictures.size(); ++i) {
            const TlgPng::Image& picture = choice_pictures[i];
            if (picture.rgba.empty()) {
                continue;
            }
            ImTextureData* tex = IM_NEW(ImTextureData)();
            tex->Create(ImTextureFormat_RGBA32, picture.width, picture.height);
            std::memcpy(tex->GetPixels(), picture.rgba.data(), picture.rgba.size());
            ImGui::RegisterUserTexture(tex);
            choice_textures[i] = tex;
        }
        choice_pictures.clear();
    }
    std::erase_if(choice_retired, [](ImTextureData* tex) {
        if (tex->Status != ImTextureStatus_Destroyed) {
            return false;
        }
        ImGui::UnregisterUserTexture(tex);
        IM_DELETE(tex);
        return true;
    });
    choice_retiring = !choice_retired.empty();
}

// The guide takes the buttons, keys and mouse until it is closed (its button, cross/A, Enter,
// Esc, circle/B); the game's input is held neutral meanwhile.
bool HandleGuideEvent(const SDL_Event& event) {
    if (!overlay_context) return false; // before Init
    bool close = false;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
        const SDL_Keycode key = event.key.key;
        close = key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE || key == SDLK_ESCAPE;
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        close = event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH || event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST;
        break;
    case SDL_EVENT_MOUSE_MOTION: {
        const float density = PixelDensity(event.motion.windowID);
        overlay_context->IO.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        const ImVec2 at = overlay_context->IO.MousePos;
        close = event.button.button == SDL_BUTTON_LEFT && guide_button_rect.GetWidth() > 0 &&
                guide_button_rect.Contains(at);
        break;
    }
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    case SDL_EVENT_MOUSE_WHEEL:
        return true;
    default:
        return false;
    }
    if (close) {
        CloseGuide();
    }
    return true;
}

void FinishSaveDialog() {
    RetireChoiceTextures();
    overlay_context->IO.MouseDrawCursor = menu_open;
}

// The save list and messages take the keys, buttons and mouse that answer them; the rest stays
// with the game (held neutral by CapturesInput).
bool HandleSaveEvent(const SDL_Event& event) {
    if (!overlay_context) return false; // before Init
    int move = 0, finish = 0; // finish: 1 accept, 2 back
    bool moved = false, click = false;
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN: {
        const SDL_Keycode key = event.key.key;
        move = key == SDLK_UP || key == SDLK_W || key == SDLK_LEFT || key == SDLK_A ? -1
               : key == SDLK_DOWN || key == SDLK_S || key == SDLK_RIGHT || key == SDLK_D ? 1
                                                                                      : 0;
        finish = key == SDLK_RETURN || key == SDLK_KP_ENTER || key == SDLK_SPACE ? 1
                 : key == SDLK_ESCAPE || key == SDLK_BACKSPACE                   ? 2
                                                                                 : 0;
        break;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN: {
        const u8 button = event.gbutton.button;
        move = button == SDL_GAMEPAD_BUTTON_DPAD_UP || button == SDL_GAMEPAD_BUTTON_DPAD_LEFT ? -1
               : button == SDL_GAMEPAD_BUTTON_DPAD_DOWN || button == SDL_GAMEPAD_BUTTON_DPAD_RIGHT ? 1
                                                                                                  : 0;
        finish = button == SDL_GAMEPAD_BUTTON_SOUTH ? 1 : button == SDL_GAMEPAD_BUTTON_EAST ? 2 : 0;
        break;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        const float density = PixelDensity(event.motion.windowID);
        save_mouse = ImVec2(event.motion.x * density, event.motion.y * density);
        overlay_context->IO.AddMousePosEvent(save_mouse.x, save_mouse.y);
        moved = true;
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
        click = event.button.button == SDL_BUTTON_LEFT;
        finish = event.button.button == SDL_BUTTON_RIGHT ? 2 : 0;
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        move = event.wheel.y > 0 ? -1 : event.wheel.y < 0 ? 1 : 0;
        break;
    case SDL_EVENT_KEY_UP:
    case SDL_EVENT_GAMEPAD_BUTTON_UP:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        return true;
    default:
        return false;
    }
    if (message_active) {
        const bool two = (message_buttons >= 0 ? message_buttons
                          : SaveMessageFor(save_kind, message_code, message_value, message_text).buttons) % 2 == 1;
        if (two && move) message_focus = move < 0 ? 0 : 1;
        for (int b = 0; b < 2 && (moved || click); ++b) {
            if (save_button_rects[b].GetWidth() > 0 && save_button_rects[b].Contains(save_mouse)) {
                message_focus = b;
                finish = click ? 1 : finish;
            }
        }
        if (finish) {
            message_result = !two || (finish == 1 && message_focus == 1) ? 1 : 2;
            message_active = false;
            FinishSaveDialog();
        }
        return true;
    }
    const int count = int(save_rows.size());
    if (move && count) {
        choice_index = (choice_index + move + count) % count;
    }
    for (int i = 0; i < int(save_row_rects.size()) && (moved || click); ++i) {
        if (save_row_rects[i].GetWidth() > 0 && save_row_rects[i].Contains(save_mouse)) {
            choice_index = i;
            finish = click ? 1 : finish;
        }
    }
    if (finish) {
        choice_result = finish == 1 && count ? choice_index : -2;
        choice_active = false;
        FinishSaveDialog();
    }
    return true;
}

bool HandleEvent(const SDL_Event& event) {
    if (!overlay_context) return false; // before Init
    std::scoped_lock lock{imgui_mutex};
    if (!initialized) {
        return false;
    }
    if (guide_active && !menu_open) {
        return HandleGuideEvent(event);
    }
    if ((choice_active || message_active) && !menu_open) {
        return HandleSaveEvent(event);
    }
    ImGuiIO& io = overlay_context->IO; // not made current: other threads draw with ImGui
    const bool is_open = menu_open;
    // A control waiting for a key in the bindings window takes the next key, click or wheel.
    if (is_open && BindingCaptureEvent(event)) {
        return true;
    }
    switch (event.type) {
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP: {
        const bool down = event.type == SDL_EVENT_KEY_DOWN;
        static const bool capture_key = [] {
            const char* env = std::getenv("TLG_FRAME_CAPTURE_KEY");
            return env && *env == '1';
        }();
        if (down && !event.key.repeat && capture_key && event.key.key == SDLK_F11) {
#ifndef TLG_RENDERER_V2
            Vulkan::FrameCapture::Request();
#endif
            return true;
        }
        // tlg: F10 shows or hides the performance overlay (FPS counter) at any time.
        if (down && !event.key.repeat && event.key.key == SDLK_F10) {
            auto& settings = TlgSettings::Get();
            settings.show_fps = !settings.show_fps;
            return true;
        }
        if (down && !event.key.repeat &&
            (event.key.key == SDLK_F1 || (is_open && event.key.key == SDLK_ESCAPE))) {
            // F1 opens/closes the menu (2026-11-06, was Insert); nothing can be bound to it.
            SetOpen(event.key.key == SDLK_F1 ? !is_open : false);
            return true;
        }
        if (!is_open) {
            return false;
        }
        io.AddKeyEvent(ImGuiMod_Ctrl, (event.key.mod & SDL_KMOD_CTRL) != 0);
        io.AddKeyEvent(ImGuiMod_Shift, (event.key.mod & SDL_KMOD_SHIFT) != 0);
        io.AddKeyEvent(ImGuiMod_Alt, (event.key.mod & SDL_KMOD_ALT) != 0);
        if (const ImGuiKey key = KeyFromSdl(event.key.key); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        const bool down = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const u8 button = event.gbutton.button;
        // R3+L2 opens the menu: L3+R3 is a game action in God of War III.
        if (button == SDL_GAMEPAD_BUTTON_RIGHT_STICK) {
            r3_down = down;
            if (down && l2_down) {
                SetOpen(!is_open);
                return true;
            }
        }
        if (!is_open) {
            return false;
        }
        if (const ImGuiKey key = KeyFromGamepad(button); key != ImGuiKey_None) {
            io.AddKeyEvent(key, down);
        }
        return true;
    }
    case SDL_EVENT_GAMEPAD_AXIS_MOTION: {
        if (event.gaxis.axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER) {
            const bool down = event.gaxis.value > 16000;
            if (down && !l2_down && r3_down) {
                l2_down = true;
                SetOpen(!is_open);
                return true;
            }
            l2_down = down;
        }
        return false;
    }
    case SDL_EVENT_TEXT_INPUT: {
        // Typed characters (Ctrl+click on a slider, a text field): key events alone erase but
        // do not type. SDL sends them while text input is on (UpdateTextInput).
        if (!is_open) {
            return false;
        }
        io.AddInputCharactersUTF8(event.text.text);
        return true;
    }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!is_open) {
            return false;
        }
        const float density = PixelDensity(event.motion.windowID);
        io.AddMousePosEvent(event.motion.x * density, event.motion.y * density);
        return true;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        if (!is_open) {
            return false;
        }
        const int button = event.button.button == SDL_BUTTON_LEFT    ? 0
                           : event.button.button == SDL_BUTTON_RIGHT  ? 1
                           : event.button.button == SDL_BUTTON_MIDDLE ? 2
                                                                      : -1;
        if (button >= 0) {
            io.AddMouseButtonEvent(button, event.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        }
        return true;
    }
    case SDL_EVENT_MOUSE_WHEEL:
        if (!is_open) {
            return false;
        }
        io.AddMouseWheelEvent(event.wheel.x, event.wheel.y);
        return true;
    default:
        return false;
    }
}

// After "Apply and restart", the new options are kept once the game has shown about ten
// seconds of frames after loading (run.py restores the previous ones otherwise).
void ConfirmRestart() {
    static u32 frames = 0;
    auto& s = TlgSettings::Get();
    if (!s.restart_unconfirmed || loading || ++frames < 600) {
        return;
    }
    s.restart_unconfirmed = false;
    TlgSettings::Save();
    std::puts("Settings: graphics options confirmed after restart");
}

void SetBackgroundLoading(u32 done, u32 total) {
    background_done = done;
    background_total = total;
}

void SetLoadingCompile(bool compile) {
    if (compile && !loading_compile) {
        loading_compile_started = std::chrono::steady_clock::now();
    }
    loading_compile = compile;
}

void SetLoading(bool active, u32 done, u32 total) {
    loading_done = done;
    loading_total = total;
    loading = active;
}

void SetBench(int state, float progress, const std::string& scene, const std::string& title) {
    {
        std::scoped_lock lock{bench.mutex};
        bench.scene = scene;
        if (!title.empty()) bench.title = title;
    }
    bench.progress = progress;
    if (state == 1 && bench.state.load() != 1) {
        bench.started = std::chrono::steady_clock::now();
    }
    bench.state = state;
}

void Notice(const std::string& text, float seconds) {
    std::scoped_lock lock{imgui_mutex};
    notice_text = text;
    notice_until = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(static_cast<int>(seconds * 1000.0f));
}

static bool NoticeActive() {
    return std::chrono::steady_clock::now() < notice_until;
}

void SetMousePad(bool active, float x, float y, bool touching, bool clicking) {
    mouse_pad_x = x;
    mouse_pad_y = y;
    mouse_pad_touch = touching;
    mouse_pad_click = clicking;
    mouse_pad_on = active;
}

bool Visible() {
    const auto& s = TlgSettings::Get();
    const auto now = std::chrono::steady_clock::now();
    bool power_wheel_visible=false,trophy_popup=false,power_art_pending=false;
#ifdef TLG_RENDERER_V2
    int wheel_open,wheel_choice;
    runtime_power_wheel_visual_status(&wheel_open,&wheel_choice);
    power_wheel_visible=wheel_open&&s.iss_power_switch_enabled;
    trophy_popup=TlgTrophiesToastActive();
    // Prepared wheel artwork is registered (one texture per frame) and its CPU copies released right after preparation.
    power_art_pending=TlgPowerArt::Pending();
#endif
    return initialized && (power_wheel_visible || trophy_popup || power_art_pending || loading || background_total || menu_open || text_entry_active || choice_active ||
                           message_active || guide_active || progress_on || now < progress_until || now < toast_until ||
                           NoticeActive() || mouse_pad_on || bench.state ||
                           choice_retiring || s.show_fps ||
                           (s.actor_watch_supported && s.enemy_health_bar));
}

bool CapturesInput() {
    return menu_open || text_entry_active || choice_active || message_active || guide_active;
}

void ShowGraffitiGuide(bool force) {
    std::scoped_lock lock{imgui_mutex};
    if (!force && TlgSettings::Get().graffiti_guide_seen) {
        return;
    }
    OpenGuide();
}

void BeginSaveList(int kind, std::vector<SaveRow> rows, std::vector<TlgPng::Image> pictures, int focus) {
    std::scoped_lock lock{imgui_mutex};
    RetireChoiceTextures();
    choice_pictures = std::move(pictures);
    choice_pictures.resize(rows.size());
    save_kind = kind;
    save_rows = std::move(rows);
    save_row_rects.clear();
    choice_index = focus >= 0 && focus < int(save_rows.size()) ? focus : 0;
    choice_first = 0;
    choice_result = -1;
    message_active = false;
    progress_on = false;
    choice_active = true;
    overlay_context->IO.MouseDrawCursor = true;
}

int PollSaveList() {
    return choice_result;
}

void BeginSaveMessage(int kind, int code, u64 value, const std::string& text, int buttons,
                      const SaveRow* entry, TlgPng::Image picture) {
    std::scoped_lock lock{imgui_mutex};
    RetireChoiceTextures();
    message_has_entry = entry != nullptr;
    if (entry) {
        message_entry = *entry;
        choice_pictures.clear();
        choice_pictures.push_back(std::move(picture));
    }
    save_kind = kind;
    message_code = code;
    message_value = value;
    message_text = text;
    message_buttons = buttons;
    // Deleting starts on "No"; everything else on the answer the player came for.
    message_focus = kind == 3 ? 0 : 1;
    save_button_rects[0] = save_button_rects[1] = ImRect();
    message_result = -1;
    choice_active = false;
    progress_on = false;
    message_active = true;
    overlay_context->IO.MouseDrawCursor = true;
}

int PollSaveMessage() {
    return message_result;
}

void CloseSaveDialog() {
    std::scoped_lock lock{imgui_mutex};
    if (choice_active.exchange(false)) {
        choice_result = -2;
    }
    if (message_active.exchange(false)) {
        message_result = 2;
    }
    FinishSaveDialog();
}

void SaveProgress(int kind, int active, int percent, const char* text) {
    std::scoped_lock lock{imgui_mutex};
    const auto now = SaveClock::now();
    if (!active) {
        progress_on = false;
        return;
    }
    if (!progress_on && now >= progress_until) {
        progress_since = now;
    }
    progress_kind = kind;
    progress_percent = percent;
    if (text) {
        progress_text = text;
    }
    if (active == 2) {
        progress_until = now + std::chrono::milliseconds(1200);
    } else {
        progress_on = true;
    }
}

void SaveToast(int kind) {
    // The "Game saved" / "Save loaded" / "Save deleted" box is off by default (2026-11-26, user
    // request): both callers (the save's unmount in runtime_savedata.c and the save dialog's
    // "finished" in runtime_services.c) come here, after the save is already written. TLG_SAVE_TOAST=1
    // (ISS_SAVE_TOAST=1) shows it again. Questions, errors and the "Saving..." panel are unchanged.
    static const bool enabled = [] {
        const char* v = std::getenv("TLG_SAVE_TOAST");
        return v && v[0] == '1';
    }();
    if (!enabled) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    const auto now = SaveClock::now();
    // A dialog's "saved" and the save's own unmount come together: one toast.
    if (now < toast_until + std::chrono::seconds(3)) {
        toast_until = std::max(toast_until, now + std::chrono::milliseconds(2600));
        return;
    }
    toast_kind = kind;
    toast_since = now;
    toast_until = now + std::chrono::milliseconds(2600);
}

void SetTextEntry(bool active, const std::string& prompt, const std::string& text) {
    std::scoped_lock lock{imgui_mutex};
    text_entry_active = active;
    text_entry_prompt = prompt;
    text_entry_text = text;
}

// HDR output (2026-11-20): the overlay draws SDR (sRGB) colours; on an HDR10 swapchain the display
// reads them as PQ code values (far too saturated and bright). Each vertex colour is converted:
// sRGB -> linear BT.709 -> BT.2020 -> nits at the reference white -> PQ. Font and solid shapes are
// exact (white texture); colour images (icons) are multiplied after, so they stay approximate.
static std::atomic<bool> hdr_output{false};
void SetHdrOutput(bool hdr) { hdr_output.store(hdr, std::memory_order_relaxed); }
static float SrgbToLinear(float v) {
    return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
}
static float LinearToPq(float nits) {
    const float y = std::clamp(nits / 10000.0f, 0.0f, 1.0f);
    const float m1 = 0.1593017578125f, m2 = 78.84375f, c1 = 0.8359375f, c2 = 18.8515625f,
                c3 = 18.6875f;
    const float p = std::pow(y, m1);
    return std::pow((c1 + c2 * p) / (1.0f + c3 * p), m2);
}
static float HdrUiWhite() {
    static const float white = [] {
        const char* p = std::getenv("ISS_HDR_UI_NITS");
        const float v = p && *p ? float(std::atof(p)) : 203.0f;
        return std::clamp(v, 80.0f, 1000.0f);
    }();
    return white;
}
// One sRGB colour (bytes) -> PQ bytes (BT.2020 at the reference white). Tables instead of pow()
// per pixel (2026-11-20: converting the power wheel's pictures pixel by pixel stalled the present
// thread for about a second): sRGB -> linear by byte, and PQ by the square root of the linear
// value (fine steps near black, where PQ is steepest).
static void SrgbBytesToPq(const unsigned char* in, unsigned char* out) {
    constexpr int N = 4096;
    static float to_linear[256];
    static unsigned char pq_by_sqrt[N + 1];
    static bool ready = false;
    if (!ready) {
        const float white = HdrUiWhite();
        for (int i = 0; i < 256; ++i) to_linear[i] = SrgbToLinear(float(i) / 255.0f);
        for (int i = 0; i <= N; ++i) {
            const float s = float(i) / N;
            pq_by_sqrt[i] = (unsigned char)std::lround(LinearToPq(s * s * white) * 255.0f);
        }
        ready = true;
    }
    const float r = to_linear[in[0]], g = to_linear[in[1]], b = to_linear[in[2]];
    const float c[3] = {0.6274f * r + 0.3293f * g + 0.0433f * b, 0.0691f * r + 0.9195f * g + 0.0114f * b,
                        0.0164f * r + 0.0880f * g + 0.8956f * b};
    for (int k = 0; k < 3; ++k) {
        const float s = std::sqrt(std::clamp(c[k], 0.0f, 1.0f));
        out[k] = pq_by_sqrt[int(s * N + 0.5f)];
    }
}
// Pictures (trophy icons, power art, save pictures: user textures, not the font atlas): an HDR twin
// with every pixel converted the same way, drawn instead of the picture while HDR is on; the vertex
// colours of those draws (a tint, usually white) are left as they are.
static std::vector<std::pair<ImTextureData*, ImTextureData*>> pq_twins; // picture -> twin
static ImTextureData* TwinOf(ImTextureData* tex) {
    for (auto& [src, twin] : pq_twins) if (src == tex) return twin;
    return nullptr;
}
static void FillTwin(ImTextureData* src, ImTextureData* twin) {
    if (src->Pixels == nullptr || twin->Pixels == nullptr) return; // GetPixels() would assert
    const unsigned char* in = static_cast<const unsigned char*>(src->GetPixels());
    unsigned char* out = static_cast<unsigned char*>(twin->GetPixels());
    const size_t n = size_t(src->Width) * src->Height;
    for (size_t i = 0; i < n; ++i) {
        SrgbBytesToPq(in + i * 4, out + i * 4);
        out[i * 4 + 3] = in[i * 4 + 3];
    }
}
static void SyncPictureTwins() {
    ImVector<ImTextureData*>& all = ImGui::GetPlatformIO().Textures;
    const ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    const auto is_atlas = [&](ImTextureData* t) {
        for (ImTextureData* a : atlas->TexList) if (a == t) return true;
        return false;
    };
    const auto is_twin = [&](ImTextureData* t) {
        for (auto& p : pq_twins) if (p.second == t) return true;
        return false;
    };
    for (int i = 0; i < all.Size; ++i) {
        ImTextureData* src = all[i];
        // Status first and the pixel pointer itself: ImTextureData::GetPixels() asserts (ends the
        // game) on a texture whose pixels are gone, e.g. the loading artwork freed once loading ends
        // (2026-11-26 crash: Esc after loading, HDR on, "Pixels != NULL" at imgui.h:3591).
        if (!src || src->Status == ImTextureStatus_WantDestroy ||
            src->Status == ImTextureStatus_Destroyed || src->Pixels == nullptr || is_atlas(src) ||
            is_twin(src) || src->Format != ImTextureFormat_RGBA32)
            continue;
        ImTextureData* twin = TwinOf(src);
        if (!twin) {
            twin = IM_NEW(ImTextureData)();
            twin->Create(ImTextureFormat_RGBA32, src->Width, src->Height);
            FillTwin(src, twin);
            ImGui::RegisterUserTexture(twin);
            pq_twins.push_back({src, twin});
        } else if ((src->Status == ImTextureStatus_WantCreate || src->Status == ImTextureStatus_WantUpdates) &&
                   twin->Width == src->Width && twin->Height == src->Height) {
            // The picture changed this frame: the whole twin again.
            FillTwin(src, twin);
            if (twin->Status == ImTextureStatus_OK) {
                ImTextureRect r{0, 0, (unsigned short)twin->Width, (unsigned short)twin->Height};
                twin->Updates.push_back(r);
                twin->UpdateRect = r;
                twin->SetStatus(ImTextureStatus_WantUpdates);
            }
        }
    }
}
static void ConvertDrawDataToPq(ImDrawData* data) {
    if (!data) return;
    std::vector<unsigned char> keep;
    for (int n = 0; n < data->CmdListsCount; ++n) {
        ImDrawList* list = data->CmdLists[n];
        keep.assign(size_t(list->VtxBuffer.Size), 0);
        for (ImDrawCmd& cmd : list->CmdBuffer) {
            if (cmd.UserCallback || !cmd.TexRef._TexData) continue;
            ImTextureData* twin = TwinOf(cmd.TexRef._TexData);
            if (!twin || twin->Status == ImTextureStatus_Destroyed) continue;
            cmd.TexRef._TexData = twin; // the picture's HDR twin; its tint stays as it is
            for (unsigned int k = 0; k < cmd.ElemCount; ++k) {
                const unsigned int v = cmd.VtxOffset + list->IdxBuffer[int(cmd.IdxOffset + k)];
                if (v < keep.size()) keep[v] = 1;
            }
        }
        for (int i = 0; i < list->VtxBuffer.Size; ++i) {
            if (keep[size_t(i)]) continue;
            ImDrawVert& v = list->VtxBuffer[i];
            const ImU32 c = v.col;
            const unsigned char in[3] = {(unsigned char)((c >> IM_COL32_R_SHIFT) & 0xFF),
                                         (unsigned char)((c >> IM_COL32_G_SHIFT) & 0xFF),
                                         (unsigned char)((c >> IM_COL32_B_SHIFT) & 0xFF)};
            unsigned char out[3];
            SrgbBytesToPq(in, out);
            v.col = (ImU32(out[0]) << IM_COL32_R_SHIFT) | (ImU32(out[1]) << IM_COL32_G_SHIFT) |
                    (ImU32(out[2]) << IM_COL32_B_SHIFT) | (c & (0xFFu << IM_COL32_A_SHIFT));
        }
    }
}

static std::atomic<bool> present_is_game_frame{true};
void SetPresentIsGameFrame(bool game_frame) { present_is_game_frame.store(game_frame, std::memory_order_relaxed); }

void Render(vk::CommandBuffer cmdbuf, vk::ImageView view, vk::Extent2D extent) {
    const ContextScope context_scope;
    // Present interval for the FPS readout (measured also while nothing is drawn).
    const auto now = std::chrono::steady_clock::now();
    const float ms = std::chrono::duration<float, std::milli>(now - last_present).count();
    last_present = now;
    if (ms > 0.0f && ms < 1000.0f) {
        frame_ms_avg = frame_ms_avg == 0.0f ? ms : frame_ms_avg * 0.95f + ms * 0.05f;
    }
    // Benchmark panel: the interval between GAME frames. Renderer v2 presents a frame again while the game is slower than
    // the display (SetPresentIsGameFrame(false) then); the classic renderer never does, so there this is the present interval.
    static auto last_game_present = now;
    if (bench.state.load(std::memory_order_relaxed) == 1) {
        if (present_is_game_frame.load(std::memory_order_relaxed)) {
            const float game_ms = std::chrono::duration<float, std::milli>(now - last_game_present).count();
            last_game_present = now;
            if (game_ms > 0.0f && game_ms < 5000.0f) {
                BenchFrame(game_ms);
            }
        }
    } else {
        last_game_present = now;
    }
    ConfirmRestart();
#ifdef TLG_RENDERER_V2
    {
        // Start the wheel artwork preparation at boot (worker thread, no ImGui), not when the wheel first opens.
        IssPowerWheelStatus art_status{};runtime_power_wheel_status(&art_status);
        if(art_status.supported&&TlgSettings::Get().iss_power_switch_enabled)TlgPowerArt::Prepare();
    }
#endif
    if (!Visible()) {
        return;
    }
    std::scoped_lock lock{imgui_mutex};
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(float(extent.width), float(extent.height));
#ifdef TLG_RENDERER_V2
    io.MouseDrawCursor = false; // SDL owns the overlay pointer across focus/mode changes
#endif
    io.DeltaTime = ms > 0.0f && ms < 1000.0f ? ms / 1000.0f : 1.0f / 60.0f;
    // UI scale follows the display height (1080p = 1).
    const float scale = std::max(float(extent.height) / 1080.0f, 0.75f);
    if (std::abs(scale - base_scale) > 0.01f) {
        ImGuiStyle& style = ImGui::GetStyle();
        TlgOverlayScale::Apply(style,base_overlay_style,scale);
        base_scale = scale;
    }

    UpdateChoiceTextures();
    UpdateLoadingArtwork();
#ifdef TLG_RENDERER_V2
    {
        // Wheel artwork: prepared off the render thread once the Second Son Power Wheel is supported and enabled
        // (never in First Light or with the wheel off), registered one texture per frame (TlgPowerArt::Update).
        IssPowerWheelStatus art_status{};runtime_power_wheel_status(&art_status);
        if(art_status.supported&&TlgSettings::Get().iss_power_switch_enabled)TlgPowerArt::Update();
    }
    if((menu_open && TlgSettings::Get().menu_tab==6) || TlgTrophiesToastActive())TlgTrophiesUpdateTextures();
#endif
    ImGui_ImplVulkan_NewFrame();
    ImGui::NewFrame();
    if (loading) {
        LoadingScreen();
    }
    if (menu_open) {
        Menu();
        if (binds_open) BindingsWindow();
    } else {
        binds_capture = -1;
    }
    if (TlgSettings::Get().show_fps && !menu_open) {
        FpsCounter();
    }
    if (bench.state && !menu_open) {
        BenchPanel();
    }
    if (!loading && !menu_open) {
        HealthDisplay();
#ifdef TLG_RENDERER_V2
        PowerWheel();
#endif
    }
    if (background_total && !loading && !menu_open) {
        BackgroundLoading();
    }
    if (text_entry_active) {
        TextEntryBox();
    }
    if (!menu_open) {
        SaveDialogs();
    }
    if (NoticeActive() && !menu_open) {
        NoticeBox();
    }
    if (mouse_pad_on && !menu_open) {
        MousePadBox();
    }
#ifdef TLG_RENDERER_V2
    if (!loading) {
        TlgTrophiesToast(base_scale);   // trophy earned: icon + name, top right
    }
#endif
    // Pictures created or changed anywhere in this frame get their HDR twin before Render, which
    // lists the textures to upload (2026-11-20: syncing before NewFrame showed a new picture's
    // original colours for a frame first).
    const bool hdr_now = hdr_output.load(std::memory_order_relaxed);
    if (hdr_now) SyncPictureTwins();
    ImGui::Render();
    if (hdr_now) ConvertDrawDataToPq(ImGui::GetDrawData());

    const vk::RenderingAttachmentInfo attachment{
        .imageView = view,
        .imageLayout = vk::ImageLayout::eColorAttachmentOptimal,
        .loadOp = vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
    };
    cmdbuf.beginRendering(vk::RenderingInfo{
        .renderArea = {{0, 0}, extent},
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    });
    {
        // Font atlas uploads submit to the graphics queue themselves.
        std::scoped_lock submit_lock{Vulkan::Scheduler::submit_mutex};
        ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmdbuf);
    }
    cmdbuf.endRendering();
}

} // namespace TlgOverlay
