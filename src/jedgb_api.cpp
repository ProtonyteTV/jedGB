#include "jedgb_api.h"
#include "rewind.hpp"
#include "bus.hpp"
#include "cpu.hpp"
#include "ppu.hpp"
#include "apu.hpp"
#include "cartridge.hpp"
#include "touch_controls.hpp"

#include "state.hpp"

#include <memory>
#include <vector>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

// Include tinyfiledialogs or native open file dialog library
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
// Phones have no tinyfiledialogs; their apps use the system document picker (see mobile.hpp)
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define JEDGB_NATIVE_DIALOG 0
#elif defined(_WIN32) || defined(__APPLE__) || defined(__linux__)
#define JEDGB_NATIVE_DIALOG 1
#include "tinyfiledialogs.h"
#else
#define JEDGB_NATIVE_DIALOG 0
#endif

struct JedGBContext {
    std::shared_ptr<Cartridge> cartridge;
    Bus bus;
    CPU cpu;
    PPU ppu;
    APU apu;
    TouchControls touch;
    uint8_t touch_applied{0};
    float host_tilt_right{0}, host_tilt_up{0};   // from jedgb_set_tilt
    float audio_gain{1.0f};
    JedGBContext* link_peer{nullptr};
    RewindBuffer rewind;
    int rewind_seconds{0};              // 0 = off
    int rewind_wait{0};                 // frames until the next snapshot
    int units{0};                       // time passed in single-speed half-cycles
    bool sgb_speed{false};

    double clock_rate() const {         // NTSC SGB1 takes its clock from the SNES
        return sgb_speed && bus.sgb_active() ? 4295454.0 : APU::CLOCK_RATE;
    }

    // Runs the rest of the machine for `cycles` CPU cycles
    void advance(int cycles) {
        const bool dbl = bus.is_double_speed();
        bus.tick(cycles);
        const int ppu_apu_cycles = dbl ? cycles / 2 : cycles;   // PPU/APU clocks don't speed up
        ppu.tick(ppu_apu_cycles);
        apu.tick(ppu_apu_cycles);
        units += dbl ? cycles : cycles * 2;
    }
    std::array<uint32_t, 160 * 144> sgb_frame{};
    std::vector<uint32_t> sgb_border_frame = std::vector<uint32_t>(256 * 224);

    JedGBContext() : cartridge(std::make_shared<Cartridge>()), cpu(bus), ppu(bus) {
        bus.insert_cartridge(cartridge);
        bus.connect_apu(&apu);
        cpu.on_cycle = [this](int cycles) { advance(cycles); };
    }
};

JedGBContext* jedgb_create(void) {
    return new JedGBContext();
}

void jedgb_destroy(JedGBContext* ctx) {
    if (!ctx) return;
    jedgb_link_disconnect(ctx);
    delete ctx;
}

// After a successful load: pick DMG/CGB mode and reset hardware state
static void sync_tilt_stick(JedGBContext* ctx);
static void rewind_capture(JedGBContext* ctx);

static bool finish_load(JedGBContext* ctx, bool ok) {
    if (ok) {
        ctx->bus.on_cartridge_loaded();
        ctx->cpu.reset();   // uses CGB boot register values when the cart is CGB
        ctx->ppu.reset();
        ctx->apu.set_master_gain(64.0f * ctx->audio_gain);   // APU::reset restored its default gain
        sync_tilt_stick(ctx);
        ctx->rewind.clear();            // history belongs to the previous game or session
        ctx->rewind_wait = 0;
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

bool jedgb_load_rom_buffer_with_save(JedGBContext* ctx, const uint8_t* buffer, size_t size, const char* save_path) {
    if (!ctx || !buffer) return false;
    return finish_load(ctx, ctx->cartridge->load_from_buffer(buffer, size, save_path ? save_path : ""));
}

void jedgb_set_camera_image(JedGBContext* ctx, const uint8_t* gray, int width, int height) {
    if (ctx) ctx->cartridge->set_camera_image(gray, width, height);
}

void jedgb_set_save_format(JedGBContext* ctx, int format) {
    if (ctx) ctx->cartridge->set_save_format(format == JEDGB_SAVE_SAMEBOY ? Cartridge::SaveFormat::SameBoy
                                                                         : Cartridge::SaveFormat::MGBA);
}

// A finger on the touch stick overrides the host's own tilt input
static void apply_tilt(JedGBContext* ctx) {
    const bool held = ctx->touch.tilt_held();
    ctx->cartridge->set_tilt(held ? ctx->touch.tilt_right() : ctx->host_tilt_right,
                             held ? ctx->touch.tilt_up() : ctx->host_tilt_up);
}

// The stick is only there for cartridges with an accelerometer (MBC7)
static void sync_tilt_stick(JedGBContext* ctx) {
    ctx->touch.enable_tilt(ctx->cartridge->is_loaded() && ctx->cartridge->get_type() == 0x22);
    apply_tilt(ctx);
}

void jedgb_set_tilt(JedGBContext* ctx, float right, float up) {
    if (!ctx) return;
    ctx->host_tilt_right = right;
    ctx->host_tilt_up = up;
    apply_tilt(ctx);
}

bool jedgb_open_rom_picker_dialog(JedGBContext* ctx) {
    if (!ctx) return false;

#if JEDGB_NATIVE_DIALOG
    const char* filter_patterns[3] = { "*.gb", "*.gbc", "*.sgb" };
    const char* selection = tinyfd_openFileDialog(
        "Select Game Boy ROM",
        "",
        3,
        filter_patterns,
        "Game Boy ROM Files (*.gb, *.gbc, *.sgb)",
        0
    );

    if (selection) {
        return finish_load(ctx, ctx->cartridge->load_from_file(selection));
    }
#endif

    return false;
}

// Advances the machine by one CPU instruction, or one M-cycle while VRAM DMA holds the CPU.
// Returns the time taken in single-speed half-cycles.
static int step_machine(JedGBContext* ctx) {
    ctx->units = 0;
    const int stall = ctx->bus.take_dma_stall(4);
    if (stall) ctx->advance(stall);
    else ctx->cpu.step();               // advances the machine as it goes
    return ctx->units;
}

static void run_one_frame(JedGBContext* ctx) {
    // Count in "single-speed half-cycles" so a frame is the same length of real time
    // in normal and double speed mode (CGB).
    constexpr int UNITS_PER_FRAME = 70224 * 2;
    int units = 0;

    while (units < UNITS_PER_FRAME) units += step_machine(ctx);
    ctx->apu.end_frame();   // push this frame's audio into the sample buffer
}

void jedgb_step_frame(JedGBContext* ctx) {
    if (!ctx) return;
    ctx->apu.set_clock_rate(ctx->clock_rate());
    run_one_frame(ctx);
    rewind_capture(ctx);
}

// ---------------------------------------------------------------------------
// Serial port / link cable
// ---------------------------------------------------------------------------
void jedgb_set_serial_callback(JedGBContext* ctx, JedGBSerialCallback cb, void* user) {
    if (ctx) ctx->bus.set_serial_callback(cb, user);
}
int  jedgb_serial_receive(JedGBContext* ctx, uint8_t byte) { return ctx ? ctx->bus.serial_receive(byte) : -1; }
void jedgb_set_serial_console_output(JedGBContext* ctx, bool on) { if (ctx) ctx->bus.set_serial_console(on); }

static int link_callback(void* user, uint8_t sent) {
    JedGBContext* self = static_cast<JedGBContext*>(user);
    return self->link_peer ? self->link_peer->bus.serial_receive(sent) : -1;
}

void jedgb_link_disconnect(JedGBContext* ctx) {
    if (!ctx) return;
    JedGBContext* peer = ctx->link_peer;
    ctx->link_peer = nullptr;
    ctx->bus.set_serial_callback(nullptr, nullptr);
    if (peer && peer->link_peer == ctx) {
        peer->link_peer = nullptr;
        peer->bus.set_serial_callback(nullptr, nullptr);
    }
}

bool jedgb_link_connect(JedGBContext* a, JedGBContext* b) {
    if (!a || !b || a == b) return false;
    jedgb_link_disconnect(a);
    jedgb_link_disconnect(b);
    a->link_peer = b; b->link_peer = a;
    a->bus.set_serial_callback(link_callback, a);
    b->bus.set_serial_callback(link_callback, b);
    return true;
}

void jedgb_link_step_frame(JedGBContext* a, JedGBContext* b) {
    if (!a) { jedgb_step_frame(b); return; }
    if (!b) { jedgb_step_frame(a); return; }
    constexpr int UNITS_PER_FRAME = 70224 * 2;
    int ua = 0, ub = 0;
    while (ua < UNITS_PER_FRAME || ub < UNITS_PER_FRAME) {
        if (ua < UNITS_PER_FRAME && (ua <= ub || ub >= UNITS_PER_FRAME)) ua += step_machine(a);
        else ub += step_machine(b);
    }
    a->apu.end_frame();
    b->apu.end_frame();
}

// ---------------------------------------------------------------------------
// Boot ROM
// ---------------------------------------------------------------------------
bool jedgb_load_boot_rom_buffer(JedGBContext* ctx, const uint8_t* data, size_t size) {
    return ctx && ctx->bus.set_boot_rom(data, size);
}

bool jedgb_load_boot_rom(JedGBContext* ctx, const char* path) {
    if (!ctx || !path) return false;
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize n = f.tellg();
    if (n <= 0 || n > 4096) return false;
    std::vector<uint8_t> buf(static_cast<size_t>(n));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(buf.data()), n)) return false;
    return ctx->bus.set_boot_rom(buf.data(), buf.size());
}

void jedgb_clear_boot_rom(JedGBContext* ctx) { if (ctx) ctx->bus.clear_boot_rom(); }
bool jedgb_boot_rom_active(JedGBContext* ctx) { return ctx && ctx->bus.boot_rom_active(); }

// ---------------------------------------------------------------------------
// Super Game Boy
// ---------------------------------------------------------------------------
void jedgb_set_sgb_speed(JedGBContext* ctx, bool on) { if (ctx) ctx->sgb_speed = on; }
double jedgb_get_frame_seconds(JedGBContext* ctx) {
    return 70224.0 / (ctx ? ctx->clock_rate() : APU::CLOCK_RATE);
}
void jedgb_set_sgb_enabled(JedGBContext* ctx, bool on) { if (ctx) ctx->bus.set_sgb_enabled(on); }
bool jedgb_get_sgb_enabled(JedGBContext* ctx) { return ctx && ctx->bus.sgb_enabled(); }
bool jedgb_is_sgb_active(JedGBContext* ctx) { return ctx && ctx->bus.sgb_active(); }
bool jedgb_sgb_border_available(JedGBContext* ctx) { return ctx && ctx->bus.sgb_active() && ctx->bus.sgb().border_valid(); }

const uint32_t* jedgb_get_sgb_border_framebuffer(JedGBContext* ctx, int* width, int* height) {
    if (width) *width = 256;
    if (height) *height = 224;
    if (!ctx || !ctx->bus.sgb_active()) return nullptr;
    const uint32_t* game = jedgb_get_framebuffer(ctx);
    ctx->bus.sgb().compose_border(game, ctx->sgb_border_frame.data());
    return ctx->sgb_border_frame.data();
}

const uint32_t* jedgb_get_framebuffer(JedGBContext* ctx) {
    if (!ctx) return nullptr;
    if (ctx->bus.sgb_active()) {
        ctx->bus.sgb().colorize(ctx->ppu.shade_buffer.data(), ctx->sgb_frame.data());
        // A palette picked by hand wins, except while the game has masked the screen
        if (ctx->ppu.dmg_palette() < 0 || ctx->bus.sgb().masked()) return ctx->sgb_frame.data();
    }
    return ctx->ppu.frame_buffer.data();
}

size_t jedgb_get_audio_samples(JedGBContext* ctx, int16_t* out_buffer, size_t max_samples) {
    if (!ctx || !out_buffer) return 0;

    const auto& samples = ctx->apu.get_sample_buffer();
    size_t count = std::min(samples.size(), max_samples);

    for (size_t i = 0; i < count; ++i) {
        out_buffer[i] = samples[i];
    }
    ctx->cartridge->mix_tone(out_buffer, count / 2, ctx->apu.sample_rate(), ctx->audio_gain);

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
    apply_tilt(ctx);
}

void jedgb_touch_set_view(JedGBContext* ctx, float width, float height,
                          float safe_left, float safe_top, float safe_right, float safe_bottom) {
    if (!ctx) return;
    ctx->touch.set_view(width, height, safe_left, safe_top, safe_right, safe_bottom);
    sync_touch(ctx);
}

void jedgb_touch_event(JedGBContext* ctx, int64_t finger_id, float x, float y, int phase) {
    if (!ctx) return;
    sync_tilt_stick(ctx);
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
    sync_tilt_stick(ctx);
    size_t n = 0;
    for (size_t i = 0; i < TouchControls::KIND_COUNT && n < max_controls; ++i) {
        if (i == TouchControls::TILT && !ctx->touch.tilt_enabled()) continue;
        if (i == TouchControls::REWIND && !ctx->touch.rewind_enabled()) continue;
        TouchRect r = ctx->touch.bounds(static_cast<int>(i));
        out[n].kind = static_cast<int>(i);
        out[n].x = r.x; out[n].y = r.y; out[n].w = r.w; out[n].h = r.h;
        out[n].pressed = ctx->touch.pressed(static_cast<int>(i));
        out[n].dpad_mask = (i == TouchControls::DPAD) ? (ctx->touch.mask() & 0x0F) : 0;
        ++n;
    }
    return n;
}

void jedgb_touch_get_tilt(JedGBContext* ctx, float* right, float* up) {
    if (right) *right = ctx ? ctx->touch.tilt_right() : 0.0f;
    if (up) *up = ctx ? ctx->touch.tilt_up() : 0.0f;
}

void jedgb_touch_get_game_rect(JedGBContext* ctx, float* x, float* y, float* w, float* h) {
    if (!ctx) return;
    const TouchRect& r = ctx->touch.game_rect();
    if (x) *x = r.x;
    if (y) *y = r.y;
    if (w) *w = r.w;
    if (h) *h = r.h;
}

// ---------------------------------------------------------------------------
// Save states
//   file = "JGBS" | u32 version | u32 rom hash | u32 payload size | u32 payload FNV-1a | payload
// ---------------------------------------------------------------------------
static constexpr uint32_t STATE_VERSION = 3;   // 1 = original; 2 adds serial port, boot ROM and Super Game Boy state; 3 CGB compatibility mode
static constexpr size_t   STATE_HEADER  = 20;
static constexpr uint32_t STATE_END     = 0x444E4547; // sentinel written after the payload data

static void serialize_all(JedGBContext* ctx, StateStream& s) {
    CPU& c = ctx->cpu;                        // all CPU state is public
    s.pod(c.a); s.pod(c.f); s.pod(c.b); s.pod(c.c);
    s.pod(c.d); s.pod(c.e); s.pod(c.h); s.pod(c.l);
    s.pod(c.sp); s.pod(c.pc);
    s.boolean(c.ime); s.boolean(c.halt_mode); s.boolean(c.enabling_ime); s.boolean(c.halt_bug);

    ctx->bus.serialize(s);
    if (!s.saving()) ctx->bus.restore_cpu_halted(c.halt_mode);
    ctx->cartridge->serialize(s);
    ctx->ppu.serialize(s);
    ctx->apu.serialize(s);

    uint32_t end = STATE_END;
    s.pod(end);
    if (!s.saving() && end != STATE_END) s.fail();
}

bool jedgb_save_state(JedGBContext* ctx, const char* path) {
    if (!ctx || !path || !ctx->cartridge->is_loaded()) return false;

    // Finish any DMA stall first, so it doesn't need a place in the save file
    while (int n = ctx->bus.take_dma_stall(4)) {
        ctx->bus.tick(n);
        int m = ctx->bus.is_double_speed() ? n / 2 : n;
        ctx->ppu.tick(m);
        ctx->apu.tick(m);
    }
    ctx->apu.end_frame();                     // states are always taken on a clean frame boundary
    StateStream payload;
    payload.set_version(static_cast<int>(STATE_VERSION));
    serialize_all(ctx, payload);

    uint8_t hdr[STATE_HEADER] = {'J', 'G', 'B', 'S'};
    const uint32_t ver = STATE_VERSION, rom = ctx->cartridge->get_rom_hash();
    const uint32_t size = static_cast<uint32_t>(payload.data().size());
    const uint32_t sum = fnv1a(payload.data().data(), payload.data().size());
    std::memcpy(hdr + 4, &ver, 4);
    std::memcpy(hdr + 8, &rom, 4);
    std::memcpy(hdr + 12, &size, 4);
    std::memcpy(hdr + 16, &sum, 4);

    const std::string tmp = std::string(path) + ".tmp";     // write-then-rename so a crash can't leave a half file
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
        f.write(reinterpret_cast<const char*>(payload.data().data()), payload.data().size());
        if (!f) { f.close(); std::remove(tmp.c_str()); return false; }
    }
    backup_file(path);                        // the state being overwritten stays as <name>.bak
    if (!replace_file(tmp, path)) { std::remove(tmp.c_str()); return false; }   // the old state stays
    return true;
}

bool jedgb_load_state(JedGBContext* ctx, const char* path) {
    if (!ctx || !path || !ctx->cartridge->is_loaded()) return false;

    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return false;
    const std::streamsize total = f.tellg();
    if (total < static_cast<std::streamsize>(STATE_HEADER) || total > (64 << 20)) return false;
    f.seekg(0);
    std::vector<uint8_t> file(static_cast<size_t>(total));
    if (!f.read(reinterpret_cast<char*>(file.data()), total)) return false;

    uint32_t ver, rom, size, sum;
    std::memcpy(&ver, &file[4], 4); std::memcpy(&rom, &file[8], 4);
    std::memcpy(&size, &file[12], 4); std::memcpy(&sum, &file[16], 4);
    if (std::memcmp(file.data(), "JGBS", 4) != 0 || (ver < 1 || ver > STATE_VERSION)) return false;
    if (rom != ctx->cartridge->get_rom_hash()) return false;                 // different game
    if (size != file.size() - STATE_HEADER) return false;
    if (fnv1a(file.data() + STATE_HEADER, size) != sum) return false;        // damaged

    // Keep a copy of the running state so a failed load can't leave a half-restored machine
    ctx->apu.end_frame();
    StateStream backup;
    backup.set_version(static_cast<int>(STATE_VERSION));
    serialize_all(ctx, backup);

    StateStream in(file.data() + STATE_HEADER, size);
    in.set_version(static_cast<int>(ver));      // older files simply lack the newer blocks
    serialize_all(ctx, in);
    if (!in.ok() || in.remaining() != 0) {
        StateStream undo(backup.data().data(), backup.data().size());
        undo.set_version(static_cast<int>(STATE_VERSION));
        serialize_all(ctx, undo);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Rewind: a snapshot every few frames, kept in memory
// ---------------------------------------------------------------------------
static constexpr int    REWIND_INTERVAL  = 4;              // frames between snapshots
static constexpr size_t REWIND_MAX_BYTES = 64u << 20;

static void rewind_capture(JedGBContext* ctx) {
    if (ctx->rewind_seconds <= 0 || ctx->link_peer || !ctx->cartridge->is_loaded()) return;
    if (ctx->rewind_wait > 0) { --ctx->rewind_wait; return; }
    if (ctx->bus.dma_busy()) return;                       // try again next frame; don't disturb the machine
    StateStream s;
    s.set_version(static_cast<int>(STATE_VERSION));
    s.set_compact(true);
    serialize_all(ctx, s);
    ctx->rewind.push(s.data());
    ctx->rewind_wait = REWIND_INTERVAL - 1;
}

void jedgb_set_rewind(JedGBContext* ctx, int seconds) {
    if (!ctx) return;
    ctx->rewind_seconds = seconds > 0 ? (seconds < 600 ? seconds : 600) : 0;
    ctx->rewind.set_limits(static_cast<size_t>(ctx->rewind_seconds) * 60 / REWIND_INTERVAL, REWIND_MAX_BYTES);
    if (!ctx->rewind_seconds) ctx->rewind.clear();
    ctx->touch.enable_rewind(ctx->rewind_seconds > 0);
}

float jedgb_rewind_available(JedGBContext* ctx) {
    return ctx ? static_cast<float>(ctx->rewind.steps() * REWIND_INTERVAL) / 59.7275f : 0.0f;
}

bool jedgb_rewind_step(JedGBContext* ctx) {
    if (!ctx || ctx->link_peer || !ctx->rewind.step_back()) return false;
    const std::vector<uint8_t>& snap = ctx->rewind.newest();
    StateStream in(snap.data(), snap.size());
    in.set_version(static_cast<int>(STATE_VERSION));
    in.set_compact(true);
    ctx->apu.end_frame();
    serialize_all(ctx, in);
    run_one_frame(ctx);                                    // draw the picture for that moment
    static int16_t discard[4096];
    while (jedgb_get_audio_samples(ctx, discard, 4096) > 0) {}
    ctx->rewind_wait = REWIND_INTERVAL - 1;
    return true;
}

bool jedgb_touch_rewind_held(JedGBContext* ctx) { return ctx && ctx->touch.rewind_held(); }

// ---------------------------------------------------------------------------
// Info / options
// ---------------------------------------------------------------------------
const char* jedgb_get_rom_path(JedGBContext* ctx) { return ctx ? ctx->cartridge->get_rom_path().c_str() : ""; }
const char* jedgb_get_title(JedGBContext* ctx)    { return ctx ? ctx->cartridge->get_title().c_str() : ""; }
bool jedgb_is_cgb(JedGBContext* ctx)              { return ctx && ctx->bus.is_cgb(); }

bool jedgb_reset(JedGBContext* ctx) {
    if (!ctx || !ctx->cartridge->is_loaded()) return false;
    const std::string path = ctx->cartridge->get_rom_path();
    if (path.empty())                               // loaded from memory: restart from the copy we already hold
        return finish_load(ctx, ctx->cartridge->reset_in_memory());
    return jedgb_load_rom(ctx, path.c_str());       // flushes the old save, reloads ROM + save, resets hardware
}

void jedgb_flush_save(JedGBContext* ctx) {
    if (ctx) ctx->cartridge->flush_save();
}

int         jedgb_get_dmg_palette_count(void)               { return PPU::dmg_palette_count(); }
const char* jedgb_get_dmg_palette_name(int index)           { return PPU::dmg_palette_name(index); }
void        jedgb_set_dmg_palette(JedGBContext* ctx, int i) { if (ctx) ctx->ppu.set_dmg_palette(i); }
int         jedgb_get_dmg_palette(JedGBContext* ctx)        { return ctx ? ctx->ppu.dmg_palette() : 0; }
void        jedgb_set_cgb_color_correction(JedGBContext* ctx, bool on) { if (ctx) ctx->bus.set_color_correction(on); }
bool        jedgb_get_cgb_color_correction(JedGBContext* ctx) { return ctx && ctx->bus.color_correction(); }

void jedgb_set_audio_gain(JedGBContext* ctx, float gain) {
    if (!ctx) return;
    ctx->audio_gain = std::max(0.0f, std::min(4.0f, gain));
    ctx->apu.set_master_gain(64.0f * ctx->audio_gain);
}
float jedgb_get_audio_gain(JedGBContext* ctx) { return ctx ? ctx->audio_gain : 1.0f; }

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