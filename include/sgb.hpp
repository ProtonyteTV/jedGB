#pragma once
#include <cstdint>
#include <array>

class StateStream;
class Bus;

// Super Game Boy: the command-packet protocol on the joypad port, colourisation (palettes and
// attribute maps), screen masking, multi-player joypad IDs and the 256x224 border
// (with a built-in one until the game uploads its own).
// Not emulated: the SNES-side sound (SOUND/SOU_TRN), OBJ_TRN, DATA_SND/DATA_TRN/JUMP.
class Sgb {
public:
    static constexpr int SCREEN_W = 160, SCREEN_H = 144;
    static constexpr int BORDER_W = 256, BORDER_H = 224;

    void reset();

    // Called for every write to the joypad register. Feeds the packet decoder.
    void on_joyp_write(uint8_t value);
    // Joypad nibble override for multi-player mode; returns -1 when the normal reading applies.
    int  joyp_read(uint8_t select_bits, uint8_t pressed_low_nibble) const;
    // Called once per VBlank so the *_TRN commands can capture their data from the screen.
    void on_vblank(const Bus& bus);

    // Turns a frame of 2-bit shades (after BGP/OBP) into RGBA using the SGB palettes.
    bool masked() const { return mask_ != 0; }
    void colorize(const uint8_t* shades, uint32_t* out_rgba);
    // Builds the 256x224 picture: border + the 160x144 game image (already colourised).
    void compose_border(const uint32_t* game_rgba, uint32_t* out_rgba) const;

    bool border_valid() const { return border_valid_; }
    int  mask_mode() const { return mask_; }
    int  player_count() const { return players_; }

    void serialize(StateStream& s);

private:
    void command_ready();
    void set_pal(int pal, const uint8_t* p6);                // 3 colours (colour 0 is separate)
    void apply_atf(int n);
    void capture_screen(const Bus& bus, uint8_t* out4096) const;
    void run_transfer(const uint8_t* data);                  // data = 4096 captured bytes
    void set_cell_pal(int x, int y, int pal) { if (x >= 0 && x < 20 && y >= 0 && y < 18) attr_[y * 20 + x] = static_cast<uint8_t>(pal & 3); }

    // --- packet decoder ---
    bool receiving_{false};
    bool bit_ready_{false};
    int  bit_count_{0};
    std::array<uint8_t, 16> packet_{};
    std::array<uint8_t, 7 * 16> command_buf_{};
    int  packets_expected_{0};
    int  packets_got_{0};

    // --- multi-player ---
    int  players_{1};
    int  current_player_{0};
    bool read_dpad_{false}, read_btn_{false};
    uint8_t last_select_{0x30};

    // --- colour ---
    std::array<uint16_t, 16> pal_{};                          // 4 active palettes x 4 colours (RGB555)
    std::array<uint16_t, 512 * 4> sys_pal_{};
    std::array<uint8_t, 45 * 90> atf_{};
    std::array<uint8_t, 20 * 18> attr_{};
    int  mask_{0};                                            // 0 off, 1 freeze, 2 black, 3 colour 0
    bool have_frame_{false};
    std::array<uint32_t, SCREEN_W * SCREEN_H> frozen_{};

    // --- border ---
    std::array<uint8_t, 8192> border_tiles_{};                // 256 tiles x 32 bytes (4bpp planar)
    std::array<uint16_t, 32 * 32> border_map_{};
    std::array<uint16_t, 4 * 16> border_pal_{};
    bool border_valid_{false};

    // --- pending VRAM transfer ---
    int  pending_trn_{-1};                                    // command id, -1 = none
    int  pending_arg_{0};
    int  pending_delay_{0};
};
