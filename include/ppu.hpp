#pragma once
#include <cstdint>
#include <array>

class Bus;

class PPU {
public:
    explicit PPU(Bus& bus);
    void reset();
    void tick(int cycles);

    // 160x144 RGBA pixel array (0xRRGGBBAA)
    std::array<uint32_t, 160 * 144> frame_buffer{};

private:
    Bus& bus;

    void render_scanline(uint8_t ly);
    void render_sprites(uint8_t ly);
    void draw_bg_pixel(int x, uint8_t ly, uint16_t map_base, int tile_row, int tile_col,
                       int py, int px, bool unsigned_addr, uint8_t bgp);

    uint8_t last_ly{0xFF};
    uint8_t window_line{0};
    uint8_t last_mode{0};

    // Per-scanline BG info used for sprite priority
    std::array<uint8_t, 160> line_bg_idx{};
    std::array<bool, 160> line_bg_prio{}; // CGB BG-to-OAM priority attribute

    uint32_t get_color_from_palette(uint8_t color_idx, uint8_t palette);
};