#include "renderer.h"
#include "world_data.h"
#include <stdio.h>
#include <string.h>

// True 16-color C64 palette mapped to crisp native Pebble 64-color ARGB8 values
static const uint8_t s_c64_to_pebble[16] = {
  GColorBlackARGB8,              // 0: Black
  GColorWhiteARGB8,              // 1: White
  GColorDarkCandyAppleRedARGB8,  // 2: Red
  GColorCyanARGB8,               // 3: Cyan
  GColorPurpleARGB8,             // 4: Purple
  GColorIslamicGreenARGB8,       // 5: Green (leaves/foliage)
  GColorCobaltBlueARGB8,         // 6: Blue
  GColorYellowARGB8,             // 7: Yellow
  GColorChromeYellowARGB8,       // 8: Orange
  GColorWindsorTanARGB8,         // 9: Brown (tree trunks/branches)
  GColorSunsetOrangeARGB8,       // 10: Light Red
  GColorDarkGrayARGB8,           // 11: Dark Grey (underground rock)
  GColorLightGrayARGB8,          // 12: Grey
  GColorBrightGreenARGB8,        // 13: Light Green (vines/ladders)
  GColorPictonBlueARGB8,         // 14: Light Blue
  GColorWhiteARGB8,              // 15: Light Grey / Highlight
};

static inline uint8_t resolve_tile_color_ov(const GameContext *gc, const uint8_t *ov, uint8_t tid) {
  uint8_t c;
  if (tid >= 0x52 && tid <= 0x58) {
    c = ov[1];
  } else if (tid >= 0x59 && tid <= 0x72) {
    c = ov[2];
  } else if (tid >= 0x73 && tid <= 0x76) {
    c = ov[3];
  } else if (tid >= 0x77 && tid <= 0xB3 && ov[0] != 0) {
    c = ov[0];
  } else {
    c = gc->tile_colors[tid];
  }
  return s_c64_to_pebble[c & 0x0F];
}

// Blit a 64-byte BTROOT sprite (24x42px: 2 halves x 21 rows x 3 nibbles, 2px horizontal scale)
static void blit_sprite_24x42(GBitmap *fb, const uint8_t *spr64, int16_t screen_x,
                              int16_t view_y, uint8_t fg_argb, bool flip_x) {
  for (int half = 0; half < 2; half++) {
    int base_n = half * 64;
    for (int row = 0; row < 21; row++) {
      int vy = view_y + half * 21 + row;
      if (vy < 0 || vy >= VIEWPORT_H) continue;
      GBitmapDataRowInfo info = gbitmap_get_data_row_info(fb, (uint16_t)(VIEWPORT_Y + vy));
      for (int col = 0; col < 3; col++) {
        int nidx = base_n + row * 3 + col;
        uint8_t byte_val = spr64[nidx >> 1];
        uint8_t nib = (nidx & 1) ? (byte_val & 0x0F) : ((byte_val >> 4) & 0x0F);
        if (nib == 0) continue;
        for (int bit = 0; bit < 4; bit++) {
          if (nib & (8 >> bit)) {
            int local_x = (col * 4 + bit) * 2;
            int sx = flip_x ? (screen_x + 22 - local_x) : (screen_x + local_x);
            if (sx >= info.min_x && sx <= info.max_x && sx >= 0 && sx < VIEWPORT_W) {
              info.data[sx] = fg_argb;
            }
            if (sx + 1 >= info.min_x && sx + 1 <= info.max_x && sx + 1 >= 0 && sx + 1 < VIEWPORT_W) {
              info.data[sx + 1] = fg_argb;
            }
          }
        }
      }
    }
  }
}

static inline uint8_t npc_color_for_lock(uint8_t lock_flag) {
  if (lock_flag == 0xE2 || lock_flag == 0xE3) return GColorYellowARGB8;    // D'ol Nekom patrol
  if (lock_flag == 0xE0 || lock_flag == 0xE1) return GColorLightGrayARGB8; // D'ol Salaat patrol
  return GColorCyanARGB8;
}

static void render_viewport_fb(const GameContext *gc, GContext *ctx) {
  GBitmap *fb = graphics_capture_frame_buffer(ctx);
  if (!fb) return;

  const RoomState *rm = &gc->room;
  int16_t cam_x = gc->cam_x;
  int16_t cam_y = (gc->smooth_scroll && gc->mode != MODE_TITLE) ? gc->cam_y : 0;

  bool multi_room = gc->smooth_scroll && gc->mode != MODE_TITLE &&
                    (cam_x < 0 || cam_x > MAX_CAM_X || cam_y != 0);

  if (!multi_room) {
    if (cam_x < 0) cam_x = 0;
    if (cam_x > MAX_CAM_X) cam_x = MAX_CAM_X;
    cam_y = 0;
  }

  uint8_t bg_argb = (gc->mode == MODE_RESTING) ? GColorOxfordBlueARGB8 : GColorBlackARGB8;

  if (!multi_room) {
    int first_col = cam_x >> 3;
    int last_col = (cam_x + VIEWPORT_W - 1) >> 3;
    if (last_col >= ROOM_COLS) last_col = ROOM_COLS - 1;

    for (int vy = 0; vy < VIEWPORT_H; vy++) {
      GBitmapDataRowInfo info = gbitmap_get_data_row_info(fb, (uint16_t)(VIEWPORT_Y + vy));
      if (info.max_x < info.min_x) continue;
      memset(info.data + info.min_x, bg_argb, (size_t)(info.max_x - info.min_x + 1));

      if (rm->is_dark) continue;

      int tile_row = vy >> 3;
      int sub_y = vy & 7;
      const uint8_t *row_tiles = &rm->tilemap[tile_row * ROOM_COLS];

      for (int col = first_col; col <= last_col; col++) {
        uint8_t tid = row_tiles[col];
        if (tid == 0) continue;
        uint8_t bits = gc->tile_bitmaps[(uint16_t)tid * 8 + sub_y];
        if (bits == 0) continue;
        uint8_t fg = resolve_tile_color_ov(gc, rm->color_overrides, tid);
        int base_sx = col * 8 - cam_x;
        for (int bit = 0; bit < 8; bit++) {
          if (bits & (0x80 >> bit)) {
            int sx = base_sx + bit;
            if (sx >= info.min_x && sx <= info.max_x && sx >= 0 && sx < VIEWPORT_W) {
              info.data[sx] = fg;
            }
          }
        }
      }
    }
  } else {
    // Seamless 2x2 smooth-scroll renderer across active room + cached adjacent rooms!
    int min_c, max_c, min_r, max_r;
    bool wrap_x;
    world_get_scroll_bounds(gc, &min_c, &max_c, &min_r, &max_r, &wrap_x);
    int cur_c = (int)(rm->room_id % WORLD_COLS);
    int cur_r = (int)(rm->room_id / WORLD_COLS);

    // Pre-resolve the 3x3 grid of pointers (dc in -1..1, dr in -1..1) once per frame
    const uint8_t *grid_tm[3][3];
    const uint8_t *grid_ov[3][3];
    bool grid_dark[3][3];
    for (int dr = -1; dr <= 1; dr++) {
      for (int dc = -1; dc <= 1; dc++) {
        if (dc == 0 && dr == 0) {
          grid_tm[1][1] = rm->tilemap;
          grid_ov[1][1] = rm->color_overrides;
          grid_dark[1][1] = rm->is_dark;
          continue;
        }
        int tr = cur_r + dr;
        int tc = cur_c + dc;
        bool ok = (tr >= min_r && tr <= max_r);
        if (wrap_x) tc = (tc + WORLD_COLS) % WORLD_COLS;
        else if (tc < min_c || tc > max_c) ok = false;
        const SmoothRoomSlot *sl = ok ? world_find_smooth_slot(gc, (uint16_t)(tr * WORLD_COLS + tc)) : NULL;
        grid_tm[dr + 1][dc + 1] = sl ? sl->tilemap : NULL;
        grid_ov[dr + 1][dc + 1] = sl ? sl->color_overrides : NULL;
        grid_dark[dr + 1][dc + 1] = sl ? sl->is_dark : true;
      }
    }

    int first_wcol = (cam_x >= 0) ? (cam_x >> 3) : -(((-cam_x) + 7) >> 3);
    int last_wcol = ((cam_x + VIEWPORT_W - 1) >= 0)
                    ? ((cam_x + VIEWPORT_W - 1) >> 3)
                    : -(((-(cam_x + VIEWPORT_W - 1)) + 7) >> 3);

    for (int vy = 0; vy < VIEWPORT_H; vy++) {
      GBitmapDataRowInfo info = gbitmap_get_data_row_info(fb, (uint16_t)(VIEWPORT_Y + vy));
      if (info.max_x < info.min_x) continue;
      memset(info.data + info.min_x, bg_argb, (size_t)(info.max_x - info.min_x + 1));

      int wy = cam_y + vy;
      int dr = (wy < 0) ? -1 : ((wy >= ROOM_PX_H) ? 1 : 0);
      int local_y = wy - dr * ROOM_SCROLL_H;
      if (local_y < 0 || local_y >= ROOM_PX_H) continue;
      int tile_row = local_y >> 3;
      int sub_y = local_y & 7;

      for (int wcol = first_wcol; wcol <= last_wcol; wcol++) {
        int dc = (wcol < 0) ? -1 : ((wcol >= ROOM_COLS) ? 1 : 0);
        int local_col = wcol - dc * ROOM_COLS;
        if (local_col < 0 || local_col >= ROOM_COLS) continue;

        if (grid_dark[dr + 1][dc + 1]) continue;
        const uint8_t *tm = grid_tm[dr + 1][dc + 1];
        if (!tm) continue;

        uint8_t tid = tm[tile_row * ROOM_COLS + local_col];
        if (tid == 0) continue;
        uint8_t bits = gc->tile_bitmaps[(uint16_t)tid * 8 + sub_y];
        if (bits == 0) continue;
        uint8_t fg = resolve_tile_color_ov(gc, grid_ov[dr + 1][dc + 1], tid);
        int base_sx = wcol * 8 - cam_x;
        for (int bit = 0; bit < 8; bit++) {
          if (bits & (0x80 >> bit)) {
            int sx = base_sx + bit;
            if (sx >= info.min_x && sx <= info.max_x && sx >= 0 && sx < VIEWPORT_W) {
              info.data[sx] = fg;
            }
          }
        }
      }
    }
  }

  // On Title Screen, show only the authentic 1984 title art (no sprites)
  if (gc->mode != MODE_TITLE) {
    // In smooth-scroll mode, render NPCs from visible cached neighbor rooms so friendly NPCs,
    // creatures, and hostile patrols appear smoothly before you cross room boundaries!
    if (multi_room) {
      int min_c, max_c, min_r, max_r;
      bool wrap_x;
      world_get_scroll_bounds(gc, &min_c, &max_c, &min_r, &max_r, &wrap_x);
      int cur_c = (int)(rm->room_id % WORLD_COLS);
      int cur_r = (int)(rm->room_id / WORLD_COLS);
      for (int dr = -1; dr <= 1; dr++) {
        for (int dc = -1; dc <= 1; dc++) {
          if (dc == 0 && dr == 0) continue;
          int tr = cur_r + dr;
          int tc = cur_c + dc;
          if (tr < min_r || tr > max_r) continue;
          if (wrap_x) tc = (tc + WORLD_COLS) % WORLD_COLS;
          else if (tc < min_c || tc > max_c) continue;
          const SmoothRoomSlot *sl = world_find_smooth_slot(gc, (uint16_t)(tr * WORLD_COLS + tc));
          if (!sl || sl->is_dark || !sl->npc_active) continue;
          int16_t sx = (int16_t)(sl->npc_px_x + dc * ROOM_PX_W - cam_x - 12);
          int16_t sy = (int16_t)(sl->npc_px_y + dr * ROOM_SCROLL_H - cam_y - 42);
          if (sx + 24 < 0 || sx >= VIEWPORT_W || sy + 42 < 0 || sy >= VIEWPORT_H) continue;
          blit_sprite_24x42(fb, sl->npc_frame0, sx, sy,
                            npc_color_for_lock(sl->npc_lock_flag), sl->npc_facing > 0);
        }
      }
    }

    if (!rm->is_dark && rm->npc.active) {
      int16_t npc_sx = rm->npc.px_x - cam_x - 12;
      int16_t npc_vy = rm->npc.px_y - cam_y - 42;
      uint8_t f = rm->npc.anim_frame;
      if (f >= NPC_FRAMES) f = 0;
      // Verified from sprites.png: all built-in NPC sprites in DS:0x68e7 face LEFT by default!
      // Mirror horizontally when facing/walking RIGHT (facing > 0) so NPCs never walk backwards!
      bool npc_flip = (rm->npc.facing > 0);
      blit_sprite_24x42(fb, &rm->npc.frames[f * SPRITE_SIZE], npc_sx, npc_vy,
                        npc_color_for_lock(rm->lock_flag), npc_flip);
    }

    uint8_t pframe = gc->player.sprite_frame;
    if (pframe >= QUESTER_FRAMES) pframe = 0;
    int16_t ply_sx = gc->player.px_x - cam_x - 12;
    int16_t ply_vy = gc->player.px_y - cam_y - 42;
    // Keep player sprite consistent white normally (and golden yellow in God Mode)
    uint8_t ply_color = gc->debug_god_mode ? GColorYellowARGB8 : GColorWhiteARGB8;
    blit_sprite_24x42(fb, &gc->quester_sprites[pframe * SPRITE_SIZE], ply_sx, ply_vy,
                      ply_color, false);
  }

  graphics_release_frame_buffer(ctx, fb);
}

// Crisp 4x5 pixel micro-glyphs for HUD stat bar acronyms (F, R, SP, ST)
static void draw_micro_glyph(GContext *ctx, int x, int y, char ch, GColor color) {
  uint8_t rows[5] = {0, 0, 0, 0, 0};
  switch (ch) {
    case 'F': rows[0] = 0xF; rows[1] = 0x8; rows[2] = 0xE; rows[3] = 0x8; rows[4] = 0x8; break;
    case 'R': rows[0] = 0xE; rows[1] = 0x9; rows[2] = 0xE; rows[3] = 0xA; rows[4] = 0x9; break;
    case 'S': rows[0] = 0x7; rows[1] = 0x8; rows[2] = 0x6; rows[3] = 0x1; rows[4] = 0xE; break;
    case 'P': rows[0] = 0xE; rows[1] = 0x9; rows[2] = 0xE; rows[3] = 0x8; rows[4] = 0x8; break;
    case 'T': rows[0] = 0xE; rows[1] = 0x4; rows[2] = 0x4; rows[3] = 0x4; rows[4] = 0x4; break;
    default: return;
  }
  graphics_context_set_fill_color(ctx, color);
  for (int r = 0; r < 5; r++) {
    uint8_t bits = rows[r];
    for (int c = 0; c < 4; c++) {
      if (bits & (0x8 >> c)) {
        graphics_fill_rect(ctx, GRect(x + c, y + r, 1, 1), 0, GCornerNone);
      }
    }
  }
}

static void draw_micro_label(GContext *ctx, int x, int y, const char *s, GColor color) {
  while (*s) {
    draw_micro_glyph(ctx, x, y, *s, color);
    x += (*s == 'T') ? 4 : 5;
    s++;
  }
}

static void draw_stat_bar(GContext *ctx, int x, int y, int w, int h,
                          uint8_t val, uint8_t max_val, GColor fill_color) {
  graphics_context_set_fill_color(ctx, GColorDarkGray);
  graphics_fill_rect(ctx, GRect(x, y, w, h), 1, GCornersAll);
  if (max_val > 0 && val > 0) {
    int fill_w = (int)val * w / (int)max_val;
    if (fill_w > w) fill_w = w;
    if (fill_w < 2) fill_w = 2;
    graphics_context_set_fill_color(ctx, fill_color);
    graphics_fill_rect(ctx, GRect(x, y, fill_w, h), 1, GCornersAll);
  }
}

static void render_hud(const GameContext *gc, GContext *ctx) {
  graphics_context_set_fill_color(ctx, GColorOxfordBlue);
  graphics_fill_rect(ctx, GRect(0, HUD_Y, SCREEN_W, HUD_H), 0, GCornerNone);
  graphics_context_set_stroke_color(ctx, GColorCobaltBlue);
  graphics_draw_line(ctx, GPoint(0, HUD_H - 1), GPoint(SCREEN_W - 1, HUD_H - 1));

  if (gc->mode == MODE_TITLE || gc->mode == MODE_DEMO) {
    graphics_context_set_text_color(ctx, (gc->mode == MODE_DEMO) ? GColorYellow : GColorBrightGreen);
    GRect title_r = PBL_IF_ROUND_ELSE(GRect(40, 22, SCREEN_W - 80, 20), GRect(0, 1, SCREEN_W, 18));
    const char *hdr;
    if (gc->mode == MODE_DEMO) {
      hdr = gc->is_sample_quest ? "SAMPLE QUEST - Tap" : "DEMO - Tap to Play";
    } else {
      SourcePlatform src = world_source_platform();
      hdr = (src == SOURCE_C64) ? "BELOW THE ROOT (C64)" :
            (src == SOURCE_APPLE2) ? "BELOW THE ROOT (Apple II)" :
            "BELOW THE ROOT (DOS)";
    }
    graphics_draw_text(ctx, hdr,
                       fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       title_r, GTextOverflowModeTrailingEllipsis,
                       GTextAlignmentCenter, NULL);
    return;
  }

  char hud_buf[28];
  const char *tag = "EXPLORE";
  if (gc->mode == MODE_EXAMINING) {
    tag = "EXAMINE";
  } else if (gc->mode == MODE_KINIPORT_BODY) {
    tag = "KINIPORT";
  } else if (gc->mode == MODE_RESTING) {
    tag = "RESTING";
  } else if (gc->player.motion == PSTATE_HURT) {
    tag = "OUCH!";
  } else if (gc->player.shuba_deployed) {
    tag = "SHUBA";
  } else if (gc->player.motion == PSTATE_CLIMBING) {
    if (gc->player.climb_dir < 0) tag = "CLIMB ^";
    else if (gc->player.climb_dir > 0) tag = "CLIMB v";
    else tag = "CLIMB";
  } else if (gc->cam_manual && gc->mode == MODE_PLAYING) {
    tag = "LOOK";
  } else if (gc->debug_noclip) {
    tag = "NOCLIP";
  } else if (gc->debug_god_mode) {
    tag = "GOD MODE";
  } else if (gc->player.auto_walk_dir < 0) {
    tag = gc->player.is_running ? "<< RUN" : "< WALK";
  } else if (gc->player.auto_walk_dir > 0) {
    tag = gc->player.is_running ? "RUN >>" : "WALK >";
  } else if (gc->stats.lamp_fuel > 0) {
    tag = "LAMP ON";
  }

  snprintf(hud_buf, sizeof(hud_buf), "D%u %s", (unsigned)gc->stats.current_day, tag);
  graphics_context_set_text_color(ctx, GColorWhite);

#if defined(PBL_ROUND)
  // Gabbro (260x260 round): centered status label in upper cap + 4 labeled stat bars below
  graphics_draw_text(ctx, hud_buf, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                     GRect(64, 9, SCREEN_W - 128, 18), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, NULL);
  // Crisp micro-acronyms centered directly above the 4 stat bars (y=29..33)
  draw_micro_label(ctx,  74, 29, "F",  GColorBrightGreen);
  draw_micro_label(ctx, 110, 29, "R",  GColorYellow);
  draw_micro_label(ctx, 143, 29, "SP", GColorCyan);
  draw_micro_label(ctx, 180, 29, "ST", GColorSunsetOrange);
  // 4 symmetric stat bars (32px wide, 6px tall, 4px gaps = 140px centered at x=60..200, y=36)
  draw_stat_bar(ctx,  60, 36, 32, 6, gc->stats.food, gc->stats.food_max, GColorBrightGreen);
  draw_stat_bar(ctx,  96, 36, 32, 6, gc->stats.rest, gc->stats.rest_max, GColorYellow);
  draw_stat_bar(ctx, 132, 36, 32, 6, gc->stats.spirit, gc->stats.spirit_max, GColorCyan);
  draw_stat_bar(ctx, 168, 36, 32, 6, gc->stats.stamina, gc->stats.stamina_max, GColorSunsetOrange);
#else
  // Emery (200x228 rect): labeled left/right stat bars framing centered HUD text
  draw_micro_label(ctx, 3, 4, "F", GColorBrightGreen);
  draw_stat_bar(ctx, 9, 4, 31, 5, gc->stats.food, gc->stats.food_max, GColorBrightGreen);
  draw_micro_label(ctx, 3, 11, "R", GColorYellow);
  draw_stat_bar(ctx, 9, 11, 31, 5, gc->stats.rest, gc->stats.rest_max, GColorYellow);

  draw_micro_label(ctx, SCREEN_W - 45, 4, "SP", GColorCyan);
  draw_stat_bar(ctx, SCREEN_W - 34, 4, 31, 5, gc->stats.spirit, gc->stats.spirit_max, GColorCyan);
  draw_micro_label(ctx, SCREEN_W - 45, 11, "ST", GColorSunsetOrange);
  draw_stat_bar(ctx, SCREEN_W - 34, 11, 31, 5, gc->stats.stamina, gc->stats.stamina_max, GColorSunsetOrange);

  graphics_draw_text(ctx, hud_buf, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                     GRect(43, 1, SCREEN_W - 91, 18), GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, NULL);
#endif
}

static void render_overlays(const GameContext *gc, GContext *ctx) {
  int cx_mid = SCREEN_W / 2;
  int cy_mid = VIEWPORT_Y + (VIEWPORT_H / 2);

  if (gc->mode != MODE_TITLE && gc->mode != MODE_DEMO) {
    // Camera pan thumb indicator (clamped cleanly to track; shows room scroll position)
    int bar_x = cx_mid - 30;
    int16_t cx_clamped = gc->cam_x;
    if (cx_clamped < 0) cx_clamped = 0;
    if (cx_clamped > MAX_CAM_X) cx_clamped = MAX_CAM_X;
    int thumb_x = (MAX_CAM_X > 0) ? ((cx_clamped * 40) / MAX_CAM_X) : 0;
    graphics_context_set_fill_color(ctx, GColorDarkGray);
    graphics_fill_rect(ctx, GRect(bar_x, VIEWPORT_Y + 2, 60, gc->cam_manual ? 3 : 2), 0, GCornerNone);
    graphics_context_set_fill_color(ctx, gc->cam_manual ? GColorYellow : GColorLightGray);
    graphics_fill_rect(ctx, GRect(bar_x + thumb_x, VIEWPORT_Y + 2, 20, gc->cam_manual ? 3 : 2), 0, GCornerNone);

    // Subtle edge zone ticks (Top=Jump, Bottom=Crouch, L/R=Walk/Run) during gameplay
    if (gc->mode == MODE_PLAYING) {
      graphics_context_set_stroke_color(ctx, GColorDarkGray);
      // Top ^
      graphics_draw_line(ctx, GPoint(cx_mid - 4, VIEWPORT_Y + 9), GPoint(cx_mid, VIEWPORT_Y + 5));
      graphics_draw_line(ctx, GPoint(cx_mid, VIEWPORT_Y + 5), GPoint(cx_mid + 4, VIEWPORT_Y + 9));
      // Bottom v
      graphics_draw_line(ctx, GPoint(cx_mid - 4, VIEWPORT_Y + VIEWPORT_H - 9), GPoint(cx_mid, VIEWPORT_Y + VIEWPORT_H - 5));
      graphics_draw_line(ctx, GPoint(cx_mid, VIEWPORT_Y + VIEWPORT_H - 5), GPoint(cx_mid + 4, VIEWPORT_Y + VIEWPORT_H - 9));
      // Left <
      graphics_draw_line(ctx, GPoint(6, cy_mid - 4), GPoint(2, cy_mid));
      graphics_draw_line(ctx, GPoint(2, cy_mid), GPoint(6, cy_mid + 4));
      // Right >
      graphics_draw_line(ctx, GPoint(VIEWPORT_W - 7, cy_mid - 4), GPoint(VIEWPORT_W - 3, cy_mid));
      graphics_draw_line(ctx, GPoint(VIEWPORT_W - 3, cy_mid), GPoint(VIEWPORT_W - 7, cy_mid + 4));
    }

    if (gc->room.is_dark) {
      graphics_context_set_text_color(ctx, GColorYellow);
      graphics_draw_text(ctx, "PITCH DARK!\nHold SEL or Menu\nto light Honeylamp",
                         fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                         GRect(24, VIEWPORT_Y + 34, VIEWPORT_W - 48, 64),
                         GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
    }
  }

  if (gc->mode == MODE_EXAMINING || gc->mode == MODE_KINIPORT_BODY) {
    graphics_context_set_stroke_color(ctx, (gc->mode == MODE_KINIPORT_BODY) ? GColorCyan : GColorYellow);
#if defined(PBL_ROUND)
    graphics_draw_line(ctx, GPoint(0, VIEWPORT_Y), GPoint(SCREEN_W - 1, VIEWPORT_Y));
    graphics_draw_line(ctx, GPoint(0, VIEWPORT_Y + VIEWPORT_H - 1), GPoint(SCREEN_W - 1, VIEWPORT_Y + VIEWPORT_H - 1));
#else
    graphics_draw_rect(ctx, GRect(0, VIEWPORT_Y, VIEWPORT_W, VIEWPORT_H));
#endif
    int cx = gc->examine_x;
    int cy = VIEWPORT_Y + gc->examine_y;
    graphics_draw_circle(ctx, GPoint(cx, cy), 8);
    graphics_draw_line(ctx, GPoint(cx - 12, cy), GPoint(cx - 4, cy));
    graphics_draw_line(ctx, GPoint(cx + 4, cy), GPoint(cx + 12, cy));
    graphics_draw_line(ctx, GPoint(cx, cy - 12), GPoint(cx, cy - 4));
    graphics_draw_line(ctx, GPoint(cx, cy + 4), GPoint(cx, cy + 12));
  } else if (gc->mode == MODE_RESTING) {
    graphics_context_set_stroke_color(ctx, GColorCyan);
#if defined(PBL_ROUND)
    graphics_draw_line(ctx, GPoint(0, VIEWPORT_Y), GPoint(SCREEN_W - 1, VIEWPORT_Y));
    graphics_draw_line(ctx, GPoint(0, VIEWPORT_Y + VIEWPORT_H - 1), GPoint(SCREEN_W - 1, VIEWPORT_Y + VIEWPORT_H - 1));
#else
    graphics_draw_rect(ctx, GRect(0, VIEWPORT_Y, VIEWPORT_W, VIEWPORT_H));
#endif
  }

  // Bottom console background, divider, and multi-page indicator
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, GRect(0, CONSOLE_Y, SCREEN_W, CONSOLE_H), 0, GCornerNone);
  graphics_context_set_stroke_color(ctx, (gc->console_page_count > 1) ? GColorBrightGreen : GColorIslamicGreen);
  graphics_draw_line(ctx, GPoint(0, CONSOLE_Y), GPoint(SCREEN_W - 1, CONSOLE_Y));

  if (gc->console_page_count > 1) {
    char pbuf[16];
    graphics_context_set_text_color(ctx, GColorBrightGreen);
#if defined(PBL_ROUND)
    snprintf(pbuf, sizeof(pbuf), "%u/%u >",
             (unsigned)(gc->console_page + 1), (unsigned)gc->console_page_count);
    graphics_draw_text(ctx, pbuf, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                       GRect(0, CONSOLE_Y + CONSOLE_H - 16, SCREEN_W, 16),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
#else
    snprintf(pbuf, sizeof(pbuf), "%u/%u  Tap >",
             (unsigned)(gc->console_page + 1), (unsigned)gc->console_page_count);
    graphics_draw_text(ctx, pbuf, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                       GRect(4, CONSOLE_Y + CONSOLE_H - 16, SCREEN_W - 8, 16),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
#endif
  } else if (gc->mode != MODE_TITLE && gc->mode != MODE_DEMO && !gc->console_hide_time) {
    // Persistent bottom-center Time of Day (automatically hidden for Speak/Pense dialogs & multi-line messages)
    const char *tod = world_time_period_name(gc->stats.time_period);
    graphics_context_set_text_color(ctx, GColorPastelYellow);
#if defined(PBL_ROUND)
    graphics_draw_text(ctx, tod, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(50, CONSOLE_Y + 21, SCREEN_W - 100, 18),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
#else
    graphics_draw_text(ctx, tod, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
                       GRect(4, CONSOLE_Y + CONSOLE_H - 21, SCREEN_W - 8, 18),
                       GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
#endif
  }
}

void renderer_draw_frame(const GameContext *gc, GContext *ctx) {
  render_viewport_fb(gc, ctx);
  render_hud(gc, ctx);
  render_overlays(gc, ctx);
}
