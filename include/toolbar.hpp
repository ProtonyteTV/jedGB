#pragma once
#include <SDL2/SDL.h>
#include <string>
#include <vector>

// Toolbar across the top of the window: Open ROM, Save state, Load state, Controls, About.
// Plain SDL drawing with the built-in 5x7 font. All coordinates are renderer pixels.
// The toolbar only reports what was chosen (Command); the frontend does the work.
namespace toolbar {

enum class Action { None, OpenRom, SaveSlot, LoadSlot };
struct Command { Action action = Action::None; int slot = 0; };

struct Slot { bool used = false; std::string when; };      // one save-state slot
constexpr int SLOT_COUNT = 10;

class Toolbar {
public:
    enum Panel { NONE, SAVE, LOAD, CONTROLS, ABOUT };

    // Call every frame: output size, pixels per window point, and safe-area insets.
    void layout(int out_w, int out_h, float pixel_ratio, float inset_l, float inset_t, float inset_r);
    int bar_bottom() const { return top_ + height_; }      // first pixel row below the bar
    int height() const { return height_; }

    // Contents for the menus and panels (set when one opens)
    void set_slots(const std::vector<Slot>& slots, int current);
    void set_about(const std::vector<std::string>& lines) { about_ = lines; }
    void set_touch_help(bool on) { touch_help_ = on; }

    Panel open_panel() const { return panel_; }
    bool is_open() const { return panel_ != NONE; }
    void open(Panel p);
    void close() { panel_ = NONE; }

    // In fullscreen the bar is hidden until the pointer goes to the top edge
    void set_auto_hide(bool on) { auto_hide_ = on; }
    bool shown() const { return !auto_hide_ || is_open() || (py_ >= 0 && py_ < bar_bottom()); }

    void pointer_move(float x, float y);
    bool pointer_down(float x, float y, Command& cmd);     // true if the toolbar used the press
    bool key(SDL_Keycode k, Command& cmd);                 // true if used (only while something is open)

    void draw(SDL_Renderer* r) const;

private:
    static constexpr int BUTTONS = 5;
    SDL_Rect button_[BUTTONS]{};
    SDL_Rect menu_{};                       // open drop-down
    int row_h_ = 0;
    int out_w_ = 0, out_h_ = 0, top_ = 0, height_ = 0, scale_ = 2;
    float px_ = -1, py_ = -1;
    bool auto_hide_ = false, touch_help_ = false;
    Panel panel_ = NONE;
    int sel_ = 0;                           // highlighted slot in the Save / Load menu
    std::vector<Slot> slots_;
    std::vector<std::string> about_;

    void place_menu();
    int button_at(float x, float y) const;
    int row_at(float x, float y) const;
    void press_button(int i, Command& cmd);
    void choose(int row, Command& cmd);
    void draw_panel(SDL_Renderer* r, const std::vector<std::string>& lines) const;
};

// Text helpers, also used for on-screen messages
int text_width(const std::string& s, int scale);
void draw_text(SDL_Renderer* r, const std::string& s, int x, int y, int scale);

} // namespace toolbar
