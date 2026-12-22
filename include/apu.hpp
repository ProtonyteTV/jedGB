#pragma once
#include <cstdint>
#include <array>
#include <vector>

class StateStream;

// ---------------------------------------------------------------------------
// BlipBuffer: band-limited step synthesizer.
//
// Instead of sampling the (very square) Game Boy waveforms at 44.1 kHz, every
// change in a channel's output is added as a band-limited step at its exact
// clock time. Reading the buffer integrates the steps into audio, then applies
// the console's DC-blocking high-pass filter. This removes the aliasing/"crunch"
// that plain sample-and-hold mixing produces.
// ---------------------------------------------------------------------------
class BlipBuffer {
public:
    static constexpr int WIDTH      = 24;   // kernel taps per step
    static constexpr int PHASE_BITS = 5;
    static constexpr int PHASES     = 1 << PHASE_BITS;
    static constexpr int CAPACITY   = 4096; // max samples between reads

    BlipBuffer();
    void setup(double clock_rate, double sample_rate);

    // Add a step of 'delta' at 'time' clocks after the start of the current frame.
    void add_delta(int time, float delta);
    // Close the frame ('clocks' long). Returns number of samples now readable.
    int  end_frame(int clocks);
    // Remove 'count' finished samples (high-pass filtered).
    void read(float* out, int count);
    void clear();                       // drop all pending audio and filter history
    void sanitize() { offset_ &= 0xFFFFFFFFull; }   // only the fraction is valid between frames
    void serialize(StateStream& s);

private:
    uint64_t factor_{0};   // samples per clock, 32.32 fixed point
    uint64_t offset_{0};   // fractional sample position carried between frames
    std::vector<float> buf_;
    double acc_{0.0};      // integrator
    double cap_{0.0};      // high-pass capacitor
    double charge_{0.996}; // per-sample capacitor charge factor
};

// ---------------------------------------------------------------------------
// APU: complete DMG / CGB sound hardware.
//   - 2 pulse channels (ch1 with frequency sweep), wave channel, noise channel
//   - 512 Hz frame sequencer (length / sweep / envelope) incl. the obscure quirks
//   - NR50/NR51 stereo mixing, NR52 power control and register masks
//   - DMG vs CGB differences (power-off behaviour, wave RAM access)
//   - CGB PCM12 / PCM34 digital output registers (0xFF76 / 0xFF77)
//
// tick() takes APU clocks (4.194304 MHz) - it does NOT speed up in CGB double speed.
// ---------------------------------------------------------------------------
class APU {
public:
    static constexpr double CLOCK_RATE = 4194304.0;

    explicit APU(int sample_rate = 44100);

    // Post-boot-ROM state. Call whenever a ROM is (re)loaded.
    void reset(bool cgb_mode);
    bool is_cgb() const { return cgb_; }

    void tick(int cycles);
    // Emulated clocks per real second; above CLOCK_RATE the sound is higher pitched (SGB)
    void set_clock_rate(double hz) {
        if (hz == clock_rate_) return;
        clock_rate_ = hz;
        left_.setup(hz, sample_rate_);
        right_.setup(hz, sample_rate_);
    }
    void end_frame();                 // flush everything up to "now" into the sample buffer

    uint8_t read(uint16_t address);   // 0xFF10-0xFF3F, plus 0xFF76/0xFF77 (CGB PCM)
    void write(uint16_t address, uint8_t value);

    // Interleaved stereo int16
    const std::vector<int16_t>& get_sample_buffer() const { return out_; }
    void clear_sample_buffer() { out_.clear(); }

    void set_master_gain(float g) { gain_ = g; }
    float master_gain() const { return gain_; }
    int sample_rate() const { return sample_rate_; }

    void serialize(StateStream& s);     // save-state support

private:
    struct Envelope {
        uint8_t reg{0};
        int  volume{0};
        int  timer{0};
        bool active{false};
        int  period() const { return reg & 7; }
        bool increase() const { return (reg & 8) != 0; }
        void trigger() { timer = period() ? period() : 8; volume = reg >> 4; active = true; }
        bool clock();                       // true if volume changed
    };

    struct Square {
        bool enabled{false};
        uint16_t freq{0};
        int  length{0};
        bool len_en{false};
        int  phase{0};
        int  next{0};                       // time of next duty step
        Envelope env;
        // sweep (channel 1 only)
        bool sweep_en{false};
        int  sweep_shadow{0};
        int  sweep_timer{0};
        bool sweep_neg_used{false};
    };

    struct Wave {
        bool enabled{false};
        uint16_t freq{0};
        int  length{0};
        bool len_en{false};
        int  phase{0};                      // 0..31, nibble last fetched
        int  next{0};
        int  sample_buf{0};
        int  last_read{0};                  // time of last wave RAM fetch
        std::array<uint8_t, 16> ram{};
    };

    struct Noise {
        bool enabled{false};
        int  length{0};
        bool len_en{false};
        Envelope env;
        uint16_t lfsr{0x7FFF};
        int  next{0};
    };

    // --- time / scheduling ---
    void run_until(int end);
    void run_channels(int end);
    void run_square(Square& s, int ch, int end);
    void run_wave(int end);
    void run_noise(int end);
    void step_frame_sequencer(int time);
    void rebase_time(int t);

    // --- frame sequencer units ---
    void clock_length(int time);
    void clock_sweep(int time);
    void clock_envelopes(int time);
    int  sweep_calc(int time);              // computes new freq, disables ch1 on overflow

    // --- register helpers ---
    void write_nr52(uint8_t v);
    void power_off();
    void power_on();
    void write_envelope(Envelope& env, bool enabled, int ch, uint8_t v);
    void write_square_nrx4(Square& s, int ch, uint8_t v);
    void write_wave_nr34(uint8_t v);
    void write_noise_nr44(uint8_t v);
    void trigger_square(Square& s, int ch);
    void write_wave_ram(int index, uint8_t v);
    uint8_t read_wave_ram(int index);

    // --- mixing ---
    int  square_amp(const Square& s) const;
    int  wave_amp() const;
    int  noise_amp() const;
    void refresh_amp(int ch, int time);
    void set_amp(int ch, int time, int amp);
    void apply_mix(int ch, int time);
    void disable_channel(int ch, int time);
    int  left_volume() const  { return ((regs_[0x14] >> 4) & 7) + 1; }
    int  right_volume() const { return (regs_[0x14] & 7) + 1; }

    void init_post_boot();

    int  sample_rate_;
    double clock_rate_{CLOCK_RATE};
    bool cgb_{false};
    bool powered_{false};

    uint8_t regs_[0x17]{};                  // raw NR10..NR52 (index = address - 0xFF10)

    Square sq1_, sq2_;
    Wave   wave_;
    Noise  noise_;

    int amp_[4]{};                          // digital channel output 0..15
    int cur_l_[4]{};                        // what each channel currently contributes to L / R
    int cur_r_[4]{};

    int now_{0};                            // clocks since last flush
    int last_{0};                           // simulated up to here
    int next_fs_{0};
    int fs_phase_{0};                       // next frame sequencer step to execute

    BlipBuffer left_, right_;
    std::vector<float> tmp_l_, tmp_r_;
    std::vector<int16_t> out_;
    float gain_{64.0f};
};