#include "bus.hpp"
#include "apu.hpp"
#include <iostream>

static uint32_t rgb555_to_rgba(uint16_t c) {
    uint32_t r = c & 0x1F, g = (c >> 5) & 0x1F, b = (c >> 10) & 0x1F;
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

    double_speed = false;
    key1 = 0;
    hdma_src = hdma_dst = 0;
    hdma_blocks = 0;
    hdma_active = false;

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

void Bus::on_cartridge_loaded() {
    reset_state(cartridge && cartridge->is_cgb());
    if (apu) apu->reset(cgb_mode);   // DMG vs CGB sound behaviour + post-boot register state
}

void Bus::insert_cartridge(std::shared_ptr<Cartridge> cart) {
    cartridge = cart;
}

void Bus::connect_apu(APU* apu_ptr) {
    apu = apu_ptr;
}

uint32_t Bus::cgb_bg_color(int palette, int color_idx) const {
    int o = (palette & 7) * 8 + (color_idx & 3) * 2;
    return rgb555_to_rgba(bg_pal[o] | (bg_pal[o + 1] << 8));
}

uint32_t Bus::cgb_obj_color(int palette, int color_idx) const {
    int o = (palette & 7) * 8 + (color_idx & 3) * 2;
    return rgb555_to_rgba(obj_pal[o] | (obj_pal[o + 1] << 8));
}

void Bus::try_speed_switch() {
    if (cgb_mode && (key1 & 0x01)) {
        double_speed = !double_speed;
        key1 &= ~0x01;
        internal_div = 0;
        check_timer_falling_edge();
    }
}

size_t Bus::wram_index(uint16_t address, int bank) {
    uint16_t m = (address >= 0xE000) ? static_cast<uint16_t>(address - 0x2000) : address; // echo RAM
    int b = (m < 0xD000) ? 0 : bank;
    return static_cast<size_t>(b) * 0x1000 + (m & 0x0FFF);
}

void Bus::copy_hdma_block() {
    for (int i = 0; i < 16; ++i) {
        uint8_t v = read_internal(static_cast<uint16_t>(hdma_src + i));
        vram[vram_bank * 0x2000 + ((hdma_dst + i) & 0x1FFF)] = v;
    }
    hdma_src += 16;
    hdma_dst = (hdma_dst + 16) & 0x1FF0;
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

uint8_t Bus::read(uint16_t address) const {
    // 1. OAM DMA Lockout
    if (dma_active && dma_delay == 0) {
        if (address < 0xFF80 || address > 0xFFFE) {
            return 0xFF;
        }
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

    return read_internal(address);
}

uint8_t Bus::read_internal(uint16_t address) const {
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
        return result;
    }

    // Timers
    if (address == 0xFF04) return static_cast<uint8_t>(internal_div >> 8);
    if (address == 0xFF05) return tima;
    if (address == 0xFF06) return tma;
    if (address == 0xFF07) return tac | 0xF8;

    // LCD / PPU Registers
    if (address == 0xFF44) return ly;

    // Interrupt Request Register
    if (address == 0xFF0F) return memory[address] | 0xE0;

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
        dma_source = static_cast<uint16_t>(value) << 8;
        dma_active = true;
        dma_byte_index = 0;
        dma_delay = 4;
        return;
    }

    if (dma_active && dma_delay == 0) {
        if (address < 0xFF80 || address > 0xFFFE) {
            return;
        }
    }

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
        return;
    }

    // Timers
    if (address == 0xFF04) {
        internal_div = 0;
        check_timer_falling_edge();
        return;
    }
    if (address == 0xFF05) {
        if (tima_reload_delay > 0) {
            tima_overflow_queued = false;
            tima_reload_delay = 0;
        }
        tima = value;
        return;
    }
    if (address == 0xFF06) {
        tma = value;
        if (tima_reload_delay > 0 && tima == 0x00) {
            tima = value;
        }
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
    if (address == 0xFF44) { ly = 0; return; }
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
                } else {
                    while (hdma_blocks > 0) {     // General purpose DMA: copy everything now
                        copy_hdma_block();
                        hdma_blocks--;
                    }
                }
                return;
            case 0xFF68: bcps = value & 0xBF; return;
            case 0xFF69:
                bg_pal[bcps & 0x3F] = value;
                if (bcps & 0x80) bcps = 0x80 | ((bcps + 1) & 0x3F);
                return;
            case 0xFF6A: ocps = value & 0xBF; return;
            case 0xFF6B:
                obj_pal[ocps & 0x3F] = value;
                if (ocps & 0x80) ocps = 0x80 | ((ocps + 1) & 0x3F);
                return;
            case 0xFF70: wram_bank = (value & 0x07) ? (value & 0x07) : 1; return;
            default: break;
        }
    }

    // Serial Data Output
    if (address == 0xFF02 && value == 0x81) {
        char c = static_cast<char>(memory[0xFF01]);
        std::cout << c << std::flush;
        memory[0xFF02] = 0;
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
    // 0. OAM DMA (runs in CPU cycles)
    for (int c = 0; c < cycles; ++c) {
        if (dma_active) {
            if (dma_delay > 0) {
                dma_delay--;
            } else {
                if ((dma_byte_index < 0xA0) && (c % 4 == 0)) {
                    uint8_t byte_val = read_internal(static_cast<uint16_t>(dma_source + dma_byte_index));
                    memory[0xFE00 + dma_byte_index] = byte_val;
                    dma_byte_index++;

                    if (dma_byte_index >= 0xA0) {
                        dma_active = false;
                    }
                }
            }
        }
    }

    // 1. Timers (run at CPU speed, so 2x faster in double speed mode)
    for (int i = 0; i < cycles; ++i) {
        if (tima_overflow_queued) {
            tima_reload_delay--;
            if (tima_reload_delay == 0) {
                tima = tma;
                memory[0xFF0F] |= 0x04;
                tima_overflow_queued = false;
            }
        }

        internal_div++;
        check_timer_falling_edge();
    }

    // 2. Display (PPU clock does not change in double speed)
    int ppu_cycles = double_speed ? cycles / 2 : cycles;

    bool lcd_enabled = (memory[0xFF40] & 0x80) != 0;

    if (!lcd_enabled) {
        scanline_cycles = 0;
        ly = 0;
        memory[0xFF41] = (memory[0xFF41] & 0x78) | 0x80;
        return;
    }

    uint8_t stat = memory[0xFF41];
    uint8_t current_mode = stat & 0x03;
    uint8_t new_mode = current_mode;
    bool req_stat_interrupt = false;

    scanline_cycles += ppu_cycles;

    if (scanline_cycles >= 456) {
        scanline_cycles -= 456;
        ly++;
        if (ly > 153) ly = 0;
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
        if (scanline_cycles < 80)       new_mode = 2;
        else if (scanline_cycles < 252) new_mode = 3;
        else                            new_mode = 0;
    }

    if (new_mode != current_mode) {
        if (new_mode == 1) {
            memory[0xFF0F] |= 0x01;
            if (stat & 0x10) req_stat_interrupt = true;
        } else if (new_mode == 2) {
            if (stat & 0x20) req_stat_interrupt = true;
        } else if (new_mode == 0) {
            if (stat & 0x08) req_stat_interrupt = true;

            // HBlank DMA: one 16-byte block per HBlank
            if (cgb_mode && hdma_active && ly < 144) {
                copy_hdma_block();
                if (--hdma_blocks <= 0) {
                    hdma_blocks = 0;
                    hdma_active = false;
                }
            }
        }
    }

    if (req_stat_interrupt) memory[0xFF0F] |= 0x02;

    memory[0xFF41] = (stat & 0xFC) | new_mode;
}