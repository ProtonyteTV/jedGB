#pragma once
#include <cstdint>
#include <array>

class Bus;
class StateStream;

class PPU {
public:
    explicit PPU(Bus& bus);
    void reset();
    void tick(int cycles);          // per-step housekeeping; drawing is clocked by the Bus
    void start_line(uint8_t ly);    // mode 3 begins
    int  pixels_out() const { return lx; }   // next pixel to draw (negative before x = 0)
    bool dot();                     // one dot of mode 3; true once the 160th pixel is out

    // DMG display palettes (the four shades used when a DMG game is running)
    static int dmg_palette_count();
    static const char* dmg_palette_name(int index);
    void set_dmg_palette(int index);
    int  dmg_palette() const { return pal_index_; }

    void serialize(StateStream& s);

    // 160x144 RGBA pixel array (0xRRGGBBAA)
    std::array<uint32_t, 160 * 144> frame_buffer{};
    // 2-bit shade (after BGP/OBP) of every pixel drawn in DMG mode; input for Super Game Boy colouring
    std::array<uint8_t, 160 * 144> shade_buffer{};
    std::array<uint8_t, 160 * 144> layer_buffer{};   // DMG palette of each pixel: BG, OBJ0, OBJ1

private:
    Bus& bus;

    // Registers as the PPU currently sees them
    struct Regs { uint8_t lcdc, scy, scx, bgp, obp0, obp1, wy, wx; };
    struct Sprite { int16_t x; uint8_t idx, line; };

    Regs read_regs() const;
    Regs delayed_regs();
    void begin_line(uint8_t ly);                  // OAM scan + per-line latches
    void fetch_step();                            // one dot of the background/window fetcher
    void push_tile();
    bool sprite_step();                           // true while a sprite holds up pixel output
    void merge_sprite(const Sprite& s);
    uint8_t read_sprite_byte(const Sprite& s, int plane) const;
    void output_pixel(bool blank);
    void cancel_line();

    struct BgPix { uint8_t color, attr; };
    struct ObjPix { uint8_t color, attr, idx; };

    Regs regs{};
    std::array<Regs, 8> history{};
    unsigned history_pos{0};
    bool line_active{false};
    uint8_t line_ly{0};
    int lx{0};                     // next screen pixel; -8..-1 are off-screen
    int warmup{0};                 // dots before the first off-screen pixel
    int discard{0};                // SCX & 7, latched at the start of the line
    int fine_scx{0};

    std::array<BgPix, 8> bg_fifo{};
    int bg_head{0}, bg_count{0};
    std::array<ObjPix, 8> obj_fifo{};
    int obj_head{0};

    int fetch_dots{0};             // 0..6; tile number, low and high byte take 2 dots each
    uint8_t f_tile{0}, f_attr{0}, f_lo{0}, f_hi{0};
    bool f_window{false};

    bool window_active{false};
    int window_start{0}, window_col{0};
    uint8_t window_row{0}, window_line_at_start{0};

    std::array<Sprite, 10> sprites{};
    int sprite_count{0}, next_sprite{0};
    int sprite_wait{-1};           // -1: not decided yet
    int sprite_dots{0};
    uint8_t sprite_lo{0}, sprite_hi{0};
    int blank_lx{-99};
    std::array<int, 10> sprite_tiles{};
    int sprite_tile_count{0};

    int pal_index_{-1};
    uint8_t last_ly{0xFF};
    uint8_t window_line{0};
    uint8_t last_mode{0};

    uint32_t get_color_from_palette(uint8_t color_idx, uint8_t palette, int layer);
    uint8_t last_shade_{0};
};