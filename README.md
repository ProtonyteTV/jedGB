# jedGB (v2.0.0 Release)

🎄 **jedPlatforms is going on a Christmas and New Year break, but jedGB will keep getting updates during the break!** 🎆

A lightweight, clean, cross-platform **Game Boy (DMG-01) and Game Boy Color (CGB)** emulator engine and developer SDK written in modern C++20 and powered by SDL2.

**jedGB** implements the core components of the Game Boy hardware: a Sharp-LR35902 CPU interpreter, memory-mapped I/O with OAM DMA and PPU lockouts, a scanline PPU with full Game Boy Color support, a band-limited 4-channel APU modeled on the DMG/CGB sound hardware, MBC1/MBC3/MBC5 cartridges with battery saves and a real-time clock, and a C-compatible developer API for integration across **Windows, macOS, Linux, iOS, and Android**.

---

## ✨ Features

| | |
| :--- | :--- |
| **Game Boy + Game Boy Color** | DMG games with selectable palettes; CGB games with 8+8 color palettes, VRAM/WRAM banking, double-speed mode, HBlank/general DMA, and CGB sprite/background attributes |
| **Sound** | Band-limited synthesis (no aliasing), frequency sweep, full frame sequencer, DMG/CGB differences, stereo panning |
| **Save states** | 10 slots per game, versioned and checksummed, bit-exact restore |
| **Battery saves** | `.sav` files written automatically (RAM + MBC3 real-time clock) |
| **Quality of life** | Fast-forward, pause, volume/mute, integer scaling, fullscreen, screenshots, drag-and-drop ROMs |
| **Input** | Keyboard, gamepad (SDL GameController), and on-screen touch controls for mobile |
| **Pacing** | Game speed is driven by the sound card, so it runs at the true 59.73 fps on any display |

---

## 🛠️ Architectural Blueprint

The emulator is split into decoupled core components wrapped by an `extern "C"` API (`jedgb_api.h`), so the engine can run as the standalone SDL2 app or as a library inside your own frontend:

```
        +-----------------------------------+
        |          Frontend / Host          |
        |   (SDL2 app, Swift, Kotlin, ...)  |
        +-----------------+-----------------+
                          | C API (jedgb_api.h)
                          v
+---------------+   +-------------+   +---------------+
|  CPU          |<->|  Bus        |<->|  PPU          |
|  cpu.cpp      |   |  bus.cpp    |   |  ppu.cpp      |
+---------------+   +------+------+   +---------------+
                           |
              +------------+------------+
              v                         v
      +---------------+         +---------------+
      |  APU          |         |  Cartridge    |
      |  apu.cpp      |         |  cartridge.cpp|
      +---------------+         +---------------+
```

### Core Components

*   **C Developer API (`jedgb_api.h` / `jedgb_api.cpp`)**: `extern "C"` ABI for custom frontends. ROM loading from a path or memory buffer, framebuffer and audio extraction, input, touch controls, save states, display and audio options, and a native desktop ROM picker.
*   **CPU (`cpu.cpp`)**: Complete instruction set with accurate flags, interrupt prioritization, the `HALT` bug, delayed `EI`, and the CGB `STOP` speed switch. Starts from the correct post-boot register values for DMG or CGB.
*   **System Bus (`bus.cpp`)**: Address decoding for ROM banks, external RAM, banked VRAM/WRAM (CGB), HRAM, timers, joypad, and CGB registers (`KEY1`, `VBK`, `SVBK`, `HDMA1-5`, palette ports, IR port). 160-cycle OAM DMA with CPU lockout, the 16-bit divider/`TIMA` falling-edge timer network with reload delay, and PPU memory lockouts.
*   **PPU (`ppu.cpp`)**: Line-based renderer driven by the four LCD modes (2, 3, 0, 1) with rising-edge `STAT` interrupts. Background, window with internal line counter, sprites (10 per line, 8x8/8x16, DMG and CGB priority rules), and CGB tile attributes (flip, bank, palette, BG-to-OAM priority). Seven DMG palettes and optional CGB color correction.
*   **APU (`apu.cpp`)**: See [Sound Engine](#-sound-engine).
*   **Cartridge (`cartridge.cpp`)**: MBC1 (basic), MBC3 with real-time clock, MBC5 (including rumble carts), battery-backed RAM saved to `.sav`, and byte-buffer loading for mobile.
*   **Save states (`state.hpp`)**: A small two-way serializer; every component implements one `serialize()` used for both saving and loading.

---

## 🔊 Sound Engine

The APU models the DMG/CGB sound hardware and renders it with band-limited synthesis (the same approach used by Blargg's `gb_snd_emu`, implemented from scratch for jedGB). Every change in a channel's output is added as a band-limited step at its exact clock time rather than sampling the square waves at 44.1 kHz, which removes aliasing. The output is then passed through the console's DC-blocking high-pass filter.

*   **Channel 1 / 2**: Four duty cycles, volume envelope, length counter. Channel 1 has the full frequency sweep, including the overflow check and negate-mode quirk.
*   **Channel 3**: 32-sample wave RAM, volume shift, DAC enable. Wave RAM access while playing behaves differently on DMG and CGB.
*   **Channel 4**: 15-bit and 7-bit LFSR noise.
*   **Frame sequencer**: 512 Hz length / sweep / envelope clocks, including the extra-length-clock and envelope "zombie mode" quirks.
*   **Mixer**: `NR50` master volume and `NR51` stereo routing, `NR52` power control with register read masks, and register clearing on power-off (DMG keeps length counters, CGB clears them).
*   **CGB**: `PCM12` / `PCM34` (`0xFF76` / `0xFF77`) digital output registers.
*   **Output**: 44.1 kHz stereo `int16`. APU timing is independent of CGB double-speed mode.

---

## 🌐 Cross-Platform Implementation Strategy

### 1. C ABI Abstraction Layer
Core C++ objects (`Bus`, `CPU`, `PPU`, `APU`, `Cartridge`) live behind an opaque `JedGBContext*`. Swift (iOS), Kotlin/JNI (Android), Rust, and C# can call `jedgb_*` directly without name-mangling issues.

### 2. In-Memory ROM Streaming
Mobile sandboxes (`content://` URIs on Android, scoped URLs on iOS) can't always hand you a file path, so `jedgb_load_rom_buffer` accepts raw ROM bytes from memory.

### 3. Native Desktop ROM Picker
`jedgb_open_rom_picker_dialog` uses the native Windows open-file dialog (`GetOpenFileNameA`, `comdlg32`). On macOS and Linux the picker is currently a stub that returns "no file", so pass the ROM path on the command line or drag a file onto the window.

### 4. Universal Input (`main.cpp`)
The SDL2 frontend handles windowing, high-DPI scaling, keyboard, gamepads, and multi-touch with a built-in on-screen controller that adapts to portrait/landscape and safe-area insets.

### 5. CMake Build
`CMakeLists.txt` builds the `jedGB` executable linked against SDL2. To embed the engine in another app, build every source file **except `main.cpp`** into a library and use `jedgb_api.h` as the interface.

---

## 📊 Emulation Accuracy & Status

| Subsystem | Hardware Behavior | Status |
| :--- | :--- | :--- |
| **PPU Mode Timings** | 4-mode cycle transitions (2, 3, 0, 1) with rising-edge STAT interrupts | ✅ Implemented |
| **Memory Lockouts** | VRAM locked in Mode 3; OAM locked in Modes 2 and 3 while the LCD is on | ✅ Implemented |
| **OAM DMA** | 160 M-cycle transfer with HRAM-only CPU access | ✅ Implemented |
| **Timers** | 16-bit divider, falling-edge `TIMA`, 4-cycle `TMA` reload delay | ✅ Implemented |
| **Joypad** | Active-low matrix (`0xFF00` bits 4/5) with edge-triggered interrupt | ✅ Implemented |
| **Game Boy Color** | Palettes, banked VRAM/WRAM, double speed, HDMA, CGB attributes | ✅ Implemented |
| **APU** | 4 channels, sweep, frame sequencer, DMG/CGB differences, band-limited output | ✅ Implemented |
| **MBC1 / MBC3 / MBC5** | ROM/RAM banking, MBC3 RTC, rumble-cart masking | ✅ Implemented |
| **Save states** | Whole-machine snapshot, versioned + checksummed | ✅ Implemented |

### Known Limitations

*   The PPU renders each scanline when it enters H-Blank, so effects that change registers in the *middle* of a line are not reproduced.
*   The CPU is not stalled during HDMA transfers, and the first HBlank-DMA block is not copied immediately when started inside H-Blank.
*   MBC1 banking mode (large 1 MB+ MBC1 ROMs) is not implemented. MBC2 and other rare mappers are not supported.
*   No boot ROM (the emulator starts from the post-boot state), no serial link cable, and no Super Game Boy features.
*   The APU has been checked for pitch, harmonic content, register behavior, and timing, but it has not been run against the full Blargg `dmg_sound` / `cgb_sound` test suites. Some obscure timing details are from documentation and may differ slightly from hardware.
*   Games loaded with `jedgb_load_rom_buffer` store their battery RAM in `savegame.sav` in the working directory and do not load an existing save automatically.

---

## 🚀 Building

### Prerequisites
*   A **C++20** compiler (GCC, Clang, or MSVC)
*   **SDL2** development libraries
*   **CMake** 3.20 or newer

### Project layout

```
jedGB/
  CMakeLists.txt
  include/    apu.hpp  bus.hpp  cartridge.hpp  cpu.hpp  ppu.hpp  state.hpp
              touch_controls.hpp  jedgb_api.h  tinyfiledialogs.h
  src/        main.cpp  bus.cpp  cpu.cpp  ppu.cpp  cartridge.cpp  apu.cpp
              touch_controls.cpp  jedgb_api.cpp  tinyfiledialogs.c
```

### Linux / macOS

```bash
git clone https://github.com/jedPlatforms/jedGB.git
cd jedGB

# Linux: sudo apt install build-essential cmake ninja-build libsdl2-dev
# macOS: brew install cmake ninja sdl2

cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
./build/jedGB path/to/game.gbc
```

### Windows (VS Code + MSYS2)

1.  Install [MSYS2](https://www.msys2.org), then in the **MSYS2 UCRT64** shell run:
    ```bash
    pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-SDL2 mingw-w64-ucrt-x86_64-gdb
    ```
2.  Add `C:\msys64\ucrt64\bin` to your `PATH` (or set it in VS Code's `terminal.integrated.env.windows` and `cmake.environment`).
3.  Install the **C/C++** and **CMake Tools** extensions in VS Code, open the project folder, and choose the **[Unspecified]** kit.
4.  Build with **F7** or:
    ```powershell
    cmake -S . -B build -G Ninja
    cmake --build build
    .\build\jedGB.exe
    ```

Running with no ROM argument opens the native file picker on Windows.

### Command-line options

| Option | Meaning |
| :--- | :--- |
| `game.gb` / `game.gbc` | ROM to load |
| `--touch` | Show the on-screen touch controls (use the mouse as a finger on desktop) |
| `--debug` | Print an emulator status line once per second |
| `--frames N` | Run N frames and exit (useful for automated tests) |

---

## 🎮 Controls

### Game Boy buttons

| Game Boy Button | Keyboard | Gamepad |
| :--- | :--- | :--- |
| **D-Pad** | Arrow keys | D-pad or left stick |
| **A** | `Z` | `A` / `Y` |
| **B** | `X` | `B` / `X` |
| **SELECT** | `Backspace` | `Back` |
| **START** | `Enter` | `Start` |

### Emulator hotkeys

| Key | Action |
| :--- | :--- |
| `F5` / `F7` | Save / load state in the current slot |
| `0` – `9` | Select state slot |
| `F6` | Reset the game |
| `Tab` (hold) / gamepad `RB` | Fast-forward (4x) |
| `P` | Pause |
| `M` | Mute |
| `-` / `=` | Volume down / up |
| `N` | Next DMG palette |
| `C` | Toggle Game Boy Color color correction |
| `I` | Integer scaling |
| `F11` | Fullscreen |
| `F12` | Screenshot (`.bmp` next to the ROM) |
| `F1` | Print the controls to the console |
| `O` | Open a ROM (Windows) |
| `Esc` | Quit |

You can also **drag and drop** a ROM onto the window. Save states are stored beside the ROM as `game.state0` … `game.state9`; battery saves as `game.sav`.

---

## 🧩 Developer API

```c
#include "jedgb_api.h"

JedGBContext* gb = jedgb_create();

// Load a ROM from a path or from memory
jedgb_load_rom(gb, "game.gbc");
// jedgb_load_rom_buffer(gb, bytes, size);

for (;;) {
    jedgb_set_button(gb, 4 /* A */, a_is_down);        // 0 Right 1 Left 2 Up 3 Down 4 A 5 B 6 Select 7 Start

    jedgb_step_frame(gb);                              // one frame (~59.73 Hz)

    const uint32_t* fb = jedgb_get_framebuffer(gb);    // 160x144, 0xRRGGBBAA
    int16_t audio[8192];
    size_t n = jedgb_get_audio_samples(gb, audio, 8192); // interleaved stereo, 44.1 kHz
    // ... present fb, queue audio ...
}

jedgb_destroy(gb);                                     // also flushes the battery save
```

| Area | Functions |
| :--- | :--- |
| **Lifecycle** | `jedgb_create`, `jedgb_destroy`, `jedgb_reset` |
| **ROM loading** | `jedgb_load_rom`, `jedgb_load_rom_buffer`, `jedgb_open_rom_picker_dialog` |
| **Emulation** | `jedgb_step_frame`, `jedgb_get_framebuffer`, `jedgb_get_audio_samples`, `jedgb_set_button` |
| **Touch controls** | `jedgb_touch_set_view`, `jedgb_touch_event`, `jedgb_touch_release_all`, `jedgb_touch_get_controls`, `jedgb_touch_get_game_rect` |
| **Save states** | `jedgb_save_state(ctx, path)`, `jedgb_load_state(ctx, path)` — refuses states from another ROM or a damaged file, and leaves the running game untouched on failure |
| **Saves** | `jedgb_flush_save` |
| **Game info** | `jedgb_get_title`, `jedgb_get_rom_path`, `jedgb_is_cgb` |
| **Display** | `jedgb_set_dmg_palette`, `jedgb_get_dmg_palette_count`, `jedgb_get_dmg_palette_name`, `jedgb_set_cgb_color_correction` |
| **Audio** | `jedgb_set_audio_gain` (1.0 = default) |
| **Debug** | `jedgb_debug_status` |

---

## 📜 Development Notes

One emulated frame is 70,224 PPU clocks. The frame loop feeds each CPU step's cycles to the other components; PPU and APU clocks do not speed up in CGB double-speed mode, so the loop counts in half-cycles to keep a frame the same length in real time:

```cpp
constexpr int UNITS_PER_FRAME = 70224 * 2;
int units = 0;
while (units < UNITS_PER_FRAME) {
    int cycles = cpu.step();                            // CPU cycles at the current speed
    bool dbl = bus.is_double_speed();
    bus.tick(cycles);
    int ppu_apu_cycles = dbl ? cycles / 2 : cycles;     // PPU / APU stay at 4.19 MHz
    ppu.tick(ppu_apu_cycles);
    apu.tick(ppu_apu_cycles);
    units += dbl ? cycles : cycles * 2;
}
apu.end_frame();                                        // flush this frame's audio
```

The standalone frontend queues audio into SDL and steps a new frame whenever fewer than about three frames of sound are buffered. That keeps video and audio locked to each other at the correct speed, independent of the monitor's refresh rate.

---

## 📝 License

Distributed under the MIT License. See `LICENSE` for details.
