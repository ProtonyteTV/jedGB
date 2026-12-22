# jedGB 27.0 "jedHeirloom"

A Game Boy, Game Boy Color and Super Game Boy emulator with an SDL2 frontend and an embeddable core with a C API. Written in C++20.

*An heirloom is something worth keeping exactly as it was, and worth handing on.* See [release.md](release.md) for everything new in 27.0.

## Features

* **Accuracy:** A dot-by-dot pixel fetcher that matches all 24 DMG mealybug-tearoom images. Known gaps are listed in [release.md](release.md).
* **Cartridges:** ROM only, MBC1, MBC2, MBC3 (with clock), MBC5, MBC6, MBC7, MMM01, HuC1, HuC3, Game Boy Camera and TAMA5.
* **Colour:** Game Boy Color games, Super Game Boy colours and borders, and selectable palettes for original Game Boy games.
* **Saves:** Crash-safe battery saves, `.bak` backups, 10 save-state slots, undo for the last state load and 60 seconds of rewind.
* **Frontend:** Toolbar, gamepad support, fast forward, screenshots, remembered settings and auto-pause.

## System requirements

| System | Needs |
| :--- | :--- |
| Windows (x86-64) | Windows 10 or later. Non-English file names need version 1903 or later |
| Linux (x86-64) | X11 or Wayland, and ALSA or PulseAudio for sound. A build made on Ubuntu 24.04 needs glibc 2.38 or later |
| macOS (Apple Silicon and Intel) | macOS 11 or later (builds from `build-macos.sh`) |

## Controls

| Action | Key |
| :--- | :--- |
| D-pad | Arrow keys |
| A / B | `Z` / `X` |
| Select / Start | `Backspace` / `Enter` |
| Open ROM | `O`, or drop a file on the window |
| Save / load state | `F5` / `F7` |
| Undo state load | `F8` |
| Choose slot | `0`–`9` |
| Reset / quit (press twice) | `F6` / `Esc` |
| Rewind / fast forward (hold) | `R` / `Tab` |
| Pause / mute / volume | `P` / `M` / `-` `=` |
| Next / previous palette | `N` / `Shift+N` |
| Colour correction / SGB border | `C` / `B` |
| Integer scaling / fullscreen | `I` / `F11` |
| Screenshot / controls list | `F12` / `F1` |

## Building

You need a C++20 compiler and CMake 3.20 or newer. For a normal build against your installed SDL2:

```bash
git clone https://github.com/jedPlatforms/jedGB.git
cd jedGB
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

## Static builds for distribution

**Ready-made static builds will be released on December 25, 2026.**

These link SDL2 into the app, so players don't have to install it. Run them from the `jedGB` folder.

### Linux (Ubuntu / Debian)

```bash
sudo apt install build-essential cmake curl libx11-dev libxext-dev libxrandr-dev \
  libxcursor-dev libxi-dev libwayland-dev libxkbcommon-dev libasound2-dev libpulse-dev

curl -LO https://github.com/libsdl-org/SDL/releases/download/release-2.30.9/SDL2-2.30.9.tar.gz
tar xzf SDL2-2.30.9.tar.gz

cmake -B build-static -DCMAKE_BUILD_TYPE=Release \
  -DJEDGB_SDL_SOURCE_DIR="$PWD/SDL2-2.30.9" -DSDL_SHARED=OFF -DSDL_STATIC=ON \
  -DCMAKE_EXE_LINKER_FLAGS="-static-libstdc++ -static-libgcc"
cmake --build build-static -j"$(nproc)"

mkdir -p dist/jedGB
cp build-static/jedGB README.md release.md LICENSE dist/jedGB/
cp SDL2-2.30.9/LICENSE.txt dist/jedGB/SDL2-LICENSE.txt
strip dist/jedGB/jedGB
tar czf jedGB-27.0-linux-x86_64.tar.gz -C dist jedGB
```

The C library stays dynamic. Build on the oldest distribution you want to support.

### Windows (MSYS2 UCRT64 terminal)

```bash
pacman -S --needed zip mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja mingw-w64-ucrt-x86_64-SDL2

cmake -B build-static -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-static

mkdir -p dist/jedGB
cp build-static/jedGB.exe README.md release.md LICENSE dist/jedGB/
cp /ucrt64/share/licenses/SDL2/LICENSE* dist/jedGB/
strip dist/jedGB/jedGB.exe
(cd dist && zip -r ../jedGB-27.0-windows-x86_64.zip jedGB)
```

Check for extra DLLs before you share it. This should list none from MSYS2 (no `SDL2.dll` or `lib*.dll`):

```bash
objdump -p build-static/jedGB.exe | grep "DLL Name"
```

### macOS

```bash
xcode-select --install
brew install cmake
bash build-macos.sh
```

This builds SDL2 and a universal (Apple Silicon and Intel) binary for macOS 11 or later, and packs it as `jedGB-27.0-macos-universal.tar.gz`. The script has not yet been run on a Mac.

The result is a command-line binary with only an ad-hoc signature. macOS will block or warn people who download it unless you sign it with a Developer ID and notarize it.

### Phones

See [android/README.md](android/README.md) and [ios/README.md](ios/README.md). These projects have not yet been built or run.

## Running the tests

The tests need no ROMs and no window. From the `jedGB` folder (Linux or MSYS2):

```bash
g++ -std=c++20 -O1 -Iinclude src/apu.cpp src/bus.cpp src/cartridge.cpp src/cpu.cpp \
  src/mappers.cpp src/ppu.cpp src/sgb.cpp src/touch_controls.cpp \
  src/tinyfiledialogs.c tests/test.cpp -o jedgb_test
./jedgb_test
```

The run writes scratch files into the current folder.

## Embedding the core

Compile `apu`, `bus`, `cartridge`, `cpu`, `mappers`, `ppu`, `sgb`, `touch_controls` and `jedgb_api` from `src/` (desktop builds also need `tinyfiledialogs.c`), with `include/` on the include path. The API is in `include/jedgb_api.h`.

```cpp
#include "jedgb_api.h"

JedGBContext* gb = jedgb_create();
if (jedgb_load_rom(gb, "game.gb")) {
    jedgb_step_frame(gb);                                      // one frame
    const uint32_t* pixels = jedgb_get_framebuffer(gb);        // 160x144 RGBA
}
jedgb_destroy(gb);
```

On Windows, paths are UTF-8 only if your program declares it, as `windows/jedgb.manifest` does.

## License

Distributed under the MIT License. See `LICENSE` for details. No games or boot ROMs are included.