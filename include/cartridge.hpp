#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <ctime>

class Cartridge {
public:
    Cartridge() = default;
    ~Cartridge();

    bool load_from_file(const std::string& filename);
    bool load_from_buffer(const uint8_t* buffer, size_t size);
    void save_ram_to_file();
    void load_ram_from_file();

    uint8_t read(uint16_t address) const;
    void write(uint16_t address, uint8_t value);

    const std::string& get_title() const { return title; }
    bool is_loaded() const { return loaded; }
    uint8_t get_type() const { return cartridge_type; }
    bool is_cgb() const { return cgb; }          // header 0x143 bit 7 (0x80 = CGB enhanced, 0xC0 = CGB only)

private:
    void parse_header();
    bool is_mbc5() const { return cartridge_type >= 0x19 && cartridge_type <= 0x1E; }
    bool is_rumble() const { return cartridge_type >= 0x1C && cartridge_type <= 0x1E; }
    bool has_rtc() const { return cartridge_type == 0x0F || cartridge_type == 0x10; }

    // --- MBC3 real-time clock ---
    int64_t rtc_time{0};        // seconds counted so far (0 .. 512*86400-1)
    int64_t rtc_last{0};        // host time of last sync
    bool rtc_halt{false};
    bool rtc_carry{false};
    uint8_t rtc_latched[5]{};   // S M H DL DH
    uint8_t rtc_latch_prev{0xFF};
    void rtc_sync();
    void rtc_latch();
    uint8_t rtc_read_reg(int reg) const { return rtc_latched[reg]; }
    void rtc_write_reg(int reg, uint8_t value);

    std::vector<uint8_t> rom_data;
    std::vector<uint8_t> ram_data;
    std::string title;
    std::string save_filename;

    uint8_t cartridge_type{0};
    bool loaded{false};
    bool cgb{false};

    // MBC Registers
    uint16_t rom_bank{1};     // 9 bits for MBC5
    uint8_t ram_bank{0};
    bool ram_enabled{false};
    uint8_t banking_mode{0};
};