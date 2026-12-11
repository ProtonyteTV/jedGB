#include <iostream>
#include <memory>
#include <vector>
#include <string>
#include <cstring>
#include <cmath>
#include <SDL2/SDL.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "jedgb_api.h"

#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define JEDGB_MOBILE 1
#else
#define JEDGB_MOBILE 0
#endif

constexpr int GB_SCREEN_WIDTH = 160;
constexpr int GB_SCREEN_HEIGHT = 144;
constexpr int DEFAULT_SCALE = 4;

// ---------------------------------------------------------------------------
// Tiny drawing helpers for the touch overlay (no font / image assets needed)
// ---------------------------------------------------------------------------
static void fill_rect(SDL_Renderer* r, float x, float y, float w, float h) {
    SDL_Rect rc{ (int)x, (int)y, (int)w, (int)h };
    SDL_RenderFillRect(r, &rc);
}

static void fill_circle(SDL_Renderer* r, float cx, float cy, float rad) {
    int ri = (int)rad;
    for (int dy = -ri; dy <= ri; ++dy) {
        int dx = (int)std::sqrt((float)(ri * ri - dy * dy));
        SDL_RenderDrawLine(r, (int)cx - dx, (int)cy + dy, (int)cx + dx, (int)cy + dy);
    }
}

static const uint8_t* glyph(char c) {
    static const uint8_t A[7] = {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11};
    static const uint8_t B[7] = {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E};
    static const uint8_t C[7] = {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E};
    static const uint8_t E[7] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F};
    static const uint8_t L[7] = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
    static const uint8_t R[7] = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11};
    static const uint8_t S[7] = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E};
    static const uint8_t T[7] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04};
    switch (c) {
        case 'A': return A; case 'B': return B; case 'C': return C; case 'E': return E;
        case 'L': return L; case 'R': return R; case 'S': return S; case 'T': return T;
    }
    return nullptr;
}

static void draw_text(SDL_Renderer* r, const char* text, float cx, float cy, int scale) {
    int n = (int)std::strlen(text);
    float total_w = (n * 6 - 1) * scale;
    float x0 = cx - total_w / 2.0f;
    float y0 = cy - (7 * scale) / 2.0f;
    for (int i = 0; i < n; ++i) {
        const uint8_t* g = glyph(text[i]);
        if (!g) continue;
        for (int row = 0; row < 7; ++row)
            for (int col = 0; col < 5; ++col)
                if ((g[row] >> (4 - col)) & 1)
                    fill_rect(r, x0 + (i * 6 + col) * scale, y0 + row * scale, scale, scale);
    }
}

static void draw_touch_controls(SDL_Renderer* r, JedGBContext* gb) {
    JedGBTouchControl c[5];
    size_t n = jedgb_touch_get_controls(gb, c, 5);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);

    for (size_t i = 0; i < n; ++i) {
        const JedGBTouchControl& k = c[i];
        float cx = k.x + k.w / 2, cy = k.y + k.h / 2;
        Uint8 base = k.pressed ? 210 : 120;

        if (k.kind == JEDGB_CTRL_DPAD) {
            float arm = k.w * 0.33f; // arm thickness
            SDL_SetRenderDrawColor(r, 200, 200, 210, 110);
            fill_rect(r, k.x, cy - arm / 2, k.w, arm);          // horizontal bar
            fill_rect(r, cx - arm / 2, k.y, arm, k.h);          // vertical bar
            SDL_SetRenderDrawColor(r, 255, 255, 255, 190);      // highlight pressed directions
            float half = k.w / 2;
            if (k.dpad_mask & 0x01) fill_rect(r, cx, cy - arm / 2, half, arm);          // right
            if (k.dpad_mask & 0x02) fill_rect(r, k.x, cy - arm / 2, half, arm);         // left
            if (k.dpad_mask & 0x04) fill_rect(r, cx - arm / 2, k.y, arm, half);         // up
            if (k.dpad_mask & 0x08) fill_rect(r, cx - arm / 2, cy, arm, half);          // down
        } else if (k.kind == JEDGB_CTRL_A || k.kind == JEDGB_CTRL_B) {
            SDL_SetRenderDrawColor(r, 190, 60, 90, k.pressed ? 230 : 140);
            fill_circle(r, cx, cy, k.w / 2);
            SDL_SetRenderDrawColor(r, 255, 255, 255, base + 40 > 255 ? 255 : base + 40);
            draw_text(r, k.kind == JEDGB_CTRL_A ? "A" : "B", cx, cy, std::max(2, (int)(k.w / 14)));
        } else {
            SDL_SetRenderDrawColor(r, 200, 200, 210, k.pressed ? 220 : 110);
            fill_rect(r, k.x, k.y, k.w, k.h);
            const char* label = (k.kind == JEDGB_CTRL_SELECT) ? "SELECT" : "START";
            int len = (int)std::strlen(label);
            int sc = std::max(1, std::min((int)(k.h * 0.5f / 7), (int)(k.w * 0.85f / (len * 6 - 1))));
            SDL_SetRenderDrawColor(r, 30, 30, 36, 255);
            draw_text(r, label, cx, cy, sc);
        }
    }
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

// Safe-area insets (notch / home indicator) in renderer pixels; zero where unsupported.
static void get_safe_insets(SDL_Window* w, int out_w, int out_h, float& l, float& t, float& r, float& b) {
    l = t = r = b = 0;
#if JEDGB_MOBILE
    int win_w = 0, win_h = 0;
    SDL_GetWindowSize(w, &win_w, &win_h);
    int di = SDL_GetWindowDisplayIndex(w);
    SDL_Rect full, usable;
    if (di >= 0 && win_w > 0 && win_h > 0 &&
        SDL_GetDisplayBounds(di, &full) == 0 && SDL_GetDisplayUsableBounds(di, &usable) == 0) {
        float sx = (float)out_w / win_w, sy = (float)out_h / win_h;
        l = std::max(0, usable.x - full.x) * sx;
        t = std::max(0, usable.y - full.y) * sy;
        r = std::max(0, (full.x + full.w) - (usable.x + usable.w)) * sx;
        b = std::max(0, (full.y + full.h) - (usable.y + usable.h)) * sy;
    }
#else
    (void)w; (void)out_w; (void)out_h;
#endif
}

int main(int argc, char* argv[]) {
    // Touch UI is automatic on iOS/Android. On desktop, pass --touch to test it with the mouse.
    bool touch_ui = JEDGB_MOBILE;
    bool debug = false;
    const char* rom_arg = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--touch") == 0) touch_ui = true;
        else if (std::strcmp(argv[i], "--debug") == 0) debug = true;
        else if (!rom_arg) rom_arg = argv[i];
    }

    // We handle touches ourselves; stop SDL from also synthesizing mouse events from them
    SDL_SetHint("SDL_TOUCH_MOUSE_EVENTS", "0");
    SDL_SetHint("SDL_MOUSE_TOUCH_EVENTS", "0");
    SDL_SetHint("SDL_IOS_ORIENTATIONS", "Portrait LandscapeLeft LandscapeRight");
    SDL_SetHint("SDL_ORIENTATIONS", "Portrait LandscapeLeft LandscapeRight");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) {
        std::cerr << "SDL Init Error: " << SDL_GetError() << "\n";
        return 1;
    }

    Uint32 win_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    int win_w = GB_SCREEN_WIDTH * DEFAULT_SCALE, win_h = GB_SCREEN_HEIGHT * DEFAULT_SCALE;
    if (JEDGB_MOBILE) {
        win_flags |= SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS;
        win_w = win_h = 0;
    } else if (touch_ui) {
        win_w = 400; win_h = 800; // phone-shaped test window
    }

    SDL_Window* window = SDL_CreateWindow(
        "jedGB Emulator", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, win_w, win_h, win_flags);

    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);

    if (!touch_ui) SDL_RenderSetLogicalSize(renderer, GB_SCREEN_WIDTH, GB_SCREEN_HEIGHT);

    SDL_Texture* texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STREAMING,
        GB_SCREEN_WIDTH, GB_SCREEN_HEIGHT);

    SDL_AudioSpec wanted_spec, have_spec;
    SDL_zero(wanted_spec);
    wanted_spec.freq = 44100;
    wanted_spec.format = AUDIO_S16SYS;
    wanted_spec.channels = 2;
    wanted_spec.samples = 2048;
    wanted_spec.callback = nullptr;

    SDL_AudioDeviceID audio_device = SDL_OpenAudioDevice(nullptr, 0, &wanted_spec, &have_spec, 0);
    if (audio_device > 0) SDL_PauseAudioDevice(audio_device, 0);

    JedGBContext* gb = jedgb_create();

    bool rom_loaded = false;
    if (rom_arg) rom_loaded = jedgb_load_rom(gb, rom_arg);
    if (!rom_loaded) {
        std::cout << "No valid command line ROM provided. Opening ROM Picker dialog...\n";
        rom_loaded = jedgb_open_rom_picker_dialog(gb);
    }

    if (!rom_loaded) {
        std::cerr << "No ROM selected or failed to load. Exiting application.\n";
        jedgb_destroy(gb);
        if (audio_device > 0) SDL_CloseAudioDevice(audio_device);
        SDL_DestroyTexture(texture);
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 0;
    }

    bool running = true;
    SDL_Event event;
    int16_t audio_buffer[4096];
    int view_w = 0, view_h = 0;
    unsigned frame_count = 0;

    while (running) {
        // Keep the touch layout in sync with the real output size (rotation, resize)
        if (touch_ui) {
            int ow = 0, oh = 0;
            SDL_GetRendererOutputSize(renderer, &ow, &oh);
            if (ow != view_w || oh != view_h) {
                view_w = ow; view_h = oh;
                float sl, st, sr, sb;
                get_safe_insets(window, ow, oh, sl, st, sr, sb);
                jedgb_touch_set_view(gb, (float)ow, (float)oh, sl, st, sr, sb);
            }
        }

        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) running = false;

            if (touch_ui) {
                switch (event.type) {
                    case SDL_FINGERDOWN:
                        jedgb_touch_event(gb, (int64_t)event.tfinger.fingerId,
                                          event.tfinger.x * view_w, event.tfinger.y * view_h, JEDGB_TOUCH_BEGAN);
                        break;
                    case SDL_FINGERMOTION:
                        jedgb_touch_event(gb, (int64_t)event.tfinger.fingerId,
                                          event.tfinger.x * view_w, event.tfinger.y * view_h, JEDGB_TOUCH_MOVED);
                        break;
                    case SDL_FINGERUP:
                        jedgb_touch_event(gb, (int64_t)event.tfinger.fingerId,
                                          event.tfinger.x * view_w, event.tfinger.y * view_h, JEDGB_TOUCH_ENDED);
                        break;
                    case SDL_WINDOWEVENT:
                        if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST ||
                            event.window.event == SDL_WINDOWEVENT_MINIMIZED)
                            jedgb_touch_release_all(gb);
                        break;
                    default: break;
                }
#if !JEDGB_MOBILE
                // Desktop testing: left mouse button acts as a single finger
                if (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP || event.type == SDL_MOUSEMOTION) {
                    int ww = 0, wh = 0;
                    SDL_GetWindowSize(window, &ww, &wh);
                    float sx = ww > 0 ? (float)view_w / ww : 1.0f, sy = wh > 0 ? (float)view_h / wh : 1.0f;
                    if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT)
                        jedgb_touch_event(gb, -1, event.button.x * sx, event.button.y * sy, JEDGB_TOUCH_BEGAN);
                    else if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT)
                        jedgb_touch_event(gb, -1, event.button.x * sx, event.button.y * sy, JEDGB_TOUCH_ENDED);
                    else if (event.type == SDL_MOUSEMOTION && (event.motion.state & SDL_BUTTON_LMASK))
                        jedgb_touch_event(gb, -1, event.motion.x * sx, event.motion.y * sy, JEDGB_TOUCH_MOVED);
                }
#endif
            }

            if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
                bool pressed = (event.type == SDL_KEYDOWN);

                if (pressed && event.key.keysym.sym == SDLK_o) {
                    jedgb_open_rom_picker_dialog(gb);
                }

                switch (event.key.keysym.sym) {
                    case SDLK_RIGHT:     jedgb_set_button(gb, 0, pressed); break;
                    case SDLK_LEFT:      jedgb_set_button(gb, 1, pressed); break;
                    case SDLK_UP:        jedgb_set_button(gb, 2, pressed); break;
                    case SDLK_DOWN:      jedgb_set_button(gb, 3, pressed); break;

                    case SDLK_z:         jedgb_set_button(gb, 4, pressed); break;
                    case SDLK_x:         jedgb_set_button(gb, 5, pressed); break;
                    case SDLK_BACKSPACE: jedgb_set_button(gb, 6, pressed); break;
                    case SDLK_RETURN:    jedgb_set_button(gb, 7, pressed); break;
                }
            }
        }

        jedgb_step_frame(gb);

        if (debug && (++frame_count % 60) == 0) {
            char status[256];
            jedgb_debug_status(gb, status, sizeof(status));
            std::cout << status << std::endl;
        }

        if (audio_device > 0) {
            size_t samples_read = jedgb_get_audio_samples(gb, audio_buffer, 4096);
            if (samples_read > 0) {
                if (SDL_GetQueuedAudioSize(audio_device) < 8192 * sizeof(int16_t)) {
                    SDL_QueueAudio(audio_device, audio_buffer, samples_read * sizeof(int16_t));
                }
            }
        }

        const uint32_t* fb = jedgb_get_framebuffer(gb);
        if (fb) {
            SDL_UpdateTexture(texture, nullptr, fb, GB_SCREEN_WIDTH * sizeof(uint32_t));
            if (touch_ui) {
                SDL_SetRenderDrawColor(renderer, 24, 24, 28, 255);
                SDL_RenderClear(renderer);

                float gx = 0, gy = 0, gw = 0, gh = 0;
                jedgb_touch_get_game_rect(gb, &gx, &gy, &gw, &gh);
                SDL_Rect dst{ (int)gx, (int)gy, (int)gw, (int)gh };
                SDL_RenderCopy(renderer, texture, nullptr, &dst);

                draw_touch_controls(renderer, gb);
            } else {
                SDL_RenderClear(renderer);
                SDL_RenderCopy(renderer, texture, nullptr, nullptr);
            }
            SDL_RenderPresent(renderer);
        }
    }

    jedgb_destroy(gb);
    if (audio_device > 0) SDL_CloseAudioDevice(audio_device);
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    return 0;
}