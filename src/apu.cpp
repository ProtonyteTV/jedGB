#include "apu.hpp"
#include "state.hpp"
#include <algorithm>
#include <cmath>

namespace {

const uint8_t DUTY[4][8] = {
    {0, 0, 0, 0, 0, 0, 0, 1},   // 12.5%
    {1, 0, 0, 0, 0, 0, 0, 1},   // 25%
    {1, 0, 0, 0, 0, 1, 1, 1},   // 50%
    {0, 1, 1, 1, 1, 1, 1, 0}    // 75%
};
const int DUTY_ONES[4]  = {1, 2, 4, 6};
const int NOISE_DIV[8]  = {8, 16, 32, 48, 64, 80, 96, 112};
const int WAVE_SHIFT[4] = {4, 0, 1, 2};

// OR-masks applied when reading NR10..NR52 (bits that always read as 1)
const uint8_t READ_MASK[0x17] = {
    0x80, 0x3F, 0x00, 0xFF, 0xBF,           // NR10-NR14
    0xFF,                                   // 0xFF15 (unused)
    0x3F, 0x00, 0xFF, 0xBF,                 // NR21-NR24
    0x7F, 0xFF, 0x9F, 0xFF, 0xBF,           // NR30-NR34
    0xFF,                                   // 0xFF1F (unused)
    0xFF, 0x00, 0x00, 0xBF,                 // NR41-NR44
    0x00, 0x00, 0x70                        // NR50-NR52
};

constexpr int FS_PERIOD    = 8192;          // 512 Hz frame sequencer
constexpr int FLUSH_CLOCKS = 2048;          // auto-flush threshold
constexpr int NEVER        = -(1 << 28);

// Writing the length-enable bit while the next frame-sequencer step will NOT clock length
// gives the counter an immediate extra clock. Returns true if that clock expired the channel.
bool length_enable_write(int fs_phase, int& length, bool& len_en, bool new_en, bool trigger) {
    const bool was = len_en;
    len_en = new_en;
    if (!was && new_en && length > 0 && (fs_phase & 1)) {
        if (--length == 0 && !trigger) return true;
    }
    return false;
}

void reload_length(int fs_phase, int& length, bool len_en, int max_len) {
    if (length == 0) {
        length = max_len;
        if (len_en && (fs_phase & 1)) --length;     // trigger with enabled length on a no-length step
    }
}

const float* blip_kernel() {
    static const std::vector<float> table = [] {
        constexpr int W = BlipBuffer::WIDTH;
        constexpr int P = BlipBuffer::PHASES;
        std::vector<float> t(static_cast<size_t>(W) * P);
        const double pi = 3.14159265358979323846;
        const double fc = 0.42;                     // cutoff, cycles/sample (Nyquist = 0.5)
        for (int p = 0; p < P; ++p) {
            const double center = (W / 2 - 1) + static_cast<double>(p) / P;
            double tmp[W];
            double sum = 0.0;
            for (int i = 0; i < W; ++i) {
                const double x = i - center;
                const double y = 2.0 * fc * x;
                const double s = std::fabs(y) < 1e-9 ? 1.0 : std::sin(pi * y) / (pi * y);
                const double a = pi * x / (W / 2);
                const double win = 0.42 + 0.5 * std::cos(a) + 0.08 * std::cos(2.0 * a);   // Blackman
                tmp[i] = 2.0 * fc * s * win;
                sum += tmp[i];
            }
            for (int i = 0; i < W; ++i) t[static_cast<size_t>(p) * W + i] = static_cast<float>(tmp[i] / sum);
        }
        return t;
    }();
    return table.data();
}

} // namespace

// ===========================================================================
// BlipBuffer
// ===========================================================================
BlipBuffer::BlipBuffer() : buf_(CAPACITY + WIDTH, 0.0f) {}

void BlipBuffer::setup(double clock_rate, double sample_rate) {
    factor_ = static_cast<uint64_t>(sample_rate / clock_rate * 4294967296.0 + 0.5);
    // Game Boy output capacitor: 0.999958 per clock
    charge_ = std::pow(0.999958, clock_rate / sample_rate);
}

void BlipBuffer::add_delta(int time, float delta) {
    if (time < 0) time = 0;
    const uint64_t pos = offset_ + static_cast<uint64_t>(time) * factor_;
    int idx = static_cast<int>(pos >> 32);
    if (idx > CAPACITY) idx = CAPACITY;
    const int phase = static_cast<int>((pos >> (32 - PHASE_BITS)) & (PHASES - 1));
    const float* k = blip_kernel() + phase * WIDTH;
    float* dst = &buf_[idx];
    for (int i = 0; i < WIDTH; ++i) dst[i] += k[i] * delta;
}

int BlipBuffer::end_frame(int clocks) {
    const uint64_t total = offset_ + static_cast<uint64_t>(clocks) * factor_;
    offset_ = total & 0xFFFFFFFFull;
    int n = static_cast<int>(total >> 32);
    return std::min(n, CAPACITY);
}

void BlipBuffer::read(float* out, int count) {
    for (int i = 0; i < count; ++i) {
        acc_ += buf_[i];
        const double in = acc_;
        const double o = in - cap_;
        cap_ = in - o * charge_;
        out[i] = static_cast<float>(o);
    }
    std::copy(buf_.begin() + count, buf_.end(), buf_.begin());
    std::fill(buf_.end() - count, buf_.end(), 0.0f);
}

void BlipBuffer::serialize(StateStream& s) {
    s.pod(offset_);
    s.pod(acc_);
    s.pod(cap_);
    s.bytes(buf_.data(), buf_.size() * sizeof(float));
}

void BlipBuffer::clear() {
    std::fill(buf_.begin(), buf_.end(), 0.0f);
    acc_ = cap_ = 0.0;
    offset_ = 0;
}

// ===========================================================================
// Envelope
// ===========================================================================
bool APU::Envelope::clock() {
    if (--timer > 0) return false;
    timer = period() ? period() : 8;
    if (period() && active) {
        const int v = volume + (increase() ? 1 : -1);
        if (v >= 0 && v <= 15) { volume = v; return true; }
        active = false;                     // hit the limit: envelope stops
    }
    return false;
}

// ===========================================================================
// Construction / reset
// ===========================================================================
APU::APU(int sample_rate) : sample_rate_(sample_rate) {
    left_.setup(CLOCK_RATE, sample_rate);
    right_.setup(CLOCK_RATE, sample_rate);
    tmp_l_.assign(BlipBuffer::CAPACITY, 0.0f);
    tmp_r_.assign(BlipBuffer::CAPACITY, 0.0f);
    out_.reserve(8192);
    init_post_boot();
}

void APU::reset(bool cgb_mode) {
    const int sr = sample_rate_;
    *this = APU(sr);
    cgb_ = cgb_mode;
    init_post_boot();
}

void APU::init_post_boot() {
    powered_ = true;
    fs_phase_ = 0;
    now_ = last_ = 0;
    next_fs_ = FS_PERIOD;
    wave_.last_read = NEVER;

    // Wave RAM contents after boot (DMG: fixed pattern, CGB: 00 FF repeating)
    static const uint8_t dmg_ram[16] = {0x84, 0x40, 0x43, 0xAA, 0x2D, 0x78, 0x92, 0x3C,
                                        0x60, 0x59, 0x59, 0xB0, 0x34, 0xB8, 0x2E, 0xDA};
    for (int i = 0; i < 16; ++i) wave_.ram[i] = cgb_ ? ((i & 1) ? 0xFF : 0x00) : dmg_ram[i];

    // Registers as left by the boot ROM (the startup "ding" has already finished)
    regs_[0x14] = 0x77;     // NR50
    regs_[0x15] = 0xF3;     // NR51
    regs_[0x01] = 0xBF;     // NR11
    regs_[0x02] = 0xF3;     // NR12
    regs_[0x04] = 0xBF;     // NR14
    sq1_.env.reg = 0xF3;
    sq1_.freq = 0x7FF;
    sq1_.enabled = true;    // NR52 reads 0xF1; volume has decayed to 0 so it is silent
    sq1_.length = 0;
}

// ===========================================================================
// Clocking
// ===========================================================================
void APU::tick(int cycles) {
    now_ += cycles;
    if (now_ >= FLUSH_CLOCKS) end_frame();
}

void APU::end_frame() {
    if (now_ <= 0) return;
    run_until(now_);

    const int n = left_.end_frame(now_);
    right_.end_frame(now_);
    rebase_time(now_);
    now_ = 0;

    if (n > 0) {
        left_.read(tmp_l_.data(), n);
        right_.read(tmp_r_.data(), n);
        if (out_.size() > (1u << 20)) out_.clear();       // nobody is draining us; don't grow forever
        for (int i = 0; i < n; ++i) {
            const float l = std::max(-32768.0f, std::min(32767.0f, tmp_l_[i] * gain_));
            const float r = std::max(-32768.0f, std::min(32767.0f, tmp_r_[i] * gain_));
            out_.push_back(static_cast<int16_t>(l));
            out_.push_back(static_cast<int16_t>(r));
        }
    }
}

void APU::rebase_time(int t) {
    last_ = 0;
    if (powered_) next_fs_ -= t;
    if (sq1_.enabled)   sq1_.next -= t;
    if (sq2_.enabled)   sq2_.next -= t;
    if (wave_.enabled)  wave_.next -= t;
    if (noise_.enabled) noise_.next -= t;
    wave_.last_read = std::max(wave_.last_read - t, NEVER);
}

void APU::run_until(int end) {
    if (!powered_) { last_ = end; return; }
    while (last_ < end) {
        const int t = std::min(end, next_fs_);
        run_channels(t);
        last_ = t;
        if (t == next_fs_) {
            step_frame_sequencer(t);
            next_fs_ += FS_PERIOD;
        }
    }
}

void APU::run_channels(int end) {
    run_square(sq1_, 0, end);
    run_square(sq2_, 1, end);
    run_wave(end);
    run_noise(end);
}

void APU::run_square(Square& s, int ch, int end) {
    if (!s.enabled) return;
    if (2048 - s.freq < 7) { s.next = end; return; }          // ultrasonic: constant (see square_amp)

    const int period = (2048 - s.freq) * 4;
    const int duty = regs_[ch == 0 ? 0x01 : 0x06] >> 6;
    while (s.next < end) {
        s.phase = (s.phase + 1) & 7;
        const int a = DUTY[duty][s.phase] ? s.env.volume : 0;
        if (a != amp_[ch]) set_amp(ch, s.next, a);
        s.next += period;
    }
}

void APU::run_wave(int end) {
    Wave& w = wave_;
    if (!w.enabled) return;
    if (2048 - w.freq < 4) { w.next = end; return; }

    const int period = (2048 - w.freq) * 2;
    const int shift = WAVE_SHIFT[(regs_[0x0C] >> 5) & 3];
    while (w.next < end) {
        w.phase = (w.phase + 1) & 31;
        const uint8_t b = w.ram[w.phase >> 1];
        w.sample_buf = (w.phase & 1) ? (b & 0x0F) : (b >> 4);
        w.last_read = w.next;
        const int a = w.sample_buf >> shift;
        if (a != amp_[2]) set_amp(2, w.next, a);
        w.next += period;
    }
}

void APU::run_noise(int end) {
    Noise& n = noise_;
    if (!n.enabled) return;
    const int nr43 = regs_[0x12];
    const int shift = nr43 >> 4;
    if (shift >= 14) { n.next = end; return; }                 // LFSR clock stopped

    const int period = NOISE_DIV[nr43 & 7] << shift;
    const bool narrow = (nr43 & 8) != 0;
    while (n.next < end) {
        const int bit = (n.lfsr ^ (n.lfsr >> 1)) & 1;
        n.lfsr = static_cast<uint16_t>((n.lfsr >> 1) | (bit << 14));
        if (narrow) n.lfsr = static_cast<uint16_t>((n.lfsr & ~0x40) | (bit << 6));
        const int a = (n.lfsr & 1) ? 0 : n.env.volume;
        if (a != amp_[3]) set_amp(3, n.next, a);
        n.next += period;
    }
}

// ===========================================================================
// Frame sequencer
// ===========================================================================
void APU::step_frame_sequencer(int time) {
    const int ph = fs_phase_;
    if (!(ph & 1))            clock_length(time);          // 256 Hz
    if (ph == 2 || ph == 6)   clock_sweep(time);           // 128 Hz
    if (ph == 7)              clock_envelopes(time);       // 64 Hz
    fs_phase_ = (ph + 1) & 7;
}

void APU::clock_length(int time) {
    auto step = [&](int& len, bool en, int ch) {
        if (en && len > 0 && --len == 0) disable_channel(ch, time);
    };
    step(sq1_.length,   sq1_.len_en,   0);
    step(sq2_.length,   sq2_.len_en,   1);
    step(wave_.length,  wave_.len_en,  2);
    step(noise_.length, noise_.len_en, 3);
}

void APU::clock_envelopes(int time) {
    if (sq1_.enabled   && sq1_.env.clock())   refresh_amp(0, time);
    if (sq2_.enabled   && sq2_.env.clock())   refresh_amp(1, time);
    if (noise_.enabled && noise_.env.clock()) refresh_amp(3, time);
}

int APU::sweep_calc(int time) {
    const int shift = regs_[0x00] & 7;
    const int delta = sq1_.sweep_shadow >> shift;
    int nf;
    if (regs_[0x00] & 8) { nf = sq1_.sweep_shadow - delta; sq1_.sweep_neg_used = true; }
    else                 { nf = sq1_.sweep_shadow + delta; }
    if (nf > 2047) disable_channel(0, time);
    return nf;
}

void APU::clock_sweep(int time) {
    Square& s = sq1_;
    if (!s.enabled) return;
    if (--s.sweep_timer > 0) return;

    const int period = (regs_[0x00] >> 4) & 7;
    s.sweep_timer = period ? period : 8;
    if (s.sweep_en && period) {
        const int nf = sweep_calc(time);
        if (nf <= 2047 && (regs_[0x00] & 7)) {
            s.sweep_shadow = nf;
            s.freq = static_cast<uint16_t>(nf);
            sweep_calc(time);                               // second overflow check, result unused
            if (s.enabled) refresh_amp(0, time);
        }
    }
}

// ===========================================================================
// Mixing
// ===========================================================================
int APU::square_amp(const Square& s) const {
    if (!s.enabled) return 0;
    const int duty = (&s == &sq1_ ? regs_[0x01] : regs_[0x06]) >> 6;
    if (2048 - s.freq < 7)                                   // ultrasonic: average level
        return (s.env.volume * DUTY_ONES[duty] + 4) >> 3;
    return DUTY[duty][s.phase] ? s.env.volume : 0;
}

int APU::wave_amp() const {
    if (!wave_.enabled) return 0;
    const int shift = WAVE_SHIFT[(regs_[0x0C] >> 5) & 3];
    if (2048 - wave_.freq < 4) {
        int sum = 0;
        for (uint8_t b : wave_.ram) sum += (b >> 4) + (b & 0x0F);
        return (sum / 32) >> shift;
    }
    return wave_.sample_buf >> shift;
}

int APU::noise_amp() const {
    return (noise_.enabled && !(noise_.lfsr & 1)) ? noise_.env.volume : 0;
}

void APU::refresh_amp(int ch, int time) {
    int a = 0;
    switch (ch) {
        case 0: a = square_amp(sq1_); break;
        case 1: a = square_amp(sq2_); break;
        case 2: a = wave_amp();       break;
        case 3: a = noise_amp();      break;
    }
    set_amp(ch, time, a);
}

void APU::set_amp(int ch, int time, int amp) {
    amp_[ch] = amp;
    apply_mix(ch, time);
}

void APU::apply_mix(int ch, int time) {
    const int a = amp_[ch];
    const int l = (regs_[0x15] & (0x10 << ch)) ? a * left_volume()  : 0;
    const int r = (regs_[0x15] & (0x01 << ch)) ? a * right_volume() : 0;
    if (l != cur_l_[ch]) { left_.add_delta(time,  static_cast<float>(l - cur_l_[ch])); cur_l_[ch] = l; }
    if (r != cur_r_[ch]) { right_.add_delta(time, static_cast<float>(r - cur_r_[ch])); cur_r_[ch] = r; }
}

void APU::disable_channel(int ch, int time) {
    switch (ch) {
        case 0: sq1_.enabled = false;   break;
        case 1: sq2_.enabled = false;   break;
        case 2: wave_.enabled = false;  break;
        case 3: noise_.enabled = false; break;
    }
    set_amp(ch, time, 0);
}

// ===========================================================================
// Register access
// ===========================================================================
uint8_t APU::read(uint16_t address) {
    if (address >= 0xFF30 && address <= 0xFF3F) {
        run_until(now_);
        return read_wave_ram(address - 0xFF30);
    }
    if (address == 0xFF76 || address == 0xFF77) {            // CGB PCM12 / PCM34
        if (!cgb_) return 0xFF;
        run_until(now_);
        return address == 0xFF76 ? static_cast<uint8_t>(amp_[0] | (amp_[1] << 4))
                                 : static_cast<uint8_t>(amp_[2] | (amp_[3] << 4));
    }
    if (address < 0xFF10 || address > 0xFF26) return 0xFF;

    run_until(now_);
    const int r = address - 0xFF10;
    if (r == 0x16) {
        uint8_t status = (powered_ ? 0x80 : 0x00) | 0x70;
        if (sq1_.enabled)   status |= 0x01;
        if (sq2_.enabled)   status |= 0x02;
        if (wave_.enabled)  status |= 0x04;
        if (noise_.enabled) status |= 0x08;
        return status;
    }
    return regs_[r] | READ_MASK[r];
}

void APU::write(uint16_t address, uint8_t v) {
    if (address >= 0xFF30 && address <= 0xFF3F) {
        run_until(now_);
        write_wave_ram(address - 0xFF30, v);
        return;
    }
    if (address < 0xFF10 || address > 0xFF26) return;

    run_until(now_);
    const int r = address - 0xFF10;

    if (r == 0x16) { write_nr52(v); return; }

    if (!powered_) {
        // DMG: length counters stay writable while the APU is off. CGB: nothing is.
        if (!cgb_) {
            switch (r) {
                case 0x01: sq1_.length   = 64 - (v & 0x3F); break;
                case 0x06: sq2_.length   = 64 - (v & 0x3F); break;
                case 0x0B: wave_.length  = 256 - v;         break;
                case 0x10: noise_.length = 64 - (v & 0x3F); break;
            }
        }
        return;
    }

    const uint8_t old = regs_[r];
    regs_[r] = v;

    switch (r) {
        // ---- Channel 1 ----
        case 0x00:
            // Clearing the negate bit after a negated sweep calculation disables the channel
            if ((old & 8) && !(v & 8) && sq1_.sweep_neg_used) disable_channel(0, now_);
            break;
        case 0x01: sq1_.length = 64 - (v & 0x3F); refresh_amp(0, now_); break;
        case 0x02: write_envelope(sq1_.env, sq1_.enabled, 0, v); break;
        case 0x03: sq1_.freq = static_cast<uint16_t>((sq1_.freq & 0x700) | v); break;
        case 0x04: write_square_nrx4(sq1_, 0, v); break;

        // ---- Channel 2 ----
        case 0x06: sq2_.length = 64 - (v & 0x3F); refresh_amp(1, now_); break;
        case 0x07: write_envelope(sq2_.env, sq2_.enabled, 1, v); break;
        case 0x08: sq2_.freq = static_cast<uint16_t>((sq2_.freq & 0x700) | v); break;
        case 0x09: write_square_nrx4(sq2_, 1, v); break;

        // ---- Channel 3 ----
        case 0x0A: if (!(v & 0x80)) disable_channel(2, now_); break;
        case 0x0B: wave_.length = 256 - v; break;
        case 0x0C: refresh_amp(2, now_); break;
        case 0x0D: wave_.freq = static_cast<uint16_t>((wave_.freq & 0x700) | v); break;
        case 0x0E: write_wave_nr34(v); break;

        // ---- Channel 4 ----
        case 0x10: noise_.length = 64 - (v & 0x3F); break;
        case 0x11: write_envelope(noise_.env, noise_.enabled, 3, v); break;
        case 0x12: break;                                            // read live by run_noise
        case 0x13: write_noise_nr44(v); break;

        // ---- Master ----
        case 0x14:
        case 0x15:
            for (int ch = 0; ch < 4; ++ch) apply_mix(ch, now_);
            break;

        default: break;
    }
}

void APU::write_envelope(Envelope& env, bool enabled, int ch, uint8_t v) {
    const uint8_t old = env.reg;
    env.reg = v;

    // "Zombie mode": changing NRx2 while the channel runs bumps the volume
    if (enabled) {
        if ((old & 7) == 0 && env.active) env.volume += 1;
        else if (!(old & 8))              env.volume += 2;
        if ((old ^ v) & 8)                env.volume = 16 - env.volume;
        env.volume &= 0x0F;
    }

    if ((v & 0xF8) == 0) disable_channel(ch, now_);      // DAC off
    else                 refresh_amp(ch, now_);
}

void APU::trigger_square(Square& s, int ch) {
    s.enabled = (s.env.reg & 0xF8) != 0;                 // DAC must be on
    reload_length(fs_phase_, s.length, s.len_en, 64);
    s.next = now_ + (2048 - s.freq) * 4 + 6;
    s.env.trigger();

    if (ch == 0) {
        s.sweep_shadow = s.freq;
        s.sweep_neg_used = false;
        const int period = (regs_[0x00] >> 4) & 7;
        const int shift  = regs_[0x00] & 7;
        s.sweep_timer = period ? period : 8;
        s.sweep_en = (period != 0) || (shift != 0);
        if (shift && s.enabled) sweep_calc(now_);        // immediate overflow check
    }
}

void APU::write_square_nrx4(Square& s, int ch, uint8_t v) {
    s.freq = static_cast<uint16_t>((s.freq & 0xFF) | ((v & 7) << 8));
    const bool trigger = (v & 0x80) != 0;
    if (length_enable_write(fs_phase_, s.length, s.len_en, (v & 0x40) != 0, trigger))
        disable_channel(ch, now_);
    if (trigger) trigger_square(s, ch);
    refresh_amp(ch, now_);
}

void APU::write_wave_nr34(uint8_t v) {
    Wave& w = wave_;
    w.freq = static_cast<uint16_t>((w.freq & 0xFF) | ((v & 7) << 8));
    const bool trigger = (v & 0x80) != 0;
    if (length_enable_write(fs_phase_, w.length, w.len_en, (v & 0x40) != 0, trigger))
        disable_channel(2, now_);

    if (trigger) {
        // DMG quirk: retriggering right as the channel fetches a sample corrupts wave RAM
        if (w.enabled && !cgb_ && (now_ - w.last_read) < 2) {
            const int pos = ((w.phase + 1) >> 1) & 0x0F;
            if (pos < 4) w.ram[0] = w.ram[pos];
            else for (int i = 0; i < 4; ++i) w.ram[i] = w.ram[(pos & ~3) + i];
        }
        w.enabled = (regs_[0x0A] & 0x80) != 0;
        reload_length(fs_phase_, w.length, w.len_en, 256);
        w.next = now_ + (2048 - w.freq) * 2 + 6;
        w.phase = 0;                                     // sample buffer keeps its old value
    }
    refresh_amp(2, now_);
}

void APU::write_noise_nr44(uint8_t v) {
    Noise& n = noise_;
    const bool trigger = (v & 0x80) != 0;
    if (length_enable_write(fs_phase_, n.length, n.len_en, (v & 0x40) != 0, trigger))
        disable_channel(3, now_);

    if (trigger) {
        n.enabled = (n.env.reg & 0xF8) != 0;
        reload_length(fs_phase_, n.length, n.len_en, 64);
        n.lfsr = 0x7FFF;
        n.env.trigger();
        const int shift = regs_[0x12] >> 4;
        n.next = now_ + (shift >= 14 ? 0 : (NOISE_DIV[regs_[0x12] & 7] << shift));
        refresh_amp(3, now_);
    }
}

// ---------------------------------------------------------------------------
// Wave RAM access while the channel is playing
//   DMG: only reachable for a moment right after the channel fetches a sample
//   CGB: always reaches the byte the channel is currently reading
// ---------------------------------------------------------------------------
uint8_t APU::read_wave_ram(int index) {
    if (!wave_.enabled) return wave_.ram[index];
    if (cgb_) return wave_.ram[wave_.phase >> 1];
    return (now_ - wave_.last_read) < 2 ? wave_.ram[wave_.phase >> 1] : 0xFF;
}

void APU::write_wave_ram(int index, uint8_t v) {
    if (!wave_.enabled) { wave_.ram[index] = v; return; }
    if (cgb_ || (now_ - wave_.last_read) < 2) wave_.ram[wave_.phase >> 1] = v;
}

void APU::serialize(StateStream& s) {
    s.boolean(cgb_);
    s.boolean(powered_);
    s.bytes(regs_, sizeof(regs_));
    s.pod(sq1_);
    s.pod(sq2_);
    s.pod(wave_);
    s.pod(noise_);
    s.bytes(amp_, sizeof(amp_));
    s.bytes(cur_l_, sizeof(cur_l_));
    s.bytes(cur_r_, sizeof(cur_r_));
    s.pod(now_);
    s.pod(last_);
    s.pod(next_fs_);
    s.pod(fs_phase_);
    left_.serialize(s);
    right_.serialize(s);

    if (!s.saving()) {
        out_.clear();
        fs_phase_ &= 7;
        sq1_.phase &= 7; sq2_.phase &= 7; wave_.phase &= 31;
        now_ = 0; last_ = 0;                 // states are always taken on a frame boundary
        left_.sanitize(); right_.sanitize();
        if (next_fs_ < 0 || next_fs_ > FS_PERIOD) next_fs_ = FS_PERIOD;
        for (Square* q : {&sq1_, &sq2_}) q->next = std::max(0, std::min(q->next, 1 << 20));
        wave_.next = std::max(0, std::min(wave_.next, 1 << 20));
        noise_.next = std::max(0, std::min(noise_.next, 1 << 20));
    }
}

// ---------------------------------------------------------------------------
// Power control (NR52 bit 7)
// ---------------------------------------------------------------------------
void APU::write_nr52(uint8_t v) {
    const bool on = (v & 0x80) != 0;
    if (on && !powered_)       power_on();
    else if (!on && powered_)  power_off();
}

void APU::power_off() {
    for (int ch = 0; ch < 4; ++ch) disable_channel(ch, now_);

    // All registers (NR10-NR51) are cleared; wave RAM is untouched
    for (int i = 0; i <= 0x15; ++i) regs_[i] = 0;

    const int l1 = sq1_.length, l2 = sq2_.length, l3 = wave_.length, l4 = noise_.length;
    sq1_ = Square();
    sq2_ = Square();
    noise_ = Noise();
    const auto saved_ram = wave_.ram;
    const int saved_last = wave_.last_read;
    wave_ = Wave();
    wave_.ram = saved_ram;
    wave_.last_read = saved_last;

    if (!cgb_) {                                         // DMG keeps its length counters
        sq1_.length = l1; sq2_.length = l2; wave_.length = l3; noise_.length = l4;
    }
    powered_ = false;
}

void APU::power_on() {
    powered_ = true;
    fs_phase_ = 0;
    next_fs_ = now_ + FS_PERIOD;
    last_ = now_;
    sq1_.phase = sq2_.phase = 0;
    wave_.phase = 0;
    wave_.sample_buf = 0;
}