#include "sgb.hpp"
#include "bus.hpp"
#include "state.hpp"
#include <algorithm>
#include <cstring>

namespace {
inline uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

uint32_t rgb555(uint16_t c) {
    uint32_t r = c & 0x1F, g = (c >> 5) & 0x1F, b = (c >> 10) & 0x1F;
    r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
    return (r << 24) | (g << 16) | (b << 8) | 0xFF;
}

enum Cmd {
    PAL01 = 0x00, PAL23 = 0x01, PAL03 = 0x02, PAL12 = 0x03, ATTR_BLK = 0x04, ATTR_LIN = 0x05,
    ATTR_DIV = 0x06, ATTR_CHR = 0x07, PAL_SET = 0x0A, PAL_TRN = 0x0B, MLT_REQ = 0x11,
    CHR_TRN = 0x13, PCT_TRN = 0x14, ATTR_TRN = 0x15, ATTR_SET = 0x16, MASK_EN = 0x17
};
}

void Sgb::reset() {
    receiving_ = false; bit_ready_ = false; bit_count_ = 0;
    packet_.fill(0); command_buf_.fill(0);
    packets_expected_ = packets_got_ = 0;
    players_ = 1; current_player_ = 0; read_dpad_ = read_btn_ = false; last_select_ = 0x30;

    // Default SGB palette: white, light grey, dark grey, black
    static const uint16_t grey[4] = {0x7FFF, 0x56B5, 0x294A, 0x0000};
    for (int p = 0; p < 4; ++p) for (int i = 0; i < 4; ++i) pal_[p * 4 + i] = grey[i];
    sys_pal_.fill(0);
    for (int p = 0; p < 512; ++p) for (int i = 0; i < 4; ++i) sys_pal_[p * 4 + i] = grey[i];
    atf_.fill(0);
    attr_.fill(0);
    mask_ = 0;
    have_frame_ = false;
    frozen_.fill(0x000000FF);

    border_tiles_.fill(0); border_map_.fill(0); border_pal_.fill(0);
    border_valid_ = false;
    pending_trn_ = -1; pending_arg_ = 0; pending_delay_ = 0;
}

// ---------------------------------------------------------------------------
// Joypad port
// ---------------------------------------------------------------------------
void Sgb::on_joyp_write(uint8_t value) {
    const uint8_t v = value & 0x30;

    // Multi-player: the ID advances once both pad lines have been read and a new read begins
    if (v == 0x10 || v == 0x20) {
        if (last_select_ == 0x30 && read_dpad_ && read_btn_) {
            current_player_ = (current_player_ + 1) % players_;
            read_dpad_ = read_btn_ = false;
        }
        if (v == 0x20) read_dpad_ = true; else read_btn_ = true;
    }
    last_select_ = v;

    // Packet transfer: 00 = reset, then 30 between bits, 20 = "0" bit, 10 = "1" bit, 128 bits + stop bit
    if (v == 0x00) {
        receiving_ = true; bit_ready_ = false; bit_count_ = 0; packet_.fill(0);
    } else if (receiving_) {
        if (v == 0x30) {
            bit_ready_ = true;
        } else if (bit_ready_) {
            bit_ready_ = false;
            if (bit_count_ < 128) {
                if (v == 0x10) packet_[bit_count_ >> 3] |= static_cast<uint8_t>(1 << (bit_count_ & 7));
                ++bit_count_;
            } else {                                     // stop bit: the packet is complete
                receiving_ = false;
                if (packets_expected_ == 0) {
                    int len = packet_[0] & 7;
                    packets_expected_ = len ? len : 1;
                    packets_got_ = 0;
                    command_buf_.fill(0);
                }
                std::memcpy(&command_buf_[packets_got_ * 16], packet_.data(), 16);
                if (++packets_got_ >= packets_expected_) {
                    command_ready();
                    packets_expected_ = packets_got_ = 0;
                }
            }
        }
    }
}

int Sgb::joyp_read(uint8_t select_bits, uint8_t pressed_low_nibble) const {
    (void)pressed_low_nibble;
    if (players_ <= 1) return -1;
    if ((select_bits & 0x30) == 0x30) return 0x0F - current_player_;   // ID read: 0F, 0E, 0D, 0C
    if (current_player_ != 0) return 0x0F;                             // only pad 1 is connected
    return -1;
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
void Sgb::apply_atf(int n) {
    if (n < 0 || n >= 45) return;
    const uint8_t* f = &atf_[n * 90];
    for (int y = 0; y < 18; ++y)
        for (int x = 0; x < 20; ++x)
            attr_[y * 20 + x] = (f[y * 5 + (x >> 2)] >> (6 - 2 * (x & 3))) & 3;
}

void Sgb::command_ready() {
    const uint8_t* d = command_buf_.data();
    const int total = packets_expected_ * 16;
    const int cmd = d[0] >> 3;

    auto pal_pair = [&](int a, int b) {
        const uint16_t c0 = rd16(d + 1);
        for (int p = 0; p < 4; ++p) pal_[p * 4] = c0;            // colour 0 is shared by all four
        for (int i = 0; i < 3; ++i) {
            pal_[a * 4 + 1 + i] = rd16(d + 3 + i * 2);
            pal_[b * 4 + 1 + i] = rd16(d + 9 + i * 2);
        }
    };

    switch (cmd) {
    case PAL01: pal_pair(0, 1); break;
    case PAL23: pal_pair(2, 3); break;
    case PAL03: pal_pair(0, 3); break;
    case PAL12: pal_pair(1, 2); break;

    case ATTR_BLK: {
        const int n = d[1];
        for (int i = 0; i < n; ++i) {
            const int o = 2 + i * 6;
            if (o + 6 > total) break;
            int ctrl = d[o] & 7;
            const int inside = d[o + 1] & 3, outside = (d[o + 1] >> 4) & 3;
            int border = (d[o + 1] >> 2) & 3;
            if ((ctrl & 1) && !(ctrl & 2)) { border = inside; ctrl |= 2; }          // inside only: the line follows
            else if ((ctrl & 4) && !(ctrl & 3)) { border = outside; ctrl |= 2; }    // outside only: the line follows
            const int x1 = std::min(d[o + 2], d[o + 4]), x2 = std::max(d[o + 2], d[o + 4]);
            const int y1 = std::min(d[o + 3], d[o + 5]), y2 = std::max(d[o + 3], d[o + 5]);
            for (int y = 0; y < 18; ++y) {
                for (int x = 0; x < 20; ++x) {
                    const bool in_box = x >= x1 && x <= x2 && y >= y1 && y <= y2;
                    if (!in_box) { if (ctrl & 4) set_cell_pal(x, y, outside); continue; }
                    const bool on_edge = x == x1 || x == x2 || y == y1 || y == y2;
                    if (on_edge) { if (ctrl & 2) set_cell_pal(x, y, border); }
                    else if (ctrl & 1) set_cell_pal(x, y, inside);
                }
            }
        }
        break;
    }

    case ATTR_LIN: {
        const int n = d[1];
        for (int i = 0; i < n && 2 + i < total; ++i) {
            const uint8_t b = d[2 + i];
            const int line = b & 31, pal = (b >> 5) & 3;
            if (b & 0x80) { for (int x = 0; x < 20; ++x) set_cell_pal(x, line, pal); }   // horizontal: a row
            else          { for (int y = 0; y < 18; ++y) set_cell_pal(line, y, pal); }   // vertical: a column
        }
        break;
    }

    case ATTR_DIV: {
        const int below_right = d[1] & 3, above_left = (d[1] >> 2) & 3, on_line = (d[1] >> 4) & 3;
        const bool horizontal = (d[1] & 0x40) != 0;                // 1 = above/below, 0 = left/right
        const int coord = d[2];
        for (int y = 0; y < 18; ++y) {
            for (int x = 0; x < 20; ++x) {
                const int v = horizontal ? y : x;
                set_cell_pal(x, y, v < coord ? above_left : (v == coord ? on_line : below_right));
            }
        }
        break;
    }

    case ATTR_CHR: {
        const int sx = d[1], sy = d[2];
        const int count = std::min(d[3] | (d[4] << 8), 360);
        const bool vertical = d[5] != 0;
        for (int i = 0; i < count; ++i) {
            const int byte = 6 + (i >> 2);
            if (byte >= total) break;
            const int pal = (d[byte] >> (6 - 2 * (i & 3))) & 3;
            int x, y;
            if (!vertical) { const int lin = (sy * 20 + sx + i) % 360; x = lin % 20; y = lin / 20; }
            else           { const int lin = (sx * 18 + sy + i) % 360; x = lin / 18; y = lin % 18; }
            set_cell_pal(x, y, pal);
        }
        break;
    }

    case PAL_SET: {
        for (int p = 0; p < 4; ++p) {
            const int idx = rd16(d + 1 + p * 2) & 0x1FF;
            for (int i = 0; i < 4; ++i) pal_[p * 4 + i] = sys_pal_[idx * 4 + i];
        }
        for (int p = 1; p < 4; ++p) pal_[p * 4] = pal_[0];        // one shared backdrop colour
        if (d[9] & 0x80) apply_atf(d[9] & 0x3F);
        if (d[9] & 0x40) mask_ = 0;
        break;
    }

    case ATTR_SET:
        apply_atf(d[1] & 0x3F);
        if (d[1] & 0x40) mask_ = 0;
        break;

    case MASK_EN:
        mask_ = d[1] & 3;
        break;

    case MLT_REQ: {
        const int v = d[1] & 3;
        players_ = (v == 1) ? 2 : (v == 3 ? 4 : 1);
        current_player_ = 0; read_dpad_ = read_btn_ = false;
        break;
    }

    // Data arrives later, read off the screen
    case PAL_TRN: case ATTR_TRN: case PCT_TRN:
        pending_trn_ = cmd; pending_arg_ = 0; pending_delay_ = 3;
        break;
    case CHR_TRN:
        pending_trn_ = cmd; pending_arg_ = d[1] & 1; pending_delay_ = 3;
        break;

    default:
        break;      // sound, OBJ_TRN, DATA_SND/TRN, JUMP, ICON/TEST/ATRC_EN: not emulated
    }
}

// ---------------------------------------------------------------------------
// *_TRN transfers: the SNES reads 4 KB from the picture the game is displaying
// ---------------------------------------------------------------------------
void Sgb::capture_screen(const Bus& bus, uint8_t* out) const {
    const uint8_t lcdc = bus.peek(0xFF40);
    const uint16_t map = (lcdc & 0x08) ? 0x9C00 : 0x9800;
    const bool unsigned_addr = (lcdc & 0x10) != 0;
    for (int i = 0; i < 256; ++i) {
        const uint8_t tn = bus.vram_read(0, static_cast<uint16_t>(map + (i / 20) * 32 + (i % 20)));
        const uint16_t base = unsigned_addr ? static_cast<uint16_t>(0x8000 + tn * 16)
                                            : static_cast<uint16_t>(0x9000 + static_cast<int8_t>(tn) * 16);
        for (int b = 0; b < 16; ++b) out[i * 16 + b] = bus.vram_read(0, static_cast<uint16_t>(base + b));
    }
}

void Sgb::on_vblank(const Bus& bus) {
    if (pending_trn_ < 0) return;
    if (--pending_delay_ > 0) return;
    uint8_t d[4096];
    capture_screen(bus, d);
    run_transfer(d);
    pending_trn_ = -1;
}

void Sgb::run_transfer(const uint8_t* d) {
    switch (pending_trn_) {
    case PAL_TRN:
        for (int i = 0; i < 512 * 4; ++i) sys_pal_[i] = rd16(d + i * 2);
        break;
    case ATTR_TRN:
        std::memcpy(atf_.data(), d, atf_.size());
        break;
    case CHR_TRN:
        std::memcpy(border_tiles_.data() + pending_arg_ * 4096, d, 4096);
        break;
    case PCT_TRN:
        for (int i = 0; i < 32 * 32; ++i) border_map_[i] = rd16(d + i * 2);
        for (int i = 0; i < 4 * 16; ++i) border_pal_[i] = rd16(d + 0x800 + i * 2);
        border_valid_ = true;
        break;
    }
}

// ---------------------------------------------------------------------------
// Output
// ---------------------------------------------------------------------------
void Sgb::colorize(const uint8_t* shades, uint32_t* out) {
    const int n = SCREEN_W * SCREEN_H;
    if (mask_ == 1) { std::memcpy(out, frozen_.data(), n * sizeof(uint32_t)); return; }
    if (mask_ == 2 || mask_ == 3) {
        const uint32_t c = (mask_ == 2) ? 0x000000FFu : rgb555(pal_[0]);
        std::fill(out, out + n, c);
        return;
    }
    uint32_t lut[16];
    for (int i = 0; i < 16; ++i) lut[i] = rgb555(pal_[i]);
    for (int y = 0; y < SCREEN_H; ++y) {
        const uint8_t* attr_row = &attr_[(y >> 3) * 20];
        for (int x = 0; x < SCREEN_W; ++x)
            out[y * SCREEN_W + x] = lut[attr_row[x >> 3] * 4 + (shades[y * SCREEN_W + x] & 3)];
    }
    std::memcpy(frozen_.data(), out, n * sizeof(uint32_t));
    have_frame_ = true;
}

namespace {
// Shown until the game uploads its own border: a dark shaded surround with a thin frame.
uint32_t default_border(int x, int y) {
    const int dx = std::max({48 - x, x - 207, 0}), dy = std::max({40 - y, y - 183, 0});
    const int d = std::max(dx, dy);                  // distance outside the game screen
    if (d >= 3 && d <= 4) return 0x8C90B4FFu;        // frame line
    if (d < 3) return 0x101018FFu;
    const uint32_t shade = static_cast<uint32_t>(y * 40 / Sgb::BORDER_H) + (((x + y) & 15) < 8 ? 6 : 0);
    return ((24 + shade / 2) << 24) | ((26 + shade / 2) << 16) | ((48 + shade) << 8) | 0xFF;
}
}

void Sgb::compose_border(const uint32_t* game, uint32_t* out) const {
    for (int y = 0; y < BORDER_H; ++y) {
        for (int x = 0; x < BORDER_W; ++x) {
            uint32_t color = border_valid_ ? 0x000000FFu : default_border(x, y);
            if (border_valid_) {
                const uint16_t e = border_map_[(y >> 3) * 32 + (x >> 3)];
                int col = x & 7, row = y & 7;
                if (e & 0x4000) col = 7 - col;
                if (e & 0x8000) row = 7 - row;
                const uint8_t* t = &border_tiles_[(e & 0xFF) * 32];
                const int bit = 7 - col;
                const int idx = ((t[row * 2] >> bit) & 1) | (((t[row * 2 + 1] >> bit) & 1) << 1) |
                                (((t[16 + row * 2] >> bit) & 1) << 2) | (((t[16 + row * 2 + 1] >> bit) & 1) << 3);
                color = rgb555(border_pal_[((e >> 10) & 3) * 16 + idx]);
            }
            out[y * BORDER_W + x] = color;
        }
    }
    for (int y = 0; y < SCREEN_H; ++y)
        std::memcpy(&out[(y + 40) * BORDER_W + 48], &game[y * SCREEN_W], SCREEN_W * sizeof(uint32_t));
}

void Sgb::serialize(StateStream& s) {
    s.boolean(receiving_); s.boolean(bit_ready_); s.pod(bit_count_);
    s.array(packet_); s.array(command_buf_);
    s.pod(packets_expected_); s.pod(packets_got_);
    s.pod(players_); s.pod(current_player_);
    s.boolean(read_dpad_); s.boolean(read_btn_); s.pod(last_select_);
    s.array(pal_); s.array(sys_pal_); s.array(atf_); s.array(attr_);
    s.pod(mask_); s.boolean(have_frame_); s.array(frozen_);
    s.array(border_tiles_); s.array(border_map_); s.array(border_pal_); s.boolean(border_valid_);
    s.pod(pending_trn_); s.pod(pending_arg_); s.pod(pending_delay_);

    if (!s.saving()) {
        bit_count_ = std::clamp(bit_count_, 0, 128);
        packets_expected_ = std::clamp(packets_expected_, 0, 7);
        packets_got_ = std::clamp(packets_got_, 0, std::max(packets_expected_, 0));
        if (players_ != 1 && players_ != 2 && players_ != 4) players_ = 1;
        current_player_ = std::clamp(current_player_, 0, players_ - 1);
        mask_ = std::clamp(mask_, 0, 3);
        for (auto& a : attr_) a &= 3;
        if (pending_trn_ != PAL_TRN && pending_trn_ != ATTR_TRN && pending_trn_ != CHR_TRN && pending_trn_ != PCT_TRN) pending_trn_ = -1;
        pending_arg_ &= 1;
    }
}
