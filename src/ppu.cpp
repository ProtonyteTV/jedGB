#include "ppu.hpp"
#include "bus.hpp"
#include "state.hpp"
#include <algorithm>

PPU::PPU(Bus& bus) : bus(bus) {
    bus.connect_ppu(this);
    reset();
}

void PPU::reset() {
    frame_buffer.fill(0xFFFFFFFF);
    shade_buffer.fill(0);
    layer_buffer.fill(0);
    last_ly = 0xFF;
    window_line = 0;
    last_mode = 0;
    cancel_line();
}

namespace {
struct DmgPalette { const char* name; uint32_t shade[3][4]; };   // BG, OBJ0, OBJ1; lightest -> darkest, 0xRRGGBBAA
const DmgPalette DMG_PALETTES[] = {
    {"Classic Green", {{0xE0F8D0FF, 0x88C070FF, 0x346856FF, 0x081820FF}, {0xE0F8D0FF, 0x88C070FF, 0x346856FF, 0x081820FF}, {0xE0F8D0FF, 0x88C070FF, 0x346856FF, 0x081820FF}}},
    {"Original DMG", {{0x9BBC0FFF, 0x8BAC0FFF, 0x306230FF, 0x0F380FFF}, {0x9BBC0FFF, 0x8BAC0FFF, 0x306230FF, 0x0F380FFF}, {0x9BBC0FFF, 0x8BAC0FFF, 0x306230FF, 0x0F380FFF}}},
    {"Pocket", {{0xC4CFA1FF, 0x8B956DFF, 0x4D533CFF, 0x1F1F1FFF}, {0xC4CFA1FF, 0x8B956DFF, 0x4D533CFF, 0x1F1F1FFF}, {0xC4CFA1FF, 0x8B956DFF, 0x4D533CFF, 0x1F1F1FFF}}},
    {"Grayscale", {{0xFFFFFFFF, 0xAAAAAAFF, 0x555555FF, 0x000000FF}, {0xFFFFFFFF, 0xAAAAAAFF, 0x555555FF, 0x000000FF}, {0xFFFFFFFF, 0xAAAAAAFF, 0x555555FF, 0x000000FF}}},
    {"Ice Blue", {{0xE8F4FFFF, 0x8FC0E8FF, 0x3A6EA5FF, 0x0B1B33FF}, {0xE8F4FFFF, 0x8FC0E8FF, 0x3A6EA5FF, 0x0B1B33FF}, {0xE8F4FFFF, 0x8FC0E8FF, 0x3A6EA5FF, 0x0B1B33FF}}},
    {"Amber", {{0xFFF1D0FF, 0xE0A860FF, 0x8A5A2BFF, 0x2B1608FF}, {0xFFF1D0FF, 0xE0A860FF, 0x8A5A2BFF, 0x2B1608FF}, {0xFFF1D0FF, 0xE0A860FF, 0x8A5A2BFF, 0x2B1608FF}}},
    {"Super GB", {{0xF8E8C8FF, 0xD89048FF, 0xA82820FF, 0x301850FF}, {0xF8E8C8FF, 0xD89048FF, 0xA82820FF, 0x301850FF}, {0xF8E8C8FF, 0xD89048FF, 0xA82820FF, 0x301850FF}}},
    // Game Boy Color style: background and both sprite palettes are coloured separately
    {"GBC Default", {{0xFFFFFFFF, 0x7BFF31FF, 0x0063C5FF, 0x000000FF}, {0xFFFFFFFF, 0xFF8484FF, 0x943A3AFF, 0x000000FF}, {0xFFFFFFFF, 0xFF8484FF, 0x943A3AFF, 0x000000FF}}},
    {"GBC Red",     {{0xFFFFFFFF, 0xFF8484FF, 0x943A3AFF, 0x000000FF}, {0xFFFFFFFF, 0x7BFF31FF, 0x008400FF, 0x000000FF}, {0xFFFFFFFF, 0x63A5FFFF, 0x0000FFFF, 0x000000FF}}},
    {"GBC Blue",    {{0xFFFFFFFF, 0x63A5FFFF, 0x0000FFFF, 0x000000FF}, {0xFFFFFFFF, 0xFF8484FF, 0x943A3AFF, 0x000000FF}, {0xFFFFFFFF, 0x7BFF31FF, 0x008400FF, 0x000000FF}}},
    {"GBC Brown",   {{0xFFFFFFFF, 0xFFAD63FF, 0x843100FF, 0x000000FF}, {0xFFFFFFFF, 0xFFAD63FF, 0x843100FF, 0x000000FF}, {0xFFFFFFFF, 0xFFAD63FF, 0x843100FF, 0x000000FF}}},
};
constexpr int DMG_PALETTE_COUNT = sizeof(DMG_PALETTES) / sizeof(DMG_PALETTES[0]);
}

int PPU::dmg_palette_count() { return DMG_PALETTE_COUNT; }
const char* PPU::dmg_palette_name(int index) {
    if (index == -1) return "Auto";
    return (index >= 0 && index < DMG_PALETTE_COUNT) ? DMG_PALETTES[index].name : "?";
}
void PPU::set_dmg_palette(int index) {
    // -1 = Auto: the game's SGB colours or the boot ROM's, else the first palette
    pal_index_ = (index == -1) ? -1 : ((index % DMG_PALETTE_COUNT) + DMG_PALETTE_COUNT) % DMG_PALETTE_COUNT;
    if (bus.is_cgb()) return;
    // Recolour the picture already on screen, so the change also shows while paused
    for (size_t i = 0; i < frame_buffer.size(); ++i) {
        const int layer = layer_buffer[i], shade = shade_buffer[i] & 3;
        if (bus.cgb_compat() && pal_index_ < 0)
            frame_buffer[i] = layer ? bus.cgb_obj_color(layer - 1, shade) : bus.cgb_bg_color(0, shade);
        else
            frame_buffer[i] = DMG_PALETTES[pal_index_ < 0 ? 0 : pal_index_].shade[layer][shade];
    }
}

uint32_t PPU::get_color_from_palette(uint8_t color_idx, uint8_t palette, int layer) {
    uint8_t shade = (palette >> (color_idx * 2)) & 0x03;
    last_shade_ = shade;
    return DMG_PALETTES[pal_index_ < 0 ? 0 : pal_index_].shade[layer][shade];
}

void PPU::serialize(StateStream& s) {
    s.pod(last_ly);
    uint8_t saved_line = (s.saving() && line_active) ? window_line_at_start : window_line;
    s.pod(saved_line);                          // a half-drawn line is replayed, so save its start value
    if (!s.saving()) window_line = saved_line;
    s.pod(last_mode);
    std::array<uint8_t, 320> unused{};          // was per-line BG info; keeps old states loadable
    s.array(unused);
    if (!s.compact()) {
        s.array(frame_buffer);
        if (s.version() >= 2) s.array(shade_buffer);
    }

    // Mid-line progress isn't saved: the Bus replays a restored line from the left.
    if (!s.saving()) {
        cancel_line();
    }
}

PPU::Regs PPU::read_regs() const {
    return { bus.peek(0xFF40), bus.peek(0xFF42), bus.peek(0xFF43), bus.peek(0xFF47),
             bus.peek(0xFF48), bus.peek(0xFF49), bus.peek(0xFF4A), bus.peek(0xFF4B) };
}

// A register write does not reach every part of the pixel pipeline at once. These delays, in dots
// from the start of the CPU's write cycle, were fitted to the DMG mealybug-tearoom screenshots.
PPU::Regs PPU::delayed_regs() {
    history[history_pos++ & 7] = read_regs();
    const auto ago = [this](unsigned dots) -> const Regs& { return history[(history_pos - 1 - dots) & 7]; };

    const bool dmg = !bus.is_cgb() && !bus.cgb_compat();
    Regs r;
    // LCDC: window enable reacts after 1 dot, sprite size after 1 (DMG) or 4 (CGB), everything else after 2
    r.lcdc = static_cast<uint8_t>((ago(2).lcdc & ~0x24) | (ago(1).lcdc & 0x20) | (ago(dmg ? 1 : 4).lcdc & 0x04));
    r.scy  = ago(2).scy;
    r.scx  = ago(2).scx;
    r.bgp  = ago(1).bgp;
    r.obp0 = ago(1).obp0;
    r.obp1 = ago(1).obp1;
    r.wy   = ago(1).wy;
    r.wx   = ago(3).wx;
    // DMG only: for one dot while BGP changes, the old and new values are ORed together
    if (!bus.is_cgb() && !bus.cgb_compat()) r.bgp |= ago(2).bgp;
    return r;
}

void PPU::cancel_line() {
    line_active = false;
    window_active = false;
}

void PPU::begin_line(uint8_t ly) {
    line_active = true;
    line_ly = ly;
    if (ly == 0) window_line = 0;
    regs = read_regs();
    history.fill(regs);
    history_pos = 0;

    lx = -8;
    blank_lx = -99;
    warmup = 4;                                   // + 8 off-screen pixels = 12 dots before x = 0
    fine_scx = discard = regs.scx & 7;
    bg_head = obj_head = 0;
    bg_count = 8;
    bg_fifo.fill({0, 0});
    obj_fifo.fill({0, 0, 0});
    fetch_dots = 0;
    window_active = false;
    window_start = window_col = 0;
    window_line_at_start = window_line;
    next_sprite = sprite_dots = sprite_tile_count = 0;
    sprite_wait = -1;

    const int height = (regs.lcdc & 0x04) ? 16 : 8;

    // OAM scan: first 10 sprites on this line (OAM order)
    sprite_count = 0;
    for (int i = 0; i < 40 && sprite_count < 10; ++i) {
        uint16_t oam_addr = 0xFE00 + (i * 4);
        int y_pos = bus.peek(oam_addr) - 16;
        if (ly < y_pos || ly >= y_pos + height) continue;
        sprites[sprite_count++] = { static_cast<int16_t>(bus.peek(oam_addr + 1) - 8),
                                    static_cast<uint8_t>(i), static_cast<uint8_t>(ly - y_pos) };
    }
    // Fetch order: left to right, then OAM order
    std::sort(sprites.begin(), sprites.begin() + sprite_count, [](const Sprite& a, const Sprite& b) {
        return a.x != b.x ? a.x < b.x : a.idx < b.idx;
    });
}

void PPU::start_line(uint8_t ly) { begin_line(ly); }

void PPU::fetch_step() {
    if (fetch_dots >= 6) return;            // waiting for the FIFO to empty
    ++fetch_dots;
    // DMG: switching the window off takes effect when the next tile fetch starts
    if (fetch_dots == 1 && !(regs.lcdc & 0x20)) window_active = false;
    if (fetch_dots & 1) return;             // each access takes 2 dots

    const bool cgb = bus.is_cgb();
    if (fetch_dots == 2) {
        f_window = window_active && (cgb || (regs.lcdc & 0x01));
        uint16_t map_addr;
        if (f_window) {
            const uint16_t base = (regs.lcdc & 0x40) ? 0x9C00 : 0x9800;
            map_addr = base + (window_row / 8) * 32 + (window_col & 31);
        } else {
            const uint16_t base = (regs.lcdc & 0x08) ? 0x9C00 : 0x9800;
            const int screen_x = lx + bg_count - discard;          // first pixel of this tile
            const int col = ((screen_x + (regs.scx & 0xF8) + fine_scx) >> 3) & 31;
            const uint8_t y = line_ly + regs.scy;
            map_addr = base + (y / 8) * 32 + col;
        }
        f_tile = bus.vram_read(0, map_addr);
        f_attr = cgb ? bus.vram_read(1, map_addr) : 0;
        return;
    }

    int py = f_window ? (window_row & 7) : ((line_ly + regs.scy) & 7);
    if (f_attr & 0x40) py = 7 - py;          // Y flip
    const uint16_t data = (regs.lcdc & 0x10)
        ? static_cast<uint16_t>(0x8000 + f_tile * 16)
        : static_cast<uint16_t>(0x9000 + static_cast<int8_t>(f_tile) * 16);
    const uint8_t byte = bus.vram_read((f_attr >> 3) & 1, data + py * 2 + (fetch_dots == 6 ? 1 : 0));
    if (fetch_dots == 4) f_lo = byte; else f_hi = byte;
}

void PPU::push_tile() {
    for (int i = 0; i < 8; ++i) {
        const int bit = (f_attr & 0x20) ? i : 7 - i;       // X flip
        bg_fifo[i] = { static_cast<uint8_t>((((f_hi >> bit) & 1) << 1) | ((f_lo >> bit) & 1)), f_attr };
    }
    bg_head = 0;
    bg_count = 8;
    fetch_dots = 0;
    if (f_window) ++window_col;
}

uint8_t PPU::read_sprite_byte(const Sprite& s, int plane) const {
    const uint16_t oam_addr = 0xFE00 + s.idx * 4;
    uint8_t tile = bus.peek(oam_addr + 2);
    const uint8_t attr = bus.peek(oam_addr + 3);
    const int height = (regs.lcdc & 0x04) ? 16 : 8;
    if (height == 16) tile &= 0xFE;
    int line = s.line & (height - 1);
    if (attr & 0x40) line = (height - 1) - line;
    const int bank = bus.is_cgb() ? ((attr >> 3) & 1) : 0;
    return bus.vram_read(bank, 0x8000 + tile * 16 + line * 2 + plane);
}

void PPU::merge_sprite(const Sprite& s) {
    const bool cgb = bus.is_cgb();
    const uint8_t attr = bus.peek(0xFE00 + s.idx * 4 + 3);
    const uint8_t lo = sprite_lo, hi = sprite_hi;

    for (int col = 0; col < 8; ++col) {
        const int k = s.x + col - lx;
        if (k < 0 || k >= 8) continue;
        const int bit = (attr & 0x20) ? col : 7 - col;
        const uint8_t color = (((hi >> bit) & 1) << 1) | ((lo >> bit) & 1);
        if (color == 0) continue;
        ObjPix& p = obj_fifo[(obj_head + k) & 7];
        // DMG: the sprite fetched first (lower X) wins. CGB: the lower OAM index wins.
        if (p.color == 0 || (cgb && s.idx < p.idx)) p = { color, attr, s.idx };
    }
}

bool PPU::sprite_step() {
    // DMG: switching sprites off cancels a fetch that is under way
    if (!bus.is_cgb() && !bus.cgb_compat() && !(history[(history_pos - 2) & 7].lcdc & 0x02) && (sprite_dots > 0 || sprite_wait >= 0)) {
        sprite_dots = 0;
        sprite_wait = -1;
        ++next_sprite;
        return false;
    }
    if (sprite_dots == 0) {
        // Sprites whose X has been reached; with sprites switched off they are skipped
        while (next_sprite < sprite_count && sprites[next_sprite].x <= lx && !(regs.lcdc & 0x02)) {
            ++next_sprite;
            sprite_wait = -1;
        }
        if (next_sprite >= sprite_count || sprites[next_sprite].x > lx) return false;

        const int sx = sprites[next_sprite].x;
        if (sprite_wait < 0) {
            int key, off;
            if (window_active && sx >= window_start) {
                key = 1000 + ((sx - window_start) >> 3);
                off = (sx - window_start) & 7;
            } else {
                key = (sx + regs.scx) >> 3;
                off = (sx + regs.scx) & 7;
            }
            bool seen = false;
            for (int i = 0; i < sprite_tile_count; ++i) if (sprite_tiles[i] == key) seen = true;
            if (!seen) sprite_tiles[sprite_tile_count++] = key;
            sprite_wait = seen ? 0 : std::max(0, 5 - fetch_dots);
        }
        if (sprite_wait > 0) {                   // let the background fetch finish
            --sprite_wait;
            fetch_step();
            return true;
        }
        sprite_dots = 6;
    }
    // DMG: the two tile bytes are read on different dots, each with the sprite size of that moment
    const int step = 6 - sprite_dots;               // 0..5
    if (step == (!bus.is_cgb() && !bus.cgb_compat() ? 3 : 5)) sprite_lo = read_sprite_byte(sprites[next_sprite], 0);
    if (step == 5) sprite_hi = read_sprite_byte(sprites[next_sprite], 1);
    if (--sprite_dots == 0) {
        merge_sprite(sprites[next_sprite++]);
        sprite_wait = -1;
    }
    return true;
}

void PPU::output_pixel(bool blank) {
    const bool cgb = bus.is_cgb();
    const BgPix bg = blank ? BgPix{0, 0} : bg_fifo[bg_head];
    if (!blank) {
        bg_head = (bg_head + 1) & 7;
        --bg_count;
    }
    const ObjPix obj = obj_fifo[obj_head];
    obj_fifo[obj_head] = { 0, 0, 0 };
    obj_head = (obj_head + 1) & 7;

    // DMG: the first visible pixel sees the BG and sprite enable bits one dot sooner than the others
    uint8_t enables = regs.lcdc;
    if (!cgb && !bus.cgb_compat() && lx == 0) enables = history[(history_pos - 2) & 7].lcdc;

    // On DMG, LCDC bit 0 disables BG+Window. On CGB it only removes BG priority over sprites.
    const bool bg_on = cgb || (enables & 0x01);
    const uint8_t bg_color = bg_on ? bg.color : 0;

    bool use_obj = obj.color != 0 && (enables & 0x02);
    if (use_obj && bg_color != 0) {
        const bool oam_priority = (obj.attr & 0x80) != 0;
        if (!cgb)                use_obj = !oam_priority;
        else if (regs.lcdc & 1)  use_obj = !(oam_priority || (bg.attr & 0x80));
    }

    if (lx < 0) { ++lx; return; }

    const int at = line_ly * 160 + lx;
    if (cgb) {
        frame_buffer[at] = use_obj ? bus.cgb_obj_color(obj.attr & 0x07, obj.color)
                                   : bus.cgb_bg_color(bg.attr & 0x07, bg_color);
    } else {
        frame_buffer[at] = use_obj
            ? get_color_from_palette(obj.color, (obj.attr & 0x10) ? regs.obp1 : regs.obp0, (obj.attr & 0x10) ? 2 : 1)
            : get_color_from_palette(bg_color, regs.bgp, 0);
        shade_buffer[at] = last_shade_;
        layer_buffer[at] = static_cast<uint8_t>(use_obj ? ((obj.attr & 0x10) ? 2 : 1) : 0);
        if (bus.cgb_compat() && pal_index_ < 0) // the boot ROM's colours, indexed by the DMG shade
            frame_buffer[at] = use_obj ? bus.cgb_obj_color((obj.attr >> 4) & 1, last_shade_)
                                       : bus.cgb_bg_color(0, last_shade_);
    }
    ++lx;
}

bool PPU::dot() {
    if (!line_active) return true;
    regs = delayed_regs();
    if (warmup > 0) { --warmup; return false; }
    const bool dmg = !bus.is_cgb() && !bus.cgb_compat();
    if (!dmg && !(regs.lcdc & 0x20)) window_active = false;
    if (sprite_dots > 0) {
        // The background fetcher keeps going until it has a whole tile ready
        fetch_step();
        if (sprite_step()) return false;
    }

    if (bg_count == 0 && fetch_dots >= 6) {
        // DMG: a switched-off window that matches WX as a tile is due lets one blank pixel through first
        if (dmg && !(history[(history_pos - 3) & 7].lcdc & 0x20) && line_ly >= regs.wy && lx > 0
            && lx + 7 == regs.wx && blank_lx != lx
            && !(window_active && lx == window_start)) {    // not while the window's own first tile is loading
            blank_lx = lx;
            output_pixel(true);
            return false;
        }
        push_tile();
    }
    if (bg_count > 0) {
        if (discard > 0) {                       // fine scroll: clocked out but not shown
            --discard;
            bg_head = (bg_head + 1) & 7;
            --bg_count;
        } else {
            // The window starts when the pixel counter reaches WX, and restarts the fetcher.
            // Switching it off and on again lets it start a second time, one row further down.
            const bool enabled = (bus.is_cgb() || (regs.lcdc & 0x01)) && (regs.lcdc & 0x20);
            const bool match = enabled && line_ly >= regs.wy && lx + 7 == regs.wx;
            // DMG: a window switched back on in the very dot that WX matches starts one pixel later
            if (match && !window_active && !bus.is_cgb() && !bus.cgb_compat() && lx > 0
                && !(history[(history_pos - 3) & 7].lcdc & 0x20))
                output_pixel(false);
            if (match && !window_active) {
                window_active = true;
                window_start = lx;               // where its tiles line up
                window_row = window_line++;
                window_col = 0;
                bg_count = 0;
                fetch_dots = 0;
                // DMG: with WX = 0 and fine scroll, the window starts one dot later
                if (!bus.is_cgb() && !bus.cgb_compat() && regs.wx == 0 && fine_scx > 0) return false;
            } else {
                if (sprite_step()) return false;
                // Matching WX again just as a window tile is loaded inserts one blank pixel
                if (match && lx != window_start && bg_count == 8 && !bus.is_cgb() && !bus.cgb_compat()) output_pixel(true);
                else output_pixel(false);
            }
        }
    }
    fetch_step();

    if (lx < 160) return false;
    cancel_line();
    return true;
}

void PPU::tick(int cycles) {
    (void)cycles;
    if (!(bus.peek(0xFF40) & 0x80)) {
        last_ly = 0;
        window_line = 0;
        last_mode = 0;
        cancel_line();
        return;
    }
    last_ly = bus.peek(0xFF44);
    last_mode = bus.peek(0xFF41) & 0x03;

    // HBlank DMA must run after the line has been drawn
    bus.run_hblank_dma();
}
