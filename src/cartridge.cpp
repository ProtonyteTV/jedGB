#include "cartridge.hpp"
#include <fstream>
#include <iostream>

Cartridge::~Cartridge() {
    save_ram_to_file();
}

void Cartridge::parse_header() {
    cartridge_type = (rom_data.size() > 0x0147) ? rom_data[0x0147] : 0;

    // CGB flag
    cgb = (rom_data.size() > 0x0143) && (rom_data[0x0143] & 0x80);

    // Title
    title.clear();
    if (rom_data.size() > 0x0143) {
        for (int i = 0x0134; i < 0x0143; ++i) {
            if (rom_data[i] == 0) break;
            title += static_cast<char>(rom_data[i]);
        }
    }

    // External RAM size from header (0x149)
    static const size_t ram_sizes[6] = {0, 0x2000, 0x2000, 0x8000, 0x20000, 0x10000};
    uint8_t code = (rom_data.size() > 0x0149) ? rom_data[0x0149] : 0;
    size_t ram_size = (code < 6) ? ram_sizes[code] : 0;
    ram_data.assign(ram_size, 0x00);

    rom_bank = 1;
    ram_bank = 0;
    ram_enabled = false;
    banking_mode = 0;

    rtc_time = 0;
    rtc_last = static_cast<int64_t>(std::time(nullptr));
    rtc_halt = false;
    rtc_carry = false;
    rtc_latch_prev = 0xFF;
    for (auto& r : rtc_latched) r = 0;
}

static constexpr int64_t RTC_DAY = 86400;
static constexpr int64_t RTC_MAX = 512 * RTC_DAY;

void Cartridge::rtc_sync() {
    int64_t now = static_cast<int64_t>(std::time(nullptr));
    if (!rtc_halt && now > rtc_last) {
        rtc_time += now - rtc_last;
        if (rtc_time >= RTC_MAX) { rtc_time %= RTC_MAX; rtc_carry = true; }
    }
    rtc_last = now;
}

void Cartridge::rtc_latch() {
    rtc_sync();
    int64_t days = rtc_time / RTC_DAY;
    rtc_latched[0] = static_cast<uint8_t>(rtc_time % 60);
    rtc_latched[1] = static_cast<uint8_t>((rtc_time / 60) % 60);
    rtc_latched[2] = static_cast<uint8_t>((rtc_time / 3600) % 24);
    rtc_latched[3] = static_cast<uint8_t>(days & 0xFF);
    rtc_latched[4] = static_cast<uint8_t>(((days >> 8) & 1) | (rtc_halt ? 0x40 : 0) | (rtc_carry ? 0x80 : 0));
}

void Cartridge::rtc_write_reg(int reg, uint8_t value) {
    rtc_sync();
    int64_t s = rtc_time % 60, m = (rtc_time / 60) % 60, h = (rtc_time / 3600) % 24;
    int64_t d = rtc_time / RTC_DAY;
    switch (reg) {
        case 0: s = value % 60; break;
        case 1: m = value % 60; break;
        case 2: h = value % 24; break;
        case 3: d = (d & 0x100) | value; break;
        case 4:
            d = (d & 0xFF) | (static_cast<int64_t>(value & 1) << 8);
            rtc_halt = (value & 0x40) != 0;
            rtc_carry = (value & 0x80) != 0;
            break;
    }
    rtc_time = d * RTC_DAY + h * 3600 + m * 60 + s;
}

bool Cartridge::load_from_file(const std::string& filename) {
    std::ifstream file(filename, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return false;

    if (loaded) save_ram_to_file(); // flush previous game's save

    std::streamsize size = file.tellg();
    file.seekg(0, std::ios::beg);

    rom_data.resize(size);
    if (!file.read(reinterpret_cast<char*>(rom_data.data()), size)) return false;

    size_t last_dot = filename.find_last_of(".");
    if (last_dot != std::string::npos) {
        save_filename = filename.substr(0, last_dot) + ".sav";
    } else {
        save_filename = filename + ".sav";
    }

    parse_header();
    load_ram_from_file();

    loaded = true;
    return true;
}

bool Cartridge::load_from_buffer(const uint8_t* buffer, size_t size) {
    if (!buffer || size == 0) return false;

    if (loaded) save_ram_to_file();

    rom_data.assign(buffer, buffer + size);
    save_filename = "savegame.sav";

    parse_header();

    loaded = true;
    return true;
}

void Cartridge::load_ram_from_file() {
    if (save_filename.empty() || (ram_data.empty() && !has_rtc())) return;
    std::ifstream save_file(save_filename, std::ios::binary);
    if (!save_file.is_open()) return;
    if (!ram_data.empty())
        save_file.read(reinterpret_cast<char*>(ram_data.data()), ram_data.size());
    if (has_rtc()) {
        // Trailer: int64 time, int64 last-sync, u8 halt, u8 carry
        int64_t t = 0, last = 0; uint8_t halt = 0, carry = 0;
        save_file.read(reinterpret_cast<char*>(&t), sizeof(t));
        save_file.read(reinterpret_cast<char*>(&last), sizeof(last));
        save_file.read(reinterpret_cast<char*>(&halt), 1);
        save_file.read(reinterpret_cast<char*>(&carry), 1);
        if (save_file && t >= 0 && t < RTC_MAX) {
            rtc_time = t; rtc_last = last; rtc_halt = halt != 0; rtc_carry = carry != 0;
            rtc_sync(); // the clock keeps running while the game is closed
        }
    }
}

void Cartridge::save_ram_to_file() {
    if (save_filename.empty() || (ram_data.empty() && !has_rtc())) return;
    std::ofstream save_file(save_filename, std::ios::binary);
    if (!save_file.is_open()) return;
    if (!ram_data.empty())
        save_file.write(reinterpret_cast<const char*>(ram_data.data()), ram_data.size());
    if (has_rtc()) {
        rtc_sync();
        uint8_t halt = rtc_halt ? 1 : 0, carry = rtc_carry ? 1 : 0;
        save_file.write(reinterpret_cast<const char*>(&rtc_time), sizeof(rtc_time));
        save_file.write(reinterpret_cast<const char*>(&rtc_last), sizeof(rtc_last));
        save_file.write(reinterpret_cast<const char*>(&halt), 1);
        save_file.write(reinterpret_cast<const char*>(&carry), 1);
    }
}

uint8_t Cartridge::read(uint16_t address) const {
    if (rom_data.empty()) return 0xFF;

    if (address < 0x4000) {
        return address < rom_data.size() ? rom_data[address] : 0xFF;
    } else if (address < 0x8000) {
        size_t num_banks = rom_data.size() / 0x4000;
        if (num_banks == 0) num_banks = 1;
        uint32_t bank = rom_bank % num_banks;
        uint32_t target_addr = (bank * 0x4000) + (address & 0x3FFF);
        if (target_addr < rom_data.size()) return rom_data[target_addr];
    } else if (address >= 0xA000 && address <= 0xBFFF) {
        if (!ram_enabled) return 0xFF;
        if (has_rtc() && ram_bank >= 0x08 && ram_bank <= 0x0C) return rtc_read_reg(ram_bank - 0x08);
        uint8_t max_bank = is_mbc5() ? 0x0F : 0x03;
        if (ram_bank <= max_bank) {
            uint32_t target_addr = (static_cast<uint32_t>(ram_bank) * 0x2000) + (address & 0x1FFF);
            if (target_addr < ram_data.size()) return ram_data[target_addr];
        }
    }
    return 0xFF;
}

void Cartridge::write(uint16_t address, uint8_t value) {
    if (address < 0x2000) {
        bool previous_state = ram_enabled;
        ram_enabled = ((value & 0x0F) == 0x0A);
        if (previous_state && !ram_enabled) save_ram_to_file();
        return;
    }

    if (is_mbc5()) {
        if (address < 0x3000) {
            rom_bank = (rom_bank & 0x100) | value;              // low 8 bits (bank 0 is allowed)
        } else if (address < 0x4000) {
            rom_bank = (rom_bank & 0x0FF) | ((value & 0x01) << 8); // bit 9
        } else if (address < 0x6000) {
            ram_bank = value & (is_rumble() ? 0x07 : 0x0F); // rumble carts use bit 3 for the motor
        } else if (address >= 0xA000 && address <= 0xBFFF) {
            if (!ram_enabled) return;
            uint32_t target_addr = (static_cast<uint32_t>(ram_bank) * 0x2000) + (address & 0x1FFF);
            if (target_addr < ram_data.size()) ram_data[target_addr] = value;
        }
        return;
    }

    // MBC1 / MBC3-style (unchanged behaviour)
    if (address < 0x4000) {
        uint8_t bank = value & 0x7F;
        if (bank == 0) bank = 1;
        rom_bank = bank;
    } else if (address < 0x6000) {
        ram_bank = value;
    } else if (address < 0x8000) {
        // MBC3 clock latch: write 0x00 then 0x01
        if (has_rtc()) {
            if (rtc_latch_prev == 0x00 && value == 0x01) rtc_latch();
            rtc_latch_prev = value;
        }
    } else if (address >= 0xA000 && address <= 0xBFFF) {
        if (!ram_enabled) return;
        if (has_rtc() && ram_bank >= 0x08 && ram_bank <= 0x0C) {
            rtc_write_reg(ram_bank - 0x08, value);
            return;
        }
        if (ram_bank <= 0x03) {
            uint32_t target_addr = (static_cast<uint32_t>(ram_bank) * 0x2000) + (address & 0x1FFF);
            if (target_addr < ram_data.size()) ram_data[target_addr] = value;
        }
    }
}