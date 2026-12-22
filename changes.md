# changes.md

## OAM DMA buses and FF50

### src/bus.cpp, include/bus.hpp
- OAM DMA now blocks only OAM and the bus it copies from. With a VRAM source, ROM and work RAM stay usable, and the other way round. A read on the busy bus returns the byte being copied; a write is ignored.
- On CGB, work RAM is treated as a separate bus.
- DMG: FF50 reads 0xFF (it was 0xFE).

### Checked
- Mooneye acceptance: 56 of 75 pass (was 46). gbmicrotest: 301 of 513, unchanged.
- mealybug DMG 24/24, `dmg-acid2` and Blargg CPU/timing tests pass. `tests/test.cpp`: 542 passed.

---

## Minor bug fixes (CPU, OAM DMA, timer, registers)

### src/cpu.cpp
- `DI` directly after `EI` no longer leaves interrupts enabled.
- Interrupt dispatch picks its vector after pushing the high byte, so a push that overwrites IE changes or cancels it.

### src/bus.cpp, include/bus.hpp
- OAM DMA: I/O registers and IE stay reachable (before, IF read as 0xFF during a transfer).
- OAM DMA: memory locks one M-cycle later, unlocks one M-cycle later, and stays locked through a restart.
- OAM DMA: FF46 reads back the last value written; sources E000-FFFF read work RAM.
- Timer: in the reload cycle a TIMA write is ignored and a TMA write also reaches TIMA.
- LY (FF44) is read-only; writing it used to reset the line counter.
- The LY=LYC flag is no longer cleared when the LCD is switched off.
- FF03, FF08-FF0E and (DMG) FF4C-FF7F without a register read 0xFF.

### Checked
- Mooneye acceptance: 13 more pass. gbmicrotest: 2 more pass. None that passed before fail.
- mealybug DMG 24/24 and `dmg-acid2` exact. `tests/test.cpp`: 542 passed, 0 failed. CMake build succeeds.

---

## DMG mealybug-tearoom: 21 wrong pixels to 0

Goal: fix the known issues on mid-line timing and `intr_1_2_timing-GS`.

### src/ppu.cpp (DMG only; CGB behaviour is unchanged)
- `PPU::dot`: no blank pixel when the window is switched off while its own first tile is loading.
- `PPU::dot`: a window re-enabled on the exact dot WX matches starts one pixel later.
  These two fix `m3_lcdc_win_en_change_multiple_wx` (13 pixels).
- `PPU::output_pixel`: the pixel at x = 0 reads the BG and OBJ enable bits one dot newer.
  Fixes `m3_lcdc_bg_en_change` (4) and both `m3_lcdc_obj_en_change` images (2 each).
  This rule was fitted to the screenshots; it is not confirmed by hardware documentation.

### release.md
- Updated Accuracy, Known issues and Testing.

### Not fixed
- Mooneye `intr_1_2_timing-GS` still fails (trade-off with gbmicrotest, described in release.md).

### Checked
- mealybug DMG 24/24 and `dmg-acid2` exact. Mooneye acceptance and gbmicrotest results are identical test by test.
- `tests/test.cpp`: 542 passed, 0 failed.
- `tests/reg.cpp`: the CGB hash is unchanged. The DMG hash changes: 13 of 200 frames differ by one pixel at x = 0, from the new first-pixel rule (that ROM rewrites LCDC mid-frame).

---

## Rewind, Android and iOS

- `include/rewind.hpp` (new): snapshot history stored as differences.
- `src/jedgb_api.cpp`: rewind capture and step; no tinyfiledialogs on phones.
- Compact states (`state.hpp`, `ppu.cpp`) leave the picture out; the save-state file format is unchanged.
- `touch_controls`: REWIND button. `main.cpp`: R / LB / touch, save on backgrounding.
- `include/mobile.hpp`, `src/mobile_android.cpp`, `src/mobile_ios.mm`, `android/`, `ios/` (new).
- `CMakeLists.txt`: Android and iOS targets, `JEDGB_SDL_SOURCE_DIR`.

---

## Toolbar

### src/toolbar.cpp, include/toolbar.hpp (new)
- `toolbar::Toolbar`: the bar, the save / load slot menus and the Controls and About panels, drawn with plain SDL. It reports a `Command`; `main.cpp` does the work.

### src/main.cpp
- The picture is now placed by `fit_picture` below the bar, replacing SDL's logical size (and `SDL_RenderSetIntegerScale`).
- The window is 28 points taller, so the game still opens at 4x.
- Cancelling the picker at launch keeps the window open.
- `pick_rom`, `save_slot`, `load_slot` are shared by the keys and the toolbar. Status messages are also drawn over the picture.
- Touch UI: the toolbar's height is added to the top inset.

### include/font5x7.hpp (new)
- The 5x7 font, moved out of `main.cpp` so every platform has it.

### CMakeLists.txt
- Adds `src/toolbar.cpp`.

---

## MBC7 and HuC3 save file compatibility

Goal: fix the known issue "MBC7 and HuC3 `.sav` files may not be compatible with other emulators".
Checked against the mGBA and SameBoy sources. The two do not agree with each other, so both are supported.

### src/cartridge.cpp, include/cartridge.hpp
- `Cartridge::SaveFormat { MGBA, SameBoy }`, `set_save_format()`. Default is mGBA.
- HuC3 clock trailer: written as mGBA (128 bytes of chip memory + u64 time = 136 bytes) or SameBoy (u64 time, minute, day, alarm minute, alarm day, alarm on = 17 bytes). Read from either, or from the jedGB 2.0.0 trailer (274 bytes), told apart by size (`huc3_load_trailer`, `huc3_make_trailer`). A SameBoy clock marked "never set" stays unset. Time spent closed is added on load.
- MBC7: EEPROM words are kept high byte first in memory (and in mGBA files). SameBoy files hold them low byte first, so they are swapped on load and save when SameBoy is chosen. The byte order cannot be detected from the file.
- MBC3 clock trailer is unchanged (it is still jedGB's own layout, see release.md).

### src/jedgb_api.cpp, include/jedgb_api.h, src/main.cpp
- `jedgb_set_save_format(ctx, JEDGB_SAVE_MGBA | JEDGB_SAVE_SAMEBOY)`; call before loading a ROM.
- `--save-format mgba|sameboy` on the command line.

### tests/test.cpp
- New `test_mapper_saves()`: MBC7 byte order both ways; HuC3 reading the mGBA, SameBoy and old jedGB layouts; writing both formats and reading them back with the other setting; unset SameBoy clock. The file now opens `Cartridge`'s private members for this (`#define private public`). 309 checks pass.

### Not done
- Not tried in the real mGBA or SameBoy, with a real MBC7 or HuC3 game, or against BGB and other emulators.
- MBC3 RTC save layout.

---

## PPU mid-line timing (v27.0)

Goal: fix the known issue "Mid-line timing is still not dot-exact".
Result on the 24 DMG mealybug-tearoom images: 62,103 -> 1,408 wrong pixels, 0 -> 11 exact.

### src/bus.cpp, include/bus.hpp
- Mode 3 starts at dot 84 (`Bus::MODE3_START`) instead of 80; STAT reads mode 2 until then.
- H-Blank STAT interrupt is raised `M0_IRQ_EARLY` (4) dots before the mode bits change (`m0_irq_sent_`).
- DMG: the mode 2 STAT source also fires when line 144 begins.
- DMG start-up: `load_boot_logo()` puts the header logo, the (R) tile and the boot tile map in VRAM when no boot ROM runs.
- Save-state restore uses `MODE3_START`.

### src/ppu.cpp, include/ppu.hpp
- New `delayed_regs()`: per-register write delays (see release.md) and the DMG BGP old|new glitch.
- Lines start at x = -8 with 8 off-screen pixels; a window with WX < 7 is matched at `lx + 7 == WX` (removed `window_skip`).
- Window can restart within a line after being switched off; each start takes the next window row (`window_row`, `window_line` now counts starts). One blank pixel when it restarts at a tile boundary.
- `output_pixel(bool blank)`, `pixels_out()`.
- Save states keep the window line as it was at the start of a half-drawn line.

### src/cpu.cpp
- WX writes are applied at the start of the write cycle like the other drawing registers.

### tests/test.cpp
- Fixed to build again (`Bus::mode3_pixels` was removed): pixel positions are recorded from the PPU, and offsets follow `MODE3_START`.
- Serial checks no longer clock the machine twice (`CPU::step()` already advances it).
- New `test_dmg_video()`: boot logo VRAM and the VBlank STAT interrupt. 253 checks pass.

### Not done
- CGB mid-line timing is unverified; mealybug CGB images were not compared.
- Remaining mealybug diffs: scy_change, tile_sel_change, window_timing_wx_0, obj_en_change_variant, win_en_change_multiple_wx and a few small ones.


---

## PPU mid-line timing, second pass

DMG mealybug-tearoom: 1,408 -> 21 wrong pixels, 11 -> 20 exact.

- `src/ppu.cpp`, `include/ppu.hpp`: background fetcher runs during sprite fetches (removed the off-screen sprite special case); `read_sprite_byte()`; DMG sprite byte sampling, sprite-size delay, fetch cancel and WX = 0 delay.
- `src/bus.cpp`: DMG line 0 mode 2 STAT interrupt 4 dots later.
- `tools/mealybug.py`, `tools/mealybug_win.py`: skip `mobile_android.cpp`, which had broken the build.
- DMG window: switch-off applies at the next tile fetch; blank-pixel glitch.
- Known regression: Mooneye `intr_1_2_timing-GS`.
