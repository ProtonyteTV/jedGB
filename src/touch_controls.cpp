#include "touch_controls.hpp"
#include <algorithm>
#include <cmath>

static bool in_circle(float px, float py, float cx, float cy, float r) {
    float dx = px - cx, dy = py - cy;
    return dx * dx + dy * dy <= r * r;
}

void TouchControls::set_view(float w, float h, float sl, float st, float sr, float sb) {
    W_ = w; H_ = h; sl_ = sl; st_ = st; sr_ = sr; sb_ = sb;
    relayout();
    release_all();
}

void TouchControls::relayout() {
    const float L = sl_, T = st_, R = W_ - sr_, B = H_ - sb_;
    const float aw = R - L, ah = B - T;
    if (aw <= 0 || ah <= 0) return;
    const float ar = 160.0f / 144.0f;

    if (aw <= ah) {
        // Portrait: screen on top, controller below
        float gw = aw, gh = gw / ar;
        if (gh > ah * 0.55f) { gh = ah * 0.55f; gw = gh * ar; }
        game_ = { L + (aw - gw) / 2, T, gw, gh };

        float cy = T + gh, ch = B - cy;
        dr_ = std::min(ch * 0.30f, aw * 0.22f);
        dcx_ = L + aw * 0.27f;  dcy_ = cy + ch * 0.42f;
        br_  = std::min(dr_ * 0.55f, aw * 0.11f);
        acx_ = L + aw * 0.85f;  acy_ = cy + ch * 0.32f;
        bcx_ = L + aw * 0.65f;  bcy_ = cy + ch * 0.52f;
        pillw_ = dr_ * 0.95f;   pillh_ = std::max(dr_ * 0.30f, 1.0f);
        pily_ = std::min(cy + ch * 0.86f, B - pillh_ * 0.5f - 4.0f);
        selx_ = L + aw * 0.37f; starx_ = L + aw * 0.63f;
        tr_  = std::min(br_ * 0.9f, ch * 0.11f);        // below A, right of Start
        tcx_ = L + aw * 0.87f;  tcy_ = cy + ch * 0.76f;
        rwx_ = L + aw * 0.5f;   rwy_ = cy + std::max(ch * 0.06f, pillh_ * 0.6f);
    } else {
        // Landscape: screen centered, controls overlaid on the sides
        float gh = ah, gw = gh * ar;
        if (gw > aw) { gw = aw; gh = gw / ar; }
        game_ = { L + (aw - gw) / 2, T + (ah - gh) / 2, gw, gh };

        dr_ = ah * 0.20f;
        dcx_ = L + dr_ * 1.6f;  dcy_ = T + ah * 0.62f;
        br_  = dr_ * 0.5f;
        acx_ = R - dr_ * 0.9f;  acy_ = T + ah * 0.50f;
        bcx_ = R - dr_ * 2.45f; bcy_ = T + ah * 0.68f;
        pillw_ = dr_ * 0.95f;   pillh_ = std::max(dr_ * 0.30f, 1.0f);
        pily_ = B - pillh_ * 1.2f;
        selx_ = L + aw * 0.5f - pillw_ * 0.65f;
        starx_ = L + aw * 0.5f + pillw_ * 0.65f;
        tr_  = dr_ * 0.6f;                       // above A and B
        tcx_ = R - dr_ * 1.2f;  tcy_ = T + ah * 0.19f;
        rwx_ = L + dr_ * 1.6f;  rwy_ = T + ah * 0.14f;
    }
}

void TouchControls::release_all() {
    fingers_.clear();
    mask_ = 0;
    tx_ = ty_ = 0;
}

void TouchControls::touch(int64_t id, float x, float y, int phase) {
    auto it = std::find_if(fingers_.begin(), fingers_.end(), [id](const Finger& f) { return f.id == id; });

    if (phase == ENDED) {
        if (it != fingers_.end()) fingers_.erase(it);
    } else if (it == fingers_.end()) {
        if (fingers_.size() < 10) {
            // A finger that starts on the d-pad owns it until lifted (can slide around freely)
            const bool stick = tilt_on_ && !tilt_held() && in_circle(x, y, tcx_, tcy_, tr_ * 1.2f);
            const bool rw = rewind_on_ && std::fabs(x - rwx_) <= pillw_ * 0.65f && std::fabs(y - rwy_) <= pillh_;
            fingers_.push_back({ id, x, y, !rw && in_circle(x, y, dcx_, dcy_, dr_ * 1.4f), stick, rw });
        }
    } else {
        it->x = x; it->y = y;
    }
    recompute();
}

uint8_t TouchControls::eval(const Finger& f) const {
    uint8_t m = 0;
    if (f.tilt || f.rewind) return 0;
    if (f.dpad) {
        float dx = f.x - dcx_, dy = f.y - dcy_;
        float ax = std::fabs(dx), ay = std::fabs(dy);
        float dead = dr_ * 0.28f;
        if (ax < dead && ay < dead) return 0;
        bool h = ax > dead, v = ay > dead;
        if (h && v) {                       // diagonal only if reasonably close to 45 degrees
            if (ax > 2.4f * ay) v = false;
            else if (ay > 2.4f * ax) h = false;
        }
        if (h) m |= (dx > 0) ? 0x01 : 0x02; // Right / Left
        if (v) m |= (dy > 0) ? 0x08 : 0x04; // Down / Up
        return m;
    }

    // Buttons use hit-testing with generous slop; one finger between A and B presses both.
    if (in_circle(f.x, f.y, acx_, acy_, br_ * 1.45f)) m |= 0x10;
    if (in_circle(f.x, f.y, bcx_, bcy_, br_ * 1.45f)) m |= 0x20;
    if (std::fabs(f.x - selx_)  <= pillw_ * 0.65f && std::fabs(f.y - pily_) <= pillh_ * 1.0f) m |= 0x40;
    if (std::fabs(f.x - starx_) <= pillw_ * 0.65f && std::fabs(f.y - pily_) <= pillh_ * 1.0f) m |= 0x80;
    return m;
}

void TouchControls::recompute() {
    uint8_t m = 0;
    tx_ = ty_ = 0;
    for (const Finger& f : fingers_) {
        m |= eval(f);
        if (!f.tilt || tr_ <= 0) continue;
        const float dx = (f.x - tcx_) / tr_, dy = (f.y - tcy_) / tr_;
        const float len = std::max(1.0f, std::sqrt(dx * dx + dy * dy));   // stay inside the circle
        tx_ = dx / len; ty_ = -dy / len;                                  // screen y points down
    }
    mask_ = m;
}

bool TouchControls::tilt_held() const {
    return std::any_of(fingers_.begin(), fingers_.end(), [](const Finger& f) { return f.tilt; });
}

void TouchControls::enable_tilt(bool on) {
    if (on == tilt_on_) return;
    tilt_on_ = on;
    fingers_.erase(std::remove_if(fingers_.begin(), fingers_.end(), [](const Finger& f) { return f.tilt; }), fingers_.end());
    recompute();
}

bool TouchControls::rewind_held() const {
    return std::any_of(fingers_.begin(), fingers_.end(), [](const Finger& f) { return f.rewind; });
}

void TouchControls::enable_rewind(bool on) {
    if (on == rewind_on_) return;
    rewind_on_ = on;
    fingers_.erase(std::remove_if(fingers_.begin(), fingers_.end(), [](const Finger& f) { return f.rewind; }), fingers_.end());
    recompute();
}

bool TouchControls::pressed(int kind) const {
    switch (kind) {
        case DPAD:       return (mask_ & 0x0F) != 0;
        case BTN_A:      return (mask_ & 0x10) != 0;
        case BTN_B:      return (mask_ & 0x20) != 0;
        case BTN_SELECT: return (mask_ & 0x40) != 0;
        case BTN_START:  return (mask_ & 0x80) != 0;
        case TILT:       return tilt_held();
        case REWIND:     return rewind_held();
    }
    return false;
}

TouchRect TouchControls::bounds(int kind) const {
    switch (kind) {
        case DPAD:       return { dcx_ - dr_, dcy_ - dr_, dr_ * 2, dr_ * 2 };
        case REWIND:     return { rwx_ - pillw_ / 2, rwy_ - pillh_ / 2, pillw_, pillh_ };
        case TILT:       return { tcx_ - tr_, tcy_ - tr_, tr_ * 2, tr_ * 2 };
        case BTN_A:      return { acx_ - br_, acy_ - br_, br_ * 2, br_ * 2 };
        case BTN_B:      return { bcx_ - br_, bcy_ - br_, br_ * 2, br_ * 2 };
        case BTN_SELECT: return { selx_ - pillw_ / 2, pily_ - pillh_ / 2, pillw_, pillh_ };
        case BTN_START:  return { starx_ - pillw_ / 2, pily_ - pillh_ / 2, pillw_, pillh_ };
    }
    return {};
}