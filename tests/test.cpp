// Headless tests for serial / boot ROM / SGB. Includes the API source to reach JedGBContext internals.
#include <fstream>
#include <iterator>
#include <vector>
#include <ctime>
#define private public     // the save-format tests look inside the cartridge
#include "../src/jedgb_api.cpp"
#undef private
#include <cstdio>
#include <cstdlib>
#include <functional>

static int g_fail = 0, g_pass = 0;
#define CHECK(c) do { if (c) ++g_pass; else { ++g_fail; std::printf("  FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define CHECKEQ(a, b) do { long long _a=(a), _b=(b); if (_a==_b) ++g_pass; else { ++g_fail; std::printf("  FAIL line %d: %s == %s  (%lld vs %lld)\n", __LINE__, #a, #b, _a, _b); } } while (0)

using Rom = std::vector<uint8_t>;

static Rom make_rom(std::vector<uint8_t> code, uint8_t cgb = 0, bool sgb = false) {
    Rom r(0x8000, 0x00);
    r[0x100] = 0x00; r[0x101] = 0xC3; r[0x102] = 0x50; r[0x103] = 0x01;     // NOP; JP 0150
    r[0x143] = cgb;
    if (sgb) { r[0x146] = 0x03; r[0x14B] = 0x33; }
    for (size_t i = 0; i < code.size(); ++i) r[0x150 + i] = code[i];
    return r;
}
static const std::vector<uint8_t> SPIN = {0x18, 0xFE};   // JR -2

// Steps the machine by instructions, returning single-speed "units" like jedgb_step_frame does
static void run_frames(JedGBContext* c, int n) { for (int i = 0; i < n; ++i) jedgb_step_frame(c); }
static JedGBContext* load(const Rom& r) {
    JedGBContext* c = jedgb_create();
    jedgb_set_serial_console_output(c, false);
    if (!jedgb_load_rom_buffer(c, r.data(), r.size())) { std::printf("load failed\n"); std::exit(1); }
    return c;
}
static uint8_t rd(JedGBContext* c, uint16_t a) { return c->bus.read(a); }

// ------------------------------------------------------------------ serial
static std::vector<uint8_t> serial_prog(uint8_t out, uint8_t sc) {
    return {0x31, 0xFE, 0xFF,            // LD SP,FFFE
            0x3E, out, 0xE0, 0x01,       // LD A,out ; LDH (01),A
            0x3E, sc,  0xE0, 0x02,       // LD A,sc  ; LDH (02),A
            0xF0, 0x02, 0xCB, 0x7F, 0x20, 0xFA,   // poll: LDH A,(02); BIT 7,A; JR NZ,poll
            0xF0, 0x01, 0xEA, 0x00, 0xC0,         // LDH A,(01); LD (C000),A
            0x18, 0xFE};
}

static void test_serial() {
    std::printf("serial\n");
    // 1. No cable: internal clock transfer finishes by itself, SB reads 0xFF, interrupt flag set
    {
        auto* c = load(make_rom(serial_prog(0x42, 0x81)));
        // measure how long the transfer takes: step until SC bit 7 clears
        long cycles = 0; bool started = false;
        for (int i = 0; i < 200000; ++i) {
            int n = c->cpu.step();
            uint8_t sc = rd(c, 0xFF02);
            if (!started && (sc & 0x80)) started = true;
            if (started) { cycles += n; if (!(sc & 0x80)) break; }
        }
        std::printf("  transfer took %ld cycles\n", cycles);
        CHECK(cycles >= 3584 && cycles <= 4096 + 32);          // 8 bits x 512, first edge anywhere in a period
        CHECK(rd(c, 0xFF0F) & 0x08);
        run_frames(c, 1);
        CHECKEQ(rd(c, 0xC000), 0xFF);
        CHECKEQ(rd(c, 0xFF02), 0x7F);                          // DMG: unused bits read 1, bit 7 cleared, clock bit kept
        jedgb_destroy(c);
    }
    // 2. Two linked consoles, master/slave, bytes swap
    {
        auto* m = load(make_rom(serial_prog(0x42, 0x81)));
        auto* s = load(make_rom(serial_prog(0x99, 0x80)));
        CHECK(jedgb_link_connect(m, s));
        for (int i = 0; i < 3; ++i) jedgb_link_step_frame(m, s);
        CHECKEQ(rd(m, 0xC000), 0x99);
        CHECKEQ(rd(s, 0xC000), 0x42);
        CHECK(rd(s, 0xFF0F) & 0x08);
        jedgb_destroy(m); jedgb_destroy(s);   // destroy must disconnect cleanly
    }
    // 3. Slave never clocked: waits forever (SC bit 7 stays set), no interrupt
    {
        auto* s = load(make_rom(serial_prog(0x99, 0x80)));
        run_frames(s, 5);
        CHECK(rd(s, 0xFF02) & 0x80);
        CHECK(!(rd(s, 0xFF0F) & 0x08));
        CHECKEQ(jedgb_serial_receive(s, 0x11), 0x99);          // host plays the master
        CHECK(!(rd(s, 0xFF02) & 0x80));
        CHECKEQ(rd(s, 0xFF01), 0x11);
        CHECKEQ(jedgb_serial_receive(s, 0x22), -1);            // no longer waiting
        jedgb_destroy(s);
    }
    // 4. Master with nobody on the other end reads 0xFF; callback path
    {
        auto* m = load(make_rom(serial_prog(0x42, 0x81)));
        static int seen = -1;
        jedgb_set_serial_callback(m, [](void*, uint8_t sent) -> int { seen = sent; return 0x5A; }, nullptr);
        run_frames(m, 2);
        CHECKEQ(seen, 0x42);
        CHECKEQ(rd(m, 0xC000), 0x5A);
        jedgb_destroy(m);
    }
    // 5. CGB fast clock: 8 bits x 16 cycles
    {
        auto* c = load(make_rom(serial_prog(0x42, 0x83), 0x80));
        long cycles = 0; bool started = false;
        for (int i = 0; i < 200000; ++i) {
            int n = c->cpu.step();
            uint8_t sc = rd(c, 0xFF02);
            if (!started && (sc & 0x80)) started = true;
            if (started) { cycles += n; if (!(sc & 0x80)) break; }
        }
        std::printf("  fast transfer took %ld cycles\n", cycles);
        CHECK(cycles >= 112 && cycles <= 128 + 32);
        CHECKEQ(rd(c, 0xFF02) & 0x7C, 0x7C);                   // CGB: bits 2-6 read 1
        jedgb_destroy(c);
    }
    // 6. Save state in the middle of a transfer keeps going
    {
        auto* c = load(make_rom(serial_prog(0x42, 0x81)));
        for (int i = 0; i < 40; ++i) { int n = c->cpu.step(); if (rd(c, 0xFF02) & 0x80) break; }
        CHECK(rd(c, 0xFF02) & 0x80);
        CHECK(jedgb_save_state(c, "ser.state"));
        jedgb_destroy(c);
        c = load(make_rom(serial_prog(0x42, 0x81)));
        CHECK(jedgb_load_state(c, "ser.state"));
        CHECK(rd(c, 0xFF02) & 0x80);
        run_frames(c, 1);
        CHECK(!(rd(c, 0xFF02) & 0x80));
        CHECKEQ(rd(c, 0xC000), 0xFF);
        jedgb_destroy(c);
    }
}

// ------------------------------------------------------------------ boot ROM
static void test_boot() {
    std::printf("boot rom\n");
    // DMG boot: LD SP,FFFE; LD A,5A; LD (C100),A; JP 00FC;  ...  00FC: LD A,01; LDH (50),A
    std::vector<uint8_t> dmg(256, 0xFF);
    uint8_t b0[] = {0x31, 0xFE, 0xFF, 0x3E, 0x5A, 0xEA, 0x00, 0xC1, 0xC3, 0xFC, 0x00};
    std::copy(b0, b0 + sizeof(b0), dmg.begin());
    dmg[0xFC] = 0x3E; dmg[0xFD] = 0x01; dmg[0xFE] = 0xE0; dmg[0xFF] = 0x50;

    Rom cart = make_rom({0x3E, 0x77, 0xEA, 0x01, 0xC1, 0x18, 0xFE});     // game: marker 77 at C101
    cart[0x00] = 0xAA; cart[0x01] = 0xBB;                                // what the cart shows at 0000

    auto* c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    CHECK(!jedgb_load_boot_rom_buffer(c, dmg.data(), 100));              // wrong size rejected
    CHECK(jedgb_load_boot_rom_buffer(c, dmg.data(), dmg.size()));
    CHECK(jedgb_load_rom_buffer(c, cart.data(), cart.size()));
    CHECK(jedgb_boot_rom_active(c));
    CHECKEQ(c->cpu.pc, 0x0000);
    CHECKEQ(rd(c, 0xFF40) & 0x80, 0);                                    // LCD starts off
    CHECKEQ(rd(c, 0x0000), 0x31);                                        // boot ROM visible
    CHECKEQ(rd(c, 0x0100), 0x00);                                        // header area is the cartridge's
    bool reached = false;
    for (int i = 0; i < 100 && !reached; ++i) { int n = c->cpu.step(); if (c->cpu.pc == 0x0100) reached = true; }
    CHECK(reached);
    CHECK(!jedgb_boot_rom_active(c));
    CHECKEQ(rd(c, 0xC100), 0x5A);
    CHECKEQ(rd(c, 0x0000), 0xAA);                                        // cartridge back at 0000
    run_frames(c, 1);
    CHECKEQ(rd(c, 0xC101), 0x77);                                        // game ran after the boot ROM
    // can't be switched back on
    c->bus.write(0xFF50, 0x00);
    CHECKEQ(rd(c, 0x0000), 0xAA);
    // reset runs the boot ROM again (reset needs a path, so reload from buffer instead)
    CHECK(jedgb_load_rom_buffer(c, cart.data(), cart.size()));
    CHECK(jedgb_boot_rom_active(c)); CHECKEQ(c->cpu.pc, 0);
    // state saved during boot restores while the boot ROM is loaded
    for (int i = 0; i < 3; ++i) { int n = c->cpu.step(); }
    CHECK(jedgb_save_state(c, "boot.state"));
    CHECK(jedgb_load_rom_buffer(c, cart.data(), cart.size()));
    CHECK(jedgb_load_state(c, "boot.state"));
    CHECK(jedgb_boot_rom_active(c));
    // without the boot ROM loaded, that state is refused and nothing is disturbed
    jedgb_clear_boot_rom(c);
    CHECK(jedgb_load_rom_buffer(c, cart.data(), cart.size()));
    CHECK(!jedgb_boot_rom_active(c)); CHECKEQ(c->cpu.pc, 0x0100);
    CHECK(!jedgb_load_state(c, "boot.state"));
    CHECKEQ(c->cpu.pc, 0x0100);
    jedgb_destroy(c);

    // CGB boot ROM (0x900 bytes): runs for CGB carts, and for DMG carts when there is no DMG boot ROM
    std::vector<uint8_t> cgb(0x900, 0xFF);
    cgb[0] = 0xC3; cgb[1] = 0x00; cgb[2] = 0x02;                          // JP 0200
    uint8_t c0[] = {0x3E, 0x5A, 0xEA, 0x00, 0xC1, 0xC3, 0xFC, 0x00};      // at 0200
    std::copy(c0, c0 + sizeof(c0), cgb.begin() + 0x200);
    cgb[0xFC] = 0x3E; cgb[0xFD] = 0x01; cgb[0xFE] = 0xE0; cgb[0xFF] = 0x50;
    c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    CHECK(jedgb_load_boot_rom_buffer(c, cgb.data(), cgb.size()));
    Rom dmgcart = cart; CHECK(jedgb_load_rom_buffer(c, dmgcart.data(), dmgcart.size()));
    CHECK(jedgb_boot_rom_active(c)); CHECK(jedgb_is_cgb(c));
    for (int i = 0; i < 100 && c->cpu.pc != 0x0100; ++i) c->cpu.step();
    CHECK(!jedgb_boot_rom_active(c)); CHECK(!jedgb_is_cgb(c)); CHECK(c->bus.cgb_compat());
    Rom cgbcart = make_rom({0x3E, 0x77, 0xEA, 0x01, 0xC1, 0x18, 0xFE}, 0x80);
    CHECK(jedgb_load_rom_buffer(c, cgbcart.data(), cgbcart.size()));
    CHECK(jedgb_boot_rom_active(c));
    CHECKEQ(rd(c, 0x0200), 0x3E);                                         // boot ROM mapped at 0200-08FF
    CHECKEQ(rd(c, 0x0150), 0x3E);                                         // cartridge code area
    reached = false;
    for (int i = 0; i < 100 && !reached; ++i) { int n = c->cpu.step(); if (c->cpu.pc == 0x0100) reached = true; }
    CHECK(reached);
    CHECKEQ(rd(c, 0xC100), 0x5A);
    run_frames(c, 1);
    CHECKEQ(rd(c, 0xC101), 0x77);
    jedgb_destroy(c);

    // compatibility mode: the palette set by the CGB boot ROM colours a DMG game, also after a state load
    {
        uint8_t red[] = {0x3E, 0x80, 0xE0, 0x68, 0x3E, 0x1F, 0xE0, 0x69, 0x3E, 0x00, 0xE0, 0x69,   // BG colour 0 = red
                         0x3E, 0xE4, 0xE0, 0x47, 0x3E, 0x91, 0xE0, 0x40, 0xC3, 0xFC, 0x00};        // BGP, LCD on
        std::copy(red, red + sizeof(red), cgb.begin() + 0x200);
        c = jedgb_create(); jedgb_set_serial_console_output(c, false);
        CHECK(jedgb_load_boot_rom_buffer(c, cgb.data(), cgb.size()));
        Rom idle = make_rom({0x18, 0xFE});
        CHECK(jedgb_load_rom_buffer(c, idle.data(), idle.size()));
        run_frames(c, 4);
        CHECK(c->bus.cgb_compat());
        const uint32_t want = c->bus.cgb_bg_color(0, 0);
        CHECKEQ(c->ppu.frame_buffer[80 * 160 + 80], want);
        CHECK(jedgb_save_state(c, "compat.state"));
        jedgb_reset(c); CHECK(!c->bus.cgb_compat());
        CHECK(jedgb_load_state(c, "compat.state"));
        CHECK(c->bus.cgb_compat()); CHECK(!jedgb_is_cgb(c));
        run_frames(c, 2);
        CHECKEQ(c->ppu.frame_buffer[80 * 160 + 80], want);
        jedgb_destroy(c);
    }

    // no boot ROM: unchanged behaviour (post-boot registers)
    c = load(cart);
    CHECKEQ(c->cpu.pc, 0x0100); CHECKEQ(c->cpu.a, 0x01);
    jedgb_destroy(c);
}

#include "test_sgb.cpp"

// ------------------------------------------------------------------ buffer saves
static void test_buffer_saves() {
    std::printf("buffer saves\n");
    // MBC1+RAM+BATTERY (0x03), 8 KB RAM (0x02); program enables RAM and stores 0x5A at A000
    Rom cart = make_rom({0x3E, 0x0A, 0xEA, 0x00, 0x00, 0x3E, 0x5A, 0xEA, 0x00, 0xA0, 0x18, 0xFE});
    cart[0x147] = 0x03; cart[0x148] = 0x00; cart[0x149] = 0x02;
    const char* path = "buffer_test.sav";
    std::remove(path); std::remove("savegame.sav");

    // plain buffer load: runs, but writes nothing to disk
    auto* c = load(cart);
    run_frames(c, 2); CHECKEQ(rd(c, 0xA000), 0x5A);
    c->bus.write(0x0000, 0x00);                                          // disable RAM -> triggers a save
    c->cartridge->flush_save(); jedgb_destroy(c);
    { std::ifstream f("savegame.sav"); CHECK(!f.is_open()); }

    // with a save path: written, then picked up by a fresh context
    c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    CHECK(jedgb_load_rom_buffer_with_save(c, cart.data(), cart.size(), path));
    CHECKEQ(c->bus.read(0xA000), 0xFF);                                  // RAM disabled, nothing yet
    run_frames(c, 2);
    c->bus.write(0x0000, 0x0A); CHECKEQ(rd(c, 0xA000), 0x5A);
    c->bus.write(0x0000, 0x00);
    c->cartridge->flush_save(); jedgb_destroy(c);
    { std::ifstream f(path, std::ios::binary | std::ios::ate); CHECK(f.is_open()); CHECKEQ((long long)f.tellg(), 8192); }

    Rom idle = cart; for (int i = 0; i < 10; ++i) idle[0x150 + i] = 0x00; idle[0x15A] = 0x18; idle[0x15B] = 0xFE;
    idle[0x150] = 0x18; idle[0x151] = 0xFE;                              // game that never touches RAM
    c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    CHECK(jedgb_load_rom_buffer_with_save(c, idle.data(), idle.size(), path));
    c->bus.write(0x0000, 0x0A);
    CHECKEQ(rd(c, 0xA000), 0x5A);                                        // existing save loaded automatically
    jedgb_destroy(c);
    std::remove(path);

    // reset works for memory-loaded ROMs, keeps battery RAM, and clears mapper state / CPU
    c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    CHECK(!jedgb_reset(c));                                              // nothing loaded yet
    CHECK(jedgb_load_rom_buffer(c, cart.data(), cart.size()));
    run_frames(c, 2);
    c->bus.write(0x0000, 0x0A); CHECKEQ(rd(c, 0xA000), 0x5A);
    c->cpu.pc = 0x1234; c->bus.write(0xC000, 0x99);
    CHECK(jedgb_reset(c));
    CHECKEQ(c->cpu.pc, 0x0100);
    CHECKEQ(rd(c, 0xA000), 0xFF);                                        // RAM gate closed again
    c->bus.write(0x0000, 0x0A);
    CHECKEQ(rd(c, 0xA000), 0x5A);                                        // battery RAM survived
    CHECK(jedgb_reset(c));                                               // repeatable
    jedgb_destroy(c);

    // with a save path the reset also flushes to the file
    c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    CHECK(jedgb_load_rom_buffer_with_save(c, cart.data(), cart.size(), path));
    run_frames(c, 2);
    CHECK(jedgb_reset(c));
    { std::ifstream f(path, std::ios::binary | std::ios::ate); CHECK(f.is_open()); CHECKEQ((long long)f.tellg(), 8192); }
    jedgb_destroy(c);
    std::remove(path);
}

// ------------------------------------------------------------------ mode 3 length
// Runs the bus one dot at a time and returns how many dots LY `line` spends in mode 3.
// OAM and registers are set up in VBlank, where they can be written freely.
static int g_px[460];            // pixels drawn so far, by dot of line 20 (filled by mode3_dots)
static int mode3_pixels(int dot) { return g_px[dot]; }
static int mode3_dots(const std::vector<std::pair<int,int>>& sprites /* OAM X, tile column offset unused */,
                      uint8_t lcdc, uint8_t scx, uint8_t wx, uint8_t wy, JedGBContext** keep = nullptr) {
    JedGBContext* c = load(make_rom(SPIN));
    Bus& b = c->bus;
    while (b.get_ly() != 150) b.tick(4);
    for (int i = 0; i < 40; ++i) { b.write(0xFE00 + i * 4, 0); b.write(0xFE00 + i * 4 + 1, 0); }
    for (size_t i = 0; i < sprites.size(); ++i) {
        b.write(0xFE00 + i * 4, 16 + 20);                       // Y: covers line 20 (8-high)
        b.write(0xFE00 + i * 4 + 1, static_cast<uint8_t>(sprites[i].first));
    }
    b.write(0xFF40, lcdc); b.write(0xFF43, scx); b.write(0xFF4B, wx); b.write(0xFF4A, wy);
    while (!(b.get_ly() == 20 && b.line_dot() < 4)) b.tick(1);
    int dots = 0;
    for (int i = 0; i < 460; ++i) g_px[i] = 0;
    while (b.get_ly() == 20) {
        b.tick(1);
        if (b.get_ly() == 20) g_px[b.line_dot()] = std::max(0, c->ppu.pixels_out());
        if (b.get_ly() == 20 && (b.read(0xFF41) & 3) == 3) ++dots;
    }
    if (keep) *keep = c; else jedgb_destroy(c);
    return dots;
}

static void test_mode3() {
    std::printf("mode 3 length\n");
    CHECKEQ(mode3_dots({}, 0x91, 0, 0xFF, 0xFF), 172);                        // bare line
    CHECKEQ(mode3_dots({}, 0x91, 5, 0xFF, 0xFF), 172 + 5);                    // SCX fine scroll
    CHECKEQ(mode3_dots({}, 0xB1, 0, 7 + 16, 0), 172 + 6);                        // window start
    CHECKEQ(mode3_dots({}, 0xB1, 0, 7 + 170, 0), 172);                           // window off the right edge
    CHECKEQ(mode3_dots({{40, 0}}, 0x93, 0, 0xFF, 0xFF), 172 + 11);               // sprite at tile start
    CHECKEQ(mode3_dots({{45, 0}}, 0x93, 0, 0xFF, 0xFF), 172 + 6);                // sprite 5 px into a tile
    CHECKEQ(mode3_dots({{40, 0}, {43, 0}}, 0x93, 0, 0xFF, 0xFF), 172 + 11 + 6);  // second sprite, same tile
    CHECKEQ(mode3_dots({{40, 0}, {48, 0}}, 0x93, 0, 0xFF, 0xFF), 172 + 11 + 11); // second sprite, next tile
    CHECKEQ(mode3_dots({{40, 0}}, 0x91, 0, 0xFF, 0xFF), 172);                    // sprites disabled
    CHECKEQ(mode3_dots({{168, 0}}, 0x93, 0, 0xFF, 0xFF), 172);                   // sprite off the right edge
    std::vector<std::pair<int,int>> many;
    for (int i = 0; i < 12; ++i) many.push_back({8 + i * 8, 0});
    CHECKEQ(mode3_dots(many, 0x93, 0, 0xFF, 0xFF), 172 + 10 * 11);               // 10 sprites per line

    // Where the pixels land: the first one is out 12 dots after mode 3 starts, and stalls push
    // everything after them back
    const int first = Bus::MODE3_START + 12;
    JedGBContext* c = nullptr;
    mode3_dots({}, 0x91, 0, 0xFF, 0xFF, &c);
    CHECKEQ(mode3_pixels(first - 1), 0);
    CHECKEQ(mode3_pixels(first + 8), 8);
    CHECKEQ(mode3_pixels(first + 160), 160);
    jedgb_destroy(c);
    mode3_dots({{40, 0}}, 0x93, 0, 0xFF, 0xFF, &c);                              // sprite at x=32, +11 dots
    CHECKEQ(mode3_pixels(first + 32), 32);
    CHECKEQ(mode3_pixels(first + 32 + 11), 32);
    CHECKEQ(mode3_pixels(first + 32 + 11 + 5), 37);
    CHECKEQ(mode3_pixels(first + 171), 160);
    jedgb_destroy(c);
    mode3_dots({}, 0x91, 3, 0xFF, 0xFF, &c);                                     // SCX&7 = 3 delays the first pixel
    CHECKEQ(mode3_pixels(first + 3 - 1), 0);
    CHECKEQ(mode3_pixels(first + 3 + 10), 10);
    jedgb_destroy(c);
}

// ------------------------------------------------------------------ DMG start-up video state
static void test_dmg_video() {
    std::printf("DMG video state\n");
    Rom cart = make_rom(SPIN);
    for (int i = 0; i < 48; ++i) cart[0x104 + i] = static_cast<uint8_t>(i * 7 + 3);   // fake logo
    auto* c = load(cart);
    // Logo tiles come from the header: first byte 0x03 = 0000 0011, high nibble first
    CHECKEQ(c->bus.vram_read(0, 0x8010), 0x00);          // 0000 -> 00 00 00 00
    CHECKEQ(c->bus.vram_read(0, 0x8014), 0x0F);          // 0011 -> 00 00 11 11
    CHECKEQ(c->bus.vram_read(0, 0x8192), 0x42);          // (R) mark, second row
    CHECKEQ(c->bus.vram_read(0, 0x9910), 0x19);          // and where it is shown
    jedgb_destroy(c);

    // A CGB cart starts with clean video memory
    c = load(make_rom(SPIN, 0x80));
    CHECKEQ(c->bus.vram_read(0, 0x9910), 0x00);
    jedgb_destroy(c);

    // DMG raises the mode 2 STAT interrupt as VBlank begins; CGB does not
    for (int cgb = 0; cgb < 2; ++cgb) {
        c = load(make_rom(SPIN, cgb ? 0x80 : 0));
        Bus& b = c->bus;
        while (b.get_ly() != 143) b.tick(4);
        b.write(0xFF41, 0x20);
        b.write(0xFF0F, 0x00);
        while (b.get_ly() != 144) b.tick(1);
        b.tick(4);
        CHECKEQ(b.read(0xFF0F) & 0x02, cgb ? 0 : 0x02);
        jedgb_destroy(c);
    }
}

// ------------------------------------------------------------------ MBC7 / HuC3 save files
static std::vector<uint8_t> slurp(const char* path) {
    std::ifstream f(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static void spit(const char* path, const std::vector<uint8_t>& v) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(v.data()), v.size());
}
static void le(std::vector<uint8_t>& v, size_t at, uint64_t x, int bytes) { for (int i = 0; i < bytes; ++i) v[at + i] = static_cast<uint8_t>(x >> (8 * i)); }
static JedGBContext* open_save(const Rom& cart, const char* path, int format) {
    JedGBContext* c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    jedgb_set_save_format(c, format);
    CHECK(jedgb_load_rom_buffer_with_save(c, cart.data(), cart.size(), path));
    return c;
}

static void test_mapper_saves() {
    std::printf("MBC7 / HuC3 save files\n");
    const char* path = "mapper_test.sav";

    // ---- MBC7: 256 bytes, and the only difference between emulators is the order of each word
    Rom m7 = make_rom(SPIN); m7[0x147] = 0x22;
    std::vector<uint8_t> eeprom(256, 0xFF); eeprom[0] = 0x12; eeprom[1] = 0x34; eeprom[254] = 0xAB; eeprom[255] = 0xCD;
    spit(path, eeprom);
    auto* c = open_save(m7, path, JEDGB_SAVE_MGBA);                       // mGBA: high byte first, as it was
    CHECKEQ(c->cartridge->ram_data[0], 0x12); CHECKEQ(c->cartridge->ram_data[1], 0x34);
    c->cartridge->save_ram_to_file();
    { auto f = slurp(path); CHECKEQ((long long)f.size(), 256); CHECKEQ(f[0], 0x12); CHECKEQ(f[1], 0x34); }
    jedgb_destroy(c);
    spit(path, eeprom);
    c = open_save(m7, path, JEDGB_SAVE_SAMEBOY);                          // SameBoy: low byte first
    CHECKEQ(c->cartridge->ram_data[0], 0x34); CHECKEQ(c->cartridge->ram_data[1], 0x12);
    CHECKEQ(c->cartridge->ram_data[254], 0xCD);
    c->cartridge->save_ram_to_file();
    { auto f = slurp(path); CHECKEQ((long long)f.size(), 256); CHECKEQ(f[0], 0x12); CHECKEQ(f[1], 0x34); CHECKEQ(f[254], 0xAB); }
    jedgb_destroy(c);

    // ---- HuC3: the RAM part is the same everywhere; the clock trailer is not
    Rom h3 = make_rom(SPIN); h3[0x147] = 0xFE; h3[0x149] = 0x03;
    const size_t RAM = 0x8000;
    const int64_t now = static_cast<int64_t>(std::time(nullptr)), stamp = now - 600;     // closed ten minutes ago
    // clock: day 5, minute 100 (01:40); alarm 0x123 minutes, day 7, on
    std::vector<uint8_t> mgba(RAM + 136, 0), sameboy(RAM + 17, 0), old(RAM + 274, 0);
    for (auto* f : {&mgba, &sameboy, &old}) (*f)[0] = 0xA5, (*f)[RAM - 1] = 0x5A;
    uint8_t mem[256] = {0};
    mem[0x10] = 100 & 15; mem[0x11] = (100 >> 4) & 15; mem[0x12] = 0; mem[0x13] = 5;
    mem[0x58] = 3; mem[0x59] = 2; mem[0x5A] = 1; mem[0x5B] = 7; mem[0x5F] = 1;
    for (int i = 0; i < 0x80; ++i) mgba[RAM + i] = static_cast<uint8_t>(mem[i * 2] | (mem[i * 2 + 1] << 4));
    le(mgba, RAM + 0x80, stamp, 8);
    le(sameboy, RAM, stamp, 8); le(sameboy, RAM + 8, 100, 2); le(sameboy, RAM + 10, 5, 2);
    le(sameboy, RAM + 12, 0x123, 2); le(sameboy, RAM + 14, 7, 2); sameboy[RAM + 16] = 1;
    le(old, RAM, 5 * 86400 + 100 * 60, 8); le(old, RAM + 8, stamp, 8); old[RAM + 16] = 0; old[RAM + 17] = 0;
    std::copy(mem, mem + 256, old.begin() + RAM + 18);
    const std::vector<uint8_t>* files[3] = {&mgba, &sameboy, &old};
    const char* names[3] = {"mGBA", "SameBoy", "jedGB 2.0.0"};
    for (int i = 0; i < 3; ++i) {
        std::printf("  reading %s\n", names[i]);
        spit(path, *files[i]);
        c = open_save(h3, path, JEDGB_SAVE_MGBA);
        CHECKEQ(c->cartridge->ram_data[0], 0xA5); CHECKEQ(c->cartridge->ram_data[RAM - 1], 0x5A);
        const int64_t minutes = c->cartridge->rtc_time / 60;                      // 5 days + 100 min + 10 min of waiting
        CHECK(minutes >= 5 * 1440 + 109 && minutes <= 5 * 1440 + 111);
        CHECKEQ(c->cartridge->huc3_mem[0x13], 5);
        CHECKEQ(c->cartridge->huc3_mem[0x5B], 7);
        CHECKEQ(c->cartridge->huc3_mem[0x5F], 1);
        jedgb_destroy(c);
    }

    // writing: each format in turn, then read back by the other format's reader
    for (int fmt = 0; fmt < 2; ++fmt) {
        spit(path, mgba);
        c = open_save(h3, path, fmt);
        c->cartridge->save_ram_to_file();
        auto f = slurp(path);
        CHECKEQ((long long)f.size(), (long long)(RAM + (fmt == JEDGB_SAVE_SAMEBOY ? 17 : 136)));
        CHECKEQ(f[0], 0xA5);
        if (fmt == JEDGB_SAVE_SAMEBOY) {
            const int minute = f[RAM + 8] | (f[RAM + 9] << 8), day = f[RAM + 10] | (f[RAM + 11] << 8);
            CHECK(minute >= 109 && minute <= 111); CHECKEQ(day, 5);
            CHECKEQ(f[RAM + 12] | (f[RAM + 13] << 8), 0x123); CHECKEQ(f[RAM + 14] | (f[RAM + 15] << 8), 7);
            CHECKEQ(f[RAM + 16], 1);
        } else {
            CHECKEQ(f[RAM + 9] >> 4, 5);                       // nybble 0x13: high half of byte 9
            CHECKEQ(f[RAM + 0x2D] >> 4, 7);                    // nybble 0x5B: high half of byte 0x2D
        }
        jedgb_destroy(c);
        // the file just written reads back with the other setting too
        c = open_save(h3, path, 1 - fmt);
        const int64_t minutes = c->cartridge->rtc_time / 60;
        CHECK(minutes >= 5 * 1440 + 109 && minutes <= 5 * 1440 + 112);
        CHECKEQ(c->cartridge->huc3_mem[0x5F], 1);
        jedgb_destroy(c);
    }

    // a SameBoy clock that was never set stays unset
    std::vector<uint8_t> blank(RAM + 17, 0);
    le(blank, RAM, now, 8); le(blank, RAM + 8, 0xFFF, 2); le(blank, RAM + 10, 0xFFFF, 2);
    spit(path, blank);
    c = open_save(h3, path, JEDGB_SAVE_MGBA);
    CHECKEQ(c->cartridge->rtc_time, 0);
    jedgb_destroy(c);
    std::remove(path);
}

static void test_mbc3_clock_saves() {
    std::printf("MBC3 clock save files\n");
    const char* path = "mbc3_test.sav";
    Rom m3 = make_rom(SPIN); m3[0x147] = 0x10; m3[0x149] = 0x03;
    const size_t RAM = 0x8000;
    const int64_t now = static_cast<int64_t>(std::time(nullptr)), stamp = now - 600;
    // 300 days, 01:02:03, saved ten minutes ago; latched 4 3 2 1 0
    std::vector<uint8_t> v48(RAM + 48, 0), v44(RAM + 44, 0), old(RAM + 18, 0);
    const int regs[10] = {3, 2, 1, 300 & 255, 1, 4, 3, 2, 1, 0};
    for (int i = 0; i < 10; ++i) le(v48, RAM + i * 4, regs[i], 4), le(v44, RAM + i * 4, regs[i], 4);
    le(v48, RAM + 40, stamp, 8); le(v44, RAM + 40, stamp, 4);
    le(old, RAM, 300 * 86400 + 3723, 8); le(old, RAM + 8, stamp, 8);
    for (const auto* file : {&v48, &v44, &old}) {
        std::vector<uint8_t> in = *file; in[0] = 0xA5; spit(path, in);
        auto* c = open_save(m3, path, JEDGB_SAVE_MGBA);
        CHECKEQ(c->cartridge->ram_data[0], 0xA5);
        const int64_t waited = c->cartridge->rtc_time - (300 * 86400 + 3723);
        CHECK(waited >= 600 && waited <= 602);
        if (in.size() != RAM + 18) CHECKEQ(c->cartridge->rtc_latched[0], 4);
        c->cartridge->save_ram_to_file();
        auto f = slurp(path);
        CHECKEQ((long long)f.size(), (long long)(RAM + 48));
        CHECKEQ(f[RAM + 4], 12); CHECKEQ(f[RAM + 8], 1); CHECKEQ(f[RAM + 12], 44); CHECKEQ(f[RAM + 16], 1);
        jedgb_destroy(c);
    }
    // halted with carry set: the clock must not move
    le(v48, RAM + 16, 0xC1, 4); spit(path, v48);
    auto* c = open_save(m3, path, JEDGB_SAVE_MGBA);
    CHECKEQ(c->cartridge->rtc_time, 300 * 86400 + 3723);
    c->cartridge->save_ram_to_file();
    CHECKEQ(slurp(path)[RAM + 16], 0xC1);
    jedgb_destroy(c);
    std::remove(path);
}

static void test_cgb_palette_lock() {
    std::printf("CGB palette RAM lock\n");
    Rom rom = make_rom(SPIN); rom[0x143] = 0x80;
    auto* c = jedgb_create();
    CHECK(jedgb_load_rom_buffer(c, rom.data(), rom.size()));
    Bus& b = c->bus;
    for (int reg : {0xFF68, 0xFF6A}) {
        const uint16_t idx = static_cast<uint16_t>(reg), data = static_cast<uint16_t>(reg + 1);
        const auto mode = [&b](int m) { b.memory[0xFF41] = static_cast<uint8_t>((b.memory[0xFF41] & ~3) | m); };
        b.memory[0xFF40] = 0x91;
        for (int m : {0, 1, 2}) {                       // reachable outside mode 3
            mode(m); b.write(idx, 0); b.write(data, static_cast<uint8_t>(0x10 + m));
            CHECKEQ(b.read(data), 0x10 + m);
        }
        mode(3);
        CHECKEQ(b.read(data), 0xFF);
        b.write(data, 0x55);                            // ignored, no auto-increment
        CHECKEQ(b.read(idx) & 0x3F, 0);
        b.write(idx, 0x80 | 0x3F);                      // the index itself stays writable
        b.write(data, 0x55);                            // ignored, but the index wraps to 0
        CHECKEQ(b.read(idx) & 0x3F, 0);
        mode(0); b.write(idx, 0); CHECKEQ(b.read(data), 0x12);
        mode(3); b.memory[0xFF40] = 0x11; CHECKEQ(b.read(data), 0x12);   // LCD off: not locked
    }
    jedgb_destroy(c);
}

static void test_huc3_tone() {
    std::printf("HuC3 tones\n");
    Rom rom = make_rom(SPIN); rom[0x147] = 0xFE; rom[0x149] = 0x03;
    auto* c = jedgb_create();
    CHECK(jedgb_load_rom_buffer(c, rom.data(), rom.size()));
    Cartridge& k = *c->cartridge;
    const auto command = [&k](int value) {
        k.write(0x0000, 0x0B); k.write(0xA000, static_cast<uint8_t>(value));
        k.write(0x0000, 0x0D); k.write(0xA000, 0xFE);
    };
    const auto loudest = [&k]() {                      // one second of silence plus the tone
        std::vector<int16_t> buf(44100 * 2, 0);
        k.mix_tone(buf.data(), 44100, 44100, 1.0f);
        int peak = 0;
        for (int16_t v : buf) peak = std::max(peak, std::abs(static_cast<int>(v)));
        return peak;
    };
    for (int tone = 0; tone < 4; ++tone) {
        command(0x46); command(0x52);                  // address 0x26
        command(0x30 | tone); command(0x31);           // tone number, enable
        command(0x6E); CHECKEQ(loudest(), 0);          // once is not enough
        command(0x6E); CHECK(loudest() > 0);
        loudest(); CHECKEQ(loudest(), 0);              // and it stops by itself
    }
    command(0x47); command(0x52); command(0x30);       // enable off
    command(0x6E); command(0x6E); CHECKEQ(loudest(), 0);
    jedgb_destroy(c);
}

static void test_touch_tilt() {
    std::printf("touch tilt stick\n");
    Rom plain = make_rom(SPIN), mbc7 = make_rom(SPIN); mbc7[0x147] = 0x22;
    const float sizes[][2] = {{390, 844}, {844, 390}, {750, 1334}, {1024, 1366}, {1366, 1024}, {640, 576}};
    auto* c = jedgb_create();
    JedGBTouchControl k[8];
    CHECK(jedgb_load_rom_buffer(c, plain.data(), plain.size()));
    jedgb_touch_set_view(c, 390, 844, 0, 0, 0, 0);
    CHECKEQ((long long)jedgb_touch_get_controls(c, k, 8), 5);
    CHECK(jedgb_load_rom_buffer(c, mbc7.data(), mbc7.size()));
    CHECKEQ((long long)jedgb_touch_get_controls(c, k, 5), 5);       // older hosts see no change
    for (const auto& s : sizes) {
        jedgb_touch_set_view(c, s[0], s[1], 0, 0, 0, 0);
        CHECKEQ((long long)jedgb_touch_get_controls(c, k, 8), 6);
        const float r = k[5].w / 2, cx = k[5].x + r, cy = k[5].y + r;
        CHECK(k[5].x >= 0 && k[5].y >= 0 && k[5].x + k[5].w <= s[0] && k[5].y + k[5].h <= s[1]);
        for (int i = 0; i < 5; ++i)                                  // overlaps no other control
            CHECK(k[5].x >= k[i].x + k[i].w || k[i].x >= k[5].x + k[5].w || k[5].y >= k[i].y + k[i].h || k[i].y >= k[5].y + k[5].h);
        float tx = 9, ty = 9;
        jedgb_touch_event(c, 1, cx, cy, JEDGB_TOUCH_BEGAN);
        jedgb_touch_event(c, 1, cx + r * 5, cy, JEDGB_TOUCH_MOVED);
        jedgb_touch_get_tilt(c, &tx, &ty);
        CHECK(tx > 0.99f && ty == 0);
        CHECKEQ(c->touch.mask(), 0);                                 // presses no buttons
        jedgb_set_tilt(c, -1, 0);                                    // the finger wins
        CHECK(c->cartridge->tilt_right > 0.99f);
        jedgb_touch_event(c, 1, cx, cy - r * 0.5f, JEDGB_TOUCH_MOVED);
        jedgb_touch_get_tilt(c, &tx, &ty);
        CHECK(ty > 0.49f && ty < 0.51f);
        jedgb_touch_event(c, 1, cx, cy, JEDGB_TOUCH_ENDED);
        CHECK(c->cartridge->tilt_right < -0.99f);                    // host input is back
        jedgb_set_tilt(c, 0, 0);
    }
    jedgb_destroy(c);
}

// ------------------------------------------------------------------ MBC6, Game Boy Camera, TAMA5
static Rom special_rom(uint8_t type) {
    Rom r = make_rom({0x18, 0xFE});
    r.resize(0x100000, 0);
    r[0x147] = type;
    r[5 * 0x2000] = 0x55;                       // marker in 8 KB bank 5
    return r;
}
static JedGBContext* special(const Rom& r, const char* save) {
    JedGBContext* c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    CHECK(jedgb_load_rom_buffer_with_save(c, r.data(), r.size(), save));
    return c;
}

static void test_mbc6() {
    std::printf("mbc6\n");
    std::remove("mbc6.sav");
    Rom r = special_rom(0x20);
    JedGBContext* c = special(r, "mbc6.sav");
    Bus& b = c->bus;
    b.write(0x2000, 5); CHECKEQ(rd(c, 0x4000), 0x55);
    b.write(0x3000, 5); CHECKEQ(rd(c, 0x6000), 0x55);
    b.write(0x0000, 0x0A); b.write(0x0400, 1); b.write(0x0800, 2);
    b.write(0xA000, 0x11); b.write(0xB000, 0x22);
    b.write(0x0800, 1); CHECKEQ(rd(c, 0xB000), 0x11);
    // flash through window A
    b.write(0x0C00, 1); b.write(0x2800, 8); b.write(0x3800, 8);
    auto cmd = [&](uint8_t v) { b.write(0x2000, 2); b.write(0x5555, 0xAA); b.write(0x2000, 1); b.write(0x4AAA, 0x55);
                                b.write(0x2000, 2); b.write(0x5555, v); };
    cmd(0x90); CHECKEQ(rd(c, 0x4000), 0xC2); CHECKEQ(rd(c, 0x4001), 0x81); b.write(0x4000, 0xF0);
    cmd(0xA0); b.write(0x2000, 16);             // sector 1
    for (int i = 0; i < 128; ++i) b.write(static_cast<uint16_t>(0x4000 + i), static_cast<uint8_t>(i));
    b.write(0x407F, 0); CHECKEQ(rd(c, 0x4000) & 0x80, 0x80); b.write(0x4000, 0xF0);
    CHECKEQ(rd(c, 0x4005), 5);
    jedgb_destroy(c);
    c = special(r, "mbc6.sav");                 // flash and RAM come back from the save
    c->bus.write(0x0C00, 1); c->bus.write(0x2800, 8); c->bus.write(0x2000, 16); CHECKEQ(rd(c, 0x4005), 5);
    c->bus.write(0x0000, 0x0A); c->bus.write(0x0400, 1); CHECKEQ(rd(c, 0xA000), 0x11);
    Bus& d = c->bus;
    auto cmd2 = [&](uint8_t v) { d.write(0x2000, 2); d.write(0x5555, 0xAA); d.write(0x2000, 1); d.write(0x4AAA, 0x55);
                                 d.write(0x2000, 2); d.write(0x5555, v); };
    cmd2(0x80); d.write(0x2000, 2); d.write(0x5555, 0xAA); d.write(0x2000, 1); d.write(0x4AAA, 0x55);
    d.write(0x2000, 16); d.write(0x4000, 0x30); d.write(0x4000, 0xF0);
    CHECKEQ(rd(c, 0x4005), 0xFF);
    jedgb_destroy(c);
}

static void test_camera() {
    std::printf("camera\n");
    Rom r = special_rom(0xFC);
    JedGBContext* c = special(r, "");
    Bus& b = c->bus;
    std::vector<uint8_t> black(128 * 112, 0);
    jedgb_set_camera_image(c, black.data(), 128, 112);
    b.write(0x4000, 0x10);
    b.write(0xA002, 0x10); b.write(0xA003, 0x00);
    for (int i = 0; i < 16; ++i) { b.write(static_cast<uint16_t>(0xA006 + i * 3), 0x40);
        b.write(static_cast<uint16_t>(0xA007 + i * 3), 0x80); b.write(static_cast<uint16_t>(0xA008 + i * 3), 0xC0); }
    b.write(0xA000, 1); CHECKEQ(rd(c, 0xA000) & 1, 1);
    run_frames(c, 20);
    CHECKEQ(rd(c, 0xA000) & 1, 0);
    b.write(0x4000, 0); CHECKEQ(rd(c, 0xA100), 0xFF); CHECKEQ(rd(c, 0xA101), 0xFF);   // black = shade 3
    jedgb_destroy(c);
}

static void test_tama5() {
    std::printf("tama5\n");
    std::remove("tama.sav");
    Rom r = special_rom(0xFD);
    JedGBContext* c = special(r, "tama.sav");
    auto set = [&](int reg, int v) { c->bus.write(0xA001, static_cast<uint8_t>(reg)); c->bus.write(0xA000, static_cast<uint8_t>(v)); };
    auto get = [&](int reg) { c->bus.write(0xA001, static_cast<uint8_t>(reg)); return rd(c, 0xA000) & 0x0F; };
    CHECKEQ(get(0xA), 1);
    set(0, 2); set(1, 0); CHECKEQ(rd(c, 0x4000), r[2 * 0x4000]);
    set(4, 0xB); set(5, 0xA); set(6, 0); set(7, 3);             // write 0xAB to address 3
    set(6, 2); set(7, 3); CHECKEQ(get(0xC), 0xB); CHECKEQ(get(0xD), 0xA);
    set(4, 4); set(5, 3); set(6, 4); set(7, 4);                 // minutes = 34
    jedgb_destroy(c);
    c = special(r, "tama.sav");
    set(6, 2); set(7, 3); CHECKEQ(get(0xC), 0xB);
    set(6, 4); set(7, 6); CHECKEQ(get(0xC), 4); CHECKEQ(get(0xD), 3);   // read minute
    jedgb_destroy(c);
}

// ------------------------------------------------------------------ VRAM DMA
static void test_vram_dma() {
    std::printf("vram dma\n");
    Rom r = make_rom({0x18, 0xFE}, 0x80);
    JedGBContext* c = load(r);
    Bus& b = c->bus;
    for (int i = 0; i < 32; ++i) b.write(static_cast<uint16_t>(0xC000 + i), static_cast<uint8_t>(i + 1));
    b.write(0xFF40, 0x00);                                   // LCD off: VRAM is readable
    b.write(0xFF51, 0xC0); b.write(0xFF52, 0x00); b.write(0xFF53, 0x00); b.write(0xFF54, 0x00);
    // General purpose: two bytes per M-cycle
    b.write(0xFF55, 0x01);
    CHECKEQ(rd(c, 0x8000), 0);
    CHECKEQ(b.take_dma_stall(4), 4);
    CHECKEQ(rd(c, 0x8001), 2); CHECKEQ(rd(c, 0x8002), 0);
    int total = 4;
    while (int n = b.take_dma_stall(4)) total += n;
    CHECKEQ(total, 64); CHECKEQ(rd(c, 0x801F), 32); CHECKEQ(rd(c, 0xFF55), 0xFF);
    // H-Blank DMA: nothing moves while the CPU is halted
    b.write(0xFF40, 0x80);
    b.write(0xFF53, 0x01); b.write(0xFF54, 0x00);
    b.set_cpu_halted(true);
    b.write(0xFF55, 0x81);
    const int before = rd(c, 0xFF55);
    for (int i = 0; i < 2000; ++i) { b.tick(4); c->ppu.tick(4); }
    CHECKEQ(rd(c, 0xFF55), before);
    b.set_cpu_halted(false);
    for (int i = 0; i < 2000; ++i) { b.tick(4); c->ppu.tick(4); }
    CHECKEQ(rd(c, 0xFF55), 0xFF);
    jedgb_destroy(c);
}

static void test_rewind() {
    std::printf("rewind\n");
    // Counts in WRAM without end, so every moment has a different value
    Rom r = make_rom({0x21, 0x00, 0xC0, 0x34, 0x20, 0xFD, 0x23, 0x34, 0x2B, 0x18, 0xF8});
    auto* c = jedgb_create();
    CHECK(jedgb_load_rom_buffer(c, r.data(), r.size()));
    CHECK(!jedgb_rewind_step(c));                                   // off by default
    jedgb_set_rewind(c, 10);
    auto count = [&] { return c->bus.peek(0xC000) | (c->bus.peek(0xC001) << 8); };
    std::vector<int> at;
    for (int i = 0; i < 41; ++i) { jedgb_step_frame(c); at.push_back(count()); }
    CHECK(jedgb_rewind_available(c) > 0.6f);
    // Snapshots were taken after frames 1, 5, ... 41; going back lands on 37 and draws frame 38
    CHECK(jedgb_rewind_step(c));
    CHECKEQ(count(), at[37]);
    CHECK(jedgb_rewind_step(c));
    CHECKEQ(count(), at[33]);
    int steps = 2;
    while (jedgb_rewind_step(c)) ++steps;
    CHECKEQ(steps, 10);
    CHECKEQ(count(), at[1]);
    jedgb_step_frame(c);                                            // play carries on from there
    CHECKEQ(count(), at[2]);
    jedgb_set_rewind(c, 1);                                          // history is capped
    for (int i = 0; i < 200; ++i) jedgb_step_frame(c);
    CHECK(jedgb_rewind_available(c) <= 1.01f);
    CHECK(jedgb_reset(c) || jedgb_load_rom_buffer(c, r.data(), r.size()));
    CHECK(!jedgb_rewind_step(c));                                   // a reload forgets the past

    jedgb_touch_set_view(c, 390, 844, 0, 0, 0, 0);
    JedGBTouchControl k[8];
    CHECKEQ((long long)jedgb_touch_get_controls(c, k, 8), 6);
    CHECKEQ(k[5].kind, JEDGB_CTRL_REWIND);
    jedgb_touch_event(c, 1, k[5].x + k[5].w / 2, k[5].y + k[5].h / 2, JEDGB_TOUCH_BEGAN);
    CHECK(jedgb_touch_rewind_held(c));
    CHECKEQ(c->touch.mask(), 0);
    jedgb_touch_event(c, 1, 0, 0, JEDGB_TOUCH_ENDED);
    CHECK(!jedgb_touch_rewind_held(c));
    const float sizes[][2] = {{390, 844}, {844, 390}, {750, 1334}, {1024, 1366}, {1366, 1024}, {640, 576}};
    for (const auto& s : sizes) {
        jedgb_touch_set_view(c, s[0], s[1], 0, 0, 0, 0);
        const size_t n = jedgb_touch_get_controls(c, k, 8);
        const JedGBTouchControl& w = k[n - 1];
        for (size_t i = 0; i + 1 < n; ++i)
            CHECK(w.x >= k[i].x + k[i].w || k[i].x >= w.x + w.w || w.y >= k[i].y + k[i].h || k[i].y >= w.y + w.h);
    }
    jedgb_destroy(c);
}

// ------------------------------------------------------------------ bad ROM paths
static void test_bad_rom_paths() {
    std::printf("bad rom paths\n");
    auto* c = load(make_rom(SPIN));
    CHECK(!jedgb_load_rom(c, "."));                     // a folder
    const char* big = "too_big.gb";
    { std::ofstream f(big, std::ios::binary); f.seekp(64 << 20); f.put(0); }
    CHECK(!jedgb_load_rom(c, big));
    std::remove(big);
    CHECK(c->cartridge->is_loaded());                   // the running game is left alone
    jedgb_destroy(c);
}

int main() {
    test_rewind();
    test_touch_tilt();
    test_huc3_tone();
    test_cgb_palette_lock();
    test_mbc3_clock_saves();
    test_serial();
    test_boot();
    test_vram_dma();
    test_mbc6();
    test_camera();
    test_tama5();
    test_sgb();
    test_buffer_saves();
    test_mode3();
    test_dmg_video();
    test_mapper_saves();
    test_bad_rom_paths();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}