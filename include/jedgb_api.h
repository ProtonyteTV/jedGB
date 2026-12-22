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
// Loads a ROM from memory. No battery save is read or written (nothing touches the disk).
bool jedgb_load_rom_buffer(JedGBContext* ctx, const uint8_t* buffer, size_t size);
// Same, but battery RAM / RTC is kept in save_path: an existing file is loaded now and the file is
// written as the game saves. Use one path per game. NULL or "" behaves like jedgb_load_rom_buffer.
bool jedgb_load_rom_buffer_with_save(JedGBContext* ctx, const uint8_t* buffer, size_t size, const char* save_path);

void jedgb_set_tilt(JedGBContext* ctx, float right, float up); // MBC7 tilt games, each -1..1

// Layout of MBC7 and HuC3 .sav files. Both are written for other emulators to read:
//   JEDGB_SAVE_MGBA     (default) mGBA. MBC7 words high byte first, HuC3 clock as chip memory + time.
//   JEDGB_SAVE_SAMEBOY  SameBoy.  MBC7 words low byte first, HuC3 clock as minute, day and alarm.
// HuC3 files from mGBA, SameBoy and jedGB 2.0.0 are all read, whichever format is chosen. MBC7 files
// cannot be told apart, so a SameBoy MBC7 save needs JEDGB_SAVE_SAMEBOY. Call before loading a ROM.
#define JEDGB_SAVE_MGBA    0
#define JEDGB_SAVE_SAMEBOY 1
void jedgb_set_save_format(JedGBContext* ctx, int format);

// Game Boy Camera: the picture the sensor sees, 8-bit grayscale, width*height bytes (copied; cropped and
// scaled to 128x112). Call again for each new frame to feed live video. NULL = built-in test pattern.
void jedgb_set_camera_image(JedGBContext* ctx, const uint8_t* gray, int width, int height);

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

// ---------------------------------------------------------------------------
// Save states. Slots are just files; the host chooses the path.
// Loading refuses states made for a different ROM or from a damaged file, and leaves the
// running game untouched if it fails.
// ---------------------------------------------------------------------------
bool jedgb_save_state(JedGBContext* ctx, const char* path);
bool jedgb_load_state(JedGBContext* ctx, const char* path);

// Game info
const char* jedgb_get_rom_path(JedGBContext* ctx);   // "" if loaded from a buffer
const char* jedgb_get_title(JedGBContext* ctx);
bool jedgb_is_cgb(JedGBContext* ctx);

// Restart the current game (battery save is flushed first). ROMs loaded from a file are re-read from disk;
// ROMs loaded from memory restart from the copy already held. Battery RAM and the RTC are kept either way.
bool jedgb_reset(JedGBContext* ctx);
// Write battery-backed RAM to disk if it changed since the last write. Cheap; call periodically.
void jedgb_flush_save(JedGBContext* ctx);

// Display options
int         jedgb_get_dmg_palette_count(void);
const char* jedgb_get_dmg_palette_name(int index);
void        jedgb_set_dmg_palette(JedGBContext* ctx, int index);
int         jedgb_get_dmg_palette(JedGBContext* ctx);
void        jedgb_set_cgb_color_correction(JedGBContext* ctx, bool enabled);
bool        jedgb_get_cgb_color_correction(JedGBContext* ctx);

// Audio: master gain multiplier for the emulated mixer (1.0 = default). Samples are clipped to int16.
void  jedgb_set_audio_gain(JedGBContext* ctx, float gain);
float jedgb_get_audio_gain(JedGBContext* ctx);

// ---------------------------------------------------------------------------
// Serial port / link cable
// ---------------------------------------------------------------------------
// Called when this Game Boy finishes a transfer it clocked itself. `sent` is the byte it sent.
// Return the byte that came back from the other side, or -1 if nobody answered (SB then reads 0xFF).
typedef int (*JedGBSerialCallback)(void* user, uint8_t sent);
void jedgb_set_serial_callback(JedGBContext* ctx, JedGBSerialCallback cb, void* user);
// For the other side of a cable: this Game Boy waits for an external clock, and `byte` is what the
// clock master sent. Returns the byte this one was sending, or -1 if it wasn't waiting for a clock.
int  jedgb_serial_receive(JedGBContext* ctx, uint8_t byte);
// Bytes sent on the internal clock are echoed to stdout (the way test ROMs report results). On by default.
void jedgb_set_serial_console_output(JedGBContext* ctx, bool enabled);
// Cable between two emulated Game Boys in the same process. Use jedgb_link_step_frame() to run both.
bool jedgb_link_connect(JedGBContext* a, JedGBContext* b);
void jedgb_link_disconnect(JedGBContext* ctx);
// Runs both consoles for one frame, always advancing whichever is behind, so transfers line up.
void jedgb_link_step_frame(JedGBContext* a, JedGBContext* b);

// ---------------------------------------------------------------------------
// Boot ROM (optional; you must supply your own dump, none is included)
// 256 bytes = DMG/SGB boot ROM, 2304 bytes = CGB boot ROM. Both can be loaded; the one matching the
// cartridge is used (DMG ROM for DMG/SGB games, CGB ROM for CGB games). With only a CGB ROM, original
// Game Boy games (not SGB mode) boot it and run colorized, as on a real Game Boy Color. Applies from the
// next ROM load or jedgb_reset(). Without one, the emulator starts straight at the cartridge as before.
// ---------------------------------------------------------------------------
bool jedgb_load_boot_rom(JedGBContext* ctx, const char* path);
bool jedgb_load_boot_rom_buffer(JedGBContext* ctx, const uint8_t* data, size_t size);
void jedgb_clear_boot_rom(JedGBContext* ctx);
bool jedgb_boot_rom_active(JedGBContext* ctx);   // boot ROM is mapped right now (still running)

// ---------------------------------------------------------------------------
// Super Game Boy
// Cartridges that declare SGB support (header 0x146 = 03, 0x14B = 33) and aren't CGB games run in SGB
// mode by default: palettes and attributes sent by the game colour the picture, MASK_EN and MLT_REQ work,
// and the border can be drawn. jedgb_get_framebuffer() returns the 160x144 picture already coloured.
// Not emulated: SNES-side sound, OBJ_TRN, DATA_SND/DATA_TRN/JUMP, the SGB's 2.4% faster clock.
// ---------------------------------------------------------------------------
void jedgb_set_sgb_enabled(JedGBContext* ctx, bool enabled);   // takes effect immediately
bool jedgb_get_sgb_enabled(JedGBContext* ctx);
// Run SGB games at the NTSC Super Game Boy's clock, about 2.4% fast (off by default)
void jedgb_set_sgb_speed(JedGBContext* ctx, bool on);
// Real time one frame should take; hosts pace jedgb_step_frame with this
double jedgb_get_frame_seconds(JedGBContext* ctx);
bool jedgb_is_sgb_active(JedGBContext* ctx);                   // running a SGB cartridge in SGB mode
bool jedgb_sgb_border_available(JedGBContext* ctx);            // the game has uploaded a border
// 256x224 RGBA picture: border + game screen at (48,40). NULL if SGB mode isn't active.
// Black where no border has been uploaded yet (check jedgb_sgb_border_available()).
const uint32_t* jedgb_get_sgb_border_framebuffer(JedGBContext* ctx, int* width, int* height);

// ---------------------------------------------------------------------------
// Rewind (off by default). While on, jedgb_step_frame() keeps a snapshot every 4 frames in memory
// (at most 64 MB). Loading a ROM or jedgb_reset() clears the history. Not available while linked.
// Rewinding also rewinds the cartridge's battery RAM, so an in-game save made after that point is undone.
// ---------------------------------------------------------------------------
void jedgb_set_rewind(JedGBContext* ctx, int seconds);   // history length, up to 600; 0 turns it off
// Goes back 4 frames and redraws the picture. False when there is no older history.
bool jedgb_rewind_step(JedGBContext* ctx);
float jedgb_rewind_available(JedGBContext* ctx);         // seconds of history held
bool jedgb_touch_rewind_held(JedGBContext* ctx);         // the on-screen rewind button is down

// Debug: writes a one-line summary of the emulator state (PC, LCDC, IE/IF, speed, ...) into out.
int jedgb_debug_status(JedGBContext* ctx, char* out, size_t out_size);

// ---------------------------------------------------------------------------
// On-screen touch controls (iOS / Android / any touch UI)
// Coordinates are in whatever pixel/point space your view uses; just be consistent.
// Button bits: 0 Right, 1 Left, 2 Up, 3 Down, 4 A, 5 B, 6 Select, 7 Start.
// ---------------------------------------------------------------------------
enum { JEDGB_TOUCH_BEGAN = 0, JEDGB_TOUCH_MOVED = 1, JEDGB_TOUCH_ENDED = 2 /* also cancelled */ };
enum { JEDGB_CTRL_DPAD = 0, JEDGB_CTRL_A = 1, JEDGB_CTRL_B = 2, JEDGB_CTRL_SELECT = 3, JEDGB_CTRL_START = 4, JEDGB_CTRL_TILT = 5, JEDGB_CTRL_REWIND = 6 };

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
// Fills up to max_controls entries; returns the count written. There are 5, then a tilt stick
// (JEDGB_CTRL_TILT) while an MBC7 game is loaded, then a rewind button (JEDGB_CTRL_REWIND) while
// rewind is on, so pass room for 7.
size_t jedgb_touch_get_controls(JedGBContext* ctx, JedGBTouchControl* out, size_t max_controls);
// Position of the tilt stick's knob, each -1..1; both 0 when it isn't held. The stick is applied
// to the game automatically, overriding jedgb_set_tilt while a finger is on it.
void jedgb_touch_get_tilt(JedGBContext* ctx, float* right, float* up);
// Rectangle where the 160x144 game image should be drawn.
void jedgb_touch_get_game_rect(JedGBContext* ctx, float* x, float* y, float* w, float* h);

#ifdef __cplusplus
}
#endif

#endif // JEDGB_API_H