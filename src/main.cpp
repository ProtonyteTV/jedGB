#include <fstream>
#include <iostream>
#include <memory>
#include <vector>
#include <string>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <ctime>
#include <algorithm>
#include <set>
#include <sys/stat.h>
#include <SDL2/SDL.h>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#include "jedgb_api.h"
#include "tinyfiledialogs.h"
#include "toolbar.hpp"
#include "pacing.hpp"
#include "font5x7.hpp"

#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
#define JEDGB_MOBILE 1
#else
#define JEDGB_MOBILE 0
#endif

#if JEDGB_MOBILE
#include "mobile.hpp"
#endif

#if !defined(_WIN32) && !JEDGB_MOBILE
#include <dirent.h>
#include <cstdlib>
#include <cctype>
#include <dlfcn.h>
#include <map>
#endif

constexpr int GB_SCREEN_WIDTH = 160;
constexpr int GB_SCREEN_HEIGHT = 144;
constexpr int DEFAULT_SCALE = 4;
constexpr int TOOLBAR_POINTS = 28;                            // toolbar height in window points
constexpr const char* JEDGB_VERSION = "27.0";

constexpr double GB_FRAME_SECONDS   = 70224.0 / 4194304.0;   // 59.7275 fps
constexpr int    AUDIO_RATE         = 44100;
constexpr int    AUDIO_TARGET_FRAMES = 4;                    // aim for ~4 frames of audio queued (~67 ms)
constexpr int    FAST_FORWARD_FACTOR = 4;
constexpr Uint32 AUTOSAVE_MS        = 15000;
constexpr int    REWIND_SECONDS     = 60;
constexpr double REWIND_STEP_SECONDS = GB_FRAME_SECONDS * 2; // one 4-frame snapshot each step: 2x speed backwards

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
    static const uint8_t D[7] = {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E};
    static const uint8_t N[7] = {0x11,0x19,0x15,0x13,0x11,0x11,0x11};
    static const uint8_t W[7] = {0x11,0x11,0x11,0x15,0x15,0x15,0x0A};
    static const uint8_t E[7] = {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F};
    static const uint8_t I[7] = {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E};
    static const uint8_t L[7] = {0x10,0x10,0x10,0x10,0x10,0x10,0x1F};
    static const uint8_t R[7] = {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11};
    static const uint8_t S[7] = {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E};
    static const uint8_t T[7] = {0x1F,0x04,0x04,0x04,0x04,0x04,0x04};
    switch (c) {
        case 'A': return A; case 'B': return B; case 'C': return C; case 'E': return E;
        case 'I': return I;
        case 'D': return D; case 'N': return N; case 'W': return W;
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
    JedGBTouchControl c[7];
    size_t n = jedgb_touch_get_controls(gb, c, 7);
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
        } else if (k.kind == JEDGB_CTRL_TILT) {
            float tx = 0, ty = 0;
            jedgb_touch_get_tilt(gb, &tx, &ty);
            const float rad = k.w / 2;
            SDL_SetRenderDrawColor(r, 200, 200, 210, 70);
            fill_circle(r, cx, cy, rad);
            SDL_SetRenderDrawColor(r, 200, 200, 210, k.pressed ? 230 : 140);
            fill_circle(r, cx + tx * rad * 0.6f, cy - ty * rad * 0.6f, rad * 0.4f);
            SDL_SetRenderDrawColor(r, 255, 255, 255, 170);
            draw_text(r, "TILT", cx, cy + rad * 0.72f, std::max(1, (int)(rad / 28)));
        } else {
            SDL_SetRenderDrawColor(r, 200, 200, 210, k.pressed ? 220 : 110);
            fill_rect(r, k.x, k.y, k.w, k.h);
            const char* label = (k.kind == JEDGB_CTRL_SELECT) ? "SELECT" : (k.kind == JEDGB_CTRL_REWIND) ? "REWIND" : "START";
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


// ---------------------------------------------------------------------------
// Built-in ROM browser: used on desktops that have no native file dialog
// (Linux without zenity/kdialog). Self-contained: a bitmap font and plain SDL drawing.
// ---------------------------------------------------------------------------
#if !defined(_WIN32) && !JEDGB_MOBILE
#define JEDGB_BUILTIN_BROWSER 1

// Marks drawn above (or below) a base letter, two rows each; '#' = lit pixel
enum Mark { M_GRAVE, M_ACUTE, M_CIRC, M_TILDE, M_MACRON, M_BREVE, M_DOT, M_DIAER, M_RING, M_DACUTE, M_CARON, M_CEDIL, M_OGONEK };
struct MarkShape { const char* r0; const char* r1; bool below; };
static const MarkShape MARK_SHAPES[] = {
    {".#...", "..#..", false},   // grave
    {"...#.", "..#..", false},   // acute
    {"..#..", ".#.#.", false},   // circumflex
    {".##.#", "#..#.", false},   // tilde
    {".....", ".###.", false},   // macron
    {"#...#", ".###.", false},   // breve
    {".....", "..#..", false},   // dot above
    {".#.#.", ".....", false},   // diaeresis
    {".##..", ".##..", false},   // ring
    {"..#.#", ".#.#.", false},   // double acute
    {".#.#.", "..#..", false},   // caron
    {"..#..", ".##..", true},    // cedilla / comma below
    {"...#.", "...##", true},    // ogonek
};

// Latin-1 Supplement and Latin Extended-A letters that are a plain letter plus one mark
struct Accented { uint16_t cp; char base; uint8_t mark; };
static const Accented ACCENTED[] = {
    {0x00C0,'A',M_GRAVE}, {0x00C1,'A',M_ACUTE}, {0x00C2,'A',M_CIRC}, {0x00C3,'A',M_TILDE},
    {0x00C4,'A',M_DIAER}, {0x00C5,'A',M_RING}, {0x00C7,'C',M_CEDIL}, {0x00C8,'E',M_GRAVE},
    {0x00C9,'E',M_ACUTE}, {0x00CA,'E',M_CIRC}, {0x00CB,'E',M_DIAER}, {0x00CC,'I',M_GRAVE},
    {0x00CD,'I',M_ACUTE}, {0x00CE,'I',M_CIRC}, {0x00CF,'I',M_DIAER}, {0x00D1,'N',M_TILDE},
    {0x00D2,'O',M_GRAVE}, {0x00D3,'O',M_ACUTE}, {0x00D4,'O',M_CIRC}, {0x00D5,'O',M_TILDE},
    {0x00D6,'O',M_DIAER}, {0x00D9,'U',M_GRAVE}, {0x00DA,'U',M_ACUTE}, {0x00DB,'U',M_CIRC},
    {0x00DC,'U',M_DIAER}, {0x00DD,'Y',M_ACUTE}, {0x00E0,'a',M_GRAVE}, {0x00E1,'a',M_ACUTE},
    {0x00E2,'a',M_CIRC}, {0x00E3,'a',M_TILDE}, {0x00E4,'a',M_DIAER}, {0x00E5,'a',M_RING},
    {0x00E7,'c',M_CEDIL}, {0x00E8,'e',M_GRAVE}, {0x00E9,'e',M_ACUTE}, {0x00EA,'e',M_CIRC},
    {0x00EB,'e',M_DIAER}, {0x00EC,'i',M_GRAVE}, {0x00ED,'i',M_ACUTE}, {0x00EE,'i',M_CIRC},
    {0x00EF,'i',M_DIAER}, {0x00F1,'n',M_TILDE}, {0x00F2,'o',M_GRAVE}, {0x00F3,'o',M_ACUTE},
    {0x00F4,'o',M_CIRC}, {0x00F5,'o',M_TILDE}, {0x00F6,'o',M_DIAER}, {0x00F9,'u',M_GRAVE},
    {0x00FA,'u',M_ACUTE}, {0x00FB,'u',M_CIRC}, {0x00FC,'u',M_DIAER}, {0x00FD,'y',M_ACUTE},
    {0x00FF,'y',M_DIAER}, {0x0100,'A',M_MACRON}, {0x0101,'a',M_MACRON}, {0x0102,'A',M_BREVE},
    {0x0103,'a',M_BREVE}, {0x0104,'A',M_OGONEK}, {0x0105,'a',M_OGONEK}, {0x0106,'C',M_ACUTE},
    {0x0107,'c',M_ACUTE}, {0x0108,'C',M_CIRC}, {0x0109,'c',M_CIRC}, {0x010A,'C',M_DOT},
    {0x010B,'c',M_DOT}, {0x010C,'C',M_CARON}, {0x010D,'c',M_CARON}, {0x010E,'D',M_CARON},
    {0x010F,'d',M_CARON}, {0x0112,'E',M_MACRON}, {0x0113,'e',M_MACRON}, {0x0114,'E',M_BREVE},
    {0x0115,'e',M_BREVE}, {0x0116,'E',M_DOT}, {0x0117,'e',M_DOT}, {0x0118,'E',M_OGONEK},
    {0x0119,'e',M_OGONEK}, {0x011A,'E',M_CARON}, {0x011B,'e',M_CARON}, {0x011C,'G',M_CIRC},
    {0x011D,'g',M_CIRC}, {0x011E,'G',M_BREVE}, {0x011F,'g',M_BREVE}, {0x0120,'G',M_DOT},
    {0x0121,'g',M_DOT}, {0x0122,'G',M_CEDIL}, {0x0123,'g',M_CEDIL}, {0x0124,'H',M_CIRC},
    {0x0125,'h',M_CIRC}, {0x0128,'I',M_TILDE}, {0x0129,'i',M_TILDE}, {0x012A,'I',M_MACRON},
    {0x012B,'i',M_MACRON}, {0x012C,'I',M_BREVE}, {0x012D,'i',M_BREVE}, {0x012E,'I',M_OGONEK},
    {0x012F,'i',M_OGONEK}, {0x0130,'I',M_DOT}, {0x0134,'J',M_CIRC}, {0x0135,'j',M_CIRC},
    {0x0136,'K',M_CEDIL}, {0x0137,'k',M_CEDIL}, {0x0139,'L',M_ACUTE}, {0x013A,'l',M_ACUTE},
    {0x013B,'L',M_CEDIL}, {0x013C,'l',M_CEDIL}, {0x013D,'L',M_CARON}, {0x013E,'l',M_CARON},
    {0x0143,'N',M_ACUTE}, {0x0144,'n',M_ACUTE}, {0x0145,'N',M_CEDIL}, {0x0146,'n',M_CEDIL},
    {0x0147,'N',M_CARON}, {0x0148,'n',M_CARON}, {0x014C,'O',M_MACRON}, {0x014D,'o',M_MACRON},
    {0x014E,'O',M_BREVE}, {0x014F,'o',M_BREVE}, {0x0150,'O',M_DACUTE}, {0x0151,'o',M_DACUTE},
    {0x0154,'R',M_ACUTE}, {0x0155,'r',M_ACUTE}, {0x0156,'R',M_CEDIL}, {0x0157,'r',M_CEDIL},
    {0x0158,'R',M_CARON}, {0x0159,'r',M_CARON}, {0x015A,'S',M_ACUTE}, {0x015B,'s',M_ACUTE},
    {0x015C,'S',M_CIRC}, {0x015D,'s',M_CIRC}, {0x015E,'S',M_CEDIL}, {0x015F,'s',M_CEDIL},
    {0x0160,'S',M_CARON}, {0x0161,'s',M_CARON}, {0x0162,'T',M_CEDIL}, {0x0163,'t',M_CEDIL},
    {0x0164,'T',M_CARON}, {0x0165,'t',M_CARON}, {0x0168,'U',M_TILDE}, {0x0169,'u',M_TILDE},
    {0x016A,'U',M_MACRON}, {0x016B,'u',M_MACRON}, {0x016C,'U',M_BREVE}, {0x016D,'u',M_BREVE},
    {0x016E,'U',M_RING}, {0x016F,'u',M_RING}, {0x0170,'U',M_DACUTE}, {0x0171,'u',M_DACUTE},
    {0x0172,'U',M_OGONEK}, {0x0173,'u',M_OGONEK}, {0x0174,'W',M_CIRC}, {0x0175,'w',M_CIRC},
    {0x0176,'Y',M_CIRC}, {0x0177,'y',M_CIRC}, {0x0178,'Y',M_DIAER}, {0x0179,'Z',M_ACUTE},
    {0x017A,'z',M_ACUTE}, {0x017B,'Z',M_DOT}, {0x017C,'z',M_DOT}, {0x017D,'Z',M_CARON},
    {0x017E,'z',M_CARON},
};

// g p q y j sit on rows 2..8 so their tails hang below the line (the cell has two spare rows there)
static const char* const DESC_G[9] = {".....", ".....", ".###.", "#...#", "#...#", "#...#", ".####", "....#", ".###."};
static const char* const DESC_P[9] = {".....", ".....", "#.##.", "##..#", "#...#", "#...#", "####.", "#....", "#...."};
static const char* const DESC_Q[9] = {".....", ".....", ".##.#", "#..##", "#...#", "#...#", ".####", "....#", "....#"};
static const char* const DESC_Y[9] = {".....", ".....", "#...#", "#...#", "#...#", "#...#", ".####", "....#", ".###."};
static const char* const DESC_J[9] = {"...#.", ".....", "...#.", "...#.", "...#.", "...#.", "...#.", "...#.", "..#.."};
static const char* const SHARP_S[7] = {".###.", "#...#", "#...#", "#.##.", "#...#", "#...#", "#.##."};
static const char* const TOFU[7]    = {"#####", "#...#", "#...#", "#...#", "#...#", "#...#", "#####"};

// Letters that are not a plain letter plus one mark
struct Special { uint16_t cp; const char* rows[7]; };
static const Special SPECIALS[] = {
    {0x0141, {"#....", "#....", "#.#..", "##...", "#....", "#....", "#####"}},
    {0x0142, {".##..", "..#..", "..#.#", "..##.", ".##..", "#.#..", ".###."}},
    {0x0110, {"###..", "#..#.", "#...#", "###.#", "#...#", "#..#.", "###.."}},
    {0x0111, {"...#.", "..###", ".###.", "#..#.", "#..#.", "#..#.", ".###."}},
    {0x00F0, {".#.#.", "..#..", ".#.#.", ".####", "#...#", "#...#", ".###."}},
    {0x00DE, {"#....", "####.", "#...#", "#...#", "####.", "#....", "#...."}},
    {0x00FE, {"#....", "#....", "####.", "#...#", "####.", "#....", "#...."}},
    {0x00C6, {".####", "#.#..", "#.#..", "####.", "#.#..", "#.#..", "#.###"}},
    {0x00E6, {".....", ".....", "##.#.", "..#.#", ".####", "#.#..", ".#.##"}},
    {0x0152, {".####", "#.#..", "#.#..", "#.##.", "#.#..", "#.#..", ".####"}},
    {0x0153, {".....", ".....", ".#.#.", "#.#.#", "#.###", "#.#..", ".#.##"}},
    {0x0126, {"#...#", "#####", "#...#", "#####", "#...#", "#...#", "#...#"}},
    {0x0127, {"#....", "###..", "#....", "#.##.", "##..#", "#...#", "#...#"}},
    {0x0166, {"#####", "..#..", "..#..", ".###.", "..#..", "..#..", "..#.."}},
    {0x0167, {".#...", "###..", ".#...", "###..", ".#...", ".#..#", "..##."}},
    {0x0131, {".....", ".....", ".##..", "..#..", "..#..", "..#..", ".###."}},
    {0x014A, {"#...#", "##..#", "#.#.#", "#..##", "#...#", "....#", "..##."}},
    {0x014B, {".....", ".....", "#.##.", "##..#", "#...#", "#...#", "..##."}},
};

// Every other script: 8x16 / 16x16 glyphs
#include "browser_font.inc"

static const UniIndex* find_uni(uint32_t cp) {
    const UniIndex* end = std::end(UNI_INDEX);
    const UniIndex* it = std::lower_bound(std::begin(UNI_INDEX), end, cp, [](const UniIndex& u, uint32_t c) { return u.cp < c; });
    return (it != end && it->cp == cp) ? it : nullptr;
}

// Size of one Unifont pixel, and the list row height that fits both fonts
static int uni_px(int scale) { return std::max(1, (scale + 1) / 2); }
static int row_height(int scale) { return std::max(11 * scale, 16 * uni_px(scale) + scale); }
// Where the small font sits in a row so that both fonts fit
static int text_top(int scale) {
    const int row = row_height(scale), px = uni_px(scale);
    return std::max((row - 7 * scale) / 2, 14 * px - 7 * scale + (row - 16 * px) / 2);
}

static void draw_rows(SDL_Renderer* r, const char* const* rows, int nrows, int x, int y, int scale) {
    for (int row = 0; row < nrows; ++row)
        for (int col = 0; col < 5; ++col)
            if (rows[row][col] == '#') fill_rect(r, (float)(x + col * scale), (float)(y + row * scale), (float)scale, (float)scale);
}

// UTF-8 -> code points (bad bytes become U+FFFD), then fold what the font can't draw into what it can
static std::vector<uint32_t> utf8_to_cps(const std::string& s) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < s.size();) {
        const unsigned char c = (unsigned char)s[i];
        int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        uint32_t cp = 0xFFFD;
        if (n > 0 && i + (size_t)n <= s.size()) {
            cp = n == 1 ? c : (c & (0xFF >> (n + 1)));
            for (int k = 1; k < n; ++k) {
                const unsigned char cc = (unsigned char)s[i + (size_t)k];
                if ((cc & 0xC0) != 0x80) { cp = 0xFFFD; n = 1; break; }
                cp = (cp << 6) | (cc & 0x3F);
            }
        } else n = 1;
        out.push_back(cp);
        i += (size_t)n;
    }
    return out;
}

// Joins a letter and a following combining mark (names copied from macOS are stored that way)
static uint32_t compose(uint32_t base, uint32_t mark) {
    if (mark == 0x3099 || mark == 0x309A) {                          // kana (han)dakuten
        const uint32_t h = (base >= 0x30A1 && base <= 0x30FF) ? base - 0x60 : base;
        const bool ha = h >= 0x306F && h <= 0x307B && (h - 0x306F) % 3 == 0;
        if (mark == 0x309A) return ha ? base + 2 : 0;
        const bool ka_to = (h >= 0x304B && h <= 0x3061 && (h & 1)) || h == 0x3064 || h == 0x3066 || h == 0x3068;
        if (ka_to || ha) return base + 1;
        return h == 0x3046 ? (base == 0x3046 ? 0x3094 : 0x30F4) : 0;
    }
    static const uint16_t COMBINING[] = {0x0300, 0x0301, 0x0302, 0x0303, 0x0304, 0x0306, 0x0307,
                                         0x0308, 0x030A, 0x030B, 0x030C, 0x0327, 0x0328};   // same order as Mark
    for (const Accented& a : ACCENTED)
        if ((uint32_t)a.base == base && (uint32_t)COMBINING[a.mark] == mark) return a.cp;
    return 0;
}

static void fold_cps(std::vector<uint32_t>& cps) {
    std::vector<uint32_t> out;
    for (uint32_t cp : cps) {
        if (!out.empty()) {
            const uint32_t joined = compose(out.back(), cp);
            if (joined) { out.back() = joined; continue; }
        }
        switch (cp) {
            case 0x2026: out.push_back('.'); out.push_back('.'); out.push_back('.'); break;
            case 0x00A0: out.push_back(' '); break;
            case 0x2018: case 0x2019: case 0x00B4: out.push_back('\''); break;
            case 0x201C: case 0x201D: out.push_back('"'); break;
            case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: out.push_back('-'); break;
            case 0x00D7: out.push_back('x'); break;
            case 0x00B7: case 0x2022: out.push_back('.'); break;
            default: out.push_back(cp);
        }
    }
    cps.swap(out);
}

// Plain letter from the font; no_dot drops the dot of i and j (they carry a mark instead)
static void draw_base(SDL_Renderer* r, char b, int x, int y, int scale, bool no_dot) {
    const char* const* desc = b == 'g' ? DESC_G : b == 'p' ? DESC_P : b == 'q' ? DESC_Q : b == 'y' ? DESC_Y : b == 'j' ? DESC_J : nullptr;
    if (desc) {
        for (int row = (b == 'j' && no_dot) ? 1 : 0; row < 9; ++row)
            for (int col = 0; col < 5; ++col)
                if (desc[row][col] == '#') fill_rect(r, (float)(x + col * scale), (float)(y + row * scale), (float)scale, (float)scale);
        return;
    }
    const uint8_t* g = FONT5X7[b - 32];
    for (int col = 0; col < 5; ++col)
        for (int row = 0; row < 7; ++row) {
            if (no_dot && b == 'i' && col == 2 && row == 0) continue;
            if ((g[col] >> row) & 1) fill_rect(r, (float)(x + col * scale), (float)(y + row * scale), (float)scale, (float)scale);
        }
}

static void draw_cp(SDL_Renderer* r, uint32_t cp, int x, int y, int scale) {
    if (cp >= 32 && cp <= 126) { draw_base(r, (char)cp, x, y, scale, false); return; }
    if (cp == 0x00DF) { draw_rows(r, SHARP_S, 7, x, y, scale); return; }
    if (cp == 0x00F8 || cp == 0x00D8) {                                   // o / O with a slash
        const bool up = cp == 0x00D8;
        draw_cp(r, up ? 'O' : 'o', x, y, scale);
        for (int k = 0; k < 5; ++k) fill_rect(r, (float)(x + (4 - k) * scale), (float)(y + ((up ? 1 : 2) + k) * scale), (float)scale, (float)scale);
        return;
    }
    for (const Special& sp : SPECIALS)
        if (sp.cp == cp) { draw_rows(r, sp.rows, 7, x, y, scale); return; }
    for (const Accented& a : ACCENTED) {
        if (a.cp != cp) continue;
        const MarkShape& m = MARK_SHAPES[a.mark];
        const char b = a.base;
        draw_base(r, b, x, y, scale, true);
        const bool tall = (b >= 'A' && b <= 'Z') || std::strchr("bdfhklt", b);
        const int top = m.below ? 7 : (tall ? -2 : 0);                    // x-height letters have two empty rows above them
        const char* const rows2[2] = {m.r0, m.r1};
        draw_rows(r, rows2, 2, x, y + top * scale, scale);
        return;
    }
    if (const UniIndex* u = find_uni(cp)) {
        const uint16_t* bits = UNI_ROWS[u - UNI_INDEX];
        const int px = uni_px(scale), top = y + 7 * scale - 14 * px;       // same baseline as the small font
        for (int row = 0; row < 16; ++row)
            for (int col = 0; col < 16; ++col)
                if (bits[row] & (0x8000 >> col)) fill_rect(r, (float)(x + col * px), (float)(top + row * px), (float)px, (float)px);
        return;
    }
    draw_rows(r, TOFU, 7, x, y, scale);                                   // something the font can't show
}

// Advance of one character in pixels
static int cp_width(uint32_t cp, int scale) {
    const bool small = (cp >= 32 && cp <= 126) || cp == 0x00DF || cp == 0x00D8 || cp == 0x00F8
        || std::any_of(std::begin(SPECIALS), std::end(SPECIALS), [cp](const Special& sp) { return sp.cp == cp; })
        || std::any_of(std::begin(ACCENTED), std::end(ACCENTED), [cp](const Accented& a) { return a.cp == cp; });
    const UniIndex* u = small ? nullptr : find_uni(cp);
    return u ? (u->wide ? 16 : 8) * uni_px(scale) : 6 * scale;
}

static std::vector<uint32_t> display_cps(const std::string& text) {
    std::vector<uint32_t> cps = utf8_to_cps(text);
    fold_cps(cps);
    return cps;
}

// Emoji and scripts that need joining, reordering or right-to-left layout are drawn by the system's
// Pango + Cairo, loaded at run time (no build dependency). Without them the bitmap font is used.
struct SysText {
    void* (*surface_create)(int, int, int);
    void* (*cairo_new)(void*);
    void (*cairo_destroy)(void*);
    void (*surface_destroy)(void*);
    void (*surface_flush)(void*);
    unsigned char* (*surface_data)(void*);
    int (*surface_stride)(void*);
    void (*set_rgb)(void*, double, double, double);
    void* (*create_layout)(void*);
    void (*show_layout)(void*, void*);
    void (*set_text)(void*, const char*, int);
    void (*extents)(void*, SDL_Rect*, SDL_Rect*);             // PangoRectangle has the same layout
    void (*move_to)(void*, double, double);
    void* (*font_new)();
    void (*font_family)(void*, const char*);
    void (*font_size)(void*, double);
    void (*font_free)(void*);
    void (*set_font)(void*, const void*);
    int (*baseline)(void*);
    void (*unref)(void*);
    bool ok = false;

    SysText() {
        void* lib = dlopen("libpangocairo-1.0.so.0", RTLD_NOW | RTLD_LOCAL);   // pulls in pango, cairo, gobject
        if (!lib) return;
        bool all = true;
        auto load = [&](auto& fn, const char* name) {
            fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, name));
            if (!fn) all = false;
        };
        load(surface_create, "cairo_image_surface_create");
        load(cairo_new, "cairo_create");
        load(cairo_destroy, "cairo_destroy");
        load(surface_destroy, "cairo_surface_destroy");
        load(surface_flush, "cairo_surface_flush");
        load(surface_data, "cairo_image_surface_get_data");
        load(surface_stride, "cairo_image_surface_get_stride");
        load(set_rgb, "cairo_set_source_rgb");
        load(create_layout, "pango_cairo_create_layout");
        load(show_layout, "pango_cairo_show_layout");
        load(set_text, "pango_layout_set_text");
        load(extents, "pango_layout_get_pixel_extents");
        load(move_to, "cairo_move_to");
        load(font_new, "pango_font_description_new");
        load(font_family, "pango_font_description_set_family");
        load(font_size, "pango_font_description_set_absolute_size");
        load(font_free, "pango_font_description_free");
        load(set_font, "pango_layout_set_font_description");
        load(baseline, "pango_layout_get_baseline");
        load(unref, "g_object_unref");
        ok = all;
    }
};

static const SysText& sys_text() { static const SysText t; return t; }

static bool needs_sys_text(const std::vector<uint32_t>& cps) {
    if (!sys_text().ok) return false;
    return std::any_of(cps.begin(), cps.end(), [](uint32_t cp) {
        return (cp >= 0x0590 && cp <= 0x109F) || (cp >= 0x1780 && cp <= 0x17FF)   // RTL, Indic, Thai, Khmer
            || cp == 0x200D || cp == 0xFE0F || cp >= 0x2E80                        // emoji sequences, CJK and up
            || (cp > 126 && cp >= 0x0600);
    });
}

// Valid UTF-8 for Pango (file names can hold any bytes)
static std::string clean_utf8(const std::string& s) {
    std::string out;
    for (uint32_t cp : utf8_to_cps(s)) {
        if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        if (cp < 0x80) out += (char)cp;
        else {
            const int n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
            out += (char)(((0xF00 >> n) & 0xFF) | (cp >> (6 * (n - 1))));
            for (int k = n - 2; k >= 0; --k) out += (char)(0x80 | ((cp >> (6 * k)) & 0x3F));
        }
    }
    return out;
}

struct SysLine { SDL_Texture* tex = nullptr; int w = 0, h = 0, base = 0; };
static std::map<std::string, SysLine> g_sys_lines;       // rendered lines, kept while the browser is open

static void clear_sys_lines() {
    for (auto& e : g_sys_lines) if (e.second.tex) SDL_DestroyTexture(e.second.tex);
    g_sys_lines.clear();
}

// Lays out one line; with a renderer it also makes the texture in the current draw colour
static SysLine sys_line(SDL_Renderer* r, const std::string& text, int scale) {
    const SysText& t = sys_text();
    Uint8 cr = 0, cg = 0, cb = 0, ca = 0;
    if (r) SDL_GetRenderDrawColor(r, &cr, &cg, &cb, &ca);
    const std::string key = std::to_string(scale) + "," + std::to_string(r ? (cr << 16) | (cg << 8) | cb : -1) + "," + text;
    const auto found = g_sys_lines.find(key);
    if (found != g_sys_lines.end()) return found->second;
    if (g_sys_lines.size() > 512) clear_sys_lines();

    // The left-to-right mark keeps "..." on the left and the extension or "/" on the right
    const std::string utf8 = "\xE2\x80\x8E" + clean_utf8(text);
    void* font = t.font_new();
    t.font_family(font, "sans-serif");
    t.font_size(font, 10.0 * scale * 1024);
    auto layout_on = [&](void* cairo) {
        void* l = t.create_layout(cairo);
        t.set_font(l, font);
        t.set_text(l, utf8.c_str(), -1);
        return l;
    };
    SysLine line;
    void* probe = t.surface_create(0 /* ARGB32 */, 1, 1);
    void* pc = t.cairo_new(probe);
    void* pl = layout_on(pc);
    SDL_Rect ink{}, box{};
    t.extents(pl, &ink, &box);
    line.w = box.w;
    line.h = ink.h;                                            // only what is actually painted
    line.base = t.baseline(pl) / 1024 - ink.y;
    t.unref(pl); t.cairo_destroy(pc); t.surface_destroy(probe);

    if (r && line.w > 0 && line.h > 0) {
        void* surf = t.surface_create(0, line.w, line.h);
        void* c = t.cairo_new(surf);
        t.set_rgb(c, cr / 255.0, cg / 255.0, cb / 255.0);
        void* l = layout_on(c);
        t.move_to(c, 0, -ink.y);
        t.show_layout(c, l);
        t.surface_flush(surf);
        if (const unsigned char* data = t.surface_data(surf)) {
            const int stride = t.surface_stride(surf);
            std::vector<uint32_t> px((size_t)line.w * (size_t)line.h);
            for (int y = 0; y < line.h; ++y)
                for (int x = 0; x < line.w; ++x) {
                    uint32_t p;
                    std::memcpy(&p, data + y * stride + x * 4, 4);
                    const uint32_t a = p >> 24;               // Cairo premultiplies, SDL does not
                    auto un = [a](uint32_t v) { return a ? std::min<uint32_t>(255, v * 255 / a) : 0; };
                    px[(size_t)y * line.w + x] = (a << 24) | (un((p >> 16) & 255) << 16) | (un((p >> 8) & 255) << 8) | un(p & 255);
                }
            line.tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, line.w, line.h);
            if (line.tex) {
                SDL_UpdateTexture(line.tex, nullptr, px.data(), line.w * 4);
                SDL_SetTextureBlendMode(line.tex, SDL_BLENDMODE_BLEND);
            }
        }
        t.unref(l); t.cairo_destroy(c); t.surface_destroy(surf);
    }
    t.font_free(font);
    g_sys_lines[key] = line;
    return line;
}

static int text_width(const std::string& text, int scale) {
    const std::vector<uint32_t> cps = display_cps(text);
    if (needs_sys_text(cps)) return sys_line(nullptr, text, scale).w;
    int n = 0;
    for (uint32_t cp : cps) n += cp_width(cp, scale);
    return n;
}

static void draw_string(SDL_Renderer* r, const std::string& text, int x, int y, int scale) {
    const std::vector<uint32_t> cps = display_cps(text);
    if (needs_sys_text(cps)) {
        const SysLine line = sys_line(r, text, scale);
        if (line.tex) {
            // Same baseline as the small font; tall scripts are shrunk to stay inside their row
            const int row = row_height(scale), row_top = y - text_top(scale);
            const float k = std::min(1.0f, (float)row / line.h);
            const int h = (int)(line.h * k);
            const int top = std::max(row_top, std::min(y + 7 * scale - (int)(line.base * k), row_top + row - h));
            const SDL_Rect dst{ x, top, (int)(line.w * k), h };
            SDL_RenderCopy(r, line.tex, nullptr, &dst);
            return;
        }
    }
    for (uint32_t cp : cps) {
        draw_cp(r, cp, x, y, scale);
        x += cp_width(cp, scale);
    }
}

struct BrowseEntry { std::string name; bool dir; };

static std::string lower_copy(std::string s) {
    for (auto& ch : s) ch = (char)std::tolower((unsigned char)ch);
    return s;
}

static bool has_rom_ext(const std::string& n) {
    size_t d = n.find_last_of('.');
    if (d == std::string::npos) return false;
    const std::string e = lower_copy(n.substr(d + 1));
    return e == "gb" || e == "gbc" || e == "sgb";
}

static std::string parent_dir(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    size_t s = p.find_last_of('/');
    return (s == std::string::npos || s == 0) ? "/" : p.substr(0, s);
}

static std::string join_path(const std::string& dir, const std::string& name) {
    return dir == "/" ? "/" + name : dir + "/" + name;
}

// show_hidden: include dot-files and dot-folders. show_all: list every file, not just ROM extensions.
static void list_dir(const std::string& dir, std::vector<BrowseEntry>& out, bool show_hidden, bool show_all) {
    out.clear();
    if (dir != "/") out.push_back({"..", true});
    DIR* d = opendir(dir.c_str());
    if (!d) return;
    std::vector<BrowseEntry> dirs, files;
    while (dirent* e = readdir(d)) {
        const std::string n = e->d_name;
        if (n.empty() || n == "." || n == "..") continue;
        if (n[0] == '.' && !show_hidden) continue;
        struct stat st;
        if (stat(join_path(dir, n).c_str(), &st) != 0) continue;      // broken links etc.
        if (S_ISDIR(st.st_mode)) dirs.push_back({n, true});
        else if (S_ISREG(st.st_mode) && (show_all || has_rom_ext(n))) files.push_back({n, false});
    }
    closedir(d);
    auto by_name = [](const BrowseEntry& a, const BrowseEntry& b) { return lower_copy(a.name) < lower_copy(b.name); };
    std::sort(dirs.begin(), dirs.end(), by_name);
    std::sort(files.begin(), files.end(), by_name);
    out.insert(out.end(), dirs.begin(), dirs.end());
    out.insert(out.end(), files.begin(), files.end());
}

// Keeps the end of a long string ("...ames/Pokemon") so the filename stays visible
static std::string fit_text(const std::string& s, int max_chars, int scale) {
    if (max_chars < 4) return "";
    size_t i = 0;
    while (i < s.size() && text_width(s.substr(i), scale) > (i ? max_chars - 3 : max_chars) * 6 * scale) {
        do { ++i; } while (i < s.size() && ((unsigned char)s[i] & 0xC0) == 0x80);   // step over one UTF-8 sequence
    }
    return i ? "..." + s.substr(i) : s;
}

// Returns the chosen ROM path, or "" if the user cancelled (or dropped nothing).
static std::string sdl_pick_rom_file(SDL_Window* window, SDL_Renderer* renderer) {
    static std::string cwd;
    if (cwd.empty()) { const char* h = std::getenv("HOME"); cwd = (h && *h) ? h : "/"; }

    int logical_w = 0, logical_h = 0;
    SDL_RenderGetLogicalSize(renderer, &logical_w, &logical_h);
    SDL_RenderSetLogicalSize(renderer, 0, 0);                         // draw in real pixels
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);

    static bool show_hidden = false, show_all = false;               // remembered between openings
    std::vector<BrowseEntry> entries;
    list_dir(cwd, entries, show_hidden, show_all);
    int sel = 0, top = 0, visible = 1;
    std::string result;
    bool done = false;
    Uint32 last_click = 0; int last_click_idx = -1;

    auto activate = [&](int i) {
        if (i < 0 || i >= (int)entries.size()) return;
        const BrowseEntry e = entries[(size_t)i];
        if (e.dir) {
            std::string came_from;
            if (e.name == "..") { came_from = cwd.substr(cwd.find_last_of('/') + 1); cwd = parent_dir(cwd); }
            else cwd = join_path(cwd, e.name);
            list_dir(cwd, entries, show_hidden, show_all);
            sel = 0; top = 0;
            for (size_t k = 0; k < entries.size(); ++k)
                if (!came_from.empty() && entries[k].name == came_from) sel = (int)k;
        } else {
            result = join_path(cwd, e.name);
            done = true;
        }
    };
    auto move_sel = [&](int to) {
        sel = std::max(0, std::min((int)entries.size() - 1, to));
        if (sel < top) top = sel;
        if (sel >= top + visible) top = sel - visible + 1;
    };

    while (!done) {
        int W = 0, H = 0;
        SDL_GetRendererOutputSize(renderer, &W, &H);
        int ww = 0, wh = 0;
        SDL_GetWindowSize(window, &ww, &wh);
        const float sy = wh > 0 ? (float)H / wh : 1.0f;
        const int scale = std::max(1, std::min(W / 320, H / 240));
        const int pad = 4 * scale, row = row_height(scale);
        const int list_y = pad + row * 2 + pad;
        visible = std::max(1, (H - list_y - row - pad) / row);
        const int max_chars = std::max(8, (W - pad * 2) / (6 * scale));
        if (sel >= top + visible) top = sel - visible + 1;            // window got smaller
        top = std::max(0, std::min(top, std::max(0, (int)entries.size() - visible)));

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
                case SDL_QUIT:
                    SDL_PushEvent(&ev);                               // let the main loop see it too
                    done = true;
                    break;
                case SDL_DROPFILE:
                    result = ev.drop.file; SDL_free(ev.drop.file); done = true;
                    break;
                case SDL_KEYDOWN:
                    switch (ev.key.keysym.sym) {
                        case SDLK_ESCAPE:   done = true; break;
                        case SDLK_UP:       move_sel(sel - 1); break;
                        case SDLK_DOWN:     move_sel(sel + 1); break;
                        case SDLK_PAGEUP:   move_sel(sel - visible); break;
                        case SDLK_PAGEDOWN: move_sel(sel + visible); break;
                        case SDLK_HOME:     move_sel(0); break;
                        case SDLK_END:      move_sel((int)entries.size() - 1); break;
                        case SDLK_RETURN: case SDLK_KP_ENTER: activate(sel); break;
                        case SDLK_h: case SDLK_a: {               // H: dot-files, A: every file type
                            if (ev.key.keysym.sym == SDLK_h) show_hidden = !show_hidden; else show_all = !show_all;
                            const std::string keep = (sel >= 0 && sel < (int)entries.size()) ? entries[(size_t)sel].name : "";
                            list_dir(cwd, entries, show_hidden, show_all);
                            sel = 0;
                            for (size_t k = 0; k < entries.size(); ++k) if (entries[k].name == keep) sel = (int)k;
                            move_sel(sel);
                            break;
                        }
                        case SDLK_BACKSPACE: if (cwd != "/") { sel = 0; activate(0); } break;   // entry 0 is ".."
                        default: break;
                    }
                    break;
                case SDL_MOUSEWHEEL:
                    top = std::max(0, std::min(top - ev.wheel.y * 3, std::max(0, (int)entries.size() - visible)));
                    break;
                case SDL_MOUSEBUTTONDOWN:
                    if (ev.button.button == SDL_BUTTON_LEFT) {
                        const int idx = top + (int)((ev.button.y * sy - list_y) / row);
                        if (ev.button.y * sy >= list_y && idx >= 0 && idx < (int)entries.size() && idx < top + visible) {
                            const Uint32 now = SDL_GetTicks();
                            if (idx == last_click_idx && now - last_click < 400) activate(idx);
                            else { sel = idx; last_click_idx = idx; last_click = now; }
                        }
                    }
                    break;
                case SDL_CONTROLLERBUTTONDOWN:
                    switch (ev.cbutton.button) {
                        case SDL_CONTROLLER_BUTTON_DPAD_UP:   move_sel(sel - 1); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: move_sel(sel + 1); break;
                        case SDL_CONTROLLER_BUTTON_A:         activate(sel); break;
                        case SDL_CONTROLLER_BUTTON_B:         done = true; break;
                        default: break;
                    }
                    break;
                default: break;
            }
            if (done) break;
        }
        if (done) break;

        SDL_SetRenderDrawColor(renderer, 24, 26, 32, 255);
        SDL_RenderClear(renderer);
        SDL_SetRenderDrawColor(renderer, 240, 240, 245, 255);
        draw_string(renderer, "Select Game Boy ROM", pad, pad + text_top(scale), scale);
        {
            std::string flags;
            if (show_all) flags += "[all files] ";
            if (show_hidden) flags += "[hidden shown]";
            SDL_SetRenderDrawColor(renderer, 230, 190, 90, 255);
            const int fw = text_width(flags, scale);
            draw_string(renderer, flags, W - pad - fw, pad + text_top(scale), scale);
            SDL_SetRenderDrawColor(renderer, 240, 240, 245, 255);
        }
        SDL_SetRenderDrawColor(renderer, 150, 170, 205, 255);
        draw_string(renderer, fit_text(cwd, max_chars, scale), pad, pad + row + text_top(scale), scale);

        for (int i = top; i < (int)entries.size() && i < top + visible; ++i) {
            const int y = list_y + (i - top) * row;
            if (i == sel) {
                SDL_SetRenderDrawColor(renderer, 50, 90, 160, 255);
                fill_rect(renderer, 0, (float)y, (float)W, (float)row);
            }
            const BrowseEntry& e = entries[(size_t)i];
            if (e.dir) SDL_SetRenderDrawColor(renderer, 130, 205, 255, 255);
            else       SDL_SetRenderDrawColor(renderer, 235, 235, 235, 255);
            draw_string(renderer, fit_text(e.dir ? e.name + "/" : e.name, max_chars, scale), pad, y + text_top(scale), scale);
        }
        if (entries.size() <= 1) {
            SDL_SetRenderDrawColor(renderer, 130, 130, 140, 255);
            draw_string(renderer, fit_text(show_all ? "(nothing here)" : "(no ROMs here - press A to show all files)", max_chars, scale), pad, list_y + row + text_top(scale), scale);
        }
        SDL_SetRenderDrawColor(renderer, 120, 125, 140, 255);
        draw_string(renderer, fit_text("Enter open  Bksp up  H hidden  A all  Esc cancel", max_chars, scale),
                    pad, H - row + text_top(scale), scale);
        SDL_RenderPresent(renderer);
        SDL_Delay(16);
    }

    clear_sys_lines();
    SDL_RenderSetLogicalSize(renderer, logical_w, logical_h);
    return result;
}
#endif  // built-in browser

// Opens the native dialog if the machine has one, otherwise the built-in browser.
// Returns true if a ROM was chosen and loaded.
static bool open_rom_dialog(JedGBContext* gb, SDL_Window* window, SDL_Renderer* renderer) {
#if defined(JEDGB_BUILTIN_BROWSER)
    if (!tinyfd_hasNativeFileDialog()) {
        const std::string path = sdl_pick_rom_file(window, renderer);
        return !path.empty() && jedgb_load_rom(gb, path.c_str());
    }
#else
    (void)window; (void)renderer;
#endif
    return jedgb_open_rom_picker_dialog(gb);
}

// ---------------------------------------------------------------------------
// Small app helpers
// ---------------------------------------------------------------------------
static std::string g_status;
static Uint32 g_status_until = 0;

static void set_status(const std::string& s) {
    g_status = s;
    g_status_until = SDL_GetTicks() + 2500;
    std::cout << s << std::endl;
}

// "<rom path without extension><suffix>"
static std::string rom_base_path(JedGBContext* gb) {
    std::string p = jedgb_get_rom_path(gb);
    if (p.empty()) return "";
    size_t dot = p.find_last_of('.');
    size_t sep = p.find_last_of("/\\");
    if (dot != std::string::npos && (sep == std::string::npos || dot > sep)) p.resize(dot);
    return p;
}

static std::string state_path(JedGBContext* gb, int slot) {
    std::string b = rom_base_path(gb);
    return b.empty() ? "" : b + ".state" + std::to_string(slot);
}

// What is in each save-state slot of the current game
static std::vector<toolbar::Slot> scan_slots(JedGBContext* gb) {
    std::vector<toolbar::Slot> slots(toolbar::SLOT_COUNT);
    for (int i = 0; i < toolbar::SLOT_COUNT; ++i) {
        const std::string p = state_path(gb, i);
        struct stat st;
        if (p.empty() || stat(p.c_str(), &st) != 0) continue;
        char stamp[32];
        const std::time_t t = st.st_mtime;
        std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", std::localtime(&t));
        slots[(size_t)i] = { true, stamp };
    }
    return slots;
}

static std::vector<std::string> about_lines(JedGBContext* gb) {
    SDL_version v;
    SDL_GetVersion(&v);
    std::string game = jedgb_get_title(gb);
    if (game.empty()) game = "(no game loaded)";
    else game += jedgb_is_cgb(gb) ? " [GBC]" : (jedgb_is_sgb_active(gb) ? " [SGB]" : " [GB]");
    return {
        "jedGB",
        "",
        std::string("Version ") + JEDGB_VERSION,
        "Game Boy and Game Boy Color",
        "emulator written in C++20.",
        "",
        "github.com/jedPlatforms/jedGB",
        "MIT License",
        "",
        "Game: " + game,
        "SDL " + std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch),
    };
}

// Where the picture goes: centred in the area below the toolbar, keeping its shape
static SDL_Rect fit_picture(int out_w, int out_h, int top, int cw, int ch, bool integer) {
    const int area_h = std::max(1, out_h - top);
    float k = std::min((float)out_w / cw, (float)area_h / ch);
    if (integer && k >= 1.0f) k = std::floor(k);
    const int w = (int)std::lround(cw * k), h = (int)std::lround(ch * k);
    return { (out_w - w) / 2, top + (area_h - h) / 2, w, h };
}

// Short message over the bottom of the picture (the window title is not visible in fullscreen or on phones)
static void draw_toast(SDL_Renderer* r, const std::string& msg, int out_w, int out_h, int scale) {
    const size_t max_chars = (size_t)std::max(4, out_w / (6 * scale) - 3);
    const std::string s = msg.size() > max_chars ? "..." + msg.substr(msg.size() - max_chars + 3) : msg;
    const int w = toolbar::text_width(s, scale) + 8 * scale;
    const SDL_Rect box{ (out_w - w) / 2, out_h - 17 * scale, w, 13 * scale };
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 190);
    SDL_RenderFillRect(r, &box);
    SDL_SetRenderDrawColor(r, 255, 255, 255, 255);
    toolbar::draw_text(r, s, box.x + 4 * scale, box.y + 3 * scale, scale);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
}

static bool save_screenshot(JedGBContext* gb, std::string& out_path) {
    const uint32_t* fb = jedgb_get_framebuffer(gb);
    if (!fb) return false;
    std::string base = rom_base_path(gb);
    if (base.empty()) base = "jedgb";
    char stamp[32];
    std::time_t t = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", std::localtime(&t));
    out_path = base + "_" + stamp + ".bmp";
    struct stat st;
    for (int n = 2; stat(out_path.c_str(), &st) == 0; ++n)      // a second shot in the same second
        out_path = base + "_" + stamp + "_" + std::to_string(n) + ".bmp";
    SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormatFrom(
        const_cast<uint32_t*>(fb), GB_SCREEN_WIDTH, GB_SCREEN_HEIGHT, 32,
        GB_SCREEN_WIDTH * 4, SDL_PIXELFORMAT_RGBA8888);
    if (!surf) return false;
    bool ok = SDL_SaveBMP(surf, out_path.c_str()) == 0;
    SDL_FreeSurface(surf);
    return ok;
}

// Keyboard and gamepad both feed the same buttons; combine them so releasing one doesn't cancel the other.
struct InputState { uint8_t kb = 0, pad = 0, applied = 0; };

static void apply_input(JedGBContext* gb, InputState& in) {
    uint8_t m = in.kb | in.pad;
    uint8_t diff = m ^ in.applied;
    for (int bit = 0; bit < 8; ++bit)
        if (diff & (1 << bit)) jedgb_set_button(gb, (uint8_t)bit, (m >> bit) & 1);
    in.applied = m;
}

static int key_to_bit(SDL_Keycode k) {
    switch (k) {
        case SDLK_RIGHT:     return 0;
        case SDLK_LEFT:      return 1;
        case SDLK_UP:        return 2;
        case SDLK_DOWN:      return 3;
        case SDLK_z:         return 4;   // A
        case SDLK_x:         return 5;   // B
        case SDLK_BACKSPACE: return 6;   // Select
        case SDLK_RETURN:    return 7;   // Start
    }
    return -1;
}

// Choices remembered between launches, as "name value" lines in the user's preference folder
struct Settings { int palette = -1, color_correction = 1, volume = 100, muted = 0, integer_scale = 0, sgb_border = 1, slot = 0; };

static std::string settings_path() {
    char* dir = SDL_GetPrefPath("jedPlatforms", "jedGB");
    if (!dir) return "";
    const std::string path = std::string(dir) + "settings.txt";
    SDL_free(dir);
    return path;
}

static Settings load_settings(const std::string& path) {
    Settings s;
    std::ifstream f(path);
    std::string name;
    int v = 0;
    while (f >> name >> v) {             // unknown names are ignored, values are kept in range
        if (name == "palette") s.palette = std::max(-1, std::min(v, jedgb_get_dmg_palette_count() - 1));
        else if (name == "color_correction") s.color_correction = v != 0;
        else if (name == "volume") s.volume = std::max(0, std::min(v, 200));
        else if (name == "muted") s.muted = v != 0;
        else if (name == "integer_scale") s.integer_scale = v != 0;
        else if (name == "sgb_border") s.sgb_border = v != 0;
        else if (name == "slot") s.slot = std::max(0, std::min(v, 9));
    }
    return s;
}

static void save_settings(const std::string& path, const Settings& s) {
    if (path.empty()) return;
    std::ofstream f(path, std::ios::trunc);
    f << "palette " << s.palette << "\ncolor_correction " << s.color_correction << "\nvolume " << s.volume
      << "\nmuted " << s.muted << "\ninteger_scale " << s.integer_scale << "\nsgb_border " << s.sgb_border
      << "\nslot " << s.slot << "\n";
}

static void print_help() {
    std::cout <<
        "\n=== jedGB controls ===\n"
        "  Arrows = D-pad   Z = A   X = B   Backspace = Select   Enter = Start\n"
        "  Gamepad: D-pad / left stick, A/Y = A, B/X = B, Start, Back = Select, RB = fast-forward\n"
        "  F5 save state   F7 load state   F8 undo load   0-9 pick slot   F6 (twice) reset game\n"
        "  W A S D or right stick = tilt (MBC7 games)\n"
        "  R (hold) or LB  rewind (up to 60 seconds)\n"
        "  Tab (hold) fast-forward   P pause   M mute   - / = volume\n"
        "  N / Shift+N next / previous DMG palette   C toggle GBC colour correction   B show/hide Super Game Boy border\n"
        "  I integer scaling   F11 fullscreen   F12 screenshot (.bmp next to the ROM)\n"
        "  O open ROM / drag a ROM onto the window   F1 controls   Esc (twice) quit\n"
        "  Toolbar: Open ROM, Save state, Load state, Controls, About\n"
        "======================\n" << std::endl;
}

int main(int argc, char* argv[]) {
    // Touch UI is automatic on iOS/Android. On desktop, pass --touch to test it with the mouse.
    bool touch_ui = JEDGB_MOBILE;
    bool debug = false;
    long max_frames = -1;                     // --frames N : run N emulated frames then exit (for testing)
    const char* rom_arg = nullptr;
    const char* camera_bmp = nullptr;          // --camera-image <file.bmp>
    std::vector<const char*> boot_args;       // --boot <file> : DMG (256 B) and/or CGB (2304 B) boot ROM dumps
    bool sgb_enabled = true;                  // --no-sgb : run Super Game Boy cartridges as plain DMG
    bool sgb_speed = false;                   // --sgb-speed : run SGB games at the SGB's faster clock
    int save_format = JEDGB_SAVE_MGBA;        // --save-format mgba|sameboy : layout of MBC7 / HuC3 .sav files
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--boot") == 0 && i + 1 < argc) boot_args.push_back(argv[++i]);
        else if (std::strcmp(argv[i], "--camera-image") == 0 && i + 1 < argc) camera_bmp = argv[++i];
        else if (std::strcmp(argv[i], "--no-sgb") == 0) sgb_enabled = false;
        else if (std::strcmp(argv[i], "--sgb-speed") == 0) sgb_speed = true;
        else if (std::strcmp(argv[i], "--save-format") == 0 && i + 1 < argc) save_format = std::strcmp(argv[++i], "sameboy") == 0 ? JEDGB_SAVE_SAMEBOY : JEDGB_SAVE_MGBA;
        else if (std::strcmp(argv[i], "--touch") == 0) touch_ui = true;
        else if (std::strcmp(argv[i], "--debug") == 0) debug = true;
        else if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) max_frames = std::atol(argv[++i]);
        else if (!rom_arg) rom_arg = argv[i];
    }

    // We handle touches ourselves; stop SDL from also synthesizing mouse events from them
    SDL_SetHint("SDL_TOUCH_MOUSE_EVENTS", "0");
    SDL_SetHint("SDL_MOUSE_TOUCH_EVENTS", "0");
    SDL_SetHint("SDL_IOS_ORIENTATIONS", "Portrait LandscapeLeft LandscapeRight");
    SDL_SetHint("SDL_ORIENTATIONS", "Portrait LandscapeLeft LandscapeRight");
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");                 // crisp pixels
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) < 0) {
        std::cerr << "SDL Init Error: " << SDL_GetError() << "\n";
        return 1;
    }
    const bool audio_ok = SDL_InitSubSystem(SDL_INIT_AUDIO) == 0;   // sound is optional
    if (!audio_ok) std::cerr << "Audio unavailable (" << SDL_GetError() << "); running without sound.\n";

    Uint32 win_flags = SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    int win_w = GB_SCREEN_WIDTH * DEFAULT_SCALE, win_h = GB_SCREEN_HEIGHT * DEFAULT_SCALE + TOOLBAR_POINTS;
    if (JEDGB_MOBILE) {
        win_flags |= SDL_WINDOW_FULLSCREEN | SDL_WINDOW_BORDERLESS;
        win_w = win_h = 0;
    } else if (touch_ui) {
        win_w = 400; win_h = 800; // phone-shaped test window
    }

    SDL_Window* window = SDL_CreateWindow(
        "jedGB Emulator", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, win_w, win_h, win_flags);
    if (!window) { std::cerr << "Window error: " << SDL_GetError() << "\n"; SDL_Quit(); return 1; }

    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!renderer) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);   // VMs / remote desktop
    if (!renderer) { std::cerr << "Renderer error: " << SDL_GetError() << "\n"; SDL_DestroyWindow(window); SDL_Quit(); return 1; }

    SDL_Texture* texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STREAMING,
        GB_SCREEN_WIDTH, GB_SCREEN_HEIGHT);
    // Super Game Boy: the 256x224 picture with the game's border around the screen
    SDL_Texture* border_texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_RGBA8888, SDL_TEXTUREACCESS_STREAMING, 256, 224);
    bool show_sgb_border = true;

    SDL_AudioSpec wanted_spec, have_spec;
    SDL_zero(wanted_spec);
    wanted_spec.freq = AUDIO_RATE;
    wanted_spec.format = AUDIO_S16SYS;
    wanted_spec.channels = 2;
    wanted_spec.samples = 1024;
    wanted_spec.callback = nullptr;

    SDL_AudioDeviceID audio_device = audio_ok ? SDL_OpenAudioDevice(nullptr, 0, &wanted_spec, &have_spec, 0) : 0;
    if (audio_device > 0) SDL_PauseAudioDevice(audio_device, 0);
    else if (audio_ok) std::cerr << "Could not open an audio device (" << SDL_GetError() << "); running without sound.\n";

    JedGBContext* gb = jedgb_create();
    for (const char* boot : boot_args) {
        if (!jedgb_load_boot_rom(gb, boot))
            std::cerr << "Could not use boot ROM \"" << boot << "\" (expected a 256 byte DMG or 2304 byte CGB dump).\n";
    }
    jedgb_set_sgb_enabled(gb, sgb_enabled);
    jedgb_set_sgb_speed(gb, sgb_speed);
    jedgb_set_save_format(gb, save_format);
    jedgb_set_rewind(gb, REWIND_SECONDS);
    if (camera_bmp) {                                     // Game Boy Camera: a still picture to photograph
        SDL_Surface* file = SDL_LoadBMP(camera_bmp);
        SDL_Surface* rgb = file ? SDL_ConvertSurfaceFormat(file, SDL_PIXELFORMAT_ARGB8888, 0) : nullptr;
        if (rgb) {
            std::vector<uint8_t> gray((size_t)rgb->w * (size_t)rgb->h);
            for (int y = 0; y < rgb->h; ++y) {
                const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(rgb->pixels) + y * rgb->pitch);
                for (int x = 0; x < rgb->w; ++x)
                    gray[(size_t)y * rgb->w + x] = (uint8_t)((((row[x] >> 16) & 255) * 77 + ((row[x] >> 8) & 255) * 150 + (row[x] & 255) * 29) >> 8);
            }
            jedgb_set_camera_image(gb, gray.data(), rgb->w, rgb->h);
        } else std::cerr << "Could not read camera image \"" << camera_bmp << "\" (a BMP file is needed).\n";
        SDL_FreeSurface(rgb);
        SDL_FreeSurface(file);
    }

    bool rom_loaded = false;
    if (rom_arg) rom_loaded = jedgb_load_rom(gb, rom_arg);
    if (!rom_loaded && !JEDGB_MOBILE) {          // phones start on the empty screen with "Open ROM"
        std::cout << "No valid command line ROM provided. Opening ROM Picker dialog...\n";
        rom_loaded = open_rom_dialog(gb, window, renderer);
    }

    if (!rom_loaded && max_frames >= 0) {       // scripted runs: nothing to do without a game
        std::cerr << "No ROM selected or failed to load. Exiting application.\n";
        jedgb_destroy(gb);
        if (audio_device > 0) SDL_CloseAudioDevice(audio_device);
        if (border_texture) SDL_DestroyTexture(border_texture);
        SDL_DestroyTexture(texture);
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 0;
    }

    print_help();

    // ---- runtime state ----
    bool running = true;
    bool paused = false, muted = false, fullscreen = false, integer_scale = false;
    bool ff_key = false, ff_pad = false, was_ff = false;
    bool rw_key = false, rw_pad = false, was_rewinding = false;
    double rewind_clock = 0.0;
    // Phones may kill a background app, so write the battery save as soon as we leave the screen
    SDL_AddEventWatch([](void* data, SDL_Event* e) -> int {
        if (e->type == SDL_APP_WILLENTERBACKGROUND || e->type == SDL_APP_TERMINATING)
            jedgb_flush_save(static_cast<JedGBContext*>(data));
        return 1;
    }, gb);
    float volume = 1.0f;
    int slot = 0;
    InputState input;
    SDL_GameController* pad = nullptr;
    uint8_t pad_buttons = 0, pad_stick = 0;
    int stick_x = 0, stick_y = 0;
    int palette = jedgb_get_dmg_palette(gb);
    bool color_correction = jedgb_get_cgb_color_correction(gb);

    // Scripted runs (--frames) stay on the defaults so their output doesn't depend on this machine
    const std::string prefs = max_frames < 0 ? settings_path() : "";
    const Settings saved = load_settings(prefs);
    palette = saved.palette;
    color_correction = saved.color_correction != 0;
    volume = saved.volume / 100.0f;
    muted = saved.muted != 0;
    integer_scale = saved.integer_scale != 0;
    show_sgb_border = saved.sgb_border != 0;
    slot = saved.slot;
    jedgb_set_dmg_palette(gb, palette);
    jedgb_set_cgb_color_correction(gb, color_correction);
    jedgb_set_audio_gain(gb, muted ? 0.0f : volume);
    auto remember = [&]() {
        save_settings(prefs, { palette, color_correction, (int)std::lround(volume * 100), muted, integer_scale, show_sgb_border, slot });
    };
    bool auto_paused = false;                    // paused because the window went to the background

    SDL_Event event;
    int view_w = 0, view_h = 0, view_top = 0;
    int out_w = 0, out_h = 0;
    float pixel_ratio = 1.0f;                    // renderer pixels per window point
    float safe_l = 0, safe_t = 0, safe_r = 0, safe_b = 0;
    toolbar::Toolbar bar;
    bar.set_touch_help(JEDGB_MOBILE);
    std::set<int64_t> bar_fingers;               // touches that began on the toolbar
    bool bar_mouse = false;                      // left button went down on the toolbar
    unsigned frame_count = 0;
    long total_frames = 0;

    const Uint64 perf_freq = SDL_GetPerformanceFrequency();
    Uint64 last_counter = SDL_GetPerformanceCounter();
    pacing::FrameClock frame_clock(GB_FRAME_SECONDS);
    Uint32 fps_mark = SDL_GetTicks(), autosave_mark = fps_mark;
    int fps_frames = 0;
    double fps = 0.0;
    std::string last_title;

    auto apply_gain = [&]() { jedgb_set_audio_gain(gb, muted ? 0.0f : volume); };

    auto unpause = [&]() {                       // a newly opened game should start running
        paused = false;
        auto_paused = false;
        if (audio_device > 0) SDL_PauseAudioDevice(audio_device, 0);
    };

    auto load_rom = [&](const char* path) {
        if (jedgb_load_rom(gb, path)) {
            if (audio_device > 0) SDL_ClearQueuedAudio(audio_device);
            apply_gain();
            input.applied = 0xFF;                        // force re-sync of held buttons into the new machine
            apply_input(gb, input);
            rom_loaded = true;
            unpause();
            bar.close();
            set_status(std::string("Loaded ") + jedgb_get_title(gb));
        } else {
            set_status("Could not load that ROM");
        }
    };

    // Drop every held button, so nothing stays stuck while a dialog or menu has the input
    auto release_input = [&]() {
        input.kb = 0; input.pad = pad_buttons | pad_stick; ff_key = false; rw_key = false;
        jedgb_touch_release_all(gb);
        apply_input(gb, input);
    };

    auto pick_rom = [&]() {
#if JEDGB_MOBILE
        release_input();
        if (!jedgb_mobile_pick_rom(window)) set_status("Could not open the file picker");
        return;                        // the chosen file arrives later as SDL_DROPFILE
#endif
        const bool opened = open_rom_dialog(gb, window, renderer);
        release_input();               // keys or touches released while a dialog was open never reached the game
        if (opened) {
            rom_loaded = true;
            unpause();
            if (audio_device > 0) SDL_ClearQueuedAudio(audio_device);
            apply_gain();
            set_status(std::string("Loaded ") + jedgb_get_title(gb));
        } else {
            set_status("No ROM opened");
        }
    };

    auto save_slot = [&]() {
        const std::string p = state_path(gb, slot);
        if (p.empty()) set_status(rom_loaded ? "Can't save state (ROM has no file path)" : "Open a ROM first");
        else set_status(jedgb_save_state(gb, p.c_str()) ? "State saved (slot " + std::to_string(slot) + ")"
                                                        : "Saving state failed");
    };

    std::string undo_file;                       // the moment before the last state load

    auto load_slot = [&]() {
        const std::string p = state_path(gb, slot);
        if (p.empty()) { set_status(rom_loaded ? "Can't load state (ROM has no file path)" : "Open a ROM first"); return; }
        const std::string undo = rom_base_path(gb) + ".undo.tmp";   // where we are now, for F8
        const std::string pending = rom_base_path(gb) + ".undo-new.tmp";   // keeps the old undo if the load fails
        std::remove(pending.c_str());
        const bool kept = jedgb_save_state(gb, pending.c_str());
        if (jedgb_load_state(gb, p.c_str())) {
            if (!undo_file.empty()) std::remove(undo_file.c_str());
            std::remove(undo.c_str());                  // also needed for rename() to succeed on Windows
            undo_file = kept && std::rename(pending.c_str(), undo.c_str()) == 0 ? undo : "";
            std::remove(pending.c_str());
            if (audio_device > 0) SDL_ClearQueuedAudio(audio_device);
            set_status("State loaded (slot " + std::to_string(slot) + ")");
        } else {
            std::remove(pending.c_str());
            set_status("No valid state in slot " + std::to_string(slot));
        }
    };


    auto undo_load = [&]() {
        if (undo_file.empty() || undo_file != rom_base_path(gb) + ".undo.tmp" || !jedgb_load_state(gb, undo_file.c_str())) {
            set_status("Nothing to undo");
            return;
        }
        std::remove(undo_file.c_str());
        undo_file.clear();
        if (audio_device > 0) SDL_ClearQueuedAudio(audio_device);
        set_status("Load undone");
    };

    // Keys that throw progress away must be pressed twice within two seconds
    SDL_Keycode armed_key = 0;
    Uint32 armed_until = 0;
    auto confirmed = [&](SDL_Keycode k, const char* prompt) {
        const Uint32 now = SDL_GetTicks();
        if (armed_key == k && now < armed_until) { armed_key = 0; return true; }
        armed_key = k; armed_until = now + 2000;
        set_status(prompt);
        return false;
    };

    // Fill in a menu that has just opened, and carry out what was picked in it
    auto after_toolbar = [&](const toolbar::Command& cmd, toolbar::Toolbar::Panel before) {
        const auto now = bar.open_panel();
        if (now != before && now != toolbar::Toolbar::NONE) {
            release_input();
            if (now == toolbar::Toolbar::SAVE || now == toolbar::Toolbar::LOAD) bar.set_slots(scan_slots(gb), slot);
            if (now == toolbar::Toolbar::ABOUT) bar.set_about(about_lines(gb));
        }
        switch (cmd.action) {
            case toolbar::Action::OpenRom:  pick_rom(); break;
            case toolbar::Action::SaveSlot: slot = cmd.slot; save_slot(); break;
            case toolbar::Action::LoadSlot: slot = cmd.slot; load_slot(); break;
            case toolbar::Action::None: break;
        }
    };

    auto bar_press = [&](float x, float y) {
        toolbar::Command cmd;
        const auto before = bar.open_panel();
        if (!bar.pointer_down(x, y, cmd)) return false;
        after_toolbar(cmd, before);
        return true;
    };

    auto bar_key = [&](SDL_Keycode k) {
        toolbar::Command cmd;
        const auto before = bar.open_panel();
        if (!bar.key(k, cmd)) return false;
        after_toolbar(cmd, before);
        return true;
    };

    // Window coordinates (mouse events) to renderer pixels
    auto to_pixels = [&](int wx, int wy, float& x, float& y) {
        int ww = 0, wh = 0;
        SDL_GetWindowSize(window, &ww, &wh);
        x = ww > 0 ? (float)wx * out_w / ww : (float)wx;
        y = wh > 0 ? (float)wy * out_h / wh : (float)wy;
    };

    std::vector<int16_t> ff_audio;                       // stereo samples waiting to be sped up
    auto step_one_frame = [&](bool fast) {
        jedgb_step_frame(gb);
        static int16_t audio_buffer[8192];
        size_t n = jedgb_get_audio_samples(gb, audio_buffer, 8192);
        if (audio_device > 0 && n > 0) {
            if (!fast) {
                const Uint32 target = (Uint32)(AUDIO_RATE * GB_FRAME_SECONDS * AUDIO_TARGET_FRAMES) * 2 * sizeof(int16_t);
                Uint32 queued = SDL_GetQueuedAudioSize(audio_device);
                if (queued == 0) {                       // starting up or ran dry: rebuild the cushion
                    const std::vector<int16_t> silence(target / sizeof(int16_t), 0);
                    SDL_QueueAudio(audio_device, silence.data(), target);
                    queued = target;
                }
                if (queued < target * 3) {               // far too full: drop rather than lag
                    const auto out = pacing::match_rate(audio_buffer, n, queued, target);
                    SDL_QueueAudio(audio_device, out.data(), (Uint32)(out.size() * sizeof(int16_t)));
                }
            } else {
                // Play it FAST_FORWARD_FACTOR times as fast, so it sounds higher: each output
                // sample is the average of that many input samples (left and right separately).
                ff_audio.insert(ff_audio.end(), audio_buffer, audio_buffer + n);
                constexpr size_t GROUP = 2 * FAST_FORWARD_FACTOR;
                const size_t groups = ff_audio.size() / GROUP;
                std::vector<int16_t> out(groups * 2);
                for (size_t g = 0; g < groups; ++g)
                    for (size_t ch = 0; ch < 2; ++ch) {
                        int sum = 0;
                        for (size_t k = ch; k < GROUP; k += 2) sum += ff_audio[g * GROUP + k];
                        out[g * 2 + ch] = (int16_t)(sum / FAST_FORWARD_FACTOR);
                    }
                ff_audio.erase(ff_audio.begin(), ff_audio.begin() + (std::ptrdiff_t)(groups * GROUP));
                if (!out.empty()) SDL_QueueAudio(audio_device, out.data(), (Uint32)(out.size() * sizeof(int16_t)));
            }
        }
        ++total_frames; ++frame_count;
        if (debug && (frame_count % 60) == 0) {
            char status[256];
            jedgb_debug_status(gb, status, sizeof(status));
            std::cout << status << std::endl;
        }
    };

    while (running) {
        // Keep the toolbar and touch layout in sync with the real output size (rotation, resize)
        {
            int ow = 0, oh = 0, ww = 0, wh = 0;
            SDL_GetRendererOutputSize(renderer, &ow, &oh);
            SDL_GetWindowSize(window, &ww, &wh);
            if (ow != out_w || oh != out_h) {
                out_w = ow; out_h = oh;
                get_safe_insets(window, ow, oh, safe_l, safe_t, safe_r, safe_b);
            }
            pixel_ratio = ww > 0 ? (float)ow / ww : 1.0f;
            bar.set_auto_hide(fullscreen);
            bar.layout(ow, oh, pixel_ratio, safe_l, safe_t, safe_r);
            const int top = bar.bar_bottom();
            if (touch_ui && (ow != view_w || oh != view_h || top != view_top)) {
                view_w = ow; view_h = oh; view_top = top;        // the game and controls sit below the toolbar
                jedgb_touch_set_view(gb, (float)ow, (float)oh, safe_l, (float)top, safe_r, safe_b);
            }
        }

        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) running = false;

            // Don't let the game run on unattended while another window has the focus
            if (event.type == SDL_WINDOWEVENT && max_frames < 0) {
                if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST && rom_loaded && !paused) {
                    paused = auto_paused = true;
                    release_input();
                    if (audio_device > 0) SDL_PauseAudioDevice(audio_device, 1);
                    jedgb_flush_save(gb);
                    remember();
                } else if (event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED && auto_paused) {
                    unpause();
                }
            }

            if (event.type == SDL_DROPFILE) {
                load_rom(event.drop.file);
                SDL_free(event.drop.file);
            }

            // ---------------- toolbar ----------------
            if (event.type == SDL_MOUSEMOTION) {
                float x, y; to_pixels(event.motion.x, event.motion.y, x, y);
                bar.pointer_move(x, y);
                if (bar_mouse) continue;
            }
            if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT) {
                float x, y; to_pixels(event.button.x, event.button.y, x, y);
                bar_mouse = false;          // a dialog opened from the toolbar can swallow the release
                if (bar_press(x, y)) { bar_mouse = true; continue; }
            }
            if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT && bar_mouse) {
                bar_mouse = false;
                continue;
            }
            if (event.type == SDL_FINGERDOWN) {
                if (bar_press(event.tfinger.x * out_w, event.tfinger.y * out_h)) {
                    bar_fingers.insert((int64_t)event.tfinger.fingerId);
                    continue;
                }
            }
            if (event.type == SDL_FINGERMOTION && bar_fingers.count((int64_t)event.tfinger.fingerId)) continue;
            if (event.type == SDL_FINGERUP && bar_fingers.erase((int64_t)event.tfinger.fingerId)) continue;
            if (bar.is_open()) {                    // a menu or panel takes over keys and gamepad buttons
                if (event.type == SDL_KEYDOWN) {
                    const SDL_Keycode k = event.key.keysym.sym;
                    if (k == SDLK_F1) bar.close();
                    else bar_key(k);
                    continue;
                }
                if (event.type == SDL_CONTROLLERBUTTONDOWN) {
                    switch (event.cbutton.button) {
                        case SDL_CONTROLLER_BUTTON_DPAD_UP:   bar_key(SDLK_UP); break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN: bar_key(SDLK_DOWN); break;
                        case SDL_CONTROLLER_BUTTON_A:         bar_key(SDLK_RETURN); break;
                        case SDL_CONTROLLER_BUTTON_B:         bar_key(SDLK_ESCAPE); break;
                        default: break;
                    }
                    continue;
                }
            }

            // ---------------- gamepad ----------------
            switch (event.type) {
                case SDL_CONTROLLERDEVICEADDED:
                    if (!pad) pad = SDL_GameControllerOpen(event.cdevice.which);
                    break;
                case SDL_CONTROLLERDEVICEREMOVED:
                    if (pad && event.cdevice.which == SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad))) {
                        SDL_GameControllerClose(pad);
                        pad = nullptr; pad_buttons = pad_stick = 0; ff_pad = false; rw_pad = false;
                        stick_x = stick_y = 0;                       // or a held direction comes back on reconnect
                        for (int i = 0; i < SDL_NumJoysticks() && !pad; ++i)   // switch to another controller
                            if (SDL_IsGameController(i)) pad = SDL_GameControllerOpen(i);
                        input.pad = 0; apply_input(gb, input);
                    }
                    break;
                case SDL_CONTROLLERBUTTONDOWN:
                case SDL_CONTROLLERBUTTONUP: {
                    const bool down = (event.type == SDL_CONTROLLERBUTTONDOWN);
                    int bit = -1;
                    switch (event.cbutton.button) {
                        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: bit = 0; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:  bit = 1; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_UP:    bit = 2; break;
                        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:  bit = 3; break;
                        case SDL_CONTROLLER_BUTTON_A:
                        case SDL_CONTROLLER_BUTTON_Y:          bit = 4; break;
                        case SDL_CONTROLLER_BUTTON_B:
                        case SDL_CONTROLLER_BUTTON_X:          bit = 5; break;
                        case SDL_CONTROLLER_BUTTON_BACK:       bit = 6; break;
                        case SDL_CONTROLLER_BUTTON_START:      bit = 7; break;
                        case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: ff_pad = down; break;
                        case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:  rw_pad = down; break;
                    }
                    if (bit >= 0) {
                        if (down) pad_buttons |= (1 << bit); else pad_buttons &= ~(1 << bit);
                        input.pad = pad_buttons | pad_stick;
                        apply_input(gb, input);
                    }
                    break;
                }
                case SDL_CONTROLLERAXISMOTION:
                    if (event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX || event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
                        if (event.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) stick_x = event.caxis.value; else stick_y = event.caxis.value;
                        const int T = 12000;
                        pad_stick = (uint8_t)((stick_x > T ? 1 : 0) | (stick_x < -T ? 2 : 0) | (stick_y < -T ? 4 : 0) | (stick_y > T ? 8 : 0));
                        input.pad = pad_buttons | pad_stick;
                        apply_input(gb, input);
                    }
                    break;
                default: break;
            }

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

            // ---------------- keyboard ----------------
            if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
                const bool pressed = (event.type == SDL_KEYDOWN);
                const SDL_Keycode key = event.key.keysym.sym;

                int bit = key_to_bit(key);
                if (bit >= 0) {
                    if (pressed) input.kb |= (1 << bit); else input.kb &= ~(1 << bit);
                    apply_input(gb, input);
                }

                if (key == SDLK_TAB) ff_key = pressed;
                if (key == SDLK_r) rw_key = pressed;

                if (pressed && !event.key.repeat) {
                    if (key >= SDLK_0 && key <= SDLK_9) {
                        slot = key - SDLK_0;
                        set_status("State slot " + std::to_string(slot));
                    }
                    switch (key) {
                        case SDLK_ESCAPE: if (!rom_loaded || confirmed(key, "Press Esc again to quit")) running = false; break;

                        case SDLK_p:
                            paused = !paused;
                            auto_paused = false;
                            if (audio_device > 0) SDL_PauseAudioDevice(audio_device, paused ? 1 : 0);
                            if (paused) jedgb_flush_save(gb);
                            break;

                        case SDLK_m:
                            muted = !muted; apply_gain();
                            set_status(muted ? "Muted" : "Sound on");
                            break;
                        case SDLK_MINUS: case SDLK_KP_MINUS:
                            volume = std::max(0.0f, volume - 0.1f); muted = false; apply_gain();
                            set_status("Volume " + std::to_string((int)std::lround(volume * 100)) + "%");
                            break;
                        case SDLK_EQUALS: case SDLK_PLUS: case SDLK_KP_PLUS:
                            volume = std::min(2.0f, volume + 0.1f); muted = false; apply_gain();
                            set_status("Volume " + std::to_string((int)std::lround(volume * 100)) + "%");
                            break;

                        case SDLK_n:
                            {   // -1 (Auto) .. last; Shift goes backwards
                                const int total = jedgb_get_dmg_palette_count() + 1;
                                const int step = (event.key.keysym.mod & KMOD_SHIFT) ? total - 1 : 1;
                                palette = (palette + 1 + step) % total - 1;
                            }
                            jedgb_set_dmg_palette(gb, palette);
                            set_status(std::string("DMG palette: ") + jedgb_get_dmg_palette_name(palette));
                            break;
                        case SDLK_b:
                            show_sgb_border = !show_sgb_border;
                            set_status(show_sgb_border ? "SGB border shown" : "SGB border hidden");
                            break;
                        case SDLK_c:
                            color_correction = !color_correction;
                            jedgb_set_cgb_color_correction(gb, color_correction);
                            set_status(color_correction ? "GBC colour correction on" : "GBC colour correction off (raw colours)");
                            break;

                        case SDLK_i:
                            integer_scale = !integer_scale;
                            set_status(integer_scale ? "Integer scaling on" : "Integer scaling off");
                            break;
                        case SDLK_F11:
                            fullscreen = !fullscreen;
                            SDL_SetWindowFullscreen(window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                            break;
                        case SDLK_F12: {
                            std::string path;
                            if (!rom_loaded) { set_status("Open a ROM first"); break; }
                            set_status(save_screenshot(gb, path) ? "Screenshot: " + path : "Screenshot failed");
                            break;
                        }

                        case SDLK_F5: save_slot(); break;
                        case SDLK_F7: load_slot(); break;
                        case SDLK_F8: undo_load(); break;
                        case SDLK_F6:
                            if (rom_loaded && !confirmed(key, "Press F6 again to reset")) break;
                            if (jedgb_reset(gb)) {
                                if (audio_device > 0) SDL_ClearQueuedAudio(audio_device);
                                apply_gain();
                                set_status("Game reset");
                            } else set_status("Reset failed (no game loaded)");
                            break;

                        case SDLK_F1:
                            print_help();
                            release_input();
                            bar.open(toolbar::Toolbar::CONTROLS);
                            break;

                        case SDLK_o: pick_rom(); break;
                        default: break;
                    }
                }
            }
        }

        // ---------------- tilt (MBC7 games): W A S D or the right stick ----------------
        {
            const Uint8* keys = SDL_GetKeyboardState(nullptr);
            float tx = float(keys[SDL_SCANCODE_D]) - float(keys[SDL_SCANCODE_A]);
            float ty = float(keys[SDL_SCANCODE_W]) - float(keys[SDL_SCANCODE_S]);
            if (pad && tx == 0 && ty == 0) {
                const float x = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTX) / 32767.0f;
                const float y = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTY) / 32767.0f;
                if (std::fabs(x) > 0.15f) tx = x;          // dead zone
                if (std::fabs(y) > 0.15f) ty = -y;
            }
            jedgb_set_tilt(gb, tx, ty);
        }

        // ---------------- timing ----------------
        const Uint64 now_counter = SDL_GetPerformanceCounter();
        double dt = (double)(now_counter - last_counter) / (double)perf_freq;
        last_counter = now_counter;
        if (dt > 0.25) dt = 0.25;

        int frames_run = 0;
        const bool rewinding = rom_loaded && !bar.is_open() && (rw_key || rw_pad || jedgb_touch_rewind_held(gb));
        if (rewinding != was_rewinding) {
            if (audio_device > 0) SDL_ClearQueuedAudio(audio_device);
            ff_audio.clear();
            rewind_clock = REWIND_STEP_SECONDS;                 // react at once
            was_rewinding = rewinding;
        }
        if (rewinding) {                                        // works while paused too
            rewind_clock += dt;
            if (rewind_clock >= REWIND_STEP_SECONDS) {
                rewind_clock = std::min(rewind_clock - REWIND_STEP_SECONDS, REWIND_STEP_SECONDS);
                if (jedgb_rewind_step(gb)) set_status("<< Rewind " + std::to_string((int)jedgb_rewind_available(gb)) + "s left");
                else set_status("<< No more rewind");
            }
        } else if (!paused && rom_loaded && !bar.is_open()) {
            const bool ff = ff_key || ff_pad;
            if (ff != was_ff) {
                if (audio_device > 0) SDL_ClearQueuedAudio(audio_device);   // don't play stale audio around a speed change
                ff_audio.clear();
                was_ff = ff;
            }
            if (ff) {
                for (int i = 0; i < FAST_FORWARD_FACTOR; ++i) { step_one_frame(true); ++frames_run; }
            } else {
                frame_clock.frame = jedgb_get_frame_seconds(gb);
                frame_clock.snap = frame_clock.frame == GB_FRAME_SECONDS;
                for (int due = frame_clock.advance(dt); due > 0; --due) { step_one_frame(false); ++frames_run; }
            }
        }

        if (max_frames >= 0 && total_frames >= max_frames) running = false;

        // ---------------- video ----------------
        const uint32_t* fb = rom_loaded ? jedgb_get_framebuffer(gb) : nullptr;
        const uint32_t* border_fb = nullptr;
        if (rom_loaded && !touch_ui && border_texture && show_sgb_border && jedgb_is_sgb_active(gb))
            border_fb = jedgb_get_sgb_border_framebuffer(gb, nullptr, nullptr);

        if (touch_ui) SDL_SetRenderDrawColor(renderer, 24, 24, 28, 255);
        else          SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
        SDL_RenderClear(renderer);

        const int picture_top = fullscreen ? 0 : bar.bar_bottom();     // in fullscreen the bar floats over the game
        const int text_scale = std::max(1, (int)std::lround(2.0f * pixel_ratio));
        if (fb) {
            SDL_UpdateTexture(texture, nullptr, fb, GB_SCREEN_WIDTH * sizeof(uint32_t));
            if (border_fb) SDL_UpdateTexture(border_texture, nullptr, border_fb, 256 * sizeof(uint32_t));
            if (touch_ui) {
                float gx = 0, gy = 0, gw = 0, gh = 0;
                jedgb_touch_get_game_rect(gb, &gx, &gy, &gw, &gh);
                SDL_Rect dst{ (int)gx, (int)gy, (int)gw, (int)gh };
                SDL_RenderCopy(renderer, texture, nullptr, &dst);

                draw_touch_controls(renderer, gb);
            } else {
                const SDL_Rect dst = fit_picture(out_w, out_h, picture_top, border_fb ? 256 : GB_SCREEN_WIDTH,
                                                 border_fb ? 224 : GB_SCREEN_HEIGHT, integer_scale);
                SDL_RenderCopy(renderer, border_fb ? border_texture : texture, nullptr, &dst);
            }
        } else {
            const std::string hint = "Open a ROM or drop one here";
            const int s = std::max(1, std::min(text_scale, out_w / toolbar::text_width(hint, 1)));
            SDL_SetRenderDrawColor(renderer, 160, 165, 180, 255);
            toolbar::draw_text(renderer, hint, (out_w - toolbar::text_width(hint, s)) / 2, out_h / 2, s);
        }
        if (SDL_GetTicks() < g_status_until) draw_toast(renderer, g_status, out_w, out_h - (int)safe_b, text_scale);
        bar.draw(renderer);
        SDL_RenderPresent(renderer);
        if (frames_run > 0) ++fps_frames;                 // count new pictures shown, not frames emulated
        if (frames_run == 0) SDL_Delay(1);                // nothing to do this pass: don't spin

        // ---------------- housekeeping ----------------
        const Uint32 now_ms = SDL_GetTicks();
        if (now_ms - fps_mark >= 1000) {
            fps = fps_frames * 1000.0 / (now_ms - fps_mark);
            fps_frames = 0; fps_mark = now_ms;
        }
        if (now_ms - autosave_mark >= AUTOSAVE_MS) { jedgb_flush_save(gb); autosave_mark = now_ms; }

        char fpsbuf[32];
        std::snprintf(fpsbuf, sizeof(fpsbuf), "%.0f fps", fps);
        std::string title = "jedGB";
        if (jedgb_get_title(gb)[0]) title += std::string(" - ") + jedgb_get_title(gb);
        if (rom_loaded) title += jedgb_is_cgb(gb) ? " [GBC]" : (jedgb_is_sgb_active(gb) ? " [SGB]" : " [GB]");
        title += std::string(" | ") + fpsbuf;
        if (rewinding) title += " | REWIND";
        else if (paused) title += " | PAUSED";
        else if (ff_key || ff_pad) title += " | FAST-FORWARD";
        if (muted) title += " | MUTED";
        else if (std::fabs(volume - 1.0f) > 0.01f) title += " | Vol " + std::to_string((int)std::lround(volume * 100)) + "%";
        title += " | Slot " + std::to_string(slot);
        if (now_ms < g_status_until) title += " | " + g_status;
        if (title != last_title) { SDL_SetWindowTitle(window, title.c_str()); last_title = title; }
    }

    jedgb_flush_save(gb);
    remember();
    if (!undo_file.empty()) std::remove(undo_file.c_str());
    if (pad) SDL_GameControllerClose(pad);
    jedgb_destroy(gb);
    if (audio_device > 0) SDL_CloseAudioDevice(audio_device);
    if (border_texture) SDL_DestroyTexture(border_texture);
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    return 0;
}