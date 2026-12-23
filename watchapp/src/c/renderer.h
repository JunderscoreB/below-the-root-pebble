#pragma once
#include "game_types.h"

// Render top 20px HUD + 200x160 direct-framebuffer tilemap & sprites + overlays
void renderer_draw_frame(const GameContext *gc, GContext *ctx);
