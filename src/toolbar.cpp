#include "toolbar.hpp"
#include "font5x7.hpp"
#include <algorithm>
#include <cmath>

namespace toolbar {

static const char* const LABELS[] = {"Open ROM", "Save state", "Load state", "Controls", "About"};

static const std::vector<std::string> KEY_HELP = {
    "CONTROLS",
    "",
    "Game          Keyboard     Gamepad",
    "D-pad         Arrows       D-pad / L stick",
    "A             Z            A or Y",
    "B             X            B or X",
    "Select        Backspace    Back",
    "Start         Enter        Start",
    "Tilt (MBC7)   W A S D      R stick",
    "",
    "R (hold) / LB     rewind",
    "Tab (hold) / RB   fast-forward",
    "F5 / F7           save / load state",
    "0-9               pick state slot",
    "O  open ROM       F6 x2  reset game",
    "F8 undo state load",
    "P  pause          M   mute",
    "-  =  volume      F12 screenshot",
    "N  DMG palette    C   GBC colours",
    "B  SGB border     I   integer scale",
    "F11 fullscreen    Esc x2 quit",
};

static const std::vector<std::string> TOUCH_HELP = {
    "CONTROLS",
    "",
    "Use the on-screen D-pad, A, B,",
    "Select and Start.",
    "Slide around the D-pad to change",
    "direction. A finger between A and B",
    "presses both.",
    "The TILT stick appears in MBC7 games.",
    "Hold REWIND to go back in time.",
};

static bool inside(const SDL_Rect& r, float x, float y) {
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

int text_width(const std::string& s, int scale) {
    return s.empty() ? 0 : (int)(s.size() * 6 - 1) * scale;
}

void draw_text(SDL_Renderer* r, const std::string& s, int x, int y, int scale) {
    for (unsigned char c : s) {
        if (c < 32 || c > 126) c = '?';
        for (int col = 0; col < 5; ++col)
            for (int row = 0; row < 7; ++row)
                if ((FONT5X7[c - 32][col] >> row) & 1) {
                    const SDL_Rect px{ x + col * scale, y + row * scale, scale, scale };
                    SDL_RenderFillRect(r, &px);
                }
        x += 6 * scale;
    }
}

static void fill(SDL_Renderer* r, const SDL_Rect& rc, Uint8 red, Uint8 g, Uint8 b, Uint8 a = 255) {
    SDL_SetRenderDrawColor(r, red, g, b, a);
    SDL_RenderFillRect(r, &rc);
}

void Toolbar::layout(int out_w, int out_h, float pixel_ratio, float inset_l, float inset_t, float inset_r) {
    out_w_ = out_w; out_h_ = out_h; top_ = (int)inset_t;
    const int avail = out_w - (int)inset_l - (int)inset_r;
    int chars = 0;
    for (const char* l : LABELS) chars += text_width(l, 1);

    // Largest text that fits: tighten the padding first, then shrink the font
    scale_ = std::max(1, (int)std::lround(2.0f * pixel_ratio));
    while (scale_ > 1 && chars * scale_ + BUTTONS * 2 * (2 * scale_) > avail) --scale_;
    int pad = std::max(2 * scale_, std::min(4 * scale_, (avail - chars * scale_) / (BUTTONS * 2)));
    height_ = std::max((int)std::lround(28 * pixel_ratio), 14 * scale_);
    if (chars * scale_ + BUTTONS * 2 * (2 * scale_) > avail) pad = scale_;   // very narrow window

    int x = (int)inset_l;
    for (int i = 0; i < BUTTONS; ++i) {
        const int w = text_width(LABELS[i], scale_) + 2 * pad;
        button_[i] = { x, top_, w, height_ };
        x += w;
    }
    place_menu();
}

void Toolbar::place_menu() {
    if (panel_ != SAVE && panel_ != LOAD) return;
    const int n = (int)slots_.size();
    if (n == 0) return;
    row_h_ = std::max(9 * scale_, std::min(14 * scale_, (out_h_ - bar_bottom()) / n));
    int w = 0;
    w = text_width("Slot 0  0000-00-00 00:00", scale_) + 8 * scale_;
    const SDL_Rect& b = button_[panel_ == SAVE ? 1 : 2];
    menu_ = { std::max(0, std::min(b.x, out_w_ - w)), bar_bottom(), w, row_h_ * n };
}

void Toolbar::set_slots(const std::vector<Slot>& slots, int current) {
    slots_ = slots;
    sel_ = std::max(0, std::min((int)slots.size() - 1, current));
    place_menu();
}

void Toolbar::open(Panel p) {
    panel_ = p;
    place_menu();
}

int Toolbar::button_at(float x, float y) const {
    for (int i = 0; i < BUTTONS; ++i)
        if (inside(button_[i], x, y)) return i;
    return -1;
}

int Toolbar::row_at(float x, float y) const {
    if ((panel_ != SAVE && panel_ != LOAD) || row_h_ <= 0 || !inside(menu_, x, y)) return -1;
    const int row = (int)((y - menu_.y) / row_h_);
    return row >= 0 && row < (int)slots_.size() ? row : -1;
}

void Toolbar::pointer_move(float x, float y) {
    px_ = x; py_ = y;
    const int row = row_at(x, y);
    if (row >= 0) sel_ = row;
}

void Toolbar::press_button(int i, Command& cmd) {
    static const Panel PANELS[BUTTONS] = { NONE, SAVE, LOAD, CONTROLS, ABOUT };
    if (PANELS[i] == NONE) { close(); cmd.action = Action::OpenRom; return; }
    if (panel_ == PANELS[i]) close(); else open(PANELS[i]);
}

void Toolbar::choose(int row, Command& cmd) {
    if (row < 0 || row >= (int)slots_.size()) return;
    if (panel_ == LOAD && !slots_[(size_t)row].used) return;        // nothing to load there
    cmd = { panel_ == SAVE ? Action::SaveSlot : Action::LoadSlot, row };
    close();
}

bool Toolbar::pointer_down(float x, float y, Command& cmd) {
    const bool was_shown = shown();
    px_ = x; py_ = y;
    if (was_shown || shown()) {
        const int b = button_at(x, y);
        if (b >= 0) { press_button(b, cmd); return true; }
        if (y >= top_ && y < bar_bottom()) { close(); return true; }
    }
    if (!is_open()) return false;
    const int row = row_at(x, y);
    if (row >= 0) choose(row, cmd);
    else close();                                                   // click outside, or on a panel
    return true;
}

bool Toolbar::key(SDL_Keycode k, Command& cmd) {
    if (!is_open()) return false;
    const int n = (int)slots_.size();
    const bool menu = (panel_ == SAVE || panel_ == LOAD) && n > 0;
    if (k == SDLK_ESCAPE || k == SDLK_BACKSPACE) close();
    else if (menu && k == SDLK_UP) sel_ = (sel_ + n - 1) % n;
    else if (menu && k == SDLK_DOWN) sel_ = (sel_ + 1) % n;
    else if (k == SDLK_RETURN || k == SDLK_KP_ENTER) { if (menu) choose(sel_, cmd); else close(); }
    else if (menu && k >= SDLK_0 && k <= SDLK_9) choose(k - SDLK_0, cmd);
    return true;
}

void Toolbar::draw_panel(SDL_Renderer* r, const std::vector<std::string>& lines) const {
    int longest = 1;
    for (const std::string& l : lines) longest = std::max(longest, (int)l.size());
    int s = scale_;
    const int room_h = out_h_ - bar_bottom(), n = (int)lines.size();
    while (s > 1 && ((longest * 6 + 12) * s > out_w_ || (n * 10 + 12) * s > room_h)) --s;

    const int w = std::min(out_w_, (longest * 6 + 12) * s), h = std::min(room_h, (n * 10 + 12) * s);
    const SDL_Rect box{ (out_w_ - w) / 2, bar_bottom() + (room_h - h) / 2, w, h };
    fill(r, { 0, bar_bottom(), out_w_, room_h }, 0, 0, 0, 150);      // dim the game
    fill(r, box, 34, 36, 46);
    SDL_SetRenderDrawColor(r, 110, 130, 190, 255);
    SDL_RenderDrawRect(r, &box);
    for (int i = 0; i < n; ++i) {
        SDL_SetRenderDrawColor(r, 235, 235, 240, 255);
        if (i == 0) SDL_SetRenderDrawColor(r, 140, 200, 255, 255);
        draw_text(r, lines[(size_t)i], box.x + 6 * s, box.y + 6 * s + i * 10 * s, s);
    }
}

void Toolbar::draw(SDL_Renderer* r) const {
    if (!shown()) return;
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    const int text_y = top_ + (height_ - 7 * scale_) / 2;
    fill(r, { 0, 0, out_w_, bar_bottom() }, 44, 46, 58);

    static const Panel PANELS[BUTTONS] = { NONE, SAVE, LOAD, CONTROLS, ABOUT };
    const int hover = button_at(px_, py_);
    for (int i = 0; i < BUTTONS; ++i) {
        if (panel_ != NONE && PANELS[i] == panel_) fill(r, button_[i], 50, 90, 160);
        else if (i == hover) fill(r, button_[i], 68, 72, 92);
        SDL_SetRenderDrawColor(r, 235, 235, 240, 255);
        const int pad = (button_[i].w - text_width(LABELS[i], scale_)) / 2;
        draw_text(r, LABELS[i], button_[i].x + pad, text_y, scale_);
    }

    if (panel_ == SAVE || panel_ == LOAD) {
        fill(r, menu_, 34, 36, 46);
        for (int i = 0; i < (int)slots_.size(); ++i) {
            const Slot& sl = slots_[(size_t)i];
            const SDL_Rect row{ menu_.x, menu_.y + i * row_h_, menu_.w, row_h_ };
            if (i == sel_) fill(r, row, 50, 90, 160);
            const bool dim = panel_ == LOAD && !sl.used;
            SDL_SetRenderDrawColor(r, dim ? 130 : 235, dim ? 132 : 235, dim ? 145 : 240, 255);
            const std::string label = "Slot " + std::to_string(i) + "  " + (sl.used ? sl.when : std::string("empty"));
            draw_text(r, label, row.x + 4 * scale_, row.y + (row_h_ - 7 * scale_) / 2, scale_);
        }
        SDL_SetRenderDrawColor(r, 110, 130, 190, 255);
        SDL_RenderDrawRect(r, &menu_);
    } else if (panel_ == CONTROLS) {
        draw_panel(r, touch_help_ ? TOUCH_HELP : KEY_HELP);
    } else if (panel_ == ABOUT) {
        draw_panel(r, about_);
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

} // namespace toolbar
