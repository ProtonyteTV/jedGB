#include <cstdio>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "cartridge.hpp"
#include <fstream>
#include <iostream>
#include "state.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

bool Cartridge::is_supported_type(uint8_t t) {
    return t <= 0x03 || t == 0x05 || t == 0x06 || t == 0x08 || t == 0x09 ||
           (t >= 0x0B && t <= 0x0D) || (t >= 0x0F && t <= 0x13) ||
           t == 0x20 || t == 0x22 || (t >= 0xFC && t <= 0xFE) || (t >= 0x19 && t <= 0x1E) || t == 0xFF;
}

Cartridge::~Cartridge() {
    save_ram_to_file();
}

size_t Cartridge::header_base() const {
    // MMM01 boots from the menu in the last 32 KB, so that header describes the cartridge
    if (rom_data.size() < 0x10000 || (rom_data.size() & 0x7FFF)) return 0;
    const size_t base = rom_data.size() - 0x8000;
    const uint8_t t = rom_data[base + 0x147];
    const bool logo = rom_data[base + 0x104] == 0xCE && rom_data[base + 0x105] == 0xED;
    return (logo && t >= 0x0B && t <= 0x0D) ? base : 0;
}

void Cartridge::parse_header() {
    // Some MMM01 dumps have the menu at the start: move it to the end, where the hardware expects it
    if (rom_data.size() >= 0x10000 && rom_data[0x147] >= 0x0B && rom_data[0x147] <= 0x0D && !header_base())
        std::rotate(rom_data.begin(), rom_data.begin() + 0x8000, rom_data.end());
    const size_t hb = header_base();
    cartridge_type = (rom_data.size() > hb + 0x0147) ? rom_data[hb + 0x0147] : 0;

    // CGB flag
    cgb = (rom_data.size() > hb + 0x0143) && (rom_data[hb + 0x0143] & 0x80);
    sgb = (rom_data.size() > hb + 0x014B) && rom_data[hb + 0x0146] == 0x03 && rom_data[hb + 0x014B] == 0x33;

    // Title
    title.clear();
    if (rom_data.size() > 0x0143) {
        for (int i = 0x0134; i < 0x0143; ++i) {
            if (rom_data[hb + i] == 0) break;
            title += static_cast<char>(rom_data[hb + i]);
        }
    }

    // External RAM size from header (0x149)
    static const size_t ram_sizes[6] = {0, 0x2000, 0x2000, 0x8000, 0x20000, 0x10000};
    uint8_t code = (rom_data.size() > hb + 0x0149) ? rom_data[hb + 0x0149] : 0;
    size_t ram_size = (code < 6) ? ram_sizes[code] : 0;
    if (is_mbc2()) ram_size = 0x200;   // built into the mapper, so the header says 0
    if (is_mbc7()) ram_size = 0x100;   // 256-byte EEPROM, not listed in the header
    if (is_mbc6())   ram_size = 0x8000;
    if (is_camera()) ram_size = 0x20000;
    if (is_tama5())  ram_size = 0x20;    // inside the cartridge's microcontroller
    ram_data.assign(ram_size, is_mbc7() ? 0xFF : 0x00);
    reset_mappers();

    mmm = Mmm01{};
    mbc7 = Mbc7{};
    mbc7.accel_x = mbc7.accel_y = 0x8000;
    mbc7.dout = 1;
    huc3_mode = huc3_cmd = huc3_resp = huc3_addr = 0;
    huc3_tone_requests = 0;
    huc3_tone = -1;
    std::fill(std::begin(huc3_mem), std::end(huc3_mem), 0);

    // MBC1 multicarts are 1 MB and repeat the logo at the start of the second game
    multicart = is_mbc1() && rom_data.size() == 0x100000 &&
                std::equal(rom_data.begin() + 0x104, rom_data.begin() + 0x134, rom_data.begin() + 0x40104);

    rom_bank = 1;
    ram_bank = 0;
    ram_enabled = false;
    banking_mode = 0;
    ram_dirty = false;

    // Identify this ROM (header bytes + size) so save states can't be loaded into another game
    uint32_t h = 2166136261u;
    const size_t hdr_end = std::min<size_t>(rom_data.size(), 0x150);
    if (hdr_end > 0x100) h = fnv1a(rom_data.data() + 0x100, hdr_end - 0x100);
    const uint64_t sz = rom_data.size();
    rom_hash = fnv1a(reinterpret_cast<const uint8_t*>(&sz), sizeof(sz), h);

    rtc_time = 0;
    rtc_last = static_cast<int64_t>(std::time(nullptr));
    rtc_halt = false;
    rtc_carry = false;
    rtc_latch_prev = 0xFF;
    for (auto& r : rtc_latched) r = 0;
}

static constexpr int64_t RTC_DAY = 86400;
static constexpr int64_t RTC_MAX = 512 * RTC_DAY;
static constexpr int64_t HUC3_MAX = 4096 * RTC_DAY;    // HuC-3 has a 12-bit day counter

void Cartridge::rtc_sync() {
    int64_t now = static_cast<int64_t>(std::time(nullptr));
    if (!rtc_halt && now > rtc_last) {
        rtc_time += now - rtc_last;
        const int64_t limit = is_huc3() ? HUC3_MAX : RTC_MAX;
        if (rtc_time >= limit) { rtc_time %= limit; rtc_carry = true; }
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

// jedGB's own files sit beside the ROM; opening one as a game would replace the running game with noise
static bool is_companion_file(const std::string& name) {
    const size_t dot = name.find_last_of('.');
    if (dot == std::string::npos) return false;
    std::string ext = name.substr(dot + 1);
    for (char& c : ext) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return ext == "sav" || ext == "bmp" || ext == "tmp" || ext == "bak" ||
           (ext.size() == 6 && ext.compare(0, 5, "state") == 0 && ext[5] >= '0' && ext[5] <= '9');
}

bool Cartridge::load_from_file(const std::string& filename) {
    if (is_companion_file(filename)) return false;
    std::ifstream file(filename, std::ios::binary | std::ios::ate);
    if (!file.is_open()) return false;

    std::streamsize size = file.tellg();
    if (size < 0x150) return false;                 // too small to contain a cartridge header
    // Far beyond any cartridge (MBC5 tops out at 8 MB). Also catches folders, which can report
    // an enormous size; without this the allocation below throws and ends the program.
    if (size > (std::streamsize{64} << 20)) return false;
    file.seekg(0, std::ios::beg);

    // Read into a temporary so a rejected file leaves the current game alone
    std::vector<uint8_t> incoming(size);
    if (!file.read(reinterpret_cast<char*>(incoming.data()), size)) return false;
    if (!is_supported_type(incoming[0x147])) {
        std::cerr << "Unsupported cartridge type 0x" << std::hex << int(incoming[0x147]) << std::dec << std::endl;
        return false;
    }

    if (loaded) save_ram_to_file(); // flush previous game's save
    rom_data = std::move(incoming);

    size_t last_dot = filename.find_last_of(".");
    const size_t last_sep = filename.find_last_of("/\\");
    if (last_dot != std::string::npos && (last_sep == std::string::npos || last_dot > last_sep)) {   // not a dot in a folder name
        save_filename = filename.substr(0, last_dot) + ".sav";
    } else {
        save_filename = filename + ".sav";
    }

    rom_path = filename;
    parse_header();
    load_ram_from_file();

    loaded = true;
    return true;
}

bool Cartridge::load_from_buffer(const uint8_t* buffer, size_t size, const std::string& save_path) {
    if (!buffer || size == 0) return false;
    if (size > 0x147 && !is_supported_type(buffer[0x147])) return false;

    if (loaded) save_ram_to_file();

    rom_data.assign(buffer, buffer + size);
    save_filename = save_path;      // empty = no battery file; the host chose where saves live
    rom_path.clear();

    parse_header();
    load_ram_from_file();           // picks up an existing save (no-op without a path)

    loaded = true;
    return true;
}

bool Cartridge::reset_in_memory() {
    if (!loaded) return false;
    if (has_rtc()) rtc_sync();
    save_ram_to_file();                              // no-op without a save path
    // Like pressing reset on the console: battery RAM and the clock survive, mapper state does not
    std::vector<uint8_t> ram = std::move(ram_data);
    const int64_t t = rtc_time, last = rtc_last;
    const bool halt = rtc_halt, carry = rtc_carry;
    std::vector<uint8_t> mcu(std::begin(huc3_mem), std::end(huc3_mem));
    std::vector<uint8_t> chip = std::move(flash);
    const bool locked = sector0_locked, stopped = tama.disabled;
    const int64_t tama_last = tama.last;
    uint8_t pages[4][16];
    std::memcpy(pages, tama.page, sizeof(pages));
    parse_header();                                  // rom_data is still here; re-derives everything else
    if (chip.size() == flash.size()) flash = std::move(chip);
    sector0_locked = locked;
    std::memcpy(tama.page, pages, sizeof(pages));
    tama.disabled = stopped; tama.last = tama_last;
    if (ram.size() == ram_data.size()) ram_data = std::move(ram);
    rtc_time = t; rtc_last = last; rtc_halt = halt; rtc_carry = carry;
    std::copy(mcu.begin(), mcu.end(), huc3_mem);
    return true;
}

// HuC-3 clock chip memory: 12-bit minute of day at 0x10, 12-bit day at 0x13, alarm at 0x58 and 0x5B
static int nybbles(const uint8_t* mem, int at, int count) {
    int v = 0;
    for (int i = count - 1; i >= 0; --i) v = (v << 4) | (mem[at + i] & 0x0F);
    return v;
}
static void set_nybbles(uint8_t* mem, int at, int count, int v) {
    for (int i = 0; i < count; ++i) mem[at + i] = (v >> (4 * i)) & 0x0F;
}
static uint64_t le64(const uint8_t* p) { uint64_t v = 0; for (int i = 7; i >= 0; --i) v = (v << 8) | p[i]; return v; }
static void put_le64(uint8_t* p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i)); }
static void swap_pairs(std::vector<uint8_t>& v) { for (size_t i = 0; i + 1 < v.size(); i += 2) std::swap(v[i], v[i + 1]); }

// The HuC-3 trailer follows the RAM. Its layout depends on who wrote it, which its size tells apart:
//   17 bytes   SameBoy: u64 time, u16 minute, u16 day, u16 alarm minute, u16 alarm day, u8 alarm on
//   136 bytes  mGBA:    the 128 bytes of chip memory (two nybbles per byte) and a u64 time
//   274 bytes  jedGB 2.0.0: i64 clock, i64 time, u8 halt, u8 carry, 256 bytes of chip memory
// All times are little-endian Unix seconds.
static constexpr size_t HUC3_SAMEBOY = 17, HUC3_MGBA = 136, HUC3_OLD = 274;

void Cartridge::huc3_load_trailer(const std::vector<uint8_t>& t) {
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    const uint8_t* p = t.data();
    int64_t stamp = now;
    int minutes = 0, days = 0;
    bool known = true;
    if (t.size() == HUC3_MGBA) {
        for (int i = 0; i < 0x80; ++i) { huc3_mem[i * 2] = p[i] & 0x0F; huc3_mem[i * 2 + 1] = p[i] >> 4; }
        stamp = static_cast<int64_t>(le64(p + 0x80));
        minutes = nybbles(huc3_mem, 0x10, 3);
        days = nybbles(huc3_mem, 0x13, 3);
    } else if (t.size() == HUC3_SAMEBOY) {
        stamp = static_cast<int64_t>(le64(p));
        minutes = p[8] | (p[9] << 8);
        days = p[10] | (p[11] << 8);
        known = !(minutes == 0xFFF && days == 0xFFFF);          // SameBoy's mark for "clock never set"
        if (known) {
            set_nybbles(huc3_mem, 0x58, 3, p[12] | (p[13] << 8));
            set_nybbles(huc3_mem, 0x5B, 4, p[14] | (p[15] << 8));
            huc3_mem[0x5F] = p[16] & 1;
        }
    } else if (t.size() == HUC3_OLD) {
        int64_t clock = 0, last = 0;
        std::memcpy(&clock, p, 8); std::memcpy(&last, p + 8, 8);
        if (clock >= 0 && clock < HUC3_MAX) { rtc_time = clock; rtc_last = last; rtc_halt = p[16] != 0; rtc_carry = p[17] != 0; rtc_sync(); }
        std::memcpy(huc3_mem, p + 18, sizeof(huc3_mem));
        return;
    } else {
        return;                                                 // no clock data: keep the defaults
    }
    if (!known) return;
    if (stamp > now || stamp < 0) stamp = now;                  // a clock set in the future cannot be advanced
    rtc_time = static_cast<int64_t>(days & 0xFFF) * RTC_DAY + (minutes % 1440) * 60;
    rtc_last = stamp;
    rtc_halt = rtc_carry = false;
    rtc_sync();                                                 // the clock kept running while closed
    set_nybbles(huc3_mem, 0x10, 3, static_cast<int>((rtc_time % RTC_DAY) / 60));
    set_nybbles(huc3_mem, 0x13, 3, static_cast<int>(rtc_time / RTC_DAY));
}

std::vector<uint8_t> Cartridge::huc3_make_trailer() {
    rtc_sync();
    set_nybbles(huc3_mem, 0x10, 3, static_cast<int>((rtc_time % RTC_DAY) / 60));
    set_nybbles(huc3_mem, 0x13, 3, static_cast<int>(rtc_time / RTC_DAY));
    std::vector<uint8_t> t;
    if (save_format == SaveFormat::SameBoy) {
        t.assign(HUC3_SAMEBOY, 0);
        put_le64(t.data(), static_cast<uint64_t>(rtc_last));
        const int minutes = nybbles(huc3_mem, 0x10, 3), days = nybbles(huc3_mem, 0x13, 3);
        const int am = nybbles(huc3_mem, 0x58, 3), ad = nybbles(huc3_mem, 0x5B, 4);
        const int v[4] = {minutes, days, am, ad};
        for (int i = 0; i < 4; ++i) { t[8 + i * 2] = v[i] & 0xFF; t[9 + i * 2] = static_cast<uint8_t>(v[i] >> 8); }
        t[16] = huc3_mem[0x5F] & 1;
    } else {
        t.assign(HUC3_MGBA, 0);
        for (int i = 0; i < 0x80; ++i) t[i] = static_cast<uint8_t>((huc3_mem[i * 2] & 0x0F) | (huc3_mem[i * 2 + 1] << 4));
        put_le64(t.data() + 0x80, static_cast<uint64_t>(rtc_last));
    }
    return t;
}

void Cartridge::load_ram_from_file() {
    save_extra.clear();
    if (save_filename.empty() || (ram_data.empty() && !has_rtc())) return;
    std::ifstream save_file(save_filename, std::ios::binary);
    if (!save_file.is_open()) return;
    if (backed_up != save_filename) {           // once per game, so a reset doesn't replace the backup
        backup_file(save_filename);
        backed_up = save_filename;
    }
    if (!ram_data.empty())
        save_file.read(reinterpret_cast<char*>(ram_data.data()), ram_data.size());
    if (is_mbc7() && save_format == SaveFormat::SameBoy) swap_pairs(ram_data);   // EEPROM words are kept high byte first
    if (is_mbc6()) {                                            // RAM, flash, hidden region, protect flag
        save_file.read(reinterpret_cast<char*>(flash.data()), flash.size());
        char locked = 0;
        if (save_file.get(locked)) sector0_locked = locked != 0;
    } else if (is_tama5()) {
        std::vector<uint8_t> rest((std::istreambuf_iterator<char>(save_file)), std::istreambuf_iterator<char>());
        tama_load_trailer(rest);
    } else if (is_huc3()) {
        // Whatever follows the RAM is the clock; its size says whose layout it is
        std::vector<uint8_t> rest((std::istreambuf_iterator<char>(save_file)), std::istreambuf_iterator<char>());
        huc3_load_trailer(rest);
    } else if (has_rtc()) {
        std::vector<uint8_t> rest((std::istreambuf_iterator<char>(save_file)), std::istreambuf_iterator<char>());
        mbc3_load_trailer(rest);
    } else {
        // Keep anything past the RAM size in the header, so writing the save back doesn't cut it off
        save_extra.assign(std::istreambuf_iterator<char>(save_file), std::istreambuf_iterator<char>());
    }
}

// MBC3 clock trailer after the RAM (VBA, BGB, mGBA, SameBoy), all little-endian:
//   five u32 running registers (S M H DL DH), five u32 latched registers,
//   then the Unix time of saving as u64 (48 bytes) or u32 (old VBA, 44 bytes).
// jedGB up to now wrote 18 bytes: i64 clock, i64 time, u8 halt, u8 carry.
static constexpr size_t MBC3_VBA64 = 48, MBC3_VBA32 = 44, MBC3_OLD = 18;

void Cartridge::mbc3_load_trailer(const std::vector<uint8_t>& t) {
    const auto le = [&t](size_t at, int bytes) {
        uint64_t v = 0;
        for (int i = 0; i < bytes; ++i) v |= static_cast<uint64_t>(t[at + i]) << (8 * i);
        return v;
    };
    int64_t stamp = 0;
    if (t.size() == MBC3_VBA64 || t.size() == MBC3_VBA32) {
        const int64_t days = t[12] | ((t[16] & 1) << 8);
        rtc_time = days * RTC_DAY + (t[8] & 0x1F) * 3600 + (t[4] & 0x3F) * 60 + (t[0] & 0x3F);
        rtc_time %= RTC_MAX;
        rtc_halt = (t[16] & 0x40) != 0;
        rtc_carry = (t[16] & 0x80) != 0;
        for (int i = 0; i < 5; ++i) rtc_latched[i] = t[20 + i * 4];
        stamp = static_cast<int64_t>(le(40, t.size() == MBC3_VBA64 ? 8 : 4));
    } else if (t.size() == MBC3_OLD) {
        const int64_t clock = static_cast<int64_t>(le(0, 8));
        if (clock < 0 || clock >= RTC_MAX) return;
        rtc_time = clock;
        stamp = static_cast<int64_t>(le(8, 8));
        rtc_halt = t[16] != 0;
        rtc_carry = t[17] != 0;
    } else {
        return;                                        // no clock data: keep the defaults
    }
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    rtc_last = (stamp < 0 || stamp > now) ? now : stamp;   // a time in the future cannot be advanced from
    rtc_sync();                                        // the clock keeps running while the game is closed
}

std::vector<uint8_t> Cartridge::mbc3_make_trailer() {
    rtc_sync();
    const int64_t days = rtc_time / RTC_DAY;
    const uint8_t regs[10] = {
        static_cast<uint8_t>(rtc_time % 60), static_cast<uint8_t>((rtc_time / 60) % 60),
        static_cast<uint8_t>((rtc_time / 3600) % 24), static_cast<uint8_t>(days & 0xFF),
        static_cast<uint8_t>(((days >> 8) & 1) | (rtc_halt ? 0x40 : 0) | (rtc_carry ? 0x80 : 0)),
        rtc_latched[0], rtc_latched[1], rtc_latched[2], rtc_latched[3], rtc_latched[4]};
    std::vector<uint8_t> t(MBC3_VBA64, 0);
    for (int i = 0; i < 10; ++i) t[i * 4] = regs[i];
    put_le64(t.data() + 40, static_cast<uint64_t>(rtc_last));
    return t;
}

void Cartridge::flush_save() {
    if (ram_dirty) save_ram_to_file();
}

void Cartridge::serialize(StateStream& s) {
    if (!ram_data.empty()) s.bytes(ram_data.data(), ram_data.size());
    s.pod(rom_bank);
    s.pod(ram_bank);
    s.boolean(ram_enabled);
    s.pod(banking_mode);
    s.pod(rtc_time);
    s.pod(rtc_last);
    s.boolean(rtc_halt);
    s.boolean(rtc_carry);
    s.bytes(rtc_latched, sizeof(rtc_latched));
    s.pod(rtc_latch_prev);
    if (is_mmm01()) s.pod(mmm);
    if (is_huc3()) { s.pod(huc3_mode); s.pod(huc3_cmd); s.pod(huc3_resp); s.pod(huc3_addr); s.bytes(huc3_mem, sizeof(huc3_mem)); }
    if (is_mbc7()) s.pod(mbc7);
    serialize_mappers(s);
    if (!s.saving()) {
        ram_dirty = true;
        huc3_tone_requests = 0;
        huc3_tone = -1;
    }
}

bool replace_file(const std::string& from, const std::string& to) {
#ifdef _WIN32
    return MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;   // rename() can't overwrite here
#else
    return std::rename(from.c_str(), to.c_str()) == 0;
#endif
}

// Keeps a copy of a file as "<name>.bak". The old backup stays if the copy fails.
void backup_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in || in.peek() == std::ifstream::traits_type::eof()) return;   // nothing worth keeping
    const std::string tmp = path + ".bak.tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << in.rdbuf();
    out.close();
    if (out.fail() || !replace_file(tmp, path + ".bak")) std::remove(tmp.c_str());
}

void Cartridge::save_ram_to_file() {
    ram_dirty = false;
    if (save_filename.empty() || (ram_data.empty() && !has_rtc())) return;
    // Write beside the old save and swap it in, so a crash or full disk can't destroy it
    const std::string tmp = save_filename + ".tmp";
    std::ofstream save_file(tmp, std::ios::binary | std::ios::trunc);
    if (!save_file.is_open()) { ram_dirty = true; return; }   // try again at the next flush
    if (!ram_data.empty()) {
        std::vector<uint8_t> out = ram_data;
        if (is_mbc7() && save_format == SaveFormat::SameBoy) swap_pairs(out);
        save_file.write(reinterpret_cast<const char*>(out.data()), out.size());
    }
    if (is_mbc6()) {
        save_file.write(reinterpret_cast<const char*>(flash.data()), flash.size());
        save_file.put(sector0_locked ? 1 : 0);
    } else if (is_tama5()) {
        const std::vector<uint8_t> t = tama_make_trailer();
        save_file.write(reinterpret_cast<const char*>(t.data()), t.size());
    } else if (is_huc3()) {
        const std::vector<uint8_t> t = huc3_make_trailer();
        save_file.write(reinterpret_cast<const char*>(t.data()), t.size());
    } else if (has_rtc()) {
        const std::vector<uint8_t> t = mbc3_make_trailer();
        save_file.write(reinterpret_cast<const char*>(t.data()), t.size());
    } else {
        save_file.write(reinterpret_cast<const char*>(save_extra.data()), save_extra.size());
    }
    save_file.close();
    if (save_file.fail() || !replace_file(tmp, save_filename)) {
        std::remove(tmp.c_str());
        ram_dirty = true;
    }
}

size_t Cartridge::low_bank() const {
    if (is_mmm01()) {
        if (!mmm.mapped) return rom_data.size() / 0x4000 - 2;
        size_t mid = mmm.rom_mid;
        if (mmm.multiplex) mid = banking_mode ? ram_bank : (ram_bank & mmm.ram_mask);
        return (mmm.rom_high << 7) | (mid << 5) | (rom_bank & mmm.rom_mask);
    }
    // MBC1 mode 1 also applies the upper bits to the fixed area (needed by 1 MB+ ROMs)
    if (is_mbc1() && banking_mode) return (ram_bank & 0x03) << (multicart ? 4 : 5);
    return 0;
}

size_t Cartridge::high_bank() const {
    if (is_mmm01()) {
        if (!mmm.mapped) return rom_data.size() / 0x4000 - 1;
        size_t low = rom_bank & 0x1F;
        if ((low & ~mmm.rom_mask) == 0) low |= 1;          // the game's bank 0 maps as 1
        const size_t mid = mmm.multiplex ? ram_bank : mmm.rom_mid;
        return (mmm.rom_high << 7) | (mid << 5) | low;
    }
    if (is_mbc1()) {
        if (multicart) return ((ram_bank & 0x03) << 4) | (rom_bank & 0x0F);
        return ((ram_bank & 0x03) << 5) | (rom_bank & 0x1F);
    }
    return rom_bank;
}

int Cartridge::ram_offset(uint16_t address) const {
    if (ram_data.empty()) return -1;
    size_t bank = 0;
    if (is_mbc1())       bank = banking_mode ? (ram_bank & 0x03) : 0;
    else if (is_mmm01()) {
        const int low = mmm.multiplex ? mmm.rom_mid : banking_mode ? ram_bank : (ram_bank & mmm.ram_mask);
        bank = (mmm.ram_high << 2) | low;
    }
    else if (is_huc3())  bank = ram_bank & 0x03;
    else if (is_mbc5())  bank = ram_bank & 0x0F;
    else if (is_huc1())  bank = ram_bank & 0x03;
    else if (!is_rom_ram()) {
        // MBC3 has 4 banks; MBC30 (64 KB of RAM) has 8
        if (ram_bank > (ram_data.size() > 0x8000 ? 0x07 : 0x03)) return -1;
        bank = ram_bank;
    }
    // Smaller RAM chips repeat through the address space
    return static_cast<int>((bank * 0x2000 + (address & 0x1FFF)) % ram_data.size());
}

uint8_t Cartridge::read(uint16_t address) const {
    if (rom_data.empty()) return 0xFF;

    if (is_mbc6() && address >= 0x4000 && (address < 0x8000 || (address >= 0xA000 && address < 0xC000)))
        return mbc6_read(address);

    if (address < 0x8000) {
        size_t num_banks = rom_data.size() / 0x4000;
        if (num_banks == 0) num_banks = 1;
        size_t bank = address < 0x4000 ? low_bank() : high_bank();
        size_t target = (bank % num_banks) * 0x4000 + (address & 0x3FFF);
        return target < rom_data.size() ? rom_data[target] : 0xFF;
    }

    if (address < 0xA000 || address > 0xBFFF) return 0xFF;
    if (is_mbc7()) return mbc7_read(address);
    if (is_camera()) return camera_read(address);
    if (is_tama5()) return const_cast<Cartridge*>(this)->tama_read(address);   // reading advances the clock
    if (is_huc3()) {
        switch (huc3_mode) {
            case 0x0: case 0xA: break;                     // cartridge RAM
            case 0xC: return 0x80 | (huc3_cmd & 0x70) | huc3_resp;
            case 0xD: return 0xFF;                         // clock chip is always ready
            case 0xE: return 0xC0;                         // IR: no light received
            default:  return 0xFF;
        }
        const int off = ram_offset(address);
        return off < 0 ? 0xFF : ram_data[off];
    }
    if (is_huc1()) {
        if (banking_mode) return 0xC0;      // IR port: no light received
    } else if (!ram_enabled && !is_rom_ram()) {
        return 0xFF;
    }
    if (is_mbc2()) return 0xF0 | ram_data[address & 0x1FF];   // 512 x 4 bits
    if (has_rtc() && ram_bank >= 0x08 && ram_bank <= 0x0C) return rtc_read_reg(ram_bank - 0x08);
    int offset = ram_offset(address);
    return offset < 0 ? 0xFF : ram_data[offset];
}

void Cartridge::write(uint16_t address, uint8_t value) {
    if (is_mbc6())   { mbc6_write(address, value); return; }
    if (is_camera()) { camera_write(address, value); return; }
    if (is_tama5())  { tama_write(address, value); return; }
    if (address >= 0xA000 && address <= 0xBFFF) {
        if (is_mbc7()) { mbc7_write(address, value); return; }
        if (is_huc3()) {
            if (huc3_mode == 0xB) huc3_cmd = value & 0x7F;
            else if (huc3_mode == 0xD) { if (!(value & 1)) huc3_execute(); }
            else if (huc3_mode == 0xA) {
                const int off = ram_offset(address);
                if (off >= 0) { ram_data[off] = value; ram_dirty = true; }
            }
            return;
        }
        if (is_huc1()) {
            if (banking_mode) return;       // IR transmitter: nothing to send to
        } else if (!ram_enabled && !is_rom_ram()) {
            return;
        }
        if (has_rtc() && ram_bank >= 0x08 && ram_bank <= 0x0C) {
            rtc_write_reg(ram_bank - 0x08, value);
            ram_dirty = true;
            return;
        }
        int offset = is_mbc2() ? (address & 0x1FF) : ram_offset(address);
        if (offset < 0) return;
        ram_data[offset] = is_mbc2() ? (value & 0x0F) : value;
        ram_dirty = true;
        return;
    }
    if (address >= 0x8000 || is_rom_ram() || cartridge_type == 0x00) return;

    if (is_mmm01()) { mmm01_write(address, value); return; }
    if (is_huc3()) {
        if (address < 0x2000)      huc3_mode = value & 0x0F;
        else if (address < 0x4000) rom_bank = value & 0x7F;    // bank 0 is allowed
        else if (address < 0x6000) ram_bank = value & 0x03;
        return;
    }
    if (is_mbc7()) {
        if (address < 0x2000)      ram_enabled = (value & 0x0F) == 0x0A;
        else if (address < 0x4000) rom_bank = value & 0x7F;
        else if (address < 0x6000) mbc7.enable2 = value == 0x40;
        return;
    }

    if (is_mbc2()) {
        if (address >= 0x4000) return;
        if (address & 0x0100) {             // address bit 8 picks the register
            rom_bank = value & 0x0F;
            if (rom_bank == 0) rom_bank = 1;
        } else {
            bool was_enabled = ram_enabled;
            ram_enabled = (value & 0x0F) == 0x0A;
            if (was_enabled && !ram_enabled) save_ram_to_file();
        }
        return;
    }

    if (address < 0x2000) {
        if (is_huc1()) { banking_mode = (value & 0x0F) == 0x0E; return; }
        bool was_enabled = ram_enabled;
        ram_enabled = (value & 0x0F) == 0x0A;
        if (was_enabled && !ram_enabled) save_ram_to_file();
        return;
    }

    if (is_mbc5()) {
        if (address < 0x3000)      rom_bank = (rom_bank & 0x100) | value;                  // bank 0 is allowed
        else if (address < 0x4000) rom_bank = (rom_bank & 0x0FF) | ((value & 0x01) << 8);  // bit 9
        else if (address < 0x6000) ram_bank = value & (is_rumble() ? 0x07 : 0x0F);         // bit 3 drives the motor
        return;
    }

    if (address < 0x4000) {
        uint8_t mask = is_mbc1() ? 0x1F : is_huc1() ? 0x3F : rom_data.size() > 0x200000 ? 0xFF : 0x7F;
        uint8_t bank = value & mask;
        rom_bank = bank ? bank : 1;
    } else if (address < 0x6000) {
        ram_bank = (is_mbc1() || is_huc1()) ? (value & 0x03) : value;
    } else if (is_mbc1()) {
        banking_mode = value & 0x01;
    } else if (has_rtc()) {
        // MBC3 clock latch: write 0x00 then 0x01
        if (rtc_latch_prev == 0x00 && value == 0x01) rtc_latch();
        rtc_latch_prev = value;
    }
}

void Cartridge::mmm01_write(uint16_t address, uint8_t value) {
    if (address < 0x2000) {
        const bool was_enabled = ram_enabled;
        ram_enabled = (value & 0x0F) == 0x0A;
        if (was_enabled && !ram_enabled) save_ram_to_file();
        if (!mmm.mapped) {
            mmm.ram_mask = (value >> 4) & 0x03;
            mmm.mapped = (value >> 6) & 1;          // locks the menu-only bits
        }
    } else if (address < 0x4000) {
        rom_bank = (rom_bank & mmm.rom_mask) | (value & 0x1F & ~mmm.rom_mask);
        if (!mmm.mapped) mmm.rom_mid = (value >> 5) & 0x03;
    } else if (address < 0x6000) {
        ram_bank = (ram_bank & mmm.ram_mask) | (value & 0x03 & ~mmm.ram_mask);
        if (!mmm.mapped) {
            mmm.ram_high = (value >> 2) & 0x03;
            mmm.rom_high = (value >> 4) & 0x03;
            mmm.mode_lock = (value >> 6) & 1;
        }
    } else {
        if (!mmm.mode_lock) banking_mode = value & 0x01;
        if (!mmm.mapped) {
            mmm.rom_mask = (value >> 1) & 0x1E;
            mmm.multiplex = (value >> 6) & 1;
        }
    }
}

void Cartridge::huc3_execute() {
    // Layout: 0x10-0x12 minute of day, 0x13-0x15 day, least significant nybble first
    auto get = [&](int at) { return huc3_mem[at] | (huc3_mem[at + 1] << 4) | (huc3_mem[at + 2] << 8); };
    auto put = [&](int at, int v) { for (int i = 0; i < 3; ++i) huc3_mem[at + i] = (v >> (4 * i)) & 0x0F; };
    auto load_clock = [&]() {
        rtc_time = static_cast<int64_t>(get(0x13)) * RTC_DAY + (get(0x10) % 1440) * 60 + rtc_time % 60;
    };

    rtc_sync();
    put(0x10, static_cast<int>((rtc_time % RTC_DAY) / 60));
    put(0x13, static_cast<int>(rtc_time / RTC_DAY));

    const int op = (huc3_cmd >> 4) & 0x07, arg = huc3_cmd & 0x0F;
    switch (op) {
        case 0x1: huc3_resp = huc3_mem[huc3_addr++]; break;
        case 0x3: {
            const uint8_t at = huc3_addr++;
            huc3_mem[at] = arg;
            if (at >= 0x10 && at <= 0x15) load_clock();
            ram_dirty = true;
            break;
        }
        case 0x4: huc3_addr = (huc3_addr & 0xF0) | arg; break;
        case 0x5: huc3_addr = (huc3_addr & 0x0F) | (arg << 4); break;
        case 0x6:
            if (arg == 0x0) {                       // copy current time to 0x00-0x06
                put(0x00, get(0x10)); put(0x03, get(0x13)); huc3_mem[0x06] = 0;
            } else if (arg == 0x1) {                // set time; the pending event keeps its distance
                const int before = get(0x13) * 1440 + get(0x10);
                put(0x10, get(0x00)); put(0x13, get(0x03));
                const int after = get(0x13) * 1440 + get(0x10);
                const int span = 4096 * 1440;
                const int event = ((get(0x5B) * 1440 + get(0x58) + after - before) % span + span) % span;
                put(0x58, event % 1440); put(0x5B, event / 1440);
                load_clock();
                ram_dirty = true;
            } else if (arg == 0x2) {
                huc3_resp = 1;                      // status: games refuse to start without it
            } else if (arg == 0xE) {                // tone: sent twice, with 0x27 set to exactly 1
                if (huc3_mem[0x27] != 1) huc3_tone_requests = 0;
                else if (++huc3_tone_requests == 2) {
                    huc3_tone_requests = 0;
                    huc3_tone = huc3_mem[0x26] & 0x03;
                    huc3_tone_pos = 0;
                    huc3_tone_phase = 0;
                }
            }
            if (arg != 0xE && arg != 0x2) huc3_tone_requests = 0;
            break;
    }
}

// The real tones come from the clock chip's own program and have only been described in words
// (ringing phone, deep beeping, fast beeping, "bing bong"), so these are approximations.
namespace {
struct ToneShape { double seconds; double (*hz)(double t); };   // hz 0 = silent at time t
const ToneShape HUC3_TONES[4] = {
    {1.4, [](double t) { return std::fmod(t, 0.8) >= 0.5 ? 0.0 : std::fmod(t, 0.05) < 0.025 ? 2000.0 : 1600.0; }},
    {1.2, [](double t) { return std::fmod(t, 0.4) < 0.2 ? 500.0 : 0.0; }},
    {1.5, [](double t) { return std::fmod(t, 0.12) < 0.06 ? 2500.0 : 0.0; }},
    {1.0, [](double t) { return t < 0.4 ? 660.0 : 520.0; }},
};
}

void Cartridge::mix_tone(int16_t* stereo, size_t frames, int sample_rate, float gain) {
    if (huc3_tone < 0 || sample_rate <= 0) return;
    const ToneShape& tone = HUC3_TONES[huc3_tone];
    for (size_t i = 0; i < frames; ++i, ++huc3_tone_pos) {
        const double t = static_cast<double>(huc3_tone_pos) / sample_rate;
        if (t >= tone.seconds) { huc3_tone = -1; return; }
        const double hz = tone.hz(t);
        if (hz <= 0) continue;
        huc3_tone_phase = std::fmod(huc3_tone_phase + hz / sample_rate, 1.0);
        const int level = static_cast<int>((huc3_tone_phase < 0.5 ? 5000 : -5000) * gain);
        for (int ch = 0; ch < 2; ++ch)
            stereo[i * 2 + ch] = static_cast<int16_t>(std::max(-32768, std::min(32767, stereo[i * 2 + ch] + level)));
    }
}

void Cartridge::set_tilt(float right, float up) {
    tilt_right = std::max(-1.0f, std::min(1.0f, right));
    tilt_up = std::max(-1.0f, std::min(1.0f, up));
}

uint8_t Cartridge::mbc7_read(uint16_t address) const {
    if (!ram_enabled || !mbc7.enable2 || address >= 0xB000) return 0xFF;
    switch ((address >> 4) & 0x0F) {
        case 0x2: return mbc7.accel_x & 0xFF;
        case 0x3: return mbc7.accel_x >> 8;
        case 0x4: return mbc7.accel_y & 0xFF;
        case 0x5: return mbc7.accel_y >> 8;
        case 0x6: return 0x00;
        case 0x8: return (mbc7.pins & 0xC2) | mbc7.dout;
        default:  return 0xFF;
    }
}

void Cartridge::mbc7_write(uint16_t address, uint8_t value) {
    if (!ram_enabled || !mbc7.enable2 || address >= 0xB000) return;
    const int reg = (address >> 4) & 0x0F;
    if (reg == 0x0 && value == 0x55) {
        mbc7.accel_x = mbc7.accel_y = 0x8000;
        mbc7.erased = 1;
    } else if (reg == 0x1 && value == 0xAA && mbc7.erased) {
        // 0x81D0 is level, 1 g is about 0x70; X counts down towards the right
        mbc7.accel_x = static_cast<uint16_t>(0x81D0 - static_cast<int>(tilt_right * 0x70));
        mbc7.accel_y = static_cast<uint16_t>(0x81D0 + static_cast<int>(tilt_up * 0x70));
        mbc7.erased = 0;
    } else if (reg == 0x8) {
        eeprom_write_pins(value);
    }
}

void Cartridge::eeprom_store(int word, uint16_t value) {
    if (!mbc7.write_enabled) return;
    ram_data[word * 2] = value >> 8;
    ram_data[word * 2 + 1] = value & 0xFF;
    ram_dirty = true;
}

void Cartridge::eeprom_write_pins(uint8_t value) {
    const bool cs = value & 0x80, rising = (value & 0x40) && !(mbc7.pins & 0x40);
    const int di = (value >> 1) & 1;
    mbc7.pins = value;
    if (!cs) {                                  // deselected: drop any unfinished command
        mbc7.started = mbc7.done = mbc7.count = mbc7.read_bits = mbc7.write_bits = 0;
        mbc7.shift = 0;
        mbc7.dout = 1;
        return;
    }
    if (!rising) return;

    if (mbc7.read_bits) {
        mbc7.dout = mbc7.out >> 15;
        mbc7.out <<= 1;
        --mbc7.read_bits;
    } else if (mbc7.write_bits) {
        mbc7.shift = (mbc7.shift << 1) | di;
        if (--mbc7.write_bits == 0) {
            if (mbc7.write_all) for (int i = 0; i < 128; ++i) eeprom_store(i, mbc7.shift);
            else eeprom_store(mbc7.addr, mbc7.shift);
            mbc7.dout = 1;                      // ready (programming time is not simulated)
        }
    } else if (!mbc7.done) {
        if (!mbc7.started) { mbc7.started = di; return; }
        mbc7.shift = (mbc7.shift << 1) | di;
        if (++mbc7.count < 10) return;          // 2 opcode bits + 8 address bits
        const int op = (mbc7.shift >> 8) & 3, sub = (mbc7.shift >> 6) & 3;
        mbc7.addr = mbc7.shift & 0x7F;
        mbc7.done = 1;
        mbc7.write_all = 0;
        mbc7.shift = 0;
        if (op == 2) {                          // READ: a dummy 0, then 16 bits
            mbc7.out = (ram_data[mbc7.addr * 2] << 8) | ram_data[mbc7.addr * 2 + 1];
            mbc7.read_bits = 16;
            mbc7.dout = 0;
        } else if (op == 1) {                   // WRITE
            mbc7.write_bits = 16;
        } else if (op == 3) {                   // ERASE
            eeprom_store(mbc7.addr, 0xFFFF);
        } else if (sub == 3) {                  // EWEN
            mbc7.write_enabled = 1;
        } else if (sub == 0) {                  // EWDS
            mbc7.write_enabled = 0;
        } else if (sub == 2) {                  // ERAL
            for (int i = 0; i < 128; ++i) eeprom_store(i, 0xFFFF);
        } else {                                // WRAL
            mbc7.write_all = 1;
            mbc7.write_bits = 16;
        }
    }
}
