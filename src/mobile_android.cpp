#include "mobile.hpp"

// Handled by MainActivity.onUnhandledMessage (SDL reserves commands below 0x8000)
static constexpr Uint32 PICK_ROM_COMMAND = 0x8000;

bool jedgb_mobile_pick_rom(SDL_Window*) {
    return SDL_AndroidSendMessage(PICK_ROM_COMMAND, 0) == 0;
}
