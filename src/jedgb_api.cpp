#include "jedgb_api.h"
#include "bus.hpp"
#include "cpu.hpp"
#include "ppu.hpp"
#include "apu.hpp"
#include "cartridge.hpp"
#include "touch_controls.hpp"

#include <memory>
#include <vector>
#include <algorithm>
#include <cstdio>

// Include tinyfiledialogs or native open file dialog library
#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
#include "tinyfiledialogs.h"
#endif

struct JedGBContext {
    std::shared_ptr<Cartridge> cartridge;
    Bus bus;
    CPU cpu;
    PPU ppu;
    APU apu;
    TouchControls touch;
    uint8_t touch_applied{0};

    JedGBContext() : cartridge(std::make_shared<Cartridge>()), cpu(bus), ppu(bus) {
        bus.insert_cartridge(cartridge);
        bus.connect_apu(&apu);
    }
};

JedGBContext* jedgb_create(void) {
    return new JedGBContext();
}

void jedgb_destroy(JedGBContext* ctx) {
    if (ctx) delete ctx;
}

// After a successful load: pick DMG/CGB mode and reset hardware state
static bool finish_load(JedGBContext* ctx, bool ok) {
    if (ok) {
        ctx->bus.on_cartridge_loaded();
        ctx->cpu.reset();   // uses CGB boot register values when the cart is CGB
        ctx->ppu.reset();
    }
    return ok;
}

bool jedgb_load_rom(JedGBContext* ctx, const char* rom_path) {
    if (!ctx || !rom_path) return false;
    return finish_load(ctx, ctx->cartridge->load_from_file(rom_path));
}

bool jedgb_load_rom_buffer(JedGBContext* ctx, const uint8_t* buffer, size_t size) {
    if (!ctx || !buffer) return false;
    return finish_load(ctx, ctx->cartridge->load_from_buffer(buffer, size));
}

bool jedgb_open_rom_picker_dialog(JedGBContext* ctx) {
    if (!ctx) return false;

#if defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
    const char* filter_patterns[2] = { "*.gb", "*.gbc" };
    const char* selection = tinyfd_openFileDialog(
        "Select Game Boy ROM",
        "",
        2,
        filter_patterns,
        "Game Boy ROM Files (*.gb, *.gbc)",
        0
    );

    if (selection) {
        return finish_load(ctx, ctx->cartridge->load_from_file(selection));
    }
#endif

    return false;
}

void jedgb_step_frame(JedGBContext* ctx) {
    if (!ctx) return;

    // Count in "single-speed half-cycles" so a frame is the same length of real time
    // in normal and double speed mode (CGB).
    constexpr int UNITS_PER_FRAME = 70224 * 2;
    int units = 0;

    while (units < UNITS_PER_FRAME) {
        int cycles = ctx->cpu.step();          // CPU cycles (T-cycles at current CPU speed)
        bool dbl = ctx->bus.is_double_speed();
        ctx->bus.tick(cycles);
        int ppu_apu_cycles = dbl ? cycles / 2 : cycles;   // PPU/APU clocks don't speed up
        ctx->ppu.tick(ppu_apu_cycles);
        ctx->apu.tick(ppu_apu_cycles);
        units += dbl ? cycles : cycles * 2;
    }
    ctx->apu.end_frame();   // push this frame's audio into the sample buffer
}

const uint32_t* jedgb_get_framebuffer(JedGBContext* ctx) {
    if (!ctx) return nullptr;
    return ctx->ppu.frame_buffer.data();
}

size_t jedgb_get_audio_samples(JedGBContext* ctx, int16_t* out_buffer, size_t max_samples) {
    if (!ctx || !out_buffer) return 0;

    const auto& samples = ctx->apu.get_sample_buffer();
    size_t count = std::min(samples.size(), max_samples);

    for (size_t i = 0; i < count; ++i) {
        out_buffer[i] = samples[i];
    }

    ctx->apu.clear_sample_buffer();
    return count;
}

void jedgb_set_button(JedGBContext* ctx, uint8_t button_bit, bool pressed) {
    if (!ctx) return;
    ctx->bus.set_button_state(button_bit, pressed);
}

// ---------------------------------------------------------------------------
// Touch controls
// ---------------------------------------------------------------------------
static void sync_touch(JedGBContext* ctx) {
    uint8_t now = ctx->touch.mask();
    uint8_t diff = now ^ ctx->touch_applied;
    for (int bit = 0; bit < 8; ++bit) {
        if (diff & (1 << bit)) ctx->bus.set_button_state(static_cast<uint8_t>(bit), (now >> bit) & 1);
    }
    ctx->touch_applied = now;
}

void jedgb_touch_set_view(JedGBContext* ctx, float width, float height,
                          float safe_left, float safe_top, float safe_right, float safe_bottom) {
    if (!ctx) return;
    ctx->touch.set_view(width, height, safe_left, safe_top, safe_right, safe_bottom);
    sync_touch(ctx);
}

void jedgb_touch_event(JedGBContext* ctx, int64_t finger_id, float x, float y, int phase) {
    if (!ctx) return;
    ctx->touch.touch(finger_id, x, y, phase);
    sync_touch(ctx);
}

void jedgb_touch_release_all(JedGBContext* ctx) {
    if (!ctx) return;
    ctx->touch.release_all();
    sync_touch(ctx);
}

size_t jedgb_touch_get_controls(JedGBContext* ctx, JedGBTouchControl* out, size_t max_controls) {
    if (!ctx || !out) return 0;
    size_t n = std::min<size_t>(max_controls, TouchControls::KIND_COUNT);
    for (size_t i = 0; i < n; ++i) {
        TouchRect r = ctx->touch.bounds(static_cast<int>(i));
        out[i].kind = static_cast<int>(i);
        out[i].x = r.x; out[i].y = r.y; out[i].w = r.w; out[i].h = r.h;
        out[i].pressed = ctx->touch.pressed(static_cast<int>(i));
        out[i].dpad_mask = (i == TouchControls::DPAD) ? (ctx->touch.mask() & 0x0F) : 0;
    }
    return n;
}

void jedgb_touch_get_game_rect(JedGBContext* ctx, float* x, float* y, float* w, float* h) {
    if (!ctx) return;
    const TouchRect& r = ctx->touch.game_rect();
    if (x) *x = r.x;
    if (y) *y = r.y;
    if (w) *w = r.w;
    if (h) *h = r.h;
}

int jedgb_debug_status(JedGBContext* ctx, char* out, size_t out_size) {
    if (!ctx || !out || out_size == 0) return 0;
    return snprintf(out, out_size,
        "\"%s\" type=%02X cgb=%d dbl=%d | PC=%04X SP=%04X A=%02X IME=%d HALT=%d | LCDC=%02X STAT=%02X LY=%02X IE=%02X IF=%02X",
        ctx->cartridge->get_title().c_str(), ctx->cartridge->get_type(),
        ctx->bus.is_cgb() ? 1 : 0, ctx->bus.is_double_speed() ? 1 : 0,
        ctx->cpu.pc, ctx->cpu.sp, ctx->cpu.a, ctx->cpu.ime ? 1 : 0, ctx->cpu.halt_mode ? 1 : 0,
        ctx->bus.read(0xFF40), ctx->bus.read(0xFF41), ctx->bus.read(0xFF44),
        ctx->bus.read(0xFFFF), ctx->bus.read(0xFF0F));
}