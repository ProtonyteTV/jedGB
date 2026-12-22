// MBC6 (Net de Get), Game Boy Camera and TAMA5 (Game de Hakken!! Tamagotchi)
// Sources: Pan Docs (MBC6, Game Boy Camera); TAMA5 register protocol as implemented by mGBA.
#include "cartridge.hpp"
#include "state.hpp"
#include <algorithm>
#include <cstring>
#include <ctime>

static constexpr size_t FLASH_SIZE = 0x100000, SECTOR = 0x20000;
static int64_t host_now() { return static_cast<int64_t>(std::time(nullptr)); }

void Cartridge::reset_mappers() {
    mbc6 = Mbc6{};
    mbc6.rom_bank[0] = 2; mbc6.rom_bank[1] = 3;
    std::memset(mbc6.page, 0xFF, sizeof(mbc6.page));
    flash.assign(is_mbc6() ? FLASH_SIZE + 256 : 0, 0xFF);    // main array, then the hidden 256 bytes
    sector0_locked = false;
    cam = Camera{};
    tama = Tama{};
    for (int p = 0; p < 4; ++p) tama.page[p][0xD] = static_cast<uint8_t>(0x8 | p);
    tama.page[0][7] = tama.page[0][9] = 1;                   // 1 January
    tama.last = host_now();
}

// ------------------------------------------------------------------ MBC6
uint8_t Cartridge::mbc6_read(uint16_t address) const {
    if (address >= 0xA000) {
        if (!ram_enabled) return 0xFF;
        const int half = (address >> 12) & 1;
        return ram_data[(mbc6.ram_bank[half] & 7) * 0x1000 + (address & 0x0FFF)];
    }
    const int half = (address >> 13) & 1;                    // 4000 = A, 6000 = B
    const size_t at = (mbc6.rom_bank[half] & 0x7F) * 0x2000u + (address & 0x1FFF);
    if (!mbc6.flash_select[half]) return rom_data[at % rom_data.size()];
    if (!mbc6.flash_enable) return 0xFF;
    switch (mbc6.mode) {
        case Mbc6::ID:     return (address & 1) ? 0x81 : 0xC2;
        case Mbc6::HIDDEN: return flash[FLASH_SIZE + (address & 0xFF)];
        case Mbc6::STATUS:
        case Mbc6::PROGRAM:
        case Mbc6::PROGRAM_HIDDEN: return static_cast<uint8_t>(0x80 | (sector0_locked ? 0x02 : 0));
        default:           return flash[at];
    }
}

void Cartridge::mbc6_write(uint16_t address, uint8_t value) {
    if (address >= 0xA000) {
        if (!ram_enabled) return;
        const int half = (address >> 12) & 1;
        ram_data[(mbc6.ram_bank[half] & 7) * 0x1000 + (address & 0x0FFF)] = value;
        ram_dirty = true;
    } else if (address < 0x0400) {
        const bool was = ram_enabled;
        ram_enabled = (value & 0x0F) == 0x0A;
        if (was && !ram_enabled && ram_dirty) save_ram_to_file();
    } else if (address < 0x0800) mbc6.ram_bank[0] = value & 7;
    else if (address < 0x0C00)   mbc6.ram_bank[1] = value & 7;
    else if (address < 0x1000)   mbc6.flash_enable = value & 1;
    else if (address < 0x2000)   { if (address == 0x1000) mbc6.flash_write = value & 1; }
    else if (address < 0x4000) {
        const int half = (address >> 12) & 1;                // 2xxx = A, 3xxx = B
        if (address & 0x0800) mbc6.flash_select[half] = value == 0x08;
        else mbc6.rom_bank[half] = value & 0x7F;
    } else {
        const int half = (address >> 13) & 1;
        if (mbc6.flash_select[half] && mbc6.flash_enable)
            flash_write((mbc6.rom_bank[half] & 0x7F) * 0x2000u + (address & 0x1FFF), value);
    }
}

void Cartridge::flash_write(uint32_t at, uint8_t value) {
    const bool protected_ok = mbc6.flash_write;              // /WP pin: sector 0 and the hidden region
    if (mbc6.mode == Mbc6::PROGRAM || mbc6.mode == Mbc6::PROGRAM_HIDDEN) {
        // 128 bytes are collected; writing the last address a second time commits them
        if (at == mbc6.last_addr && (at & 0x7F) == 0x7F) {
            if (value == 0xF0) { mbc6.mode = Mbc6::READ; return; }
            const bool hidden = mbc6.mode == Mbc6::PROGRAM_HIDDEN;
            const size_t base = hidden ? FLASH_SIZE + (at & 0x80) : at & ~0x7Fu;
            const bool allowed = hidden ? protected_ok : at >= SECTOR || (protected_ok && !sector0_locked);
            if (allowed) for (int i = 0; i < 128; ++i) flash[base + i] &= mbc6.page[i];   // can only clear bits
            ram_dirty |= allowed;
            mbc6.mode = Mbc6::STATUS;
            return;
        }
        if (value == 0xF0 && mbc6.last_addr == 0xFFFFFFFF) { mbc6.mode = Mbc6::READ; return; }
        mbc6.page[at & 0x7F] = value;
        mbc6.last_addr = at;
        return;
    }
    if (value == 0xF0) { mbc6.mode = Mbc6::READ; mbc6.phase = mbc6.prefix = 0; return; }

    const uint32_t cmd = at & 0x7FFF;
    if (mbc6.phase == 0) { if (cmd == 0x5555 && value == 0xAA) mbc6.phase = 1; return; }
    if (mbc6.phase == 1) { mbc6.phase = (cmd == 0x2AAA && value == 0x55) ? 2 : 0; return; }
    mbc6.phase = 0;
    const uint8_t prefix = mbc6.prefix;
    mbc6.prefix = 0;
    if (prefix == 0x80 && value == 0x30) {                   // erase the sector holding this address
        const size_t base = at & ~(SECTOR - 1);
        if (base || (protected_ok && !sector0_locked)) { std::fill_n(flash.begin() + base, SECTOR, 0xFF); ram_dirty = true; }
        mbc6.mode = Mbc6::STATUS;
        return;
    }
    if (cmd != 0x5555) return;
    if (prefix == 0x80 && value == 0x10) {                   // erase the chip (not the hidden region)
        const size_t from = (protected_ok && !sector0_locked) ? 0 : SECTOR;
        std::fill(flash.begin() + from, flash.begin() + FLASH_SIZE, 0xFF);
        ram_dirty = true;
        mbc6.mode = Mbc6::STATUS;
    } else if (prefix == 0x77 && value == 0x77) {
        mbc6.mode = Mbc6::HIDDEN;
    } else if (prefix == 0x60) {
        if (!protected_ok) return;
        if (value == 0x04) { std::fill(flash.begin() + FLASH_SIZE, flash.end(), 0xFF); ram_dirty = true; mbc6.mode = Mbc6::STATUS; }
        else if (value == 0x20 || value == 0x40) { sector0_locked = value == 0x20; ram_dirty = true; mbc6.mode = Mbc6::STATUS; }
        else if (value == 0xE0) { mbc6.mode = Mbc6::PROGRAM_HIDDEN; mbc6.last_addr = 0xFFFFFFFF; std::memset(mbc6.page, 0xFF, 128); }
    } else if (prefix == 0) {
        if (value == 0x80 || value == 0x60 || value == 0x77) mbc6.prefix = value;
        else if (value == 0x90) mbc6.mode = Mbc6::ID;
        else if (value == 0xA0) { mbc6.mode = Mbc6::PROGRAM; mbc6.last_addr = 0xFFFFFFFF; std::memset(mbc6.page, 0xFF, 128); }
    }
}

// ------------------------------------------------------------------ Game Boy Camera
void Cartridge::set_camera_image(const uint8_t* gray, int width, int height) {
    camera_image.clear();
    if (!gray || width <= 0 || height <= 0) return;          // back to the test pattern
    camera_image.resize(128 * 112);
    // Crop the middle to 8:7, then scale to the sensor's 128 x 112
    int cw = width, ch = height;
    if (static_cast<int64_t>(width) * 7 > static_cast<int64_t>(height) * 8) cw = std::max(1, height * 8 / 7);
    else ch = std::max(1, width * 7 / 8);
    const int ox = (width - cw) / 2, oy = (height - ch) / 2;
    for (int y = 0; y < 112; ++y)
        for (int x = 0; x < 128; ++x)
            camera_image[y * 128 + x] = gray[static_cast<size_t>(oy + y * ch / 112) * width + ox + x * cw / 128];
}

void Cartridge::camera_capture() {
    const uint8_t* r = cam.latched;
    const bool n = r[1] & 0x80, invert = r[4] & 0x08;
    const int vh = (r[1] >> 5) & 3, exposure = (r[2] << 8) | r[3];
    static constexpr int RATIO4[8] = {2, 3, 4, 5, 8, 12, 16, 20};          // edge ratio in quarters
    const int ratio = RATIO4[(r[4] >> 4) & 7];

    std::vector<int> in(128 * 112);
    for (int y = 0; y < 112; ++y)
        for (int x = 0; x < 128; ++x) {
            const int gray = camera_image.empty() ? (x * 2 + ((x / 16 + y / 16) & 1) * 48) * 255 / 302
                                                  : camera_image[y * 128 + x];
            const int v = std::min<int64_t>(255, static_cast<int64_t>(gray) * exposure / 0x1000);
            in[y * 128 + x] = invert ? 255 - v : v;
        }
    auto at = [&](int x, int y) { return in[std::max(0, std::min(111, y)) * 128 + std::max(0, std::min(127, x))]; };

    uint8_t* tiles = ram_data.data() + 0x100;                // 16 x 14 tiles in bank 0
    std::memset(tiles, 0, 16 * 14 * 16);
    for (int y = 0; y < 112; ++y)
        for (int x = 0; x < 128; ++x) {
            const int p = at(x, y);
            int v = p;
            if (vh == 1 || vh == 3) v += (2 * p - at(x - 1, y) - at(x + 1, y)) * ratio / 4;   // horizontal edges
            if (vh >= 2 || n)       v += (2 * p - at(x, y - 1) - at(x, y + 1)) * ratio / 4;   // vertical edges
            v = std::max(0, std::min(255, v));
            const uint8_t* m = cam.latched + 6 + ((y & 3) * 4 + (x & 3)) * 3;                 // dither thresholds
            const int shade = v < m[0] ? 3 : v < m[1] ? 2 : v < m[2] ? 1 : 0;
            uint8_t* row = tiles + (y / 8) * 256 + (x / 8) * 16 + (y & 7) * 2;
            if (shade & 1) row[0] |= 0x80 >> (x & 7);
            if (shade & 2) row[1] |= 0x80 >> (x & 7);
        }
    ram_dirty = true;
}

void Cartridge::tick(int cycles) {
    if (cam.busy <= 0 || !(cam.reg[0] & 1)) return;
    cam.busy -= cycles;
    if (cam.busy > 0) return;
    cam.busy = 0;
    cam.reg[0] &= ~1;
    camera_capture();
}

uint8_t Cartridge::camera_read(uint16_t address) const {
    if (cam.selected) return (address & 0x7F) == 0 ? (cam.reg[0] & 0x07) : 0x00;
    if (cam.busy > 0 && (cam.reg[0] & 1)) return 0x00;
    return ram_data[(ram_bank & 0x0F) * 0x2000 + (address & 0x1FFF)];
}

void Cartridge::camera_write(uint16_t address, uint8_t value) {
    if (address >= 0xA000) {
        if (cam.selected) {
            const int reg = address & 0x7F;
            if (reg >= 0x36) return;
            if (reg == 0) {
                cam.reg[0] = value & 0x07;
                if ((value & 1) && cam.busy <= 0) {          // a stopped capture resumes with its old settings
                    std::memcpy(cam.latched, cam.reg, sizeof(cam.reg));
                    const int exposure = (cam.reg[2] << 8) | cam.reg[3];
                    cam.busy = 4 * (32446 + ((cam.reg[1] & 0x80) ? 0 : 512) + 16 * exposure);
                }
            } else cam.reg[reg] = value;
        } else if (ram_enabled && !(cam.busy > 0 && (cam.reg[0] & 1))) {
            ram_data[(ram_bank & 0x0F) * 0x2000 + (address & 0x1FFF)] = value;
            ram_dirty = true;
        }
    } else if (address < 0x2000) {
        const bool was = ram_enabled;
        ram_enabled = (value & 0x0F) == 0x0A;
        if (was && !ram_enabled && ram_dirty) save_ram_to_file();
    } else if (address < 0x4000) rom_bank = value & 0x3F;    // bank 0 is allowed
    else if (address < 0x6000) {
        cam.selected = (value & 0x10) != 0;
        if (!cam.selected) ram_bank = value & 0x0F;
    }
}

// ------------------------------------------------------------------ TAMA5
// Clock pages hold one digit per register. Page 0: s s m m h h weekday d d month month y y.
// Page 1 also holds the 24-hour flag (A) and the leap-year counter (B).
void Cartridge::tama_sync() {
    const int64_t now = host_now();
    int64_t passed = now - tama.last;
    tama.last = now;
    if (passed <= 0 || tama.disabled) return;
    uint8_t* t = tama.page[0];
    const bool h24 = tama.page[1][0xA] & 1;
    int hour = h24 ? t[5] * 10 + t[4] : t[4] + (t[5] & 1) * 10 + (t[5] & 2) * 6;   // 12h: bit 1 = PM
    int64_t total = (t[1] * 10 + t[0]) + (t[3] * 10 + t[2]) * 60LL + hour * 3600LL + passed;
    int64_t days = total / 86400;
    total %= 86400;
    const int sec = total % 60, min = (total / 60) % 60;
    hour = static_cast<int>(total / 3600);
    int day = t[8] * 10 + t[7], month = t[10] * 10 + t[9], year = t[12] * 10 + t[11], leap = tama.page[1][0xB] & 3;
    month = std::max(1, std::min(12, month));
    day = std::max(1, day);
    t[6] = static_cast<uint8_t>((t[6] + days) % 7);
    static constexpr int LEN[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    while (days-- > 0) {
        if (++day > LEN[month - 1] + (month == 2 && leap == 0 ? 1 : 0)) {
            day = 1;
            if (++month > 12) { month = 1; year = (year + 1) % 100; leap = (leap + 1) & 3; }
        }
    }
    auto put = [t](int at, int v) { t[at] = v % 10; t[at + 1] = v / 10; };
    put(0, sec); put(2, min); put(7, day); put(9, month); put(11, year);
    if (h24) put(4, hour);
    else { t[4] = (hour % 12) % 10; t[5] = static_cast<uint8_t>((hour % 12) / 10 + (hour / 12) * 2); }
    tama.page[1][0xB] = static_cast<uint8_t>(leap);
}

uint8_t Cartridge::tama_read(uint16_t address) {
    if (address & 1) return 0xFF;
    if (tama.select == 0xA) return 0xF1;                     // ready
    if (tama.select != 0xC && tama.select != 0xD) return 0xF1;
    const uint8_t cmd = tama.reg[6] >> 1, addr = static_cast<uint8_t>(((tama.reg[6] << 4) & 0x10) | tama.reg[7]);
    uint8_t value = 0xFF;
    if (cmd == 0x1) value = ram_data[addr];
    else if (cmd == 0x2) {
        tama_sync();
        const uint8_t* t = tama.page[0];
        value = addr == 0x6 ? static_cast<uint8_t>((t[3] << 4) | t[2])
              : addr == 0x7 ? static_cast<uint8_t>((t[5] << 4) | t[4]) : addr;
    } else if (cmd == 0x4) {
        tama_sync();
        const uint8_t index = tama.reg[4];
        value = index <= 0xD && (tama.reg[7] & 1) ? tama.page[(tama.reg[7] >> 1) & 3][index] : 0;
    }
    return static_cast<uint8_t>(0xF0 | ((tama.select == 0xD ? value >> 4 : value) & 0x0F));
}

void Cartridge::tama_write(uint16_t address, uint8_t value) {
    if (address < 0xA000) return;
    if (address & 1) { tama.select = value; return; }
    if (tama.select >= 8) return;
    tama.reg[tama.select] = value & 0x0F;
    if (tama.select == 0 || tama.select == 1) { rom_bank = tama.reg[0] | (tama.reg[1] << 4); return; }
    if (tama.select != 7) return;                            // writing the low address runs the command

    const uint8_t cmd = tama.reg[6] >> 1, addr = static_cast<uint8_t>(((tama.reg[6] << 4) & 0x10) | tama.reg[7]);
    const uint8_t out = static_cast<uint8_t>((tama.reg[5] << 4) | tama.reg[4]);
    if (cmd == 0x0) { ram_data[addr] = out; ram_dirty = true; return; }
    auto page_bit = [this](int bit, bool on) {
        for (auto& p : tama.page) p[0xD] = static_cast<uint8_t>(on ? p[0xD] | bit : p[0xD] & ~bit);
    };
    if (cmd == 0x2) {
        tama_sync();
        uint8_t* t = tama.page[0];
        switch (addr) {
            case 0x00: tama.disabled = true;  page_bit(0x8, false); break;
            case 0x01: tama.disabled = false; page_bit(0x8, true); t[0] = t[1] = 0; break;
            case 0x04: t[2] = out & 0x0F; t[3] = out >> 4; break;
            case 0x05: t[4] = out & 0x0F; t[5] = out >> 4; break;
            case 0x10: page_bit(0x4, false); break;          // alarm off / on (it does not sound)
            case 0x11: page_bit(0x4, true); break;
            default: return;
        }
        ram_dirty = true;
    } else if (cmd == 0x4 && !(tama.reg[7] & 1) && tama.reg[4] < 0xD) {
        static constexpr uint8_t MASK[2][16] = {
            {15, 7, 15, 7, 15, 3, 7, 15, 3, 15, 1, 15, 15}, {0, 0, 15, 7, 15, 3, 7, 15, 3, 0, 1, 3, 0}};
        tama_sync();
        const int p = (tama.reg[7] >> 1) & 3, index = tama.reg[4];
        tama.page[p][index] = p < 2 ? tama.reg[5] & MASK[p][index] : tama.reg[5];
        ram_dirty = true;
    }
}

// The .sav trailer is mGBA's: four pages packed two digits per byte, then the Unix time
void Cartridge::tama_load_trailer(const std::vector<uint8_t>& t) {
    if (t.size() != 40) return;
    for (int p = 0; p < 4; ++p)
        for (int i = 0; i < 8; ++i) { tama.page[p][i * 2] = t[p * 8 + i] & 0x0F; tama.page[p][i * 2 + 1] = t[p * 8 + i] >> 4; }
    uint64_t stamp = 0;
    for (int i = 7; i >= 0; --i) stamp = (stamp << 8) | t[32 + i];
    tama.disabled = !(tama.page[0][0xD] & 0x8);
    const int64_t now = host_now();
    tama.last = static_cast<int64_t>(stamp) < 0 || static_cast<int64_t>(stamp) > now ? now : static_cast<int64_t>(stamp);
    tama_sync();
}

std::vector<uint8_t> Cartridge::tama_make_trailer() {
    tama_sync();
    std::vector<uint8_t> t(40, 0);
    for (int p = 0; p < 4; ++p)
        for (int i = 0; i < 8; ++i) t[p * 8 + i] = static_cast<uint8_t>((tama.page[p][i * 2] & 0x0F) | (tama.page[p][i * 2 + 1] << 4));
    for (int i = 0; i < 8; ++i) t[32 + i] = static_cast<uint8_t>(static_cast<uint64_t>(tama.last) >> (8 * i));
    return t;
}

void Cartridge::serialize_mappers(StateStream& s) {
    if (is_mbc6()) { s.pod(mbc6); s.boolean(sector0_locked); s.bytes(flash.data(), flash.size()); }
    if (is_camera()) s.pod(cam);
    if (is_tama5()) s.pod(tama);
}
