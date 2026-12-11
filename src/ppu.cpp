#include "ppu.hpp"
#include "bus.hpp"
#include <algorithm>
#include <vector>

PPU::PPU(Bus& bus) : bus(bus) {
    reset();
}

void PPU::reset() {
    frame_buffer.fill(0xFFFFFFFF);
    line_bg_idx.fill(0);
    line_bg_prio.fill(false);
    last_ly = 0xFF;
    window_line = 0;
    last_mode = 0;
}

uint32_t PPU::get_color_from_palette(uint8_t color_idx, uint8_t palette) {
    uint8_t shade = (palette >> (color_idx * 2)) & 0x03;
    switch (shade) {
        case 0: return 0xE0F8D0FF;
        case 1: return 0x88C070FF;
        case 2: return 0x346856FF;
        case 3: return 0x081820FF;
    }
    return 0xFFFFFFFF;
}

// Fetches and draws one BG/Window pixel (handles CGB attributes + VRAM banks)
void PPU::draw_bg_pixel(int x, uint8_t ly, uint16_t map_base, int tile_row, int tile_col,
                        int py, int px, bool unsigned_addr, uint8_t bgp) {
    bool cgb = bus.is_cgb();

    uint16_t map_addr = map_base + (tile_row * 32) + tile_col;
    uint8_t tile_num = bus.vram_read(0, map_addr);
    uint8_t attr = cgb ? bus.vram_read(1, map_addr) : 0;

    uint16_t tile_data_addr;
    if (unsigned_addr) {
        tile_data_addr = 0x8000 + (tile_num * 16);
    } else {
        tile_data_addr = static_cast<uint16_t>(0x9000 + (static_cast<int8_t>(tile_num) * 16));
    }

    if (attr & 0x40) py = 7 - py; // Y flip
    if (attr & 0x20) px = 7 - px; // X flip
    int bank = (attr >> 3) & 1;

    uint8_t byte1 = bus.vram_read(bank, tile_data_addr + (py * 2));
    uint8_t byte2 = bus.vram_read(bank, tile_data_addr + (py * 2) + 1);

    int bit_idx = 7 - px;
    uint8_t color_idx = (((byte2 >> bit_idx) & 1) << 1) | ((byte1 >> bit_idx) & 1);

    frame_buffer[ly * 160 + x] = cgb ? bus.cgb_bg_color(attr & 0x07, color_idx)
                                     : get_color_from_palette(color_idx, bgp);
    line_bg_idx[x] = color_idx;
    line_bg_prio[x] = (attr & 0x80) != 0;
}

void PPU::render_scanline(uint8_t ly) {
    uint8_t lcdc = bus.peek(0xFF40);
    bool cgb = bus.is_cgb();

    if (!(lcdc & 0x80)) {
        for (int x = 0; x < 160; ++x) frame_buffer[ly * 160 + x] = 0xFFFFFFFF;
        return;
    }

    uint8_t bgp = bus.peek(0xFF47);
    line_bg_idx.fill(0);
    line_bg_prio.fill(false);

    // On DMG, LCDC bit 0 disables BG+Window. On CGB it only removes BG priority over sprites.
    bool bg_enabled = cgb || (lcdc & 0x01);

    // 1. Background
    if (bg_enabled) {
        uint8_t scy = bus.peek(0xFF42);
        uint8_t scx = bus.peek(0xFF43);
        uint16_t map_base = (lcdc & 0x08) ? 0x9C00 : 0x9800;
        bool unsigned_addressing = (lcdc & 0x10) != 0;

        uint8_t y_pos = ly + scy;
        for (int x = 0; x < 160; ++x) {
            uint8_t x_pos = x + scx;
            draw_bg_pixel(x, ly, map_base, y_pos / 8, x_pos / 8, y_pos % 8, x_pos % 8,
                          unsigned_addressing, bgp);
        }
    } else {
        uint32_t bg_color_0 = get_color_from_palette(0, bgp);
        for (int x = 0; x < 160; ++x) frame_buffer[ly * 160 + x] = bg_color_0;
    }

    // 2. Window
    bool window_enable = (lcdc & 0x20) != 0 && bg_enabled;
    uint8_t wy = bus.peek(0xFF4A);
    int16_t wx = static_cast<int16_t>(bus.peek(0xFF4B)) - 7;

    if (window_enable && ly >= wy && wx < 160) {
        uint16_t win_map_base = (lcdc & 0x40) ? 0x9C00 : 0x9800;
        bool unsigned_addressing = (lcdc & 0x10) != 0;
        uint8_t win_y = window_line;

        for (int x = 0; x < 160; ++x) {
            if (x < wx) continue;
            uint8_t win_x = x - wx;
            draw_bg_pixel(x, ly, win_map_base, win_y / 8, win_x / 8, win_y % 8, win_x % 8,
                          unsigned_addressing, bgp);
        }
        window_line++;
    }

    // 3. Sprites
    render_sprites(ly);
}

void PPU::render_sprites(uint8_t ly) {
    uint8_t lcdc = bus.peek(0xFF40);
    if (!(lcdc & 0x02)) return;

    bool cgb = bus.is_cgb();
    bool sprite_size_16 = (lcdc & 0x04) != 0;
    int sprite_height = sprite_size_16 ? 16 : 8;

    uint8_t obp0 = bus.peek(0xFF48);
    uint8_t obp1 = bus.peek(0xFF49);

    struct Spr { int16_t x; int idx; };
    std::vector<Spr> list;
    list.reserve(10);

    // OAM scan: first 10 sprites on this line (OAM order)
    for (int i = 0; i < 40 && list.size() < 10; ++i) {
        uint16_t oam_addr = 0xFE00 + (i * 4);
        int16_t y_pos = static_cast<int16_t>(bus.peek(oam_addr)) - 16;
        if (ly < y_pos || ly >= y_pos + sprite_height) continue;
        list.push_back({ static_cast<int16_t>(static_cast<int16_t>(bus.peek(oam_addr + 1)) - 8), i });
    }

    // Draw order: last drawn wins.
    // CGB: lower OAM index wins. DMG: lower X wins, then lower OAM index.
    if (cgb) {
        std::sort(list.begin(), list.end(), [](const Spr& a, const Spr& b) { return a.idx > b.idx; });
    } else {
        std::sort(list.begin(), list.end(), [](const Spr& a, const Spr& b) {
            if (a.x != b.x) return a.x > b.x;
            return a.idx > b.idx;
        });
    }

    for (const Spr& s : list) {
        uint16_t oam_addr = 0xFE00 + (s.idx * 4);
        int16_t y_pos = static_cast<int16_t>(bus.peek(oam_addr)) - 16;
        int16_t x_pos = s.x;
        uint8_t tile_idx = bus.peek(oam_addr + 2);
        uint8_t attributes = bus.peek(oam_addr + 3);

        bool oam_priority = (attributes & 0x80) != 0;
        bool y_flip = (attributes & 0x40) != 0;
        bool x_flip = (attributes & 0x20) != 0;
        uint8_t dmg_palette = (attributes & 0x10) ? obp1 : obp0;
        int bank = cgb ? ((attributes >> 3) & 1) : 0;
        int cgb_pal = attributes & 0x07;

        if (sprite_size_16) tile_idx &= 0xFE;

        int line = ly - y_pos;
        if (y_flip) line = (sprite_height - 1) - line;

        uint16_t tile_data_addr = 0x8000 + (tile_idx * 16) + (line * 2);
        uint8_t byte1 = bus.vram_read(bank, tile_data_addr);
        uint8_t byte2 = bus.vram_read(bank, tile_data_addr + 1);

        for (int x = 0; x < 8; ++x) {
            int pixel_x = x_pos + x;
            if (pixel_x < 0 || pixel_x >= 160) continue;

            int bit_idx = x_flip ? x : (7 - x);
            uint8_t color_idx = (((byte2 >> bit_idx) & 1) << 1) | ((byte1 >> bit_idx) & 1);
            if (color_idx == 0) continue;

            if (line_bg_idx[pixel_x] != 0) {
                bool bg_wins;
                if (!cgb)            bg_wins = oam_priority;
                else if (lcdc & 1)   bg_wins = oam_priority || line_bg_prio[pixel_x];
                else                 bg_wins = false; // CGB: LCDC.0 clear => sprites always on top
                if (bg_wins) continue;
            }

            frame_buffer[ly * 160 + pixel_x] = cgb ? bus.cgb_obj_color(cgb_pal, color_idx)
                                                   : get_color_from_palette(color_idx, dmg_palette);
        }
    }
}

void PPU::tick(int cycles) {
    (void)cycles;
    uint8_t lcdc = bus.peek(0xFF40);

    if (!(lcdc & 0x80)) {
        last_ly = 0;
        window_line = 0;
        last_mode = 0;
        return;
    }

    uint8_t current_ly = bus.peek(0xFF44);
    uint8_t stat = bus.peek(0xFF41);
    uint8_t current_mode = stat & 0x03;

    if (current_ly == 0 && last_ly != 0) {
        window_line = 0;
    }

    // Render the scanline when entering Mode 0 (H-Blank)
    if (current_mode == 0 && last_mode == 3) {
        render_scanline(current_ly);
    }

    last_ly = current_ly;
    last_mode = current_mode;
}