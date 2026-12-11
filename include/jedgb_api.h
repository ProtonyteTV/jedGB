#ifndef JEDGB_API_H
#define JEDGB_API_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JedGBContext JedGBContext;

// Core Lifecycle
JedGBContext* jedgb_create(void);
void jedgb_destroy(JedGBContext* ctx);

// ROM Loading Functions
bool jedgb_load_rom(JedGBContext* ctx, const char* rom_path);
bool jedgb_load_rom_buffer(JedGBContext* ctx, const uint8_t* buffer, size_t size);

// Native Desktop Dialog Picker (Windows, macOS, Linux)
// Opens a file dialog window filtering for .gb / .gbc files.
// Returns true if a valid ROM was selected and loaded.
bool jedgb_open_rom_picker_dialog(JedGBContext* ctx);

// Execution Control
void jedgb_step_frame(JedGBContext* ctx);

// Graphics & Audio Buffers
const uint32_t* jedgb_get_framebuffer(JedGBContext* ctx);
size_t jedgb_get_audio_samples(JedGBContext* ctx, int16_t* out_buffer, size_t max_samples);

// Input Control
void jedgb_set_button(JedGBContext* ctx, uint8_t button_bit, bool pressed);

// Debug: writes a one-line summary of the emulator state (PC, LCDC, IE/IF, speed, ...) into out.
int jedgb_debug_status(JedGBContext* ctx, char* out, size_t out_size);

// ---------------------------------------------------------------------------
// On-screen touch controls (iOS / Android / any touch UI)
// Coordinates are in whatever pixel/point space your view uses; just be consistent.
// Button bits: 0 Right, 1 Left, 2 Up, 3 Down, 4 A, 5 B, 6 Select, 7 Start.
// ---------------------------------------------------------------------------
enum { JEDGB_TOUCH_BEGAN = 0, JEDGB_TOUCH_MOVED = 1, JEDGB_TOUCH_ENDED = 2 /* also cancelled */ };
enum { JEDGB_CTRL_DPAD = 0, JEDGB_CTRL_A = 1, JEDGB_CTRL_B = 2, JEDGB_CTRL_SELECT = 3, JEDGB_CTRL_START = 4 };

typedef struct {
    int kind;            // JEDGB_CTRL_*
    float x, y, w, h;    // bounding box in view coordinates (for drawing)
    bool pressed;        // currently held
    uint8_t dpad_mask;   // for the d-pad: bits 0-3 = Right/Left/Up/Down held
} JedGBTouchControl;

// Call whenever the view size / orientation / safe area changes. Releases all touch buttons.
void jedgb_touch_set_view(JedGBContext* ctx, float width, float height,
                          float safe_left, float safe_top, float safe_right, float safe_bottom);
// Forward every touch (use a stable per-finger id; UITouch pointer hash, MotionEvent pointerId, SDL fingerId...).
void jedgb_touch_event(JedGBContext* ctx, int64_t finger_id, float x, float y, int phase);
void jedgb_touch_release_all(JedGBContext* ctx);
// Fills up to max_controls entries (5 total); returns the count written.
size_t jedgb_touch_get_controls(JedGBContext* ctx, JedGBTouchControl* out, size_t max_controls);
// Rectangle where the 160x144 game image should be drawn.
void jedgb_touch_get_game_rect(JedGBContext* ctx, float* x, float* y, float* w, float* h);

#ifdef __cplusplus
}
#endif

#endif // JEDGB_API_H