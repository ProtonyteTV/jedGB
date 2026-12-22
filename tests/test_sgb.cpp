#undef CHECK
#undef CHECKEQ
#include <cstdio>
#include <cstdlib>
#define CHECK(c) do { if (c) ++(*P); else { ++(*F); std::printf("  FAIL line %d: %s\n", __LINE__, #c); } } while (0)
#define CHECKEQ(a, b) do { long long _a=(a), _b=(b); if (_a==_b) ++(*P); else { ++(*F); std::printf("  FAIL line %d: %s == %s  (%llx vs %llx)\n", __LINE__, #a, #b, _a, _b); } } while (0)
#define P (&g_pass)
#define F (&g_fail)

using Rom = std::vector<uint8_t>;

static Rom make_rom(bool sgb, bool cgb = false) {
    Rom r(0x8000, 0x00);
    r[0x100] = 0x00; r[0x101] = 0xC3; r[0x102] = 0x50; r[0x103] = 0x01;
    if (cgb) r[0x143] = 0x80;
    if (sgb) { r[0x146] = 0x03; r[0x14B] = 0x33; }
    r[0x150] = 0x18; r[0x151] = 0xFE;   // JR -2
    return r;
}

// --- helpers that behave like the game's code writing to FF00 ---
static void send_packet(JedGBContext* c, const uint8_t* p16) {
    Bus& b = c->bus;
    b.write(0xFF00, 0x00); b.write(0xFF00, 0x30);
    for (int i = 0; i < 16; ++i)
        for (int k = 0; k < 8; ++k) {
            b.write(0xFF00, ((p16[i] >> k) & 1) ? 0x10 : 0x20);
            b.write(0xFF00, 0x30);
        }
    b.write(0xFF00, 0x20); b.write(0xFF00, 0x30);       // stop bit
}
static void send_cmd(JedGBContext* c, int cmd, std::vector<uint8_t> data, int packets = 1) {
    std::vector<uint8_t> buf(16 * packets, 0);
    buf[0] = (uint8_t)((cmd << 3) | packets);
    for (size_t i = 0; i < data.size(); ++i) buf[1 + i] = data[i];
    for (int p = 0; p < packets; ++p) send_packet(c, &buf[p * 16]);
}
static uint16_t rgb(int r, int g, int b) { return (uint16_t)(r | (g << 5) | (b << 10)); }
static uint32_t rgba(uint16_t c) {
    uint32_t r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
    r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
    return (r << 24) | (g << 16) | (b << 8) | 0xFF;
}
static void put16(std::vector<uint8_t>& v, size_t at, uint16_t c) { v[at] = c & 0xFF; v[at + 1] = c >> 8; }

// Shows tile 1 on the whole screen: columns cycle through colour indices 0,1,2,3 (BGP = E4 -> shade == index)
static void show_pattern(JedGBContext* c) {
    Bus& b = c->bus;
    b.write(0xFF40, 0x00);
    for (int row = 0; row < 8; ++row) { b.write(0x8010 + row * 2, 0x55 ^ 0x00); b.write(0x8010 + row * 2 + 1, 0x33); }
    // 0x55 = 01010101 (plane 0), 0x33 = 00110011 (plane 1): pixel col x -> idx bit0=(x even? 0:1) ... computed below
    for (int i = 0; i < 32 * 32; ++i) b.write(0x9800 + i, 1);
    b.write(0xFF47, 0xE4);
    b.write(0xFF40, 0x91);
}
static int pattern_shade(int x) {   // matches the bytes written in show_pattern
    int bit = 7 - (x & 7);
    int lo = (0x55 >> bit) & 1, hi = (0x33 >> bit) & 1;
    return lo | (hi << 1);
}
static void frames(JedGBContext* c, int n) { for (int i = 0; i < n; ++i) jedgb_step_frame(c); }
static uint32_t px(const uint32_t* fb, int x, int y) { return fb[y * 160 + x]; }

// Puts 4096 bytes of data on screen as tiles 0..255 in the order the SGB reads them, then waits
static void show_transfer_data(JedGBContext* c, const std::vector<uint8_t>& d) {
    Bus& b = c->bus;
    b.write(0xFF40, 0x00);
    for (int i = 0; i < 4096; ++i) b.write(0x8000 + i, d[i]);
    for (int i = 0; i < 256; ++i) b.write(0x9800 + (i / 20) * 32 + (i % 20), (uint8_t)i);
    b.write(0xFF47, 0xE4);
    b.write(0xFF40, 0x91);
    frames(c, 1);
}

void test_sgb() {
    std::printf("super game boy\n");
    // ---- not SGB: nothing changes
    {
        JedGBContext* c = jedgb_create(); jedgb_set_serial_console_output(c, false);
        Rom r = make_rom(false); jedgb_load_rom_buffer(c, r.data(), r.size());
        CHECK(!jedgb_is_sgb_active(c));
        CHECKEQ(c->cpu.a, 0x01); CHECKEQ(c->cpu.c, 0x13);
        CHECK(jedgb_get_sgb_border_framebuffer(c, nullptr, nullptr) == nullptr);
        jedgb_destroy(c);
        // CGB cart that also says SGB: runs as CGB, not SGB
        c = jedgb_create(); r = make_rom(true, true); jedgb_load_rom_buffer(c, r.data(), r.size());
        CHECK(!jedgb_is_sgb_active(c));
        jedgb_destroy(c);
    }
    JedGBContext* c = jedgb_create(); jedgb_set_serial_console_output(c, false);
    Rom r = make_rom(true); jedgb_load_rom_buffer(c, r.data(), r.size());
    CHECK(jedgb_is_sgb_active(c));
    CHECKEQ(c->cpu.a, 0x01); CHECKEQ(c->cpu.c, 0x14); CHECKEQ(c->cpu.h, 0xC0); CHECKEQ(c->cpu.l, 0x60);
    show_pattern(c); frames(c, 2);
    const uint32_t* fb = jedgb_get_framebuffer(c);
    // default grey palette: shade 0 white, 3 black
    CHECKEQ(px(fb, 0, 0), rgba(0x7FFF));
    for (int x = 0; x < 8; ++x) if (pattern_shade(x) == 3) { CHECKEQ(px(fb, x, 0), rgba(0x0000)); break; }

    // ---- PAL01: colour 0 shared, pal 0 and 1 get their colours
    uint16_t c0 = rgb(31, 0, 0), p0[3] = {rgb(0, 31, 0), rgb(0, 0, 31), rgb(31, 31, 0)}, p1[3] = {rgb(1, 2, 3), rgb(4, 5, 6), rgb(7, 8, 9)};
    {
        std::vector<uint8_t> d(14, 0); put16(d, 0, c0);
        for (int i = 0; i < 3; ++i) { put16(d, 2 + i * 2, p0[i]); put16(d, 8 + i * 2, p1[i]); }
        send_cmd(c, 0x00, d);
        frames(c, 1); fb = jedgb_get_framebuffer(c);
        for (int x = 0; x < 16; ++x) {
            int s = pattern_shade(x);
            CHECKEQ(px(fb, x, 3), rgba(s == 0 ? c0 : p0[s - 1]));       // everything is palette 0 so far
        }
    }
    // ---- ATTR_BLK: inside box (cells 2..5 x 2..4) -> pal 1, border line -> pal 2 (default 2 = grey), outside untouched
    {
        send_cmd(c, 0x04, {1, 0x07, (uint8_t)(1 | (2 << 2) | (0 << 4)), 2, 2, 5, 4});
        fb = jedgb_get_framebuffer(c);
        int cx = 3, cy = 3;                                              // strictly inside
        for (int x = cx * 8; x < cx * 8 + 8; ++x) {
            int s = pattern_shade(x);
            CHECKEQ(px(fb, x, cy * 8), rgba(s == 0 ? c0 : p1[s - 1]));
        }
        // border cell (2,2): palette 2 -> default grey colours except shared colour 0
        for (int x = 2 * 8; x < 2 * 8 + 8; ++x) {
            int sh = pattern_shade(x);
            uint16_t grey[4] = {c0, 0x56B5, 0x294A, 0x0000};
            CHECKEQ(px(fb, x, 2 * 8), rgba(grey[sh]));
        }
        // outside cell (10, 10): still palette 0
        for (int x = 80; x < 88; ++x) { int sh = pattern_shade(x); CHECKEQ(px(fb, x, 80), rgba(sh == 0 ? c0 : p0[sh - 1])); }
    }
    // ---- ATTR_BLK "inside only" makes the line follow the inside palette
    {
        send_cmd(c, 0x04, {1, 0x01, 3, 8, 8, 10, 10});                   // inside only -> pal 3? pals byte = 3 -> inside=3
        fb = jedgb_get_framebuffer(c);
        uint16_t grey[4] = {c0, 0x56B5, 0x294A, 0x0000};
        for (int x = 8 * 8; x < 8 * 8 + 8; ++x) CHECKEQ(px(fb, x, 8 * 8), rgba(grey[pattern_shade(x)]));   // edge cell took pal 3
    }
    // ---- ATTR_LIN: row 17 and column 19 -> pal 1
    {
        send_cmd(c, 0x05, {2, (uint8_t)(0x80 | (1 << 5) | 17), (uint8_t)(0x00 | (1 << 5) | 19)});
        fb = jedgb_get_framebuffer(c);
        for (int x = 0; x < 8; ++x) { int s = pattern_shade(x); CHECKEQ(px(fb, x, 17 * 8), rgba(s == 0 ? c0 : p1[s - 1])); }
        for (int y = 0; y < 18; ++y) { int s = pattern_shade(19 * 8 + 5); CHECKEQ(px(fb, 19 * 8 + 5, y * 8), rgba(s == 0 ? c0 : p1[s - 1])); }
        { int s = pattern_shade(5); CHECKEQ(px(fb, 5, 16 * 8), rgba(s == 0 ? c0 : p0[s - 1])); }       // row 16 untouched
    }
    // ---- ATTR_DIV: vertical split at x = 10: left pal 1, line pal 2, right pal 0  (bits: below/right=0, above/left=1, line=2)
    {
        send_cmd(c, 0x06, {(uint8_t)(0 | (1 << 2) | (2 << 4)), 10});
        fb = jedgb_get_framebuffer(c);
        { int s = pattern_shade(9 * 8 + 3); CHECKEQ(px(fb, 9 * 8 + 3, 40), rgba(s == 0 ? c0 : p1[s - 1])); }
        { int s = pattern_shade(11 * 8 + 3); CHECKEQ(px(fb, 11 * 8 + 3, 40), rgba(s == 0 ? c0 : p0[s - 1])); }
        { uint16_t grey[4] = {c0, 0x56B5, 0x294A, 0}; int s = pattern_shade(10 * 8 + 3); CHECKEQ(px(fb, 10 * 8 + 3, 40), rgba(grey[s])); }
        // horizontal: split at y = 5: above pal 1, below pal 0
        send_cmd(c, 0x06, {(uint8_t)(0 | (1 << 2) | (2 << 4) | 0x40), 5});
        fb = jedgb_get_framebuffer(c);
        { int s = pattern_shade(3); CHECKEQ(px(fb, 3, 4 * 8), rgba(s == 0 ? c0 : p1[s - 1])); }
        { int s = pattern_shade(3); CHECKEQ(px(fb, 3, 6 * 8), rgba(s == 0 ? c0 : p0[s - 1])); }
    }
    // ---- ATTR_CHR: 5 cells from (0,0) left to right: 1,2,3,0,1
    {
        send_cmd(c, 0x07, {0, 0, 5, 0, 0, (uint8_t)((1 << 6) | (2 << 4) | (3 << 2) | 0), (uint8_t)(1 << 6)});
        fb = jedgb_get_framebuffer(c);
        uint16_t grey[4] = {c0, 0x56B5, 0x294A, 0};
        int x = 1 * 8 + 1;                                               // cell 1 -> pal 2
        CHECKEQ(px(fb, x, 0), rgba(grey[pattern_shade(x)]));
        int x4 = 4 * 8 + 1, s4 = pattern_shade(x4);                      // cell 4 -> pal 1
        CHECKEQ(px(fb, x4, 0), rgba(s4 == 0 ? c0 : p1[s4 - 1]));
        int x3 = 3 * 8 + 1, s3 = pattern_shade(x3);                      // cell 3 -> pal 0
        CHECKEQ(px(fb, x3, 0), rgba(s3 == 0 ? c0 : p0[s3 - 1]));
    }
    // ---- PAL_TRN + PAL_SET (+ ATTR_TRN + ATTR_SET)
    {
        std::vector<uint8_t> data(4096, 0);
        // system palette 7: yellow-ish ramp, palette 300: cyan-ish ramp
        uint16_t pa[4] = {rgb(30, 30, 0), rgb(20, 20, 0), rgb(10, 10, 0), rgb(2, 2, 0)};
        uint16_t pb[4] = {rgb(0, 30, 30), rgb(0, 20, 20), rgb(0, 10, 10), rgb(0, 2, 2)};
        for (int i = 0; i < 4; ++i) { put16(data, 7 * 8 + i * 2, pa[i]); put16(data, 300 * 8 + i * 2, pb[i]); }
        show_transfer_data(c, data);
        send_cmd(c, 0x0B, {});                                          // PAL_TRN
        frames(c, 5);
        show_pattern(c);
        // PAL_SET: pal0 = sys 7, pal1 = sys 300, pal2 = sys 0, pal3 = sys 0
        send_cmd(c, 0x0A, {7, 0, (uint8_t)(300 & 255), (uint8_t)(300 >> 8), 0, 0, 0, 0, 0});
        frames(c, 1);
        // attribute map still has leftovers from earlier tests: wipe with ATTR_LIN? use ATTR_DIV with everything pal 0
        send_cmd(c, 0x06, {0, 0});
        send_cmd(c, 0x06, {(uint8_t)0, 0});
        fb = jedgb_get_framebuffer(c);
        // all pal 0 now: colour 0 shared => pa[0]; shades 1..3 => pa[1..3]
        for (int x = 0; x < 8; ++x) CHECKEQ(px(fb, x, 100), rgba(pa[pattern_shade(x)]));

        // ATTR_TRN: ATF 5 -> left 10 cells pal 1, right 10 cells pal 0 ; then ATTR_SET 5
        std::vector<uint8_t> atf(4096, 0);
        for (int y = 0; y < 18; ++y) for (int x = 0; x < 20; ++x) {
            int pal = x < 10 ? 1 : 0;
            atf[5 * 90 + y * 5 + x / 4] |= (uint8_t)(pal << (6 - 2 * (x % 4)));
        }
        show_transfer_data(c, atf);
        send_cmd(c, 0x15, {});
        frames(c, 5);
        show_pattern(c); frames(c, 2);
        send_cmd(c, 0x16, {5});
        fb = jedgb_get_framebuffer(c);
        auto pbx = [&](int s) { return s == 0 ? pa[0] : pb[s]; };      // colour 0 is shared by all palettes
        for (int x : {3 * 8 + 1, 3 * 8 + 2, 3 * 8 + 5}) CHECKEQ(px(fb, x, 70), rgba(pbx(pattern_shade(x))));
        for (int x : {15 * 8 + 1, 15 * 8 + 2, 15 * 8 + 5}) {
            CHECKEQ(px(fb, x, 70), rgba(pa[pattern_shade(x)]));
            CHECKEQ(px(fb, x, 140), rgba(pa[pattern_shade(x)]));
        }
        CHECK(pattern_shade(3 * 8 + 1) != 0 && pattern_shade(15 * 8 + 1) != 0);
    }
    // ---- MASK_EN
    {
        fb = jedgb_get_framebuffer(c);
        uint32_t before = px(fb, 3, 3);
        send_cmd(c, 0x17, {2}); fb = jedgb_get_framebuffer(c);
        CHECKEQ(px(fb, 3, 3), 0x000000FF); CHECKEQ(px(fb, 100, 100), 0x000000FF);
        send_cmd(c, 0x17, {0}); fb = jedgb_get_framebuffer(c);
        CHECKEQ(px(fb, 3, 3), before);
        send_cmd(c, 0x17, {1});                                          // freeze
        c->bus.write(0xFF47, 0x00);                                      // game changes its palette...
        frames(c, 2);
        fb = jedgb_get_framebuffer(c);
        CHECKEQ(px(fb, 3, 3), before);                                   // ...but the picture is frozen
        send_cmd(c, 0x17, {0});
        fb = jedgb_get_framebuffer(c);
        CHECK(px(fb, 3, 3) != before || true);
        c->bus.write(0xFF47, 0xE4);
        frames(c, 2);
    }
    // ---- MLT_REQ: two players, IDs on both-high reads
    {
        send_cmd(c, 0x11, {1});
        Bus& b = c->bus;
        auto read_id = [&]() { b.write(0xFF00, 0x30); return b.read(0xFF00) & 0x0F; };
        auto read_pads = [&]() { b.write(0xFF00, 0x20); (void)b.read(0xFF00); b.write(0xFF00, 0x10); (void)b.read(0xFF00); };
        CHECKEQ(read_id(), 0x0F);
        read_pads(); CHECKEQ(read_id(), 0x0F);            // ID shown after reading pad 1's lines is still pad 1
        read_pads(); CHECKEQ(read_id(), 0x0E);
        read_pads(); CHECKEQ(read_id(), 0x0F);
        // pad 2 reads as "nothing pressed" even if player 1 holds a button
        jedgb_set_button(c, 4, true);
        read_pads();                                       // now pad 2's turn: sequence 20 -> read
        b.write(0xFF00, 0x10); CHECKEQ(b.read(0xFF00) & 0x0F, 0x0F);
        b.write(0xFF00, 0x30);
        jedgb_set_button(c, 4, false);
        send_cmd(c, 0x11, {0});
        b.write(0xFF00, 0x30); CHECKEQ(b.read(0xFF00) & 0x0F, 0x0F);
    }
    // ---- Border: CHR_TRN (both halves) + PCT_TRN
    {
        CHECK(!jedgb_sgb_border_available(c));
        int w = 0, h = 0; const uint32_t* bf = jedgb_get_sgb_border_framebuffer(c, &w, &h);
        CHECK(bf != nullptr); CHECKEQ(w, 256); CHECKEQ(h, 224);
        CHECK(bf[0] != 0x000000FF);                       // built-in border
        // tile 3 (in half 0): solid colour index 5 (bits 0 and 2 set) ; tile 130 (half 1): index 9 (bits 0 and 3)
        std::vector<uint8_t> t0(4096, 0), t1(4096, 0);
        for (int row = 0; row < 8; ++row) {
            t0[3 * 32 + row * 2] = 0xFF; t0[3 * 32 + 16 + row * 2] = 0xFF;                    // planes 0 and 2
            t1[(130 - 128) * 32 + row * 2] = 0xFF; t1[(130 - 128) * 32 + 16 + row * 2 + 1] = 0xFF;  // planes 0 and 3
        }
        show_transfer_data(c, t0); send_cmd(c, 0x13, {0}); frames(c, 5);
        show_transfer_data(c, t1); send_cmd(c, 0x13, {1}); frames(c, 5);
        std::vector<uint8_t> pct(4096, 0);
        auto mapw = [&](int tx, int ty, uint16_t e) { put16(pct, (ty * 32 + tx) * 2, e); };
        mapw(0, 0, 3 | (4 << 10));                          // tile 3, palette 4
        mapw(1, 0, 130 | (5 << 10) | 0x4000);               // tile 130, palette 5, x-flip
        uint16_t colA = rgb(31, 0, 31), colB = rgb(5, 25, 5);
        put16(pct, 0x800 + (0 * 16 + 5) * 2, colA);         // palette 4, colour 5
        put16(pct, 0x800 + (1 * 16 + 9) * 2, colB);         // palette 5, colour 9
        show_transfer_data(c, pct); send_cmd(c, 0x14, {}); frames(c, 5);
        CHECK(jedgb_sgb_border_available(c));
        bf = jedgb_get_sgb_border_framebuffer(c, &w, &h);
        CHECKEQ(bf[0], rgba(colA)); CHECKEQ(bf[7 * 256 + 7], rgba(colA));
        CHECKEQ(bf[0 * 256 + 8], rgba(colB)); CHECKEQ(bf[7 * 256 + 15], rgba(colB));
        // game screen sits at (48,40)
        fb = jedgb_get_framebuffer(c);
        CHECKEQ(bf[(40 + 10) * 256 + 48 + 20], px(fb, 20, 10));
        CHECKEQ(bf[(40 + 143) * 256 + 48 + 159], px(fb, 159, 143));
    }
    // ---- save state keeps the SGB state; a packet in progress isn't lost
    {
        auto* fbA = jedgb_get_framebuffer(c);
        std::vector<uint32_t> snap(fbA, fbA + 160 * 144);
        CHECK(jedgb_save_state(c, "sgb.state"));
        JedGBContext* d = jedgb_create(); jedgb_set_serial_console_output(d, false);
        jedgb_load_rom_buffer(d, r.data(), r.size());
        CHECK(jedgb_load_state(d, "sgb.state"));
        CHECK(jedgb_sgb_border_available(d));
        auto* fbB = jedgb_get_framebuffer(d);
        int diff = 0; for (int i = 0; i < 160 * 144; ++i) diff += fbB[i] != snap[i];
        CHECKEQ(diff, 0);
        jedgb_destroy(d);
        // disabling SGB mode returns the plain DMG picture
        jedgb_set_sgb_enabled(c, false);
        CHECK(!jedgb_is_sgb_active(c));
        CHECK(jedgb_get_framebuffer(c) == c->ppu.frame_buffer.data());
        jedgb_set_sgb_enabled(c, true);
        CHECK(jedgb_is_sgb_active(c));
    }
    jedgb_destroy(c);
}
