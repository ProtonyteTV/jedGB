#pragma once
#include <SDL2/SDL.h>

// Opens the system document picker (Android / iOS). It returns at once; the chosen file is copied into
// the app's own storage and then arrives as an SDL_DROPFILE event, so saves and states sit beside it.
// Returns false if the picker could not be shown.
bool jedgb_mobile_pick_rom(SDL_Window* window);
