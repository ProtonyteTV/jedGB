#pragma once
#include <cstdint>
#include <array>
#include <memory>
#include <vector>
#include "cartridge.hpp"
#include "sgb.hpp"

class APU;
class PPU;
class StateStream;

class Bus {
public:
    Bus();
    void insert_cartridge(std::shared_ptr<Cartridge> cart);
    void connect_apu(APU* apu_ptr);
    void connect_ppu(PPU* ppu_ptr) { ppu_ = ppu_ptr; }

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
    static constexpr int M0_IRQ_EARLY = 4;             // dots
    static constexpr int MODE3_START = 84;             // dot, counted from the LY change
    int line_dot() const { return scanline_cycles; }   // PPU position within the line, 0-455
    // Mode 3 lasts as long as the PPU's fetcher needs to output 160 pixels (172 dots or more).
    // This is the length of the last line that finished drawing.
    int mode3_length() const { return m3_len_; }
    void run_hblank_dma();     // called by the PPU once the line is drawn
    void set_cpu_halted(bool halted);                          // H-Blank DMA pauses during HALT
    void restore_cpu_halted(bool halted) { cpu_halted_ = halted; }   // save-state load
    // Takes up to max_cycles of the time the CPU owes to VRAM DMA; 0 = CPU is free to run
    int take_dma_stall(int max_cycles);
    bool dma_busy() const { return dma_stall > 0 || gdma_left > 0; }   // VRAM DMA holds the CPU

    // --- CGB support ---
    bool is_cgb() const { return cgb_mode; }
    // Original Game Boy game on a Game Boy Color (after the CGB boot ROM): DMG behaviour, CGB palettes
    bool cgb_compat() const { return compat_; }
    bool is_double_speed() const { return double_speed; }
    void try_speed_switch();   // called by CPU on STOP

    // PPU helpers (bypass CPU access lockouts). address = 0x8000-0x9FFF
    uint8_t vram_read(int bank, uint16_t address) const { return vram[(bank & 1) * 0x2000 + (address & 0x1FFF)]; }
    uint32_t cgb_bg_color(int palette, int color_idx) const { return bg_rgba_[((palette & 7) << 2) | (color_idx & 3)]; }   // 0xRRGGBBAA
    uint32_t cgb_obj_color(int palette, int color_idx) const { return obj_rgba_[((palette & 7) << 2) | (color_idx & 3)]; }

    // Make CGB colours look like the real LCD instead of raw RGB555
    void set_color_correction(bool on);
    bool color_correction() const { return color_correct_; }

    // --- Serial port (link cable) ---
    // Called when an internal-clock transfer finishes. Gets the byte that was sent and returns the
    // byte received from the other side, or -1 if nothing answered (SB then reads 0xFF).
    using SerialCallback = int (*)(void* user, uint8_t sent);
    void set_serial_callback(SerialCallback cb, void* user) { serial_cb_ = cb; serial_user_ = user; }
    // The other Game Boy is the clock master: completes a waiting external-clock transfer.
    // Returns the byte we were sending, or -1 if we weren't waiting for a clock.
    int  serial_receive(uint8_t in);
    void set_serial_console(bool on) { serial_console_ = on; }

    // --- Boot ROM (optional, supplied by the user) ---
    // 256 bytes = DMG/SGB boot ROM, 2304 bytes = CGB boot ROM. Used on the next cartridge load.
    bool set_boot_rom(const uint8_t* data, size_t size);
    void clear_boot_rom() { boot_dmg_.clear(); boot_cgb_.clear(); }
    bool boot_rom_active() const { return boot_sel_ != 0; }   // still mapped over the cartridge

    // --- Super Game Boy ---
    void set_sgb_enabled(bool on) { sgb_enabled_ = on; if (!on) sgb_active_ = false; else sgb_active_ = sgb_wanted(); }
    bool sgb_enabled() const { return sgb_enabled_; }
    bool sgb_active() const { return sgb_active_; }
    Sgb& sgb() { return sgb_; }

    void serialize(StateStream& s);

private:
    bool sgb_wanted() const { return sgb_enabled_ && cartridge && cartridge->is_loaded() && cartridge->is_sgb() && !cgb_mode; }
    void serial_edge();
    void serial_shift();
    void power_on_state();
    void load_boot_logo();
    bool serial_fast() const { return cgb_mode && (memory[0xFF02] & 0x02); }

    uint8_t read_internal(uint16_t address) const;  // no DMA / PPU lockouts
    static size_t wram_index(uint16_t address, int bank);
    void reset_state(bool cgb);
    void copy_hdma_block();
    void rebuild_color_cache();
    void advance_dot();

    std::array<uint8_t, 0x10000> memory{};
    std::array<uint8_t, 0x4000> vram{};   // 2 x 8KB
    std::array<uint8_t, 0x8000> wram{};   // 8 x 4KB
    std::shared_ptr<Cartridge> cartridge;
    APU* apu{nullptr};

    // --- CGB state ---
    bool cgb_mode{false};
    bool compat_{false};
    uint8_t vram_bank{0};
    uint8_t wram_bank{1};
    std::array<uint8_t, 64> bg_pal{};
    std::array<uint8_t, 64> obj_pal{};
    uint32_t bg_rgba_[32]{};
    uint32_t obj_rgba_[32]{};
    bool color_correct_{true};
    uint8_t bcps{0};
    uint8_t ocps{0};
    bool double_speed{false};
    uint8_t key1{0};
    // HDMA
    uint16_t hdma_src{0};
    uint16_t hdma_dst{0};
    int hdma_blocks{0};        // remaining 16-byte blocks
    bool hdma_active{false};   // HBlank DMA running
    bool hdma_pending{false};  // a block is due at the end of this step
    int dma_stall{0};          // CPU cycles still halted by GDMA / HDMA
    int gdma_left{0};          // bytes general-purpose DMA still has to copy
    int gdma_clock{0};         // CPU cycles towards its next byte
    bool cpu_halted_{false};
    bool hblank_served_{false};   // a block was copied in the current H-Blank
    void copy_hdma_byte(int offset);

    // --- Serial port ---
    bool serial_active_{false};
    int  serial_bits_{0};
    uint8_t serial_out_{0};
    bool serial_prev_{false};
    SerialCallback serial_cb_{nullptr};
    void* serial_user_{nullptr};
    bool serial_console_{true};   // print bytes sent on the internal clock (test ROMs report this way)

    // --- Boot ROM ---
    std::vector<uint8_t> boot_dmg_;
    std::vector<uint8_t> boot_cgb_;
    uint8_t boot_sel_{0};         // 0 = not mapped, 1 = DMG boot ROM mapped, 2 = CGB boot ROM mapped

    // --- Super Game Boy ---
    Sgb sgb_;
    bool sgb_enabled_{true};
    bool sgb_active_{false};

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

    // Mode 3 progress for the current line
    PPU* ppu_{nullptr};
    bool dma_locked() const { return dma_active && dma_delay == 0 && (dma_byte_index > 0 || dma_restart_); }
    bool dma_conflict(uint16_t address) const;
    bool dma_restart_{false};
    bool tima_reloaded_{false};             // TIMA was reloaded from TMA in this M-cycle
    int  m3_len_{172};
    int  m3_dots_{0};
    bool m0_irq_sent_{false};
    int  m3_state_{0};                     // 0 not started, 1 drawing, 2 done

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