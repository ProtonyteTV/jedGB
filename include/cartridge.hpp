#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <ctime>

class StateStream;

// Renames `from` over `to`, replacing it in one step
bool replace_file(const std::string& from, const std::string& to);

void backup_file(const std::string& path);   // copies `path` to "<path>.bak"

class Cartridge {
public:
    Cartridge() = default;
    ~Cartridge();

    static bool is_supported_type(uint8_t type);
    bool load_from_file(const std::string& filename);
    bool load_from_buffer(const uint8_t* buffer, size_t size, const std::string& save_path = "");
    void save_ram_to_file();
    void load_ram_from_file();
    bool reset_in_memory();                  // restart the loaded ROM without touching disk; keeps battery RAM + RTC
    void flush_save();                       // writes save RAM only if it changed since the last write
    void serialize(StateStream& s);          // save-state support (RAM, bank registers, RTC)
    // Which emulator's .sav layout MBC7 and HuC3 saves are written in. Existing files are read
    // whichever it is, except MBC7's byte order, which cannot be detected. Set before loading.
    enum class SaveFormat { MGBA, SameBoy };
    void set_save_format(SaveFormat f) { save_format = f; }
    // Adds the HuC-3 buzzer, if it is sounding, to interleaved stereo samples
    void mix_tone(int16_t* stereo, size_t frames, int sample_rate, float gain);
    void set_tilt(float right, float up);    // MBC7 accelerometer, each -1..1 (0 = flat)
    // Game Boy Camera: 8-bit grayscale picture seen by the sensor; nullptr = built-in test pattern
    void set_camera_image(const uint8_t* gray, int width, int height);
    void tick(int cycles);                   // advances a camera capture

    uint8_t read(uint16_t address) const;
    void write(uint16_t address, uint8_t value);

    const std::string& get_title() const { return title; }
    bool is_loaded() const { return loaded; }
    uint8_t get_type() const { return cartridge_type; }
    const std::string& get_rom_path() const { return rom_path; }
    uint32_t get_rom_hash() const { return rom_hash; }   // identifies the ROM for save states
    bool is_sgb() const { return sgb; }          // header 0x146 = 03 and old licensee 0x14B = 33
    bool is_cgb() const { return cgb; }          // header 0x143 bit 7 (0x80 = CGB enhanced, 0xC0 = CGB only)

private:
    void parse_header();
    bool is_mbc1() const { return cartridge_type >= 0x01 && cartridge_type <= 0x03; }
    bool is_mbc2() const { return cartridge_type == 0x05 || cartridge_type == 0x06; }
    bool is_huc1() const { return cartridge_type == 0xFF; }
    bool is_rom_ram() const { return cartridge_type == 0x08 || cartridge_type == 0x09; }
    size_t low_bank() const;       // bank mapped at 0x0000-0x3FFF
    size_t high_bank() const;      // bank mapped at 0x4000-0x7FFF
    int ram_offset(uint16_t address) const;   // -1 if no RAM is mapped there
    bool is_mbc5() const { return cartridge_type >= 0x19 && cartridge_type <= 0x1E; }
    bool is_rumble() const { return cartridge_type >= 0x1C && cartridge_type <= 0x1E; }
    bool is_mmm01() const { return cartridge_type >= 0x0B && cartridge_type <= 0x0D; }
    bool is_mbc7() const { return cartridge_type == 0x22; }
    bool is_huc3() const { return cartridge_type == 0xFE; }
    bool has_rtc() const { return cartridge_type == 0x0F || cartridge_type == 0x10 || is_huc3(); }
    size_t header_base() const;    // 0, except MMM01 where the menu header is in the last 32 KB

    // --- MMM01 (multi-game cartridges; rom_bank/ram_bank/banking_mode hold the MBC1 part) ---
    struct Mmm01 {
        uint8_t rom_mid, rom_high, ram_high, rom_mask, ram_mask;
        uint8_t mapped, multiplex, mode_lock;
    } mmm{};
    void mmm01_write(uint16_t address, uint8_t value);

    // --- HuC-3 (RAM/IR/clock chip) ---
    uint8_t huc3_mode{0}, huc3_cmd{0}, huc3_resp{0}, huc3_addr{0};
    uint8_t huc3_mem[256]{};       // nybbles inside the clock MCU
    void huc3_execute();
    uint8_t huc3_tone_requests{0};   // the tone command has to arrive twice
    int     huc3_tone{-1};           // tone being played, -1 = silent
    size_t  huc3_tone_pos{0};        // samples played so far
    double  huc3_tone_phase{0};
    SaveFormat save_format{SaveFormat::MGBA};
    void huc3_load_trailer(const std::vector<uint8_t>& t);
    std::vector<uint8_t> huc3_make_trailer();

    // --- MBC7 (accelerometer + 93LC56 EEPROM) ---
    struct Mbc7 {
        uint16_t accel_x, accel_y;
        uint16_t shift, out;
        uint8_t enable2, erased, pins, dout;
        uint8_t started, done, count, read_bits, write_bits, write_all, addr, write_enabled;
    } mbc7{};
    float tilt_right{0}, tilt_up{0};
    uint8_t mbc7_read(uint16_t address) const;
    void mbc7_write(uint16_t address, uint8_t value);
    void eeprom_write_pins(uint8_t value);
    void eeprom_store(int word, uint16_t value);

    // --- MBC3 real-time clock ---
    int64_t rtc_time{0};        // seconds counted so far (0 .. 512*86400-1)
    int64_t rtc_last{0};        // host time of last sync
    bool rtc_halt{false};
    bool rtc_carry{false};
    uint8_t rtc_latched[5]{};   // S M H DL DH
    uint8_t rtc_latch_prev{0xFF};
    void rtc_sync();
    void mbc3_load_trailer(const std::vector<uint8_t>& t);
    std::vector<uint8_t> mbc3_make_trailer();
    void rtc_latch();
    uint8_t rtc_read_reg(int reg) const { return rtc_latched[reg]; }
    void rtc_write_reg(int reg, uint8_t value);

    // --- MBC6, Game Boy Camera, TAMA5 (mappers.cpp) ---
    bool is_mbc6() const { return cartridge_type == 0x20; }
    bool is_camera() const { return cartridge_type == 0xFC; }
    bool is_tama5() const { return cartridge_type == 0xFD; }
    void reset_mappers();
    void serialize_mappers(StateStream& s);

    struct Mbc6 {
        enum Mode : uint8_t { READ, ID, HIDDEN, STATUS, PROGRAM, PROGRAM_HIDDEN };
        uint8_t rom_bank[2], ram_bank[2], flash_select[2];
        uint8_t flash_enable, flash_write, mode, phase, prefix;
        uint32_t last_addr;
        uint8_t page[128];
    } mbc6{};
    std::vector<uint8_t> flash;
    bool sector0_locked{false};
    uint8_t mbc6_read(uint16_t address) const;
    void mbc6_write(uint16_t address, uint8_t value);
    void flash_write(uint32_t at, uint8_t value);

    struct Camera { int32_t busy; uint8_t selected; uint8_t reg[0x36], latched[0x36]; } cam{};
    std::vector<uint8_t> camera_image;
    void camera_capture();
    uint8_t camera_read(uint16_t address) const;
    void camera_write(uint16_t address, uint8_t value);

    struct Tama { uint8_t select, reg[8], page[4][16]; bool disabled; int64_t last; } tama{};
    void tama_sync();
    uint8_t tama_read(uint16_t address);
    void tama_write(uint16_t address, uint8_t value);
    void tama_load_trailer(const std::vector<uint8_t>& t);
    std::vector<uint8_t> tama_make_trailer();

    std::vector<uint8_t> rom_data;
    std::vector<uint8_t> ram_data;
    std::string title;
    std::string save_filename;
    std::string rom_path;
    uint32_t rom_hash{0};
    bool ram_dirty{false};
    std::string backed_up;                    // save file already copied to .bak
    std::vector<uint8_t> save_extra;          // bytes in the .sav beyond the RAM size

    uint8_t cartridge_type{0};
    bool loaded{false};
    bool cgb{false};
    bool sgb{false};

    // MBC Registers
    uint16_t rom_bank{1};     // 9 bits for MBC5
    uint8_t ram_bank{0};
    bool ram_enabled{false};
    uint8_t banking_mode{0};  // MBC1: mode bit. HuC1: 1 = IR port selected
    bool multicart{false};    // MBC1M: the second bank register starts at bit 4
};