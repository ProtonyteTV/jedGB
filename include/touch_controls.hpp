#pragma once
#include <cstdint>
#include <vector>

// Platform-independent on-screen Game Boy controller.
// Works in "view pixels": whatever coordinate space the host UI uses for touches.
// Button bits match jedgb_set_button: 0 Right, 1 Left, 2 Up, 3 Down, 4 A, 5 B, 6 Select, 7 Start.

struct TouchRect { float x{0}, y{0}, w{0}, h{0}; };

class TouchControls {
public:
    enum Kind { DPAD = 0, BTN_A = 1, BTN_B = 2, BTN_SELECT = 3, BTN_START = 4, TILT = 5, REWIND = 6, KIND_COUNT = 7 };
    enum Phase { BEGAN = 0, MOVED = 1, ENDED = 2 }; // ENDED also means "cancelled"

    // View size plus safe-area insets (notch / home indicator), all in view pixels.
    void set_view(float w, float h, float safe_l, float safe_t, float safe_r, float safe_b);
    void touch(int64_t finger_id, float x, float y, int phase);
    void release_all();
    void enable_tilt(bool on);              // the tilt stick exists only when on
    bool tilt_enabled() const { return tilt_on_; }
    bool tilt_held() const;
    float tilt_right() const { return tx_; }  // -1..1, 0 when not held
    float tilt_up() const { return ty_; }

    void enable_rewind(bool on);            // the rewind button exists only when on
    bool rewind_enabled() const { return rewind_on_; }
    bool rewind_held() const;

    uint8_t mask() const { return mask_; }
    bool pressed(int kind) const;
    TouchRect bounds(int kind) const;       // bounding box for drawing
    const TouchRect& game_rect() const { return game_; } // where the 160x144 screen should be drawn

private:
    struct Finger { int64_t id; float x, y; bool dpad, tilt, rewind; };

    void relayout();
    uint8_t eval(const Finger& f) const;
    void recompute();

    float W_{0}, H_{0}, sl_{0}, st_{0}, sr_{0}, sb_{0};
    TouchRect game_;
    float dcx_{0}, dcy_{0}, dr_{0};           // d-pad center / radius
    float acx_{0}, acy_{0}, bcx_{0}, bcy_{0}, br_{0}; // A / B centers, radius
    float selx_{0}, starx_{0}, pily_{0}, pillw_{0}, pillh_{0}; // Select / Start pills (centers)

    float tcx_{0}, tcy_{0}, tr_{0};           // tilt stick center / radius
    bool tilt_on_{false};
    float tx_{0}, ty_{0};
    float rwx_{0}, rwy_{0};                   // rewind button center (same size as Select)
    bool rewind_on_{false};

    std::vector<Finger> fingers_;
    uint8_t mask_{0};
};