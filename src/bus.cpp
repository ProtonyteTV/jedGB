#include "bus.hpp"
#include "ppu.hpp"
#include <algorithm>
#include "apu.hpp"
#include "state.hpp"
#include <iostream>

static uint32_t rgb555_to_rgba(uint16_t c, bool correct) {
    uint32_t r = c & 0x1F, g = (c >> 5) & 0x1F, b = (c >> 10) & 0x1F;
    if (correct) {                                   // approximates the CGB LCD's colour mixing
        uint32_t R = (r * 13 + g * 2 + b) >> 4;
        uint32_t G = (g * 3 + b) >> 2;
        uint32_t B = (r * 3 + g * 2 + b * 11) >> 4;
        r = R > 31 ? 31 : R; g = G > 31 ? 31 : G; b = B > 31 ? 31 : B;
    }
    r = (r << 3) | (r >> 2);
    g = (g << 3) | (g >> 2);
    b = (b << 3) | (b >> 2);
    return (r << 24) | (g << 16) | (b << 8) | 0xFF;
}

Bus::Bus() {
    reset_state(false);
}

void Bus::reset_state(bool cgb) {
    cgb_mode = cgb;
    compat_ = false;
    memory.fill(0);
    memory[0xFF41] = 0x80; // STAT default (Bit 7 is always 1)

    // Post-boot-ROM hardware state (we skip the boot ROM). The LCD must be ON, otherwise
    // LY never advances and games that wait for VBlank before touching the LCD hang forever.
    memory[0xFF40] = 0x91; // LCDC
    memory[0xFF47] = 0xFC; // BGP
    memory[0xFF48] = 0xFF; // OBP0
    memory[0xFF49] = 0xFF; // OBP1
    memory[0xFF0F] = 0x01; // IF (VBlank pending)
    vram.fill(0);
    wram.fill(0);
    vram_bank = 0;
    wram_bank = 1;

    for (int i = 0; i < 64; i += 2) { // all white (0x7FFF)
        bg_pal[i] = 0xFF;  bg_pal[i + 1] = 0x7F;
        obj_pal[i] = 0xFF; obj_pal[i + 1] = 0x7F;
    }
    bcps = ocps = 0;
    rebuild_color_cache();

    double_speed = false;
    key1 = 0;
    hdma_src = hdma_dst = 0;
    hdma_blocks = 0;
    hdma_active = false;
    hdma_pending = false;
    dma_stall = 0;
    gdma_left = gdma_clock = 0;
    cpu_halted_ = hblank_served_ = false;

    tima = tma = tac = 0;
    prev_timer_bit = false;
    tima_overflow_queued = false;
    tima_reload_delay = 0;

    ly = 0;
    scanline_cycles = 0;
    dma_active = false;
    dma_delay = 0;
    dma_byte_index = 0;
}

bool Bus::set_boot_rom(const uint8_t* data, size_t size) {
    if (!data) return false;
    if (size == 0x100)  { boot_dmg_.assign(data, data + size); return true; }
    if (size == 0x900)  { boot_cgb_.assign(data, data + size); return true; }
    return false;
}

// The DMG boot ROM leaves the cartridge header's logo and a (R) mark in video memory
void Bus::load_boot_logo() {
    if (!cartridge || !cartridge->is_loaded()) return;
    int at = 0x0010;                                   // tile 1 onwards
    for (uint16_t i = 0x104; i < 0x134; ++i) {
        const uint8_t byte = cartridge->read(i);
        for (int half = 4; half >= 0; half -= 4) {
            uint8_t wide = 0;                          // each bit is doubled horizontally
            for (int b = 3; b >= 0; --b) wide = static_cast<uint8_t>((wide << 2) | (((byte >> (half + b)) & 1) * 3));
            vram[at] = vram[at + 2] = wide;            // and vertically; only the low plane is written
            at += 4;
        }
    }
    static constexpr uint8_t mark[8] = {0x3C, 0x42, 0xB9, 0xA5, 0xB9, 0xA5, 0x42, 0x3C};
    for (int i = 0; i < 8; ++i) vram[0x0190 + i * 2] = mark[i];
    for (int i = 0; i < 12; ++i) {
        vram[0x1904 + i] = static_cast<uint8_t>(i + 1);
        vram[0x1924 + i] = static_cast<uint8_t>(i + 13);
    }
    vram[0x1910] = 0x19;
}

// Hardware as it is at power-on, for when a real boot ROM is going to run
void Bus::power_on_state() {
    memory[0xFF40] = 0x00;   // LCD off
    memory[0xFF47] = memory[0xFF48] = memory[0xFF49] = 0x00;
    memory[0xFF0F] = 0x00;
    memory[0xFF41] = 0x80;
    internal_div = 0;
    prev_timer_bit = false;
}

void Bus::on_cartridge_loaded() {
    reset_state(cartridge && cartridge->is_cgb());
    // CGB games need the CGB boot ROM. Other games use the DMG one if loaded, else the CGB one as on a
    // real Game Boy Color. Super Game Boy games are left alone: that is a different machine.
    if (cgb_mode) boot_sel_ = boot_cgb_.empty() ? 0 : 2;
    else if (!boot_dmg_.empty()) boot_sel_ = 1;
    else boot_sel_ = (boot_cgb_.empty() || sgb_wanted()) ? 0 : 2;
    if (boot_sel_ == 2) cgb_mode = true;          // Color hardware until the boot ROM hands over
    if (boot_sel_) power_on_state();
    else if (!cgb_mode) load_boot_logo();
    sgb_.reset();
    sgb_active_ = sgb_wanted();
    serial_active_ = false; serial_bits_ = 0; serial_prev_ = false;
    if (apu) {
        apu->reset(cgb_mode);   // DMG vs CGB sound behaviour + post-boot register state
        if (boot_sel_) apu->write(0xFF26, 0x00);   // the boot ROM powers the sound hardware up itself
    }
}

void Bus::insert_cartridge(std::shared_ptr<Cartridge> cart) {
    cartridge = cart;
}

void Bus::connect_apu(APU* apu_ptr) {
    apu = apu_ptr;
}

void Bus::rebuild_color_cache() {
    for (int i = 0; i < 32; ++i) {
        bg_rgba_[i]  = rgb555_to_rgba(static_cast<uint16_t>(bg_pal[i * 2]  | (bg_pal[i * 2 + 1]  << 8)), color_correct_);
        obj_rgba_[i] = rgb555_to_rgba(static_cast<uint16_t>(obj_pal[i * 2] | (obj_pal[i * 2 + 1] << 8)), color_correct_);
    }
}

void Bus::set_color_correction(bool on) {
    color_correct_ = on;
    rebuild_color_cache();
}

void Bus::serialize(StateStream& s) {
    s.boolean(cgb_mode);
    s.pod(vram_bank);
    s.pod(wram_bank);
    s.bytes(memory.data(), memory.size());
    s.bytes(vram.data(), vram.size());
    s.bytes(wram.data(), wram.size());
    s.bytes(bg_pal.data(), bg_pal.size());
    s.bytes(obj_pal.data(), obj_pal.size());
    s.pod(bcps);
    s.pod(ocps);
    s.boolean(double_speed);
    s.pod(key1);
    s.pod(hdma_src);
    s.pod(hdma_dst);
    s.pod(hdma_blocks);
    s.boolean(hdma_active);
    s.pod(internal_div);
    s.pod(tima);
    s.pod(tma);
    s.pod(tac);
    s.boolean(prev_timer_bit);
    s.boolean(tima_overflow_queued);
    s.pod(tima_reload_delay);
    s.pod(ly);
    s.pod(lcdc);
    s.pod(bgp);
    s.pod(scanline_cycles);
    s.pod(joypad_select);            // held-button state is NOT saved: it follows the real keys
    s.boolean(dma_active);
    s.pod(dma_source);
    s.pod(dma_byte_index);
    s.pod(dma_delay);

    if (s.version() >= 2) {
        s.boolean(serial_active_);
        s.pod(serial_bits_);
        s.pod(serial_out_);
        s.boolean(serial_prev_);
        uint8_t sel = boot_sel_;
        s.pod(sel);
        sgb_.serialize(s);
        if (s.version() >= 3) s.boolean(compat_);
        else if (!s.saving()) compat_ = false;
        if (!s.saving()) {
            if (serial_bits_ < 0 || serial_bits_ > 7) serial_bits_ = 0;
            // A state taken while the boot ROM was running needs that boot ROM to be loaded
            if (sel == 1 && boot_dmg_.empty()) s.fail();
            else if (sel == 2 && boot_cgb_.empty()) s.fail();
            else if (sel > 2) s.fail();
            else boot_sel_ = sel;
        }
    } else if (!s.saving()) {
        serial_active_ = false; serial_bits_ = 0; boot_sel_ = 0; compat_ = false;
    }

    if (!s.saving()) {
        hdma_pending = false;
        dma_stall = 0;
        gdma_left = gdma_clock = 0;     // finished before the state was saved
        hblank_served_ = false;
        vram_bank &= 1;
        wram_bank &= 7; if (wram_bank == 0) wram_bank = 1;
        if (ly > 153) ly = 0;
        if (scanline_cycles < 0 || scanline_cycles >= 456) scanline_cycles = 0;
        // Mode 3 progress isn't saved: a line still being drawn is replayed from the left
        m3_len_ = 172; m3_dots_ = 0;
        m3_state_ = (scanline_cycles > MODE3_START && (memory[0xFF41] & 0x03) == 0) ? 2 : 0;
        if (hdma_blocks < 0 || hdma_blocks > 128) hdma_blocks = 0;
        hdma_dst &= 0x1FF0;
        if (dma_byte_index > 0xA0) dma_byte_index = 0xA0;
        if (tima_reload_delay < 0 || tima_reload_delay > 4) { tima_reload_delay = 0; tima_overflow_queued = false; }
        rebuild_color_cache();
    }
}

void Bus::try_speed_switch() {
    if (cgb_mode && (key1 & 0x01)) {
        double_speed = !double_speed;
        key1 &= ~0x01;
        internal_div = 0;
        check_timer_falling_edge();
        serial_edge();
    }
}

size_t Bus::wram_index(uint16_t address, int bank) {
    uint16_t m = (address >= 0xE000) ? static_cast<uint16_t>(address - 0x2000) : address; // echo RAM
    int b = (m < 0xD000) ? 0 : bank;
    return static_cast<size_t>(b) * 0x1000 + (m & 0x0FFF);
}

void Bus::copy_hdma_byte(int offset) {
    uint8_t v = read_internal(static_cast<uint16_t>(hdma_src + offset));
    vram[vram_bank * 0x2000 + ((hdma_dst + offset) & 0x1FFF)] = v;
}

void Bus::copy_hdma_block() {
    for (int i = 0; i < 16; ++i) copy_hdma_byte(i);
    hdma_src += 16;
    hdma_dst = (hdma_dst + 16) & 0x1FF0;
    // 8 us per block in real time: 8 M-cycles, or 16 in double speed
    dma_stall += double_speed ? 64 : 32;
}

int Bus::take_dma_stall(int max_cycles) {
    int n = dma_stall < max_cycles ? dma_stall : max_cycles;
    dma_stall -= n;
    // General-purpose DMA moves 2 bytes per M-cycle (1 in double speed) while the CPU waits
    if (gdma_left > 0) {
        const int per_byte = double_speed ? 4 : 2;
        for (gdma_clock += n; gdma_clock >= per_byte && gdma_left > 0; gdma_clock -= per_byte) {
            copy_hdma_byte((16 - gdma_left % 16) % 16);
            if (--gdma_left % 16 == 0) {
                hdma_src += 16;
                hdma_dst = (hdma_dst + 16) & 0x1FF0;
                if (hdma_blocks > 0) --hdma_blocks;
            }
        }
    }
    return n;
}

// The block for an H-Blank that starts during HALT is skipped, unless the CPU wakes before it ends
void Bus::set_cpu_halted(bool halted) {
    const bool woke = cpu_halted_ && !halted;
    cpu_halted_ = halted;
    if (woke && cgb_mode && hdma_active && !hblank_served_ && ly < 144 &&
        (memory[0xFF40] & 0x80) && (memory[0xFF41] & 0x03) == 0)
        hdma_pending = true;
}

void Bus::run_hblank_dma() {
    if (!hdma_pending) return;
    hdma_pending = false;
    if (cpu_halted_) return;
    hblank_served_ = true;
    copy_hdma_block();
    if (--hdma_blocks <= 0) {
        hdma_blocks = 0;
        hdma_active = false;
    }
}

// The serial clock is a bit of the divider (8192 Hz, or 262144 Hz on CGB with SC bit 1): one bit is
// shifted on each falling edge.
void Bus::serial_edge() {
    const bool cur = ((internal_div >> (serial_fast() ? 3 : 8)) & 1) != 0;
    if (serial_prev_ && !cur && serial_active_ && (memory[0xFF02] & 0x01)) serial_shift();
    serial_prev_ = cur;
}

void Bus::serial_shift() {
    memory[0xFF01] = static_cast<uint8_t>((memory[0xFF01] << 1) | 1);   // nothing connected = 1s come in
    if (++serial_bits_ < 8) return;

    serial_active_ = false;
    memory[0xFF02] &= 0x7F;
    if (serial_cb_) {
        int in = serial_cb_(serial_user_, serial_out_);
        if (in >= 0) memory[0xFF01] = static_cast<uint8_t>(in);
    }
    memory[0xFF0F] |= 0x08;
}

int Bus::serial_receive(uint8_t in) {
    if (!serial_active_ || (memory[0xFF02] & 0x01)) return -1;   // not waiting for an external clock
    const uint8_t out = memory[0xFF01];
    memory[0xFF01] = in;
    serial_active_ = false;
    memory[0xFF02] &= 0x7F;
    memory[0xFF0F] |= 0x08;
    return out;
}

void Bus::check_timer_falling_edge() {
    static constexpr int bit_for_tac[4] = {9, 3, 5, 7};

    int bit = bit_for_tac[tac & 0x03];
    bool tac_enabled = (tac & 0x04) != 0;
    bool current_bit = tac_enabled && ((internal_div >> bit) & 1);

    if (prev_timer_bit && !current_bit) {
        tima++;
        if (tima == 0) {
            tima_overflow_queued = true;
            tima_reload_delay = 4;
        }
    }

    prev_timer_bit = current_bit;
}

// OAM DMA occupies one memory bus. Game Boy: video RAM, or cartridge + work RAM. Color: work RAM is separate.
bool Bus::dma_conflict(uint16_t address) const {
    if (address >= 0xFE00) return false;
    const auto bus_of = [this](uint16_t a) {
        if (a >= 0x8000 && a <= 0x9FFF) return 1;
        return (cgb_mode && a >= 0xC000) ? 2 : 0;
    };
    return bus_of(address) == bus_of(dma_source);
}

uint8_t Bus::read(uint16_t address) const {
    // 1. OAM DMA Lockout
    if (dma_locked()) {
        if (address >= 0xFE00 && address < 0xFF00) return 0xFF;
        // A read on the bus the DMA is using sees the byte being transferred
        if (dma_conflict(address))
            return read_internal(static_cast<uint16_t>(dma_source + (dma_byte_index ? dma_byte_index - 1 : 0)));
    }

    uint8_t stat = memory[0xFF41];
    uint8_t mode = stat & 0x03;
    bool lcd_enabled = (memory[0xFF40] & 0x80) != 0;

    // 2. PPU Memory Lockouts
    if (address >= 0x8000 && address <= 0x9FFF) {
        if (lcd_enabled && mode == 3) return 0xFF;
    }
    if (address >= 0xFE00 && address <= 0xFE9F) {
        if (lcd_enabled && (mode == 2 || mode == 3)) return 0xFF;
    }
    // CGB palette data can't be reached while the PPU is drawing with it (the index registers can)
    if (cgb_mode && (address == 0xFF69 || address == 0xFF6B)) {
        if (lcd_enabled && mode == 3) return 0xFF;
    }

    return read_internal(address);
}

uint8_t Bus::read_internal(uint16_t address) const {
    // Boot ROM overlays the cartridge until the game's first write to FF50
    if (boot_sel_ == 1 && address < 0x100) return boot_dmg_[address];
    if (boot_sel_ == 2 && (address < 0x100 || (address >= 0x200 && address < 0x900))) return boot_cgb_[address];

    // ROM and Save RAM
    if ((address < 0x8000 || (address >= 0xA000 && address <= 0xBFFF)) && cartridge && cartridge->is_loaded()) {
        return cartridge->read(address);
    }

    // VRAM (banked on CGB)
    if (address >= 0x8000 && address <= 0x9FFF) {
        return vram[vram_bank * 0x2000 + (address & 0x1FFF)];
    }

    // WRAM + Echo RAM (banked on CGB)
    if (address >= 0xC000 && address <= 0xFDFF) {
        return wram[wram_index(address, wram_bank)];
    }

    // APU Audio Registers (0xFF10 - 0xFF3F)
    if (address >= 0xFF10 && address <= 0xFF3F) {
        if (apu) return apu->read(address);
        return 0x00;
    }

    // Joypad
    if (address == 0xFF00) {
        uint8_t result = 0xC0 | (joypad_select & 0x30);

        bool select_directions = !(joypad_select & 0x10);
        bool select_buttons    = !(joypad_select & 0x20);

        if (select_directions && select_buttons) {
            result |= (joypad_directions & joypad_buttons & 0x0F);
        } else if (select_directions) {
            result |= (joypad_directions & 0x0F);
        } else if (select_buttons) {
            result |= (joypad_buttons & 0x0F);
        } else {
            result |= 0x0F;
        }
        if (sgb_active_) {                       // multi-player pad IDs
            int o = sgb_.joyp_read(joypad_select, result & 0x0F);
            if (o >= 0) result = static_cast<uint8_t>(0xC0 | (joypad_select & 0x30) | (o & 0x0F));
        }
        return result;
    }

    // Serial port
    if (address == 0xFF02) return memory[0xFF02] | (cgb_mode ? 0x7C : 0x7E);
    if (address == 0xFF50) return 0xFF;              // write-only

    // Timers
    if (address == 0xFF04) return static_cast<uint8_t>(internal_div >> 8);
    if (address == 0xFF05) return tima;
    if (address == 0xFF06) return tma;
    if (address == 0xFF07) return tac | 0xF8;

    // LCD / PPU Registers
    if (address == 0xFF44) return ly;

    // Interrupt Request Register
    if (address == 0xFF0F) return memory[address] | 0xE0;

    // Addresses with no register behind them read as all ones
    if (address == 0xFF03 || (address >= 0xFF08 && address <= 0xFF0E) ||
        (!cgb_mode && address >= 0xFF4C && address <= 0xFF7F && address != 0xFF50)) return 0xFF;

    // CGB registers
    if (cgb_mode) {
        switch (address) {
            case 0xFF4D: return (double_speed ? 0x80 : 0x00) | 0x7E | (key1 & 0x01);
            case 0xFF4F: return 0xFE | vram_bank;
            case 0xFF51: case 0xFF52: case 0xFF53: case 0xFF54: return 0xFF;
            case 0xFF55:
                if (hdma_active) return static_cast<uint8_t>((hdma_blocks - 1) & 0x7F);
                if (hdma_blocks > 0) return static_cast<uint8_t>(0x80 | ((hdma_blocks - 1) & 0x7F)); // terminated early
                return 0xFF;
            case 0xFF68: return bcps | 0x40;
            case 0xFF69: return bg_pal[bcps & 0x3F];
            case 0xFF6A: return ocps | 0x40;
            case 0xFF6B: return obj_pal[ocps & 0x3F];
            case 0xFF76: case 0xFF77: return apu ? apu->read(address) : 0x00;   // PCM12 / PCM34
            case 0xFF56: return (memory[0xFF56] & 0xC1) | 0x3E;   // IR port: bit 1 = 1 means "no light seen"
            case 0xFF6C: return 0xFE | (memory[0xFF6C] & 0x01);   // OPRI
            case 0xFF70: return 0xF8 | wram_bank;
            case 0xFF75: return memory[0xFF75] | 0x8F;
            default: break;
        }
    }

    return memory[address];
}

void Bus::write(uint16_t address, uint8_t value) {
    // 1. OAM DMA Trigger / Lockout
    if (address == 0xFF46) {
        memory[0xFF46] = value;                     // reads back the last value written
        dma_restart_ = dma_locked();                // a restart keeps memory locked while it waits
        dma_source = static_cast<uint16_t>(value) << 8;
        if (dma_source >= 0xE000) dma_source -= 0x2000;   // E000-FFFF reads work RAM
        dma_active = true;
        dma_byte_index = 0;
        dma_delay = 4;
        return;
    }

    if (dma_locked() && ((address >= 0xFE00 && address < 0xFF00) || dma_conflict(address))) return;

    uint8_t stat = memory[0xFF41];
    uint8_t mode = stat & 0x03;
    bool lcd_enabled = (memory[0xFF40] & 0x80) != 0;

    // 2. PPU Memory Lockouts
    if (address >= 0x8000 && address <= 0x9FFF) {
        if (lcd_enabled && mode == 3) return;
    }
    if (address >= 0xFE00 && address <= 0xFE9F) {
        if (lcd_enabled && (mode == 2 || mode == 3)) return;
    }
    if (cgb_mode && (address == 0xFF69 || address == 0xFF6B)) {
        if (lcd_enabled && mode == 3) {
            uint8_t& index = address == 0xFF69 ? bcps : ocps;      // the byte is lost, but the index still moves on
            if (index & 0x80) index = 0x80 | ((index + 1) & 0x3F);
            return;
        }
    }

    // ROM and Save RAM Registers
    if ((address < 0x8000 || (address >= 0xA000 && address <= 0xBFFF)) && cartridge) {
        cartridge->write(address, value);
        return;
    }

    // VRAM
    if (address >= 0x8000 && address <= 0x9FFF) {
        vram[vram_bank * 0x2000 + (address & 0x1FFF)] = value;
        return;
    }

    // WRAM + Echo RAM
    if (address >= 0xC000 && address <= 0xFDFF) {
        wram[wram_index(address, wram_bank)] = value;
        return;
    }

    // APU
    if (address >= 0xFF10 && address <= 0xFF3F) {
        if (apu) apu->write(address, value);
        return;
    }

    // Joypad
    if (address == 0xFF00) {
        joypad_select = value & 0x30;
        if (sgb_active_) sgb_.on_joyp_write(value);
        return;
    }

    // Boot ROM switch-off (one way: it can't be mapped back in)
    if (address == 0xFF50) {
        if (value) {
            if (boot_sel_ == 2 && cartridge && !cartridge->is_cgb()) {   // lock the CGB features
                cgb_mode = false;
                compat_ = true;
                vram_bank = 0;
                wram_bank = 1;
                double_speed = false;
                key1 = 0;
                hdma_active = false;
                hdma_pending = false;
                hdma_blocks = 0;
                gdma_left = 0;
            }
            boot_sel_ = 0;
            memory[0xFF50] = 1;
        }
        return;
    }

    // Timers
    if (address == 0xFF04) {
        internal_div = 0;
        check_timer_falling_edge();
        serial_edge();
        return;
    }
    if (address == 0xFF05) {
        if (tima_reloaded_) return;                 // the reload wins over a write in the same cycle
        if (tima_reload_delay > 0) {
            tima_overflow_queued = false;
            tima_reload_delay = 0;
        }
        tima = value;
        return;
    }
    if (address == 0xFF06) {
        tma = value;
        if (tima_reloaded_) tima = value;           // the new TMA is what gets loaded
        return;
    }
    if (address == 0xFF07) {
        tac = value & 0x07;
        check_timer_falling_edge();
        return;
    }

    // LCD / PPU Registers
    if (address == 0xFF40) { memory[0xFF40] = value; return; }
    if (address == 0xFF41) {
        memory[0xFF41] = (memory[0xFF41] & 0x07) | (value & 0x78) | 0x80;
        return;
    }
    if (address == 0xFF44) return;                 // LY is read-only
    if (address == 0xFF45) { memory[0xFF45] = value; return; }
    if (address == 0xFF47) { memory[0xFF47] = value; return; }
    if (address == 0xFF48) { memory[0xFF48] = value; return; }
    if (address == 0xFF49) { memory[0xFF49] = value; return; }

    // CGB registers
    if (cgb_mode) {
        switch (address) {
            case 0xFF4D: key1 = (key1 & 0xFE) | (value & 0x01); return;
            case 0xFF4F: vram_bank = value & 0x01; return;
            case 0xFF51: hdma_src = (hdma_src & 0x00F0) | (static_cast<uint16_t>(value) << 8); return;
            case 0xFF52: hdma_src = (hdma_src & 0xFF00) | (value & 0xF0); return;
            case 0xFF53: hdma_dst = (hdma_dst & 0x00F0) | (static_cast<uint16_t>(value & 0x1F) << 8); return;
            case 0xFF54: hdma_dst = (hdma_dst & 0x1F00) | (value & 0xF0); return;
            case 0xFF55:
                if (hdma_active && !(value & 0x80)) { // cancel running HBlank DMA
                    hdma_active = false;
                    return;
                }
                hdma_blocks = (value & 0x7F) + 1;
                if (value & 0x80) {
                    hdma_active = true;           // copies 16 bytes each HBlank
                    // Started inside H-Blank (or with the LCD off): the first block goes now
                    if (mode == 0 && ly < 144) {
                        hdma_pending = true;
                        run_hblank_dma();
                    }
                } else {
                    // General purpose DMA: the CPU waits while take_dma_stall() copies
                    gdma_left = hdma_blocks * 16;
                    gdma_clock = 0;
                    dma_stall += hdma_blocks * (double_speed ? 64 : 32);
                }
                return;
            case 0xFF68: bcps = value & 0xBF; return;
            case 0xFF69:
                bg_pal[bcps & 0x3F] = value;
                { int e = (bcps & 0x3F) >> 1;
                  bg_rgba_[e] = rgb555_to_rgba(static_cast<uint16_t>(bg_pal[e * 2] | (bg_pal[e * 2 + 1] << 8)), color_correct_); }
                if (bcps & 0x80) bcps = 0x80 | ((bcps + 1) & 0x3F);
                return;
            case 0xFF6A: ocps = value & 0xBF; return;
            case 0xFF6B:
                obj_pal[ocps & 0x3F] = value;
                { int e = (ocps & 0x3F) >> 1;
                  obj_rgba_[e] = rgb555_to_rgba(static_cast<uint16_t>(obj_pal[e * 2] | (obj_pal[e * 2 + 1] << 8)), color_correct_); }
                if (ocps & 0x80) ocps = 0x80 | ((ocps + 1) & 0x3F);
                return;
            case 0xFF70: wram_bank = (value & 0x07) ? (value & 0x07) : 1; return;
            default: break;
        }
    }

    // Serial port: SC bit 7 = transfer in progress, bit 0 = internal clock, bit 1 = fast clock (CGB)
    if (address == 0xFF02) {
        const uint8_t v = value & (cgb_mode ? 0x83 : 0x81);
        memory[0xFF02] = v;
        serial_prev_ = ((internal_div >> (serial_fast() ? 3 : 8)) & 1) != 0;
        if (v & 0x80) {
            serial_active_ = true;
            serial_bits_ = 0;
            serial_out_ = memory[0xFF01];
            if ((v & 0x01) && serial_console_) std::cout << static_cast<char>(serial_out_) << std::flush;
        } else {
            serial_active_ = false;
        }
        return;
    }

    // Interrupt Request Register
    if (address == 0xFF0F) {
        memory[address] = value & 0x1F;
        return;
    }

    memory[address] = value;
}

void Bus::set_button_state(uint8_t button_bit, bool pressed) {
    bool is_action = (button_bit >= 4);
    uint8_t bit_mask = 1 << (button_bit % 4);

    uint8_t& target = is_action ? joypad_buttons : joypad_directions;
    uint8_t old_state = target;

    if (pressed) target &= ~bit_mask;
    else         target |= bit_mask;

    bool select_directions = !(joypad_select & 0x10);
    bool select_buttons    = !(joypad_select & 0x20);
    bool line_selected = (is_action && select_buttons) || (!is_action && select_directions);

    if (line_selected && (old_state & bit_mask) && !(target & bit_mask)) {
        memory[0xFF0F] |= 0x10;
    }
}

void Bus::tick(int cycles) {
    if (cartridge) cartridge->tick(cycles);

    // 0. OAM DMA (runs in CPU cycles)
    for (int c = 0; c < cycles; ++c) {
        if (dma_active) {
            if (dma_delay > 0) {
                dma_delay--;
            } else {
                // Memory stays locked for the whole M-cycle that moves the last byte
                if (c % 4 == 0 && dma_byte_index >= 0xA0) {
                    dma_active = false;
                } else if (c % 4 == 0) {
                    uint8_t byte_val = read_internal(static_cast<uint16_t>(dma_source + dma_byte_index));
                    memory[0xFE00 + dma_byte_index] = byte_val;
                    dma_byte_index++;
                }
            }
        }
    }

    // 1. Timers (run at CPU speed, so 2x faster in double speed mode)
    tima_reloaded_ = false;
    for (int i = 0; i < cycles; ++i) {
        if (tima_overflow_queued) {
            tima_reload_delay--;
            if (tima_reload_delay == 0) {
                tima = tma;
                tima_reloaded_ = true;
                memory[0xFF0F] |= 0x04;
                tima_overflow_queued = false;
            }
        }

        internal_div++;
        check_timer_falling_edge();
        serial_edge();
    }

    // 2. Display (PPU clock does not change in double speed)
    int ppu_cycles = double_speed ? cycles / 2 : cycles;

    bool lcd_enabled = (memory[0xFF40] & 0x80) != 0;

    if (!lcd_enabled) {
        scanline_cycles = 0;
        ly = 0;
        m3_state_ = 0;
        memory[0xFF41] = (memory[0xFF41] & 0x7C) | 0x80;   // the LY=LYC flag is kept while off
        return;
    }

    for (int i = 0; i < ppu_cycles; ++i) advance_dot();
}

void Bus::advance_dot() {
    uint8_t stat = memory[0xFF41];
    uint8_t current_mode = stat & 0x03;
    uint8_t new_mode = current_mode;
    bool req_stat_interrupt = false;

    ++scanline_cycles;

    if (scanline_cycles >= 456) {
        scanline_cycles -= 456;
        ly++;
        if (ly > 153) ly = 0;
        m3_state_ = 0;
        m0_irq_sent_ = false;
    }

    // Mode 3 starts after dot 84 and ends when the PPU has output the whole line
    if (ly < 144 && scanline_cycles > Bus::MODE3_START && m3_state_ != 2) {
        int dots = 1;
        if (m3_state_ == 0) {
            if (ppu_) ppu_->start_line(ly);
            m3_state_ = 1;
            m3_dots_ = 0;
            dots = scanline_cycles - MODE3_START;       // more than 1 only after loading a state
        }
        while (dots-- > 0 && m3_state_ == 1) {
            ++m3_dots_;
            if (ppu_ ? ppu_->dot() : m3_dots_ >= 172) { m3_state_ = 2; m3_len_ = m3_dots_; }
        }
        // The H-Blank STAT interrupt is raised a little before the mode bits change
        if (m3_state_ == 1 && !m0_irq_sent_ && ppu_ && ppu_->pixels_out() >= 160 - M0_IRQ_EARLY) {
            m0_irq_sent_ = true;
            if (stat & 0x08) req_stat_interrupt = true;
        }
    }

    bool lyc_match = (ly == memory[0xFF45]);
    bool prev_lyc_match = (stat & 0x04) != 0;

    if (lyc_match) {
        stat |= 0x04;
        if (!prev_lyc_match && (stat & 0x40)) req_stat_interrupt = true;
    } else {
        stat &= ~0x04;
    }

    if (ly >= 144) {
        new_mode = 1;
    } else {
        if (scanline_cycles < MODE3_START) new_mode = 2;
        else if (m3_state_ != 2)        new_mode = 3;
        else                            new_mode = 0;
    }

    // DMG: on line 0 the mode 2 interrupt comes one M-cycle later than on other lines
    const bool dmg = !cgb_mode && !compat_;
    if (dmg && ly == 0 && scanline_cycles == 4 && (stat & 0x20)) req_stat_interrupt = true;

    if (new_mode != current_mode) {
        if (new_mode == 1) {
            memory[0xFF0F] |= 0x01;
            if (sgb_active_) sgb_.on_vblank(*this);
            // On DMG the mode 2 (OAM) interrupt source also fires as line 144 begins
            if ((stat & 0x10) || (dmg && (stat & 0x20))) req_stat_interrupt = true;
        } else if (new_mode == 2) {
            if ((stat & 0x20) && !(ly == 0 && dmg)) req_stat_interrupt = true;
        } else if (new_mode == 0) {
            if ((stat & 0x08) && !m0_irq_sent_) req_stat_interrupt = true;

            // HBlank DMA: one 16-byte block per HBlank
            hblank_served_ = false;
            if (cgb_mode && hdma_active && !cpu_halted_ && ly < 144) hdma_pending = true;
        }
    }

    if (req_stat_interrupt) memory[0xFF0F] |= 0x02;

    memory[0xFF41] = (stat & 0xFC) | new_mode;
}