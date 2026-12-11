#pragma once
#include <cstdint>
#include <array>
#include <memory>
#include "cartridge.hpp"

class APU;

class Bus {
public:
    Bus();
    void insert_cartridge(std::shared_ptr<Cartridge> cart);
    void connect_apu(APU* apu_ptr);

    // Call after a ROM has been loaded: resets memory/CGB state and picks DMG vs CGB mode.
    void on_cartridge_loaded();

    uint8_t read(uint16_t address) const;
    // Raw hardware-side read for the PPU: ignores OAM-DMA / PPU lockouts
    uint8_t peek(uint16_t address) const { return read_internal(address); }
    void write(uint16_t address, uint8_t value);
    void tick(int cycles);
    void set_button_state(uint8_t button_bit, bool pressed);

    uint8_t get_ly() const { return ly; }
    bool is_dma_active() const { return dma_active; }

    // --- CGB support ---
    bool is_cgb() const { return cgb_mode; }
    bool is_double_speed() const { return double_speed; }
    void try_speed_switch();   // called by CPU on STOP

    // PPU helpers (bypass CPU access lockouts). address = 0x8000-0x9FFF
    uint8_t vram_read(int bank, uint16_t address) const { return vram[(bank & 1) * 0x2000 + (address & 0x1FFF)]; }
    uint32_t cgb_bg_color(int palette, int color_idx) const;   // returns 0xRRGGBBAA
    uint32_t cgb_obj_color(int palette, int color_idx) const;

private:
    uint8_t read_internal(uint16_t address) const;  // no DMA / PPU lockouts
    static size_t wram_index(uint16_t address, int bank);
    void reset_state(bool cgb);
    void copy_hdma_block();

    std::array<uint8_t, 0x10000> memory{};
    std::array<uint8_t, 0x4000> vram{};   // 2 x 8KB
    std::array<uint8_t, 0x8000> wram{};   // 8 x 4KB
    std::shared_ptr<Cartridge> cartridge;
    APU* apu{nullptr};

    // --- CGB state ---
    bool cgb_mode{false};
    uint8_t vram_bank{0};
    uint8_t wram_bank{1};
    std::array<uint8_t, 64> bg_pal{};
    std::array<uint8_t, 64> obj_pal{};
    uint8_t bcps{0};
    uint8_t ocps{0};
    bool double_speed{false};
    uint8_t key1{0};
    // HDMA
    uint16_t hdma_src{0};
    uint16_t hdma_dst{0};
    int hdma_blocks{0};        // remaining 16-byte blocks
    bool hdma_active{false};   // HBlank DMA running

    // --- Timer Subsystem State ---
    uint16_t internal_div{0xABCC};
    uint8_t tima{0};
    uint8_t tma{0};
    uint8_t tac{0};

    bool prev_timer_bit{false};
    bool tima_overflow_queued{false};
    int tima_reload_delay{0};

    // --- Display / PPU State ---
    uint8_t ly{0};
    uint8_t lcdc{0x91};
    uint8_t bgp{0xFC};
    int scanline_cycles{0};

    // --- Joypad ---
    uint8_t joypad_directions{0x0F};
    uint8_t joypad_buttons{0x0F};
    uint8_t joypad_select{0x30};

    // --- OAM DMA ---
    bool dma_active{false};
    uint16_t dma_source{0};
    uint8_t dma_byte_index{0};
    int dma_delay{0};

    void check_timer_falling_edge();
};