// src/c/main.c — Below the Root (1984) Native PebbleOS Port (Phase 3)
// Target: Pebble Time 2 (emery, 200x228, 64-color MIP + capacitive touch + 4 buttons)
#include <pebble.h>
#include <stdio.h>
#include <string.h>

#include "game_types.h"
#include "world_data.h"
#include "renderer.h"
#include "save_system.h"
#include "menu_overlay.h"
#include "audio.h"

// Physics constants (1/4 px fixed point at 30 FPS, calibrated frame-by-frame to 1984 DOS gameplay)
#define WALK_SPEED_PX     2      // ~60 px/s (matches 1984 DOS walk)
#define RUN_SPEED_PX      3      // ~90 px/s (matches 1984 DOS run: ~285px in 3.2s)
#define JUMP_SPEED_PX     3      // ~90 px/s (matches running speed, ~0.47-0.60s jump arc)
#define CRAWL_SPEED_PX    1      // ~30 px/s (matches 1984 DOS crawl)
#define CLIMB_SPEED_PX    2      // ~60 px/s (matches 1984 DOS ladder/vine climb: ~128px in 2.2s)
#define JUMP_STEP_VY_Q    12     // 3 px/f vertical rise/fall (6f = 18px forward, 24px straight-up)
#define GRAVITY_Q         2
#define MAX_FALL_VY_Q     12     // 3.0 px/f terminal fall (authentic Shuba reaction time)
// Authentic 1984 DOS Shuba glide: ~67.5 px/s at strict 1:1 (45-degree) descent (~2.35s per room)
#define GLIDE_STEP_Q      9
#define GLIDE_VY_Q        9
#define SHUBA_MIN_FALL_PX 16     // Exact BTROOT.EXE 0x0F3E: must fall >= 2 tiles before Shuba opens
#define HARD_FALL_PX      48     // Exact BTROOT.EXE 0x0ED7: >= 6 tiles (48px) causes hard landing

// Touch timing & smart backlight timeout
#define LONG_PRESS_MS        500
#define DOUBLE_TAP_MS        350
#define PENDING_WALK_MS      240 // Brief delay on idle forward tap so double-tap jumps with zero steps
#define RAPID_TURN_WINDOW_MS 400 // Rapid opposite-arrow taps: 1-3 turn only, 4th jumps
#define BTN_DOUBLE_PRESS_MS  350
#define DRAG_THRESHOLD_PX    8
#define BACKLIGHT_IDLE_TICKS 450 // ~15 seconds of inactivity before returning to auto-off

static Window *s_window;
static Layer *s_canvas_layer;
static TextLayer *s_console_layer;
static AppTimer *s_game_timer;
static AppTimer *s_long_press_timer;
static bool s_touch_subscribed;
static bool s_has_active_quest;
static bool s_backlight_held;
static uint16_t s_idle_backlight_ticks;
static uint8_t s_demo_stage;
static uint16_t s_demo_ticks;
static bool s_demo_subjump_done;
static uint16_t s_demo_last_room;

static GameContext *s_gc;

static void keep_backlight_awake(void) {
  s_idle_backlight_ticks = 0;
  if (!s_backlight_held) {
    light_enable(true);
    s_backlight_held = true;
  }
}

static void release_backlight(void) {
  if (s_backlight_held) {
    light_enable(false);
    s_backlight_held = false;
  }
}

// Touch gesture & physical button camera-pan tracking
static bool s_touch_active;
static int16_t s_touch_down_x;
static int16_t s_touch_down_y;
static int16_t s_touch_last_x;
static int16_t s_touch_last_y;
static bool s_touch_dragged;
static bool s_long_press_fired;
static uint32_t s_last_tap_ms;
static int8_t s_pending_walk_dir;
static AppTimer *s_pending_walk_timer;
static uint8_t s_turn_tap_count;
static int8_t s_turn_tap_dir;
static uint32_t s_turn_tap_ms;
static int8_t s_cam_hold_dir;    // -1 while UP held (pan left), +1 while DOWN held (pan right)
static uint8_t s_cam_hold_ticks;
static int8_t s_last_cam_btn_dir;
static uint32_t s_last_cam_btn_ms;

static uint32_t now_ms(void) {
  time_t sec;
  uint16_t ms;
  time_ms(&sec, &ms);
  return (uint32_t)(sec * 1000u + ms);
}

#define CONSOLE_MAX_PAGES 4
#define CONSOLE_PAGE_LEN  96
static char s_console_pages[CONSOLE_MAX_PAGES][CONSOLE_PAGE_LEN];
static bool s_console_scroll_active = false;

static void set_console_ex(const char *msg, bool hide_time) {
  snprintf(s_gc->console_text, sizeof(s_gc->console_text), "%s", msg ? msg : "");
  const char *src = s_gc->console_text;
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
  const int16_t box_w = PBL_IF_ROUND_ELSE(154, SCREEN_W - 8);
  const int16_t single_h = PBL_IF_ROUND_ELSE(34, 42);
  const int16_t multi_h = 32;

  GSize full_sz = graphics_text_layout_get_content_size(
      src, font, GRect(0, 0, box_w, 200), GTextOverflowModeWordWrap, GTextAlignmentCenter);
  if (full_sz.h <= single_h || src[0] == '\0') {
    snprintf(s_console_pages[0], sizeof(s_console_pages[0]), "%.95s", src);
    s_gc->console_page_count = 1;
    s_gc->console_page = 0;
    s_console_scroll_active = false;
    // Show persistent bottom-center time of day whenever message fits on 1 line and isn't a dialog
    s_gc->console_hide_time = hide_time || (full_sz.h > 22);
    text_layer_set_text(s_console_layer, s_console_pages[0]);
    return;
  }

  uint8_t pages = 0;
  const char *p = src;
  while (*p && pages < CONSOLE_MAX_PAGES) {
    while (*p == ' ') p++;
    if (!*p) break;

    if (pages == CONSOLE_MAX_PAGES - 1) {
      snprintf(s_console_pages[pages], sizeof(s_console_pages[pages]), "%.95s", p);
      pages++;
      break;
    }

    size_t best_len = 0;
    const char *scan = p;
    char cand[CONSOLE_PAGE_LEN];
    while (*scan) {
      while (*scan == ' ') scan++;
      if (!*scan) break;
      const char *word_end = scan;
      while (*word_end && *word_end != ' ') word_end++;
      size_t len = (size_t)(word_end - p);
      if (len >= sizeof(cand)) {
        if (best_len == 0) best_len = sizeof(cand) - 1;
        break;
      }
      memcpy(cand, p, len);
      cand[len] = '\0';
      GSize sz = graphics_text_layout_get_content_size(
          cand, font, GRect(0, 0, box_w, 200), GTextOverflowModeWordWrap, GTextAlignmentCenter);
      if (sz.h <= multi_h) {
        best_len = len;
        scan = word_end;
      } else {
        if (best_len == 0) best_len = len;
        break;
      }
    }

    if (best_len == 0) break;
    if (best_len >= sizeof(s_console_pages[pages])) {
      best_len = sizeof(s_console_pages[pages]) - 1;
    }
    memcpy(s_console_pages[pages], p, best_len);
    s_console_pages[pages][best_len] = '\0';
    pages++;
    p += best_len;
  }

  if (pages == 0) {
    s_console_pages[0][0] = '\0';
    pages = 1;
  }
  s_gc->console_page_count = pages;
  s_gc->console_page = 0;
  s_gc->console_hide_time = true;
  s_console_scroll_active = (pages > 1);
  text_layer_set_text(s_console_layer, s_console_pages[0]);
}

static void set_console(const char *msg) {
  set_console_ex(msg, false);
}

static void advance_console_page(void) {
  if (s_gc->console_page_count <= 1) return;
  s_gc->console_page = (uint8_t)((s_gc->console_page + 1) % s_gc->console_page_count);
  text_layer_set_text(s_console_layer, s_console_pages[s_gc->console_page]);
  audio_play_sfx(SFX_MENU_TICK);
  if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
}

static void get_cam_limits(int16_t *out_min_x, int16_t *out_max_x,
                           int16_t *out_min_y, int16_t *out_max_y) {
  if (!s_gc->smooth_scroll || s_gc->mode == MODE_TITLE) {
    *out_min_x = 0;
    *out_max_x = MAX_CAM_X;
    *out_min_y = 0;
    *out_max_y = 0;
    return;
  }

  int min_c, max_c, min_r, max_r;
  bool wrap_x;
  world_get_scroll_bounds(s_gc, &min_c, &max_c, &min_r, &max_r, &wrap_x);
  int cur_c = (int)(s_gc->room.room_id % WORLD_COLS);
  int cur_r = (int)(s_gc->room.room_id / WORLD_COLS);

  if (wrap_x) {
    *out_min_x = -ROOM_PX_W;
    *out_max_x = ROOM_PX_W;
  } else {
    *out_min_x = (int16_t)((min_c - cur_c) * ROOM_PX_W);
    *out_max_x = (int16_t)((max_c - cur_c) * ROOM_PX_W + MAX_CAM_X);
  }
  *out_min_y = (int16_t)((min_r - cur_r) * ROOM_SCROLL_H);
  *out_max_y = (int16_t)((max_r - cur_r) * ROOM_SCROLL_H);
}

static int16_t clamp_cam_val(int16_t x) {
  int16_t min_x, max_x, min_y, max_y;
  get_cam_limits(&min_x, &max_x, &min_y, &max_y);
  if (x < min_x) return min_x;
  if (x > max_x) return max_x;
  return x;
}

static int16_t clamp_cam_y_val(int16_t y) {
  int16_t min_x, max_x, min_y, max_y;
  get_cam_limits(&min_x, &max_x, &min_y, &max_y);
  if (y < min_y) return min_y;
  if (y > max_y) return max_y;
  return y;
}

static void clamp_camera(void) {
  s_gc->cam_x = clamp_cam_val(s_gc->cam_x);
  s_gc->cam_target_x = clamp_cam_val(s_gc->cam_target_x);
  s_gc->cam_y = clamp_cam_y_val(s_gc->cam_y);
  s_gc->cam_target_y = clamp_cam_y_val(s_gc->cam_target_y);
}

static void center_camera_on_player(void) {
  s_gc->cam_manual = false;
  s_gc->cam_x = clamp_cam_val((int16_t)(s_gc->player.px_x - (VIEWPORT_W / 2)));
  s_gc->cam_target_x = s_gc->cam_x;
  if (s_gc->smooth_scroll && s_gc->mode != MODE_TITLE) {
    s_gc->cam_y = clamp_cam_y_val((int16_t)(s_gc->player.px_y - 21 - (VIEWPORT_H / 2)));
  } else {
    s_gc->cam_y = 0;
  }
  s_gc->cam_target_y = s_gc->cam_y;
  world_sync_smooth_cache(s_gc);
}

static void update_camera(void) {
  if (s_gc->mode == MODE_TITLE) return;
  if (s_gc->mode == MODE_KINIPORT_BODY) {
    // Freeze viewport strictly on the currently visible screen while aiming Kiniport Body!
    world_sync_smooth_cache(s_gc);
    return;
  }

  // Smooth continuous pan while UP (left) or DOWN (right) button is held
  if (s_cam_hold_dir != 0 &&
      (s_gc->mode == MODE_PLAYING || s_gc->mode == MODE_EXAMINING)) {
    keep_backlight_awake();
    if (s_cam_hold_ticks < 255) s_cam_hold_ticks++;
    if (s_cam_hold_ticks >= 5) {
      s_gc->cam_manual = true;
      s_gc->cam_target_x = clamp_cam_val((int16_t)(s_gc->cam_target_x + s_cam_hold_dir * 6));
    }
  }

  if (s_gc->cam_manual) {
    int16_t diff = (int16_t)(s_gc->cam_target_x - s_gc->cam_x);
    if (diff > 10) s_gc->cam_x = (int16_t)(s_gc->cam_x + 10);
    else if (diff < -10) s_gc->cam_x = (int16_t)(s_gc->cam_x - 10);
    else s_gc->cam_x = s_gc->cam_target_x;

    int16_t diff_y = (int16_t)(s_gc->cam_target_y - s_gc->cam_y);
    if (diff_y > 10) s_gc->cam_y = (int16_t)(s_gc->cam_y + 10);
    else if (diff_y < -10) s_gc->cam_y = (int16_t)(s_gc->cam_y - 10);
    else s_gc->cam_y = s_gc->cam_target_y;
  } else if (s_gc->mode == MODE_PLAYING || (s_gc->mode == MODE_DEMO && s_demo_stage > 0)) {
    int16_t desired_x = clamp_cam_val((int16_t)(s_gc->player.px_x - (VIEWPORT_W / 2)));
    int16_t diff_x = (int16_t)(desired_x - s_gc->cam_x);
    if (s_gc->smooth_scroll) {
      // Smooth damped horizontal tracking (no abrupt jumps on room seams or turns)
      if (diff_x != 0) {
        int16_t step_x = (int16_t)(diff_x / 3);
        if (step_x == 0) step_x = (diff_x > 0) ? 1 : -1;
        if (step_x > 6) step_x = 6;
        if (step_x < -6) step_x = -6;
        s_gc->cam_x = (int16_t)(s_gc->cam_x + step_x);
      }
    } else {
      if (diff_x > 12) s_gc->cam_x = (int16_t)(s_gc->cam_x + 12);
      else if (diff_x < -12) s_gc->cam_x = (int16_t)(s_gc->cam_x - 12);
      else s_gc->cam_x = desired_x;
    }
    s_gc->cam_target_x = s_gc->cam_x;

    if (s_gc->smooth_scroll) {
      // Smooth damped vertical tracking (glides cleanly over 8px discrete stair steps!)
      int16_t desired_y = clamp_cam_y_val((int16_t)(s_gc->player.px_y - 21 - (VIEWPORT_H / 2)));
      int16_t diff_y = (int16_t)(desired_y - s_gc->cam_y);
      if (diff_y != 0) {
        int16_t step_y = (int16_t)(diff_y / 4);
        if (step_y == 0) step_y = (diff_y > 0) ? 1 : -1;
        if (step_y > 5) step_y = 5;
        if (step_y < -5) step_y = -5;
        s_gc->cam_y = (int16_t)(s_gc->cam_y + step_y);
      }
      s_gc->cam_target_y = s_gc->cam_y;
    } else {
      s_gc->cam_y = 0;
      s_gc->cam_target_y = 0;
    }
  }
  clamp_camera();
  world_sync_smooth_cache(s_gc);
}

// Single-column center check matching BTROOT.EXE so 1-tile (8px) holes drop player cleanly!
static bool has_solid_floor_at(int px_x, int px_y, bool crouching) {
  int row = px_y / 8;
  if (row < 0 || row >= ROOM_ROWS) return false;
  int col = px_x / 8;
  return tile_is_solid(room_get_tile(&s_gc->room, col, row), crouching);
}

// BTROOT.EXE 0x0C22: climbable ladder/vine tops also provide walkable foot support!
static bool has_support_at(int px_x, int px_y, bool crouching) {
  if (has_solid_floor_at(px_x, px_y, crouching)) return true;
  int row = px_y / 8;
  if (row < 0 || row >= ROOM_ROWS) return false;
  uint8_t tc = room_get_tile(&s_gc->room, px_x / 8, row);
  return tile_is_climbable(tc);
}

// BTROOT.EXE 0x11C0, 0x13D7, 0x140C vs 0x0FCC:
// Jumping & Shuba-gliding land ONLY on solid tiles (never snagging on vines); pure falling can land on vine tops.
static bool has_landing_at(int px_x, int px_y, bool solid_only) {
  return solid_only ? has_solid_floor_at(px_x, px_y, false)
                    : has_support_at(px_x, px_y, false);
}

// Authentic BTROOT.EXE 0x1714..0x1762 exertion drain (jumps=5, climbs=1/tile, hard falls=64)
static void apply_exertion(uint8_t cost) {
  if (s_gc->debug_noclip || s_gc->debug_god_mode || cost == 0) return;
  RpgStats *st = &s_gc->stats;
  if (cost > st->exertion) {
    st->exertion = (uint8_t)(st->exertion - cost);
    if (st->food > 0) st->food--;
    if (st->rest > 0) st->rest--;
    if (st->food == 0) {
      set_console("You are hungry! Open Menu (BACK) -> Inventory to eat.");
    } else if (st->rest == 0) {
      set_console("You are exhausted! Find a nid to Rest.");
    }
  } else {
    st->exertion = (uint8_t)(st->exertion - cost);
  }
}

static bool is_standing_at_bed(void) {
  int col = s_gc->player.px_x / 8;
  int base_row = (s_gc->player.px_y - 4) / 8;
  for (int dr = -2; dr <= 1; dr++) {
    for (int dc = -1; dc <= 1; dc++) {
      if (tile_is_bed(room_get_tile(&s_gc->room, col + dc, base_row + dr))) {
        return true;
      }
    }
  }
  return false;
}

static uint32_t spirit_npc_flag_bit(uint8_t npc_id) {
  static const uint8_t s_leaders[5] = { 0x3C, 0x3F, 0x48, 0x33, 0x4A };
  for (int i = 0; i < 5; i++) {
    if (s_leaders[i] == npc_id) return (1u << i);
  }
  static const uint8_t s_animals[10] = {
    0x58, 0x5B, 0x5E, 0x60, 0x61, 0x63, 0x64, 0x67, 0x69, 0x76
  };
  for (int i = 0; i < 10; i++) {
    if (s_animals[i] == npc_id) return (1u << (5 + i));
  }
  return 0;
}

static const char *newly_unlocked_skill_name(uint8_t gained_mask) {
  if (gained_mask & SKILL_KINIPORT_BODY)  return "Kiniport Body";
  if (gained_mask & SKILL_KINIPORT_TOOLS) return "Kiniport Tools";
  if (gained_mask & SKILL_GRUNSPREKE)     return "Grunspreke";
  if (gained_mask & SKILL_HEAL)           return "Heal Yourself";
  if (gained_mask & SKILL_PENSE_MESSAGE)  return "Pense Messages";
  if (gained_mask & SKILL_PENSE_EMOTION)  return "Pense Emotions";
  return NULL;
}

static uint8_t get_dream_state(void) {
  return (uint8_t)((s_gc->stats.story_flags & STORY_DREAM_MASK) >> STORY_DREAM_SHIFT);
}

static void set_dream_state(uint8_t st) {
  s_gc->stats.story_flags = (s_gc->stats.story_flags & ~STORY_DREAM_MASK) |
                            (((uint32_t)(st & 3u)) << STORY_DREAM_SHIFT);
}

static void handle_hostile_encounter(uint8_t flag);

// Authentic BTROOT.EXE 0x697D..0x6A6E Rest / Bed validation, Sky-Nid dream, & hostile nid traps!
static void try_start_resting(void) {
  if (s_gc->player.motion != PSTATE_IDLE && s_gc->player.motion != PSTATE_WALKING) {
    set_console("Stand still on a nid to rest.");
    return;
  }
  // 1. Must be indoors and standing at a bed/nid tile (0x3C/0x3D)
  if (!s_gc->room.is_interior || !is_standing_at_bed()) {
    vibes_short_pulse();
    audio_play_sfx(SFX_ERROR);
    set_console("There is no nid here.");
    return;
  }
  // 2. Must be own Home Nid, Sky-Nid (0x0009), or offered by inhabitant
  uint16_t home_room = 0x03D;
  world_get_quester_start(s_gc->stats.quester_id, &home_room, NULL, NULL);
  bool allowed = (s_gc->room.room_id == home_room) ||
                 (s_gc->room.room_id == 0x0009) ||
                 s_gc->room.nid_offered;
  if (!allowed) {
    vibes_short_pulse();
    audio_play_sfx(SFX_ERROR);
    set_console("No one offered you a nid.");
    return;
  }

  // 3. Dishonest inhabitant nid traps (BTROOT.EXE 0x6A33..0x6A6E): rob or kidnap!
  uint8_t lf = s_gc->room.lock_flag;
  if (!s_gc->debug_no_sentries && lf == 0x21) {
    handle_hostile_encounter(0xE0); // Kidnapped by D'ol Salaat -> Int 0x01C
    return;
  }
  if (!s_gc->debug_no_sentries && lf == 0x23) {
    handle_hostile_encounter(0xE2); // Kidnapped by D'ol Nekom -> Int 0x03B
    return;
  }
  if (lf == 0x20 || lf == 0x22) {
    uint8_t target = (lf == 0x20) ? ITEM_TOKEN : ITEM_SHUBA;
    bool stole = false;
    for (int i = (int)s_gc->stats.inventory_count - 1; i >= 0; i--) {
      if (s_gc->stats.inventory[i] == target) {
        world_remove_inventory_item(s_gc, (uint8_t)i);
        stole = true;
        if (target == ITEM_SHUBA) break;
      }
    }
    if (stole) {
      vibes_double_pulse();
      audio_play_sfx(SFX_HURT);
      set_console(lf == 0x20 ? "You were robbed of your Tokens while sleeping!"
                             : "Your Shuba was stolen while you slept!");
      return;
    }
  }

  // 4. Resting in Sky-Nid (0x0009) primes D'ol Neshom's Cloud Dream (BTROOT.EXE 0x6A15..0x6A25)!
  if (s_gc->room.room_id == 0x0009) {
    set_dream_state(1);
  }

  s_gc->mode = MODE_RESTING;
  s_gc->player.auto_walk_dir = 0;
  s_gc->player.is_running = false;
  s_gc->player.climb_dir = 0;
  s_gc->player.sprite_frame = 23; // sleeping/curled up in nid
  vibes_short_pulse();
  if (s_gc->room.room_id == 0x0009) {
    set_console("RESTING in Sky-Nid: You dream of clouds... Exit door to visit D'ol Neshom!");
  } else {
    set_console("RESTING in nid: Recovering Rest, Spirit & Stamina. Tap/BACK to wake.");
  }
}

static void trigger_hurt_bonk(const char *msg, uint8_t duration, uint8_t stamina_dmg) {
  PlayerState *p = &s_gc->player;
  if (!s_gc->debug_god_mode && stamina_dmg > 0 && s_gc->stats.stamina > 1) {
    s_gc->stats.stamina = (s_gc->stats.stamina > stamina_dmg) ?
                          (s_gc->stats.stamina - stamina_dmg) : 1;
  }
  p->auto_walk_dir = 0;
  p->is_running = false;
  p->climb_dir = 0;
  p->shuba_deployed = false;
  p->vy = 0;
  p->y_sub = 0;
  p->glide_x_sub = 0;
  p->jump_arc_frames = 0;
  p->jump_hang_frames = 0;
  p->fall_accum_px = 0;
  p->bonked_in_air = false;
  p->motion = PSTATE_HURT;
  p->hurt_timer = duration;
  p->sprite_frame = 15;
  vibes_double_pulse();
  audio_play_sfx(SFX_HURT);
  if (msg) set_console(msg);
}

static bool is_on_climbable(int px_x, int px_y, int *out_center_x) {
  int col = px_x / 8;
  int row_feet = (px_y - 2) / 8;
  int row_below = px_y / 8;
  uint8_t t_mid = room_get_tile(&s_gc->room, col, row_feet);
  uint8_t t_bel = room_get_tile(&s_gc->room, col, row_below);
  uint8_t t = tile_is_climbable(t_mid) ? t_mid : (tile_is_climbable(t_bel) ? t_bel : 0);
  if (t == 0) return false;
  if (out_center_x) {
    int center_col = col;
    if (t == 0xB4 || t == 0xB7) center_col = col + 1;
    else if (t == 0xB6 || t == 0xB9) center_col = col - 1;
    *out_center_x = center_col * 8 + 4;
  }
  return true;
}

static int8_t find_door_at_player(void) {
  int col = s_gc->player.px_x / 8;
  int row = (s_gc->player.px_y - 8) / 8;
  for (int dy = 0; dy <= 1; dy++) {
    int8_t slot = tile_door_slot(room_get_tile(&s_gc->room, col, row - dy));
    if (slot >= 0) return slot;
  }
  return -1;
}

static void describe_current_room(void) {
  char buf[96];
  const char *zone = s_gc->room.is_interior ? "Interior" :
                     (s_gc->room.room_id >= 0x180 ? "Below Root" : "Green-Sky");
  if (s_gc->room.is_dark) {
    snprintf(buf, sizeof(buf), "%s #%u - Pitch dark!",
             zone, (unsigned)s_gc->room.room_id);
  } else if (s_gc->room.npc.active) {
    snprintf(buf, sizeof(buf), "%s #%u - Someone here",
             zone, (unsigned)s_gc->room.room_id);
  } else {
    snprintf(buf, sizeof(buf), "%s #%u",
             zone, (unsigned)s_gc->room.room_id);
  }
  set_console(buf);
}

static void enter_room_ex(uint16_t room_id, bool is_interior, int px_x, int px_y,
                          bool reset_fall, bool recenter_cam) {
  world_load_room(s_gc, room_id, is_interior);
  s_gc->player.px_x = (int16_t)px_x;
  s_gc->player.px_y = (int16_t)px_y;
  if (reset_fall) {
    s_gc->player.fall_accum_px = 0;
  }
  if (recenter_cam) {
    center_camera_on_player();
  }

  if (s_gc->mode == MODE_DEMO) {
    return;
  }

  // Special Raamo's Chamber (0x1D0) & underground entry (0x180) music
  if (room_id == 0x1D0) {
    set_console("RAAMO'S CHAMBER! Kiniport Body to the ledge & offer Shuba!");
    vibes_double_pulse();
    audio_play_song(SONG_MAIN_THEME);
    return;
  }
  if (room_id == 0x0BE || room_id == 0x180) {
    audio_play_random_motif();
  }
  describe_current_room();
}

static void enter_room(uint16_t room_id, bool is_interior, int px_x, int px_y, bool reset_fall) {
  enter_room_ex(room_id, is_interior, px_x, px_y, reset_fall, true);
}

static bool check_water_hazard(void) {
  PlayerState *p = &s_gc->player;
  int col = p->px_x / 8;
  int row_feet = (p->px_y - 2) / 8;
  int row_below = p->px_y / 8;
  if (!tile_is_water(room_get_tile(&s_gc->room, col, row_feet)) &&
      !tile_is_water(room_get_tile(&s_gc->room, col, row_below))) {
    return false;
  }

  // Authentic BTROOT.EXE 0x593d drowning rescue: return to Home Nid, time passes!
  uint16_t nid_room = 0x03D;
  uint8_t sx = 22, sy = 9;
  world_get_quester_start(s_gc->stats.quester_id, &nid_room, &sx, &sy);

  p->auto_walk_dir = 0;
  p->is_running = false;
  p->climb_dir = 0;
  p->shuba_deployed = false;
  p->vy = 0;
  p->y_sub = 0;
  p->fall_accum_px = 0;
  p->motion = PSTATE_IDLE;
  p->sprite_frame = (p->facing < 0) ? 0 : 3;

  // Advance clock by 4 periods (half a day) and recover stamina/rest slightly
  s_gc->stats.time_period = (uint8_t)(s_gc->stats.time_period + 4);
  if (s_gc->stats.time_period >= 8) {
    s_gc->stats.time_period = (uint8_t)(s_gc->stats.time_period - 8);
    if (s_gc->stats.current_day < 50) s_gc->stats.current_day++;
  }
  s_gc->stats.period_ticks = 0;
  if (s_gc->stats.stamina < s_gc->stats.stamina_max) {
    s_gc->stats.stamina = s_gc->stats.stamina_max;
  }

  enter_room(nid_room, true, sx * 8 + 4, (sy + 1) * 8, true);
  vibes_double_pulse();
  audio_play_sfx(SFX_HURT);
  set_console("You were found near the water. Time has passed.");
  return true;
}

static void start_new_quest_for_quester(uint8_t quester_id) {
  world_data_init(s_gc, quester_id);
  uint16_t nid_room = 0x03D;
  uint8_t sx = 22, sy = 9;
  world_get_quester_start(quester_id, &nid_room, &sx, &sy);

  // Start inside the quester's home Nid (just like original BTROOT), with doorway right there!
  s_gc->mode = MODE_PLAYING;
  s_gc->player.facing = 1;
  s_gc->player.auto_walk_dir = 0;
  s_gc->player.climb_dir = 0;
  s_gc->player.shuba_deployed = false;
  s_gc->player.vy = 0;
  s_gc->player.motion = PSTATE_IDLE;
  s_has_active_quest = true;

  enter_room(nid_room, true, sx * 8 + 4, (sy + 1) * 8, true);
  // Manual slots 1..5 stay untouched until player saves manually; exiting writes Exit Snapshot!
  save_system_set_active_slot(SAVE_SLOT_NONE);
  char welcome[128];
  snprintf(welcome, sizeof(welcome), "%s's Nid! Grab gear (Center/SEL), tap Top at door.",
           world_quester_name(quester_id));
  set_console(welcome);
  audio_play_song(SONG_ATTRACT_FANFARE);
}

static void show_title_screen(void) {
  s_gc->mode = MODE_TITLE;
  world_load_room(s_gc, TITLE_ROOM_ID, false);
  // Center the viewport cleanly over the 320px title banner on both emery (cam=60) and gabbro (cam=30)
  s_gc->cam_x = MAX_CAM_X / 2;
  s_gc->cam_target_x = s_gc->cam_x;
  s_gc->cam_y = 0;
  s_gc->cam_target_y = 0;
  s_gc->cam_manual = false;
  if (save_system_has_any_save()) {
    set_console("SEL/Tap: Resume / Saved Quests | DN: New Quest");
  } else {
    set_console("SEL/Tap: Choose Your Quester & Begin Quest!");
  }
  audio_play_song(SONG_MAIN_THEME);
}

static void demo_start_quester_reel(uint8_t quester_id, uint16_t room_id,
                                    int px_x, int px_y, int8_t facing,
                                    SongId song, const char *caption) {
  world_data_init(s_gc, quester_id);
  s_gc->stats.stamina = 30;
  s_gc->stats.stamina_max = 30;
  s_gc->stats.inventory_count = 1;
  s_gc->stats.inventory[0] = ITEM_SHUBA;
  world_sync_inventory_flags(s_gc);

  s_gc->mode = MODE_DEMO;
  s_demo_ticks = 0;
  s_demo_subjump_done = false;

  PlayerState *p = &s_gc->player;
  p->facing = facing;
  p->auto_walk_dir = 0;
  p->is_running = false;
  p->climb_dir = 0;
  p->shuba_deployed = false;
  p->vy = 0;
  p->y_sub = 0;
  p->glide_x_sub = 0;
  p->jump_arc_frames = 0;
  p->jump_hang_frames = 0;
  p->fall_accum_px = 0;
  p->bonked_in_air = false;
  p->motion = PSTATE_IDLE;
  p->sprite_frame = (facing < 0) ? 0 : 3;

  enter_room(room_id, false, px_x, px_y, true);
  set_console(caption);
  audio_play_song(song);
}

static void start_demo_intro(void) {
  // Reel 0: Authentic 1984 Windham Classics attract demo (BTROOT.EXE CS:0x430C..0x4567):
  // Quester Genaa (ID 1) starts on center stage beneath "BELOW THE ROOT" (Room 0x09D)!
  s_gc->is_sample_quest = false;
  s_demo_stage = 0;
  char banner[96];
  world_load_string(s_gc, META_STR_COPYRIGHT, banner, sizeof(banner));
  demo_start_quester_reel(1, TITLE_ROOM_ID, 12 * 8 + 4, 14 * 8, 1,
                          SONG_MAIN_THEME, banner);
  // Frame the full "BELOW THE ROOT" banner on opening beat before tracking Genaa
  s_gc->cam_x = MAX_CAM_X / 2;
  s_gc->cam_target_x = s_gc->cam_x;
  s_gc->cam_y = 0;
  s_gc->cam_target_y = 0;
  s_gc->cam_manual = false;
}

static void start_sample_quest(void) {
  // Authentic 1984 BTROOT.EXE Main Menu -> SAMPLE QUEST (0x606F -> 0x79E0, Script 0 CS:0x4110..0x430B):
  // Preserve any active quest in Exit Snapshot first so player never loses progress!
  if (s_has_active_quest && s_gc) {
    save_system_save_slot(SAVE_SLOT_SNAPSHOT, s_gc);
    s_has_active_quest = false;
  }
  s_gc->is_sample_quest = true;
  s_demo_stage = 30;
  // Exact BTROOT.EXE 0x7A03 start: Neric (ID 0) in Room 0x0E4 at (24, 15) with Shuba + Attract Fanfare!
  demo_start_quester_reel(0, 0x0E4, 24 * 8 + 4, 15 * 8, -1,
                          SONG_ATTRACT_FANFARE,
                          "SAMPLE QUEST: Watch Neric explore Green-Sky! (Tap/SEL: Menu)");
  s_gc->player.auto_walk_dir = -1;
  s_gc->player.is_running = false;
}

static void handle_title_start(bool force_new);

static void exit_demo_to_start(bool force_new) {
  s_gc->mode = MODE_TITLE;
  s_gc->player.auto_walk_dir = 0;
  s_gc->player.is_running = false;
  s_gc->player.climb_dir = 0;
  s_gc->player.shuba_deployed = false;
  handle_title_start(force_new);
}

static bool try_enter_door(void) {
  int8_t slot = find_door_at_player();
  if (slot < 0) return false;

  // Authentic BTROOT.EXE 0x16BF..0x170E Sky-Nid Cloud Dream warp (0x009 <-> 0x0BE/0x0BF)!
  uint8_t dream = get_dream_state();
  if (dream == 1 && s_gc->room.room_id == 0x0009) {
    set_dream_state(2);
    s_gc->player.auto_walk_dir = 0;
    s_gc->player.is_running = false;
    s_gc->player.climb_dir = 0;
    s_gc->player.shuba_deployed = false;
    s_gc->player.vy = 0;
    s_gc->player.motion = PSTATE_IDLE;
    vibes_short_pulse();
    audio_play_random_motif();
    enter_room(0x00BE, true, 0x12 * 8 + 4, (0x0E + 1) * 8, true);
    set_console("A DREAM OF CLOUDS... Walk east to meet D'ol Neshom!");
    return true;
  }
  if (dream == 2 && s_gc->room.room_id == 0x00BE) {
    set_dream_state(0);
    s_gc->player.auto_walk_dir = 0;
    s_gc->player.is_running = false;
    s_gc->player.climb_dir = 0;
    s_gc->player.shuba_deployed = false;
    s_gc->player.vy = 0;
    s_gc->player.motion = PSTATE_IDLE;
    vibes_short_pulse();
    audio_play_sfx(SFX_DOOR);
    enter_room(0x0009, true, 0x18 * 8 + 4, (0x0D + 1) * 8, true);
    set_console("You awaken back inside the Sky-Nid!");
    return true;
  }

  DoorInfo *d = &s_gc->room.doors[slot];
  if (!d->valid) return false;

  // Authentic BTROOT.EXE 0x1711..0x1757 Guarded Doors:
  // - 0xC0 (Room 0x160): bribed by offering Wissenberries to Guard 0x34 (permanent after 2)
  // - 0xC1 (Room 0x020): bribed by offering a Token to Guard 0x35
  if (!s_gc->debug_noclip && s_gc->room.lock_flag == 0xC0 &&
      !s_gc->room.guard_pass && !(s_gc->stats.story_flags & STORY_FLAG_GUARD1_PERM)) {
    set_console("THE DOOR IS LOCKED (Offer Wissenberries to the guard!)");
    vibes_short_pulse();
    audio_play_sfx(SFX_ERROR);
    return true;
  }
  if (!s_gc->debug_noclip && s_gc->room.lock_flag == 0xC1 && !s_gc->room.guard_pass) {
    set_console("THE DOOR IS LOCKED (Offer a Token to the guard!)");
    vibes_short_pulse();
    audio_play_sfx(SFX_ERROR);
    return true;
  }

  bool was_crouching = (s_gc->player.motion == PSTATE_CROUCHING);
  s_gc->player.auto_walk_dir = 0;
  s_gc->player.is_running = false;
  s_gc->player.climb_dir = 0;
  s_gc->player.shuba_deployed = false;
  s_gc->player.vy = 0;
  s_gc->player.motion = was_crouching ? PSTATE_CROUCHING : PSTATE_IDLE;
  s_gc->player.sprite_frame = was_crouching
      ? ((s_gc->player.facing < 0) ? 17 : 20)
      : ((s_gc->player.facing < 0) ? 0 : 3);
  vibes_short_pulse();
  audio_play_sfx(SFX_DOOR);
  enter_room(d->dest_room, d->dest_interior, d->dest_x * 8 + 4, (d->dest_y + 1) * 8, true);
  return true;
}

static void speak_with_npc(bool pense_mode) {
  NpcState *npc = &s_gc->room.npc;
  if (!npc->active) {
    set_console(pense_mode ? "PENSE WHOM?" : "No one is here.");
    return;
  }
  // Exact BTROOT.EXE 0x3680 trust check: compare quester's Kindar (8E23/pense_skill)
  // or Erdling (8E24/kini_skill) affinity against NPC's required threshold (buf[226] >> 4).
  uint8_t my_trust = (npc->faction == 1) ? s_gc->stats.kini_skill : s_gc->stats.pense_skill;
  bool trusted = (my_trust >= npc->trust_req);

  char l1[60], l2[60], out[128];
  if (pense_mode) {
    if ((s_gc->stats.spirit_skills & (SKILL_PENSE_EMOTION | SKILL_PENSE_MESSAGE)) == 0) {
      audio_play_sfx(SFX_ERROR);
      set_console("YOU LACK THE SPIRIT SKILL");
      return;
    }
    if (!s_gc->debug_god_mode) {
      if (s_gc->stats.spirit < 1) {
        audio_play_sfx(SFX_ERROR);
        set_console("YOU NEED MORE SPIRIT STRENGTH");
        return;
      }
      s_gc->stats.spirit--;
    }
    uint8_t emo = trusted ? npc->kindar_pense[0] : npc->erdling_pense[0];
    uint8_t deep = (s_gc->stats.spirit_skills & SKILL_PENSE_MESSAGE)
                   ? (trusted ? npc->kindar_pense[1] : npc->erdling_pense[1])
                   : 0;
    world_load_string(s_gc, emo, l1, sizeof(l1));
    world_load_string(s_gc, deep, l2, sizeof(l2));

    // Authentic BTROOT.EXE 0x392C..0x3960: Pensing Forest Animals (lock_flag == 0x01)
    // with Pense Messages raises Spirit Limit +1 (once per animal) & refills Spirit!
    bool animal_boosted = false;
    const char *learned = NULL;
    if (s_gc->room.lock_flag == 0x01 && (s_gc->stats.spirit_skills & SKILL_PENSE_MESSAGE)) {
      uint32_t bit = spirit_npc_flag_bit(npc->npc_id);
      if (bit && !(s_gc->stats.story_flags & bit)) {
        s_gc->stats.story_flags |= bit;
        uint8_t prev_skills = s_gc->stats.spirit_skills;
        if (s_gc->stats.spirit_max < 35) s_gc->stats.spirit_max++;
        s_gc->stats.spirit = s_gc->stats.spirit_max;
        s_gc->stats.spirit_skills = (uint8_t)(s_gc->stats.spirit_skills |
                                              spirit_skills_for_limit(s_gc->stats.spirit_max));
        learned = newly_unlocked_skill_name((uint8_t)(s_gc->stats.spirit_skills & ~prev_skills));
        animal_boosted = true;
      }
    }

    if (animal_boosted && learned) {
      vibes_double_pulse();
      audio_play_song(SONG_VICTORY_FANFARE);
      snprintf(out, sizeof(out), "THE SPIRIT RISES! (Sp %u) Learned %s!",
               (unsigned)s_gc->stats.spirit_max, learned);
    } else if (animal_boosted) {
      vibes_short_pulse();
      audio_play_random_motif();
      snprintf(out, sizeof(out), "THE SPIRIT RISES WITHIN! (Spirit Limit -> %u)",
               (unsigned)s_gc->stats.spirit_max);
    } else if (l1[0] && l2[0]) {
      audio_play_random_motif();
      snprintf(out, sizeof(out), "EMOTION: %.40s | \"%.54s\"", l1, l2);
    } else if (l1[0]) {
      audio_play_sfx(SFX_MENU_CONFIRM);
      snprintf(out, sizeof(out), "EMOTION: %.96s", l1);
    } else {
      snprintf(out, sizeof(out), "NO RESPONSE");
    }
  } else {
    uint8_t s1 = trusted ? npc->kindar_speak[0] : npc->erdling_speak[0];
    uint8_t s2 = trusted ? npc->kindar_speak[1] : npc->erdling_speak[1];
    // BTROOT.EXE 0x69B0: speaking to an NPC whose offer_item == 0x10 offers you a nid!
    if (npc->offer_item == 0x10) {
      s_gc->room.nid_offered = true;
    }
    // Authentic BTROOT.EXE 0x3AD4: Speaking to D'ol Falla (lock_flag == 0xD0) grants Falla's Key!
    if (s_gc->room.lock_flag == 0xD0) {
      s_gc->stats.story_flags |= STORY_FLAG_FALLA_PERM;
      vibes_short_pulse();
      audio_play_random_motif();
    }
    // Authentic BTROOT.EXE 0x3AE5..0x3B13: Speaking to any of the 5 Spiritual Leaders
    // (lock_flag == 0x40: Wise Child, Hermit, Raamo's Mother, D'ol Neshom, Vatar) raises Spirit Limit +5!
    const char *learned = NULL;
    bool leader_boosted = false;
    if (s_gc->room.lock_flag == 0x40) {
      uint32_t bit = spirit_npc_flag_bit(npc->npc_id);
      if (bit && !(s_gc->stats.story_flags & bit)) {
        s_gc->stats.story_flags |= bit;
        uint8_t prev_skills = s_gc->stats.spirit_skills;
        s_gc->stats.spirit_max = (uint8_t)((s_gc->stats.spirit_max + 5 <= 35)
                                           ? (s_gc->stats.spirit_max + 5) : 35);
        s_gc->stats.spirit = s_gc->stats.spirit_max;
        s_gc->stats.spirit_skills = (uint8_t)(s_gc->stats.spirit_skills |
                                              spirit_skills_for_limit(s_gc->stats.spirit_max));
        learned = newly_unlocked_skill_name((uint8_t)(s_gc->stats.spirit_skills & ~prev_skills));
        leader_boosted = true;
      }
    }
    world_load_string(s_gc, s1, l1, sizeof(l1));
    world_load_string(s_gc, s2, l2, sizeof(l2));
    if (leader_boosted && learned) {
      vibes_double_pulse();
      audio_play_song(SONG_VICTORY_FANFARE);
      snprintf(out, sizeof(out), "\"%.55s\" NEW SPIRIT SKILL: %s!", l1, learned);
    } else if (leader_boosted) {
      vibes_short_pulse();
      audio_play_random_motif();
      snprintf(out, sizeof(out), "\"%.65s\" Spirit Limit -> %u!",
               l1, (unsigned)s_gc->stats.spirit_max);
    } else if (l1[0] && l2[0]) {
      snprintf(out, sizeof(out), "\"%.55s %.55s\"", l1, l2);
    } else if (l1[0]) {
      snprintf(out, sizeof(out), "\"%.110s\"", l1);
    } else {
      // Exact BTROOT.EXE CS:0x372C fallback when NPC has no dialogue (e.g. creatures/guards)
      snprintf(out, sizeof(out), "NO RESPONSE");
    }
  }
  // Hide persistent time-of-day footer while showing Speak/Pense dialogue
  set_console_ex(out, true);
}

static bool player_carries_item(ItemType type) {
  for (uint8_t i = 0; i < s_gc->stats.inventory_count; i++) {
    if (s_gc->stats.inventory[i] == (uint8_t)type) return true;
  }
  return false;
}

static bool try_take_nearby(void) {
  int tx = s_gc->player.px_x / 8;
  int ty = (s_gc->player.px_y - 12) / 8; // body center so items on Nid shelves & floors are easy to grab
  int16_t oid = world_find_object_near(s_gc, tx, ty, 3);
  if (oid < 0) return false;
  // Exact BTROOT.EXE 0x2257 merchant guard: must pay 1 Token via BUY before taking shop merchandise!
  if (s_gc->room.lock_flag == 0x80 && !s_gc->room.shop_paid && !s_gc->debug_noclip) {
    vibes_short_pulse();
    audio_play_sfx(SFX_ERROR);
    set_console("IT WAS NOT OFFERED TO YOU");
    return true;
  }
  int8_t itype = world_object_item_type(s_gc, (uint8_t)oid);
  // Exact BTROOT.EXE 0x22B3: D'ol Falla's Key requires D'ol Falla's permission (Int 0x047)!
  if (itype == ITEM_FALLA_KEY && !(s_gc->stats.story_flags & STORY_FLAG_FALLA_PERM) && !s_gc->debug_noclip) {
    vibes_short_pulse();
    audio_play_sfx(SFX_ERROR);
    set_console("IT WAS NOT OFFERED TO YOU (Visit D'ol Falla in Vine Palace!)");
    return true;
  }
  if (world_take_object(s_gc, (uint8_t)oid)) {
    if (s_gc->room.shop_paid) {
      s_gc->room.shop_paid = false;
    }
    char buf[96];
    snprintf(buf, sizeof(buf), "Taken: %s (%u/%u carried)",
             world_item_name((uint8_t)itype),
             (unsigned)s_gc->stats.inventory_count, (unsigned)INVENTORY_MAX);
    set_console(buf);
    vibes_short_pulse();
    audio_play_sfx(SFX_MENU_CONFIRM);
  } else {
    audio_play_sfx(SFX_ERROR);
    set_console("You can carry no more! (Open Menu -> Drop to free a slot)");
  }
  return true;
}

static bool is_living_branch_tile(uint8_t tid) {
  return (tid >= 0x02 && tid <= 0x06) || tid == 0xDF;
}

static bool is_sellable_item_type(uint8_t itype) {
  switch (itype) {
    case ITEM_HONEYLAMP:
    case ITEM_ROAST_LAPAN:
    case ITEM_PAN_BREAD:
    case ITEM_FRUITS_NUTS:
    case ITEM_SHUBA:
    case ITEM_TRENCHER:
    case ITEM_WISSENBERRY:
    case ITEM_VINE_ROPE:
      return true;
    default:
      return false;
  }
}

// Exact BTROOT.EXE 0x3784 / 0x3EE0..0x3F6A Merchant BUY
static void action_buy(void) {
  if (s_gc->room.lock_flag != 0x80) {
    audio_play_sfx(SFX_ERROR);
    set_console("THERE IS NO MERCHANT HERE");
    return;
  }
  if (s_gc->room.shop_paid) {
    set_console("TAKE WHICHEVER ONE PLEASES YOU");
    return;
  }
  int tok_idx = -1;
  for (uint8_t i = 0; i < s_gc->stats.inventory_count; i++) {
    if (s_gc->stats.inventory[i] == ITEM_TOKEN) {
      tok_idx = i;
      break;
    }
  }
  if (tok_idx < 0) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU HAVE NO TOKENS");
    return;
  }
  world_remove_inventory_item(s_gc, (uint8_t)tok_idx);
  s_gc->room.shop_paid = true;
  vibes_short_pulse();
  audio_play_sfx(SFX_MENU_CONFIRM);
  set_console("TAKE WHICHEVER ONE PLEASES YOU");
}

// Exact BTROOT.EXE 0x3FB8..0x4100 Merchant SELL
static void action_sell_item(uint8_t inv_idx) {
  if (s_gc->room.lock_flag != 0x80) {
    audio_play_sfx(SFX_ERROR);
    set_console("THERE IS NO MERCHANT HERE");
    return;
  }
  if (inv_idx >= s_gc->stats.inventory_count) return;
  uint8_t itype = s_gc->stats.inventory[inv_idx];
  if (!is_sellable_item_type(itype)) {
    audio_play_sfx(SFX_ERROR);
    set_console("I'M NOT INTERESTED");
    return;
  }
  s_gc->stats.inventory[inv_idx] = ITEM_TOKEN;
  world_sync_inventory_flags(s_gc);
  world_update_room_lighting(s_gc);
  vibes_short_pulse();
  audio_play_sfx(SFX_MENU_CONFIRM);
  set_console("HERE IS YOUR TOKEN");
}

// Exact BTROOT.EXE 0x50E9..0x52B6 OFFER item to NPC
static void action_offer_item(uint8_t inv_idx) {
  if (!s_gc->room.npc.active) {
    audio_play_sfx(SFX_ERROR);
    set_console("OFFER TO WHOM?");
    return;
  }
  if (inv_idx >= s_gc->stats.inventory_count) return;
  uint8_t itype = s_gc->stats.inventory[inv_idx];
  uint8_t npc_id = s_gc->room.npc.npc_id;

  if (npc_id == 0x49 && (itype == ITEM_SHUBA || itype == ITEM_VINE_ROPE)) {
    world_remove_inventory_item(s_gc, inv_idx);
    vibes_long_pulse();
    audio_play_song(SONG_VICTORY_FANFARE);
    char vtxt[112];
    world_load_string(s_gc, META_STR_VICTORY, vtxt, sizeof(vtxt));
    char buf[144];
    snprintf(buf, sizeof(buf), "%s (Day %u)",
             vtxt[0] ? vtxt : "QUEST COMPLETE!",
             (unsigned)s_gc->stats.current_day);
    set_console(buf);
  } else if (npc_id == 0x34 && itype == ITEM_WISSENBERRY) {
    // Exact BTROOT.EXE 0x5266..0x52B6: Bribe Guard 0x34 -> unlocks 0x160 door to 0x000!
    world_remove_inventory_item(s_gc, inv_idx);
    s_gc->room.guard_pass = true;
    if (s_gc->stats.story_flags & STORY_FLAG_GUARD1_ONCE) {
      s_gc->stats.story_flags |= STORY_FLAG_GUARD1_PERM;
    } else {
      s_gc->stats.story_flags |= STORY_FLAG_GUARD1_ONCE;
    }
    vibes_short_pulse();
    audio_play_random_motif();
    set_console("YOU MAY ENTER");
  } else if (npc_id == 0x35 && itype == ITEM_TOKEN) {
    // Exact BTROOT.EXE 0x527E..0x52B6: Bribe Guard 0x35 -> unlocks 0x020 door to 0x180!
    world_remove_inventory_item(s_gc, inv_idx);
    s_gc->room.guard_pass = true;
    vibes_short_pulse();
    audio_play_random_motif();
    set_console("YOU MAY ENTER");
  } else if (itype == ITEM_TOKEN) {
    world_remove_inventory_item(s_gc, inv_idx);
    s_gc->stats.food = s_gc->stats.food_max;
    s_gc->stats.rest = s_gc->stats.rest_max;
    s_gc->room.nid_offered = true;
    vibes_short_pulse();
    audio_play_random_motif();
    set_console("THANK YOU! The inhabitant shares food & offers you a nid.");
  } else {
    audio_play_sfx(SFX_ERROR);
    set_console("NO RESPONSE");
  }
}

// Exact BTROOT.EXE 0x4A18..0x4A98 RENEW (return to Home Nid, restore all stats, advance 1 day)
static void action_renew(void) {
  uint16_t nid_room = 0x03D;
  uint8_t sx = 22, sy = 9;
  world_get_quester_start(s_gc->stats.quester_id, &nid_room, &sx, &sy);

  PlayerState *p = &s_gc->player;
  p->auto_walk_dir = 0;
  p->is_running = false;
  p->climb_dir = 0;
  p->shuba_deployed = false;
  p->vy = 0;
  p->y_sub = 0;
  p->glide_x_sub = 0;
  p->jump_arc_frames = 0;
  p->jump_hang_frames = 0;
  p->fall_accum_px = 0;
  p->bonked_in_air = false;
  p->motion = PSTATE_IDLE;
  p->sprite_frame = (p->facing < 0) ? 0 : 3;

  RpgStats *st = &s_gc->stats;
  if (st->current_day < 50) st->current_day++;
  st->period_ticks = 0;
  st->food = st->food_max;
  st->rest = st->rest_max;
  st->stamina = st->stamina_max;
  st->spirit = st->spirit_max;

  enter_room(nid_room, true, sx * 8 + 4, (sy + 1) * 8, true);
  vibes_double_pulse();
  audio_play_song(SONG_ATTRACT_FANFARE);
  set_console("YOU HAVE BEEN RENEWED. A DAY HAS PASSED.");
}

static void start_examine_mode(void) {
  s_gc->mode = MODE_EXAMINING;
  s_gc->player.auto_walk_dir = 0;
  s_gc->player.climb_dir = 0;
  int16_t cx = (int16_t)(s_gc->player.px_x - s_gc->cam_x);
  if (cx < 16 || cx > VIEWPORT_W - 16) cx = VIEWPORT_W / 2;
  s_gc->examine_x = cx;
  s_gc->examine_y = (int16_t)(s_gc->player.px_y - s_gc->cam_y - 16);
  if (s_gc->examine_y < 8 || s_gc->examine_y >= VIEWPORT_H) s_gc->examine_y = VIEWPORT_H / 2;
  vibes_short_pulse();
  set_console("EXAMINE: Drag to pan room, tap NPC/item to Pense/inspect. BACK exits.");
}

static void start_kiniport_body(void) {
  if ((s_gc->stats.spirit_skills & SKILL_KINIPORT_BODY) == 0) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU LACK THE SPIRIT SKILL");
    return;
  }
  if (!s_gc->debug_god_mode && s_gc->stats.spirit < 10) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU NEED MORE SPIRIT STRENGTH");
    return;
  }
  s_gc->mode = MODE_KINIPORT_BODY;
  s_gc->player.auto_walk_dir = 0;
  s_gc->player.is_running = false;
  s_gc->player.climb_dir = 0;
  int16_t cx = (int16_t)(s_gc->player.px_x - s_gc->cam_x);
  if (cx < 16 || cx > VIEWPORT_W - 16) cx = VIEWPORT_W / 2;
  s_gc->examine_x = cx;
  s_gc->examine_y = (int16_t)(s_gc->player.px_y - s_gc->cam_y - 16);
  if (s_gc->examine_y < 8 || s_gc->examine_y >= VIEWPORT_H) s_gc->examine_y = VIEWPORT_H / 2;
  vibes_short_pulse();
  set_console("KINIPORT BODY: Tap any visible spot on screen to teleport. BACK cancels.");
}

static void kiniport_body_to_point(int16_t vx, int16_t vy) {
  if (!s_gc->debug_god_mode && s_gc->stats.spirit < 10) {
    audio_play_sfx(SFX_ERROR);
    s_gc->mode = MODE_PLAYING;
    set_console("YOU NEED MORE SPIRIT STRENGTH");
    return;
  }
  // Strictly allow teleporting ONLY to places on the visible screen!
  if (vx < 0 || vx >= VIEWPORT_W || vy < 0 || vy >= VIEWPORT_H) {
    audio_play_sfx(SFX_ERROR);
    set_console("Pick a visible spot on screen to Kiniport!");
    return;
  }

  int world_x = s_gc->cam_x + vx;
  int world_y = s_gc->cam_y + vy;

  int dc = 0, dr = 0;
  if (s_gc->smooth_scroll) {
    if (world_x < 0) dc = -1;
    else if (world_x >= ROOM_PX_W) dc = 1;
    if (world_y < 0) dr = -1;
    else if (world_y >= ROOM_PX_H) dr = 1;
  }

  int local_x = world_x - dc * ROOM_PX_W;
  int local_y = world_y - dr * ROOM_SCROLL_H;
  if (local_x < 8) local_x = 8;
  if (local_x > ROOM_PX_W - 8) local_x = ROOM_PX_W - 8;
  if (local_y < 16) local_y = 16;
  if (local_y > ROOM_PX_H - 1) local_y = ROOM_PX_H - 1;

  int col = local_x / 8;
  int row = (local_y - 2) / 8;
  if (row < 0) row = 0;
  if (row >= ROOM_ROWS) row = ROOM_ROWS - 1;

  uint16_t target_room = s_gc->room.room_id;
  const uint8_t *target_tm = s_gc->room.tilemap;
  bool target_dark = s_gc->room.is_dark;

  if (dc != 0 || dr != 0) {
    int min_c, max_c, min_r, max_r;
    bool wrap_x;
    world_get_scroll_bounds(s_gc, &min_c, &max_c, &min_r, &max_r, &wrap_x);
    int tc = (int)(s_gc->room.room_id % WORLD_COLS) + dc;
    int tr = (int)(s_gc->room.room_id / WORLD_COLS) + dr;
    bool ok = (tr >= min_r && tr <= max_r);
    if (wrap_x) tc = (tc + WORLD_COLS) % WORLD_COLS;
    else if (tc < min_c || tc > max_c) ok = false;
    if (!ok) {
      audio_play_sfx(SFX_ERROR);
      set_console("Cannot Kiniport outside the room!");
      return;
    }
    target_room = (uint16_t)(tr * WORLD_COLS + tc);
    const SmoothRoomSlot *sl = world_find_smooth_slot(s_gc, target_room);
    if (!sl) {
      audio_play_sfx(SFX_ERROR);
      set_console("Cannot Kiniport there!");
      return;
    }
    target_tm = sl->tilemap;
    target_dark = sl->is_dark;
  }

  if (target_dark && !s_gc->debug_noclip) {
    audio_play_sfx(SFX_ERROR);
    set_console("Too dark to see where to Kiniport!");
    return;
  }

  uint8_t t_feet = target_tm[row * ROOM_COLS + col];
  uint8_t t_head = (row >= 2) ? target_tm[(row - 2) * ROOM_COLS + col] : 0;
  if (!s_gc->debug_noclip && (tile_is_hard_wall(t_feet) || tile_is_hard_wall(t_head))) {
    audio_play_sfx(SFX_ERROR);
    set_console("Cannot Kiniport inside solid wall! Pick open space.");
    return;
  }
  if (tile_is_solid(t_feet, false)) {
    local_y = row * 8;
  }

  if (!s_gc->debug_god_mode) {
    s_gc->stats.spirit = (uint8_t)(s_gc->stats.spirit - 10);
  }
  if (target_room != s_gc->room.room_id) {
    int16_t prev_cx = s_gc->cam_x;
    int16_t prev_cy = s_gc->cam_y;
    world_cache_current_room(s_gc);
    enter_room_ex(target_room, s_gc->room.is_interior, local_x, local_y, true, false);
    s_gc->cam_x = clamp_cam_val((int16_t)(prev_cx - dc * ROOM_PX_W));
    s_gc->cam_y = clamp_cam_y_val((int16_t)(prev_cy - dr * ROOM_SCROLL_H));
    s_gc->cam_target_x = s_gc->cam_x;
    s_gc->cam_target_y = s_gc->cam_y;
    world_sync_smooth_cache(s_gc);
  }
  PlayerState *p = &s_gc->player;
  p->px_x = (int16_t)local_x;
  p->px_y = (int16_t)local_y;
  p->auto_walk_dir = 0;
  p->is_running = false;
  p->climb_dir = 0;
  p->shuba_deployed = false;
  p->vy = 0;
  p->y_sub = 0;
  p->glide_x_sub = 0;
  p->jump_arc_frames = 0;
  p->jump_hang_frames = 0;
  p->fall_accum_px = 0;
  p->bonked_in_air = false;
  p->motion = has_support_at(p->px_x, p->px_y, false) ? PSTATE_IDLE : PSTATE_FALLING;
  p->sprite_frame = (p->facing < 0) ? 0 : 3;

  s_gc->mode = MODE_PLAYING;
  s_gc->cam_manual = false;
  vibes_double_pulse();
  audio_play_random_motif();
  set_console("YOU KINIPORT THROUGH GREEN-SKY!");
}

static void try_interact_grounded(void) {
  // Prioritize doorways over nearby items so Select / Center tap cleanly exits shops & rooms!
  if (try_enter_door()) return;
  if (try_take_nearby()) return;
  if (s_gc->room.npc.active) {
    int dx = s_gc->room.npc.px_x - s_gc->player.px_x;
    if (dx < 0) dx = -dx;
    if (dx <= 72) {
      speak_with_npc(false);
      return;
    }
  }
  set_console("Nothing nearby. BACK: Menu");
}

// Exact BTROOT.EXE 0x7314..0x73C2 GRUNSPREKE: grow a living limb (tile 0xDF) ahead!
static void cast_grunspreke(void) {
  if ((s_gc->stats.spirit_skills & SKILL_GRUNSPREKE) == 0) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU LACK THE SPIRIT SKILL");
    return;
  }
  if (!s_gc->debug_god_mode && s_gc->stats.spirit < 2) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU NEED MORE SPIRIT STRENGTH");
    return;
  }
  PlayerState *p = &s_gc->player;
  int col = p->px_x / 8;
  int row = p->px_y / 8;
  int dir = (p->facing < 0) ? -1 : 1;
  int target_col = col + dir;

  bool outdoors = (!s_gc->room.is_interior && !s_gc->room.is_underground);
  uint8_t t_under = (row >= 0 && row < ROOM_ROWS) ? room_get_tile(&s_gc->room, col, row) : 0;
  uint8_t t_ahead = (row >= 0 && row < ROOM_ROWS && target_col >= 0 && target_col < ROOM_COLS)
                    ? room_get_tile(&s_gc->room, target_col, row) : 0xFF;

  if (!outdoors || !is_living_branch_tile(t_under) ||
      target_col < 0 || target_col >= ROOM_COLS || row < 0 || row >= ROOM_ROWS ||
      is_living_branch_tile(t_ahead) || tile_is_hard_wall(t_ahead)) {
    audio_play_sfx(SFX_ERROR);
    set_console("GRUNSPREKING DOESN'T WORK HERE");
    return;
  }

  s_gc->room.tilemap[row * ROOM_COLS + target_col] = 0xDF;
  if (!s_gc->debug_god_mode) {
    s_gc->stats.spirit = (uint8_t)(s_gc->stats.spirit - 2);
  }
  p->px_x = (int16_t)(target_col * 8 + 4);
  p->auto_walk_dir = 0;
  p->is_running = false;
  vibes_short_pulse();
  audio_play_random_motif();
  set_console("THE LIMB GROWS");
}

// Exact BTROOT.EXE 0x71B1 KINIPORT TOOLS (5 Spirit): pull loose object in room to hands
static void cast_kiniport(void) {
  if ((s_gc->stats.spirit_skills & SKILL_KINIPORT_TOOLS) == 0) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU LACK THE SPIRIT SKILL");
    return;
  }
  if (!s_gc->debug_god_mode && s_gc->stats.spirit < 5) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU NEED MORE SPIRIT STRENGTH");
    return;
  }
  if (s_gc->room.lock_flag == 0x80 && !s_gc->room.shop_paid && !s_gc->debug_noclip) {
    audio_play_sfx(SFX_ERROR);
    set_console("IT WAS NOT OFFERED TO YOU");
    return;
  }
  // Only Kiniport objects currently visible on the watch screen!
  int16_t oid = world_find_visible_object(s_gc);
  if (oid < 0) {
    audio_play_sfx(SFX_ERROR);
    set_console("KINIPORT: No visible object on screen to pull.");
    return;
  }
  int8_t itype = world_object_item_type(s_gc, (uint8_t)oid);
  if (itype == ITEM_FALLA_KEY && !(s_gc->stats.story_flags & STORY_FLAG_FALLA_PERM) && !s_gc->debug_noclip) {
    audio_play_sfx(SFX_ERROR);
    set_console("IT WAS NOT OFFERED TO YOU");
    return;
  }
  if (world_take_object(s_gc, (uint8_t)oid)) {
    if (!s_gc->debug_god_mode) {
      s_gc->stats.spirit = (uint8_t)(s_gc->stats.spirit - 5);
    }
    if (s_gc->room.shop_paid) s_gc->room.shop_paid = false;
    char buf[112];
    snprintf(buf, sizeof(buf), "KINIPORT: You pull %s straight into your hands!",
             world_item_name((uint8_t)itype));
    set_console(buf);
    vibes_double_pulse();
    audio_play_random_motif();
  } else {
    audio_play_sfx(SFX_ERROR);
    set_console("KINIPORT: Inventory full! Drop an item first.");
  }
}

// Exact BTROOT.EXE 0x7284..0x72E2 HEAL (5 Spirit): restores Food (+2), Rest (+2) & Stamina
static void cast_heal(void) {
  if ((s_gc->stats.spirit_skills & SKILL_HEAL) == 0) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU LACK THE SPIRIT SKILL");
    return;
  }
  if (!s_gc->debug_god_mode && s_gc->stats.spirit < 5) {
    audio_play_sfx(SFX_ERROR);
    set_console("YOU NEED MORE SPIRIT STRENGTH");
    return;
  }
  RpgStats *st = &s_gc->stats;
  if (!s_gc->debug_god_mode) {
    st->spirit = (uint8_t)(st->spirit - 5);
  }
  st->food = (uint8_t)((st->food + 2 > st->food_max) ? st->food_max : st->food + 2);
  st->rest = (uint8_t)((st->rest + 2 > st->rest_max) ? st->rest_max : st->rest + 2);
  st->stamina = st->stamina_max;
  vibes_short_pulse();
  audio_play_random_motif();
  set_console("YOU HEAL YOURSELF");
}

// Exact BTROOT.EXE 0x5FDB..0x6050: clear a vertical column of target_tile (0x08 gate or 0x1C bush)
static bool clear_tile_column_ahead(uint8_t target_tile) {
  PlayerState *p = &s_gc->player;
  int dir = (p->facing < 0) ? -1 : 1;
  int base_col = p->px_x / 8;
  int feet_row = (p->px_y - 2) / 8;
  bool cleared = false;
  // Check 1 column ahead, current column, and 2 columns ahead (forgiving watch distance)
  int cols[3] = { base_col + dir, base_col, base_col + dir * 2 };
  for (int ci = 0; ci < 3 && !cleared; ci++) {
    int c = cols[ci];
    if (c < 0 || c >= ROOM_COLS) continue;
    for (int r = feet_row - 5; r <= feet_row; r++) {
      if (r >= 0 && r < ROOM_ROWS && room_get_tile(&s_gc->room, c, r) == target_tile) {
        s_gc->room.tilemap[r * ROOM_COLS + c] = 0;
        cleared = true;
      }
    }
  }
  return cleared;
}

static void use_inventory_item(uint8_t inv_idx) {
  if (inv_idx >= s_gc->stats.inventory_count) return;
  uint8_t itype = s_gc->stats.inventory[inv_idx];
  RpgStats *st = &s_gc->stats;

  switch (itype) {
    case ITEM_ROAST_LAPAN:
      st->food = (uint8_t)((st->food + 5 > st->food_max) ? st->food_max : st->food + 5);
      world_remove_inventory_item(s_gc, inv_idx);
      if (st->is_erdling) {
        st->stamina = st->stamina_max;
        set_console("THE LAPAN IS GOOD! Food restored.");
        vibes_short_pulse();
      } else {
        // Exact BTROOT.EXE 0x3198..0x31C9: Kindar do not eat meat -> drains 12 Spirit!
        if (!s_gc->debug_god_mode) {
          st->spirit = (st->spirit > 12) ? (uint8_t)(st->spirit - 12) : 0;
        }
        set_console("THE LAPAN HAS A STRANGE TASTE! (Spirit drained)");
        vibes_double_pulse();
        audio_play_sfx(SFX_ERROR);
      }
      break;
    case ITEM_PAN_BREAD:
    case ITEM_FRUITS_NUTS:
      st->food = (uint8_t)((st->food + 5 > st->food_max) ? st->food_max : st->food + 5);
      world_remove_inventory_item(s_gc, inv_idx);
      set_console(itype == ITEM_PAN_BREAD ? "THE PAN BREAD IS GOOD." : "THE FRUIT AND NUTS ARE GOOD.");
      vibes_short_pulse();
      break;
    case ITEM_WISSENBERRY:
      // Exact BTROOT.EXE 0x3218..0x3242: Wissenberries are a dizzying drug (offer to Guard 0x34, don't eat!)
      if (!s_gc->debug_god_mode) {
        st->spirit = (st->spirit > 16) ? (uint8_t)(st->spirit - 16) : 0;
        st->rest = (st->rest > 2) ? (uint8_t)(st->rest - 2) : 0;
      }
      world_remove_inventory_item(s_gc, inv_idx);
      set_console("THE BERRIES MAKE YOU DIZZY! (Spirit & Rest drained)");
      vibes_double_pulse();
      audio_play_sfx(SFX_HURT);
      break;
    case ITEM_ELIXER: {
      // Exact BTROOT.EXE 0x3244..0x326C: Strange Elixer raises Stamina +5 & scales Food/Rest max!
      st->stamina_max = (uint8_t)((st->stamina_max + 5 <= 35) ? st->stamina_max + 5 : 35);
      st->stamina = st->stamina_max;
      uint8_t half = (uint8_t)(st->stamina_max >> 1);
      st->food_max = (uint8_t)(half + 1);
      st->rest_max = (uint8_t)(half + 1);
      st->food = half;
      st->rest = half;
      world_remove_inventory_item(s_gc, inv_idx);
      char buf[112];
      snprintf(buf, sizeof(buf), "Strange Elixer! Stamina -> %u, Food & Rest -> %u!",
               (unsigned)st->stamina_max, (unsigned)half);
      set_console(buf);
      vibes_double_pulse();
      audio_play_random_motif();
      break;
    }
    case ITEM_HONEYLAMP:
      st->lamp_fuel = (uint8_t)(st->lamp_fuel + 8);
      world_remove_inventory_item(s_gc, inv_idx);
      world_update_room_lighting(s_gc);
      set_console("Honeylamp lit! Warm glow illuminates underground caverns.");
      vibes_short_pulse();
      break;
    case ITEM_SPIRIT_LAMP:
      world_update_room_lighting(s_gc);
      set_console("The Spirit Lamp shines without end!");
      break;
    case ITEM_SHUBA:
      set_console("Shuba ready: press SEL or L/R while falling to glide!");
      break;
    case ITEM_VINE_ROPE: {
      // Authentic BTROOT.TXT: throw Vine Rope HORIZONTALLY across a gap to a solid anchor!
      // Creates tile 0xE0 bridge that ONLY supports you while CRAWLING!
      PlayerState *p = &s_gc->player;
      int dir = (p->facing < 0) ? -1 : 1;
      int start_col = (p->px_x / 8) + dir;
      int row = p->px_y / 8;
      if (row >= ROOM_ROWS) row = ROOM_ROWS - 1;
      // Allow standing 1-2 tiles back from the ledge lip before the gap begins
      for (int skip = 0; skip < 2 && start_col >= 0 && start_col < ROOM_COLS; skip++) {
        uint8_t t_lip = room_get_tile(&s_gc->room, start_col, row);
        if (tile_is_solid(t_lip, false)) {
          start_col += dir;
        } else {
          break;
        }
      }
      int anchor_col = -1;
      int gap_tiles = 0;
      for (int c = start_col; c >= 0 && c < ROOM_COLS; c += dir) {
        uint8_t t_at = room_get_tile(&s_gc->room, c, row);
        uint8_t t_ab = room_get_tile(&s_gc->room, c, row - 1);
        bool solid_here = tile_is_solid(t_at, false) || tile_is_hard_wall(t_at) ||
                          tile_is_solid(t_ab, false) || tile_is_hard_wall(t_ab);
        if (solid_here) {
          if (gap_tiles > 0) anchor_col = c;
          break;
        }
        gap_tiles++;
      }
      if (anchor_col >= 0 && gap_tiles > 0) {
        for (int c = start_col; c != anchor_col; c += dir) {
          s_gc->room.tilemap[row * ROOM_COLS + c] = 0xE0;
        }
        world_remove_inventory_item(s_gc, inv_idx);
        set_console("Vine Rope cast across gap! CRAWL across or you'll fall!");
        vibes_short_pulse();
      } else {
        set_console("Face a gap with a branch opposite to throw Vine Rope.");
      }
      break;
    }
    case ITEM_TRENCHER: {
      // Exact BTROOT.EXE 0x6234..0x62B9: cut 0x1C bramble layer; 1-in-16 chance to break!
      if (clear_tile_column_ahead(0x1C)) {
        if ((rand() & 0xFF) > 0xF0) {
          world_remove_inventory_item(s_gc, inv_idx);
          vibes_double_pulse();
          audio_play_sfx(SFX_HURT);
          set_console("THE BEAK BROKE!");
        } else {
          vibes_short_pulse();
          audio_play_sfx(SFX_MENU_CONFIRM);
          set_console("THE BEAK CUTS THROUGH THE BRAMBLES.");
        }
      } else {
        audio_play_sfx(SFX_ERROR);
        set_console("Face brambles closely to cut through them.");
      }
      break;
    }
    case ITEM_WAND_BEFAL: {
      // Exact BTROOT.EXE 0x61EA..0x6233: unbreakable bramble cutter (0x1C) + creature banisher!
      NpcState *npc = &s_gc->room.npc;
      bool banished = false;
      if (npc->active && (npc->sprite_type == 8 || npc->sprite_type == 9)) {
        int dx = npc->px_x - s_gc->player.px_x;
        if (dx < 0) dx = -dx;
        if (dx <= 28) {
          npc->active = false;
          banished = true;
        }
      }
      if (banished || clear_tile_column_ahead(0x1C)) {
        vibes_short_pulse();
        audio_play_random_motif();
        set_console("THE WAND CUTS SWIFTLY!");
      } else {
        audio_play_sfx(SFX_ERROR);
        set_console("THE WAND IS USELESS HERE.");
      }
      break;
    }
    case ITEM_TEMPLE_KEY: {
      // Exact BTROOT.EXE 0x631C..0x635A: unlocks tile 0x08 gates in every room EXCEPT 0x04A!
      if (s_gc->room.room_id != 0x04A && clear_tile_column_ahead(0x08)) {
        vibes_short_pulse();
        audio_play_random_motif();
        set_console("The Temple Key unlocks the gate!");
      } else {
        audio_play_sfx(SFX_ERROR);
        set_console("THE KEY IS USELESS HERE.");
      }
      break;
    }
    case ITEM_FALLA_KEY: {
      // Exact BTROOT.EXE 0x635B..0x6398: unlocks the TWO tile 0x08 gates in Room 0x04A!
      if (s_gc->room.room_id == 0x04A && clear_tile_column_ahead(0x08)) {
        vibes_short_pulse();
        audio_play_random_motif();
        set_console("ENTER THE CHAMBER OF THE FORGOTTEN.");
      } else {
        audio_play_sfx(SFX_ERROR);
        set_console("THE KEY IS USELESS HERE.");
      }
      break;
    }
    case ITEM_SPIRIT_BELL:
      vibes_double_pulse();
      audio_play_sfx(SFX_SPIRIT_BELL);
      set_console("The Spirit Bell rings clearly across Green-Sky!");
      break;
    case ITEM_TOKEN:
      if (s_gc->room.npc.active) {
        world_remove_inventory_item(s_gc, inv_idx);
        st->food = st->food_max;
        st->rest = st->rest_max;
        s_gc->room.nid_offered = true;
        set_console("You offer a Token. The inhabitant shares food & offers you a nid!");
        vibes_short_pulse();
        audio_play_random_motif();
      } else {
        set_console("Hold a Token near an inhabitant to offer or trade.");
      }
      break;
    default: {
      char buf[96];
      snprintf(buf, sizeof(buf), "You examine %s closely.", world_item_name(itype));
      set_console(buf);
      break;
    }
  }
}

static void on_rpg_menu_action(RpgMenuAction action, uint8_t param) {
  switch (action) {
    case RPG_ACT_RESUME:
      break;
    case RPG_ACT_SPEAK:
      speak_with_npc(false);
      break;
    case RPG_ACT_OFFER_PICK:
      audio_play_sfx(SFX_ERROR);
      set_console("OFFER TO WHOM?");
      break;
    case RPG_ACT_OFFER_ITEM:
      action_offer_item(param);
      break;
    case RPG_ACT_TAKE:
      if (!try_take_nearby()) set_console("Nothing here to take.");
      break;
    case RPG_ACT_BUY:
      action_buy();
      break;
    case RPG_ACT_SELL_PICK:
      audio_play_sfx(SFX_ERROR);
      set_console("THERE IS NO MERCHANT HERE");
      break;
    case RPG_ACT_SELL_ITEM:
      action_sell_item(param);
      break;
    case RPG_ACT_USE_PICK:
    case RPG_ACT_EAT_PICK:
    case RPG_ACT_DROP_PICK:
      break;
    case RPG_ACT_EXAMINE:
      start_examine_mode();
      break;
    case RPG_ACT_DOOR:
      if (!try_enter_door()) set_console("Stand in front of a doorway to enter.");
      break;
    case RPG_ACT_REST:
      try_start_resting();
      break;
    case RPG_ACT_RENEW:
      action_renew();
      break;
    case RPG_ACT_SAVE_MENU:
      menu_overlay_open_saves(s_gc, on_rpg_menu_action);
      break;
    case RPG_ACT_LOAD_MENU:
      menu_overlay_open_loads(s_gc, on_rpg_menu_action);
      break;
    case RPG_ACT_SAVE_SLOT: {
      char buf[96];
      if (save_system_save_slot(param, s_gc)) {
        vibes_short_pulse();
        world_refresh_hostile_on_save(s_gc);
        snprintf(buf, sizeof(buf), "Quest saved to Slot %u!", (unsigned)(param + 1));
        set_console(buf);
      } else {
        set_console("Save failed!");
      }
      break;
    }
    case RPG_ACT_LOAD_SLOT: {
      if (save_system_load_slot(param, s_gc)) {
        s_gc->mode = MODE_PLAYING;
        s_has_active_quest = true;
        center_camera_on_player();
        char buf[112];
        if (param == SAVE_SLOT_SNAPSHOT) {
          snprintf(buf, sizeof(buf), "Loaded Exit Snapshot: %s, Day %u/50 (%s).",
                   world_quester_name(s_gc->stats.quester_id),
                   (unsigned)s_gc->stats.current_day,
                   world_time_period_name(s_gc->stats.time_period));
        } else {
          snprintf(buf, sizeof(buf), "Loaded Slot %u: %s, Day %u/50 (%s).",
                   (unsigned)(param + 1),
                   world_quester_name(s_gc->stats.quester_id),
                   (unsigned)s_gc->stats.current_day,
                   world_time_period_name(s_gc->stats.time_period));
        }
        set_console(buf);
        vibes_short_pulse();
      } else {
        set_console("Could not load that save slot.");
      }
      break;
    }
    case RPG_ACT_PENSE:
      speak_with_npc(true);
      break;
    case RPG_ACT_GRUNSPREKE:
      cast_grunspreke();
      break;
    case RPG_ACT_KINIPORT:
      cast_kiniport();
      break;
    case RPG_ACT_KINIPORT_BODY:
      start_kiniport_body();
      break;
    case RPG_ACT_HEAL:
      cast_heal();
      break;
    case RPG_ACT_USE_ITEM:
      use_inventory_item(param);
      break;
    case RPG_ACT_DROP_ITEM: {
      uint8_t itype = s_gc->stats.inventory[param];
      if (world_drop_inventory_item(s_gc, param)) {
        char buf[96];
        snprintf(buf, sizeof(buf), "Dropped %s on the ground.", world_item_name(itype));
        set_console(buf);
        vibes_short_pulse();
      }
      break;
    }
    case RPG_ACT_TOGGLE_SOUND:
    case RPG_ACT_TOGGLE_DEMO:
    case RPG_ACT_TOGGLE_SCROLL:
      break;
    case RPG_ACT_DEBUG_MENU:
      menu_overlay_open_debug(s_gc);
      break;
    case RPG_ACT_NEW_QUEST:
      menu_overlay_open_quester_select(start_new_quest_for_quester);
      break;
    case RPG_ACT_SAMPLE_QUEST:
      start_sample_quest();
      break;
    case RPG_ACT_QUIT: {
      if (s_has_active_quest && s_gc) {
        save_system_save_slot(SAVE_SLOT_SNAPSHOT, s_gc);
      }
      window_stack_pop(true);
      break;
    }
  }
}

static void examine_at_point(int16_t vx, int16_t vy) {
  int world_x = s_gc->cam_x + vx;
  int world_y = s_gc->cam_y + vy;
  int tx = world_x / 8;
  int ty = world_y / 8;

  if (s_gc->room.npc.active) {
    int dx = world_x - s_gc->room.npc.px_x;
    int dy = world_y - (s_gc->room.npc.px_y - 21);
    if (dx > -20 && dx < 20 && dy > -24 && dy < 24) {
      speak_with_npc(true);
      vibes_short_pulse();
      return;
    }
  }

  int16_t oid = world_find_object_near(s_gc, tx, ty, 2);
  if (oid >= 0) {
    int8_t itype = world_object_item_type(s_gc, (uint8_t)oid);
    char buf[96];
    snprintf(buf, sizeof(buf), "EXAMINE: It looks like %s.", world_item_name((uint8_t)itype));
    set_console(buf);
    return;
  }

  uint8_t tid = room_get_tile(&s_gc->room, tx, ty);
  if (tile_door_slot(tid) >= 0) {
    set_console("EXAMINE: A doorway leading to another chamber.");
  } else if (tile_is_climbable(tid)) {
    set_console("EXAMINE: Sturdy vines (tap Top/Bottom to climb).");
  } else if (tile_is_solid(tid, false)) {
    set_console(s_gc->room.is_underground ? "EXAMINE: Solid root-stone." :
                                            "EXAMINE: Solid Green-Sky bough.");
  } else {
    char buf[96];
    snprintf(buf, sizeof(buf), "EXAMINE: Open air (%d,%d). Double-tap or BACK exits.", tx, ty);
    set_console(buf);
  }
}

static void exit_special_mode(void) {
  s_gc->mode = MODE_PLAYING;
  center_camera_on_player();
  describe_current_room();
}

static void on_title_slot_picked(uint8_t slot_or_cmd) {
  if (slot_or_cmd == TITLE_CMD_SAMPLE) {
    start_sample_quest();
    return;
  }
  if (slot_or_cmd == TITLE_CMD_WATCHDEMO) {
    start_demo_intro();
    return;
  }
  if (slot_or_cmd == TITLE_CMD_QUIT) {
    window_stack_pop(true);
    return;
  }
  bool valid_slot = (slot_or_cmd < SAVE_SLOT_COUNT || slot_or_cmd == SAVE_SLOT_SNAPSHOT);
  if (valid_slot && save_system_load_slot(slot_or_cmd, s_gc)) {
    s_gc->mode = MODE_PLAYING;
    s_has_active_quest = true;
    center_camera_on_player();
    char buf[112];
    if (slot_or_cmd == SAVE_SLOT_SNAPSHOT) {
      snprintf(buf, sizeof(buf), "Resumed Snapshot: %s! Day %u/50 (%s).",
               world_quester_name(s_gc->stats.quester_id),
               (unsigned)s_gc->stats.current_day,
               world_time_period_name(s_gc->stats.time_period));
    } else {
      snprintf(buf, sizeof(buf), "Slot %u: Welcome back, %s! Day %u/50 (%s).",
               (unsigned)(slot_or_cmd + 1),
               world_quester_name(s_gc->stats.quester_id),
               (unsigned)s_gc->stats.current_day,
               world_time_period_name(s_gc->stats.time_period));
    }
    set_console(buf);
    vibes_short_pulse();
    audio_play_song(SONG_ATTRACT_FANFARE);
  } else {
    menu_overlay_open_quester_select(start_new_quest_for_quester);
  }
}

static void handle_title_start(bool force_new) {
  if (!force_new) {
    menu_overlay_open_title_saves(on_title_slot_picked);
  } else {
    menu_overlay_open_quester_select(start_new_quest_for_quester);
  }
}

static void long_press_callback(void *data) {
  s_long_press_timer = NULL;
  if (!s_touch_active || s_touch_dragged) return;
  if (s_gc->mode == MODE_TITLE || s_gc->mode == MODE_DEMO || s_gc->mode == MODE_KINIPORT_BODY) return;
  s_long_press_fired = true;

  if (s_touch_down_y < VIEWPORT_Y + 8) {
    if (s_gc->mode == MODE_RESTING) {
      exit_special_mode();
    } else {
      try_start_resting();
    }
    return;
  }

  if (s_touch_down_y >= VIEWPORT_Y && s_touch_down_y < CONSOLE_Y) {
    if (s_gc->mode == MODE_EXAMINING) {
      exit_special_mode();
    } else {
      s_gc->mode = MODE_EXAMINING;
      s_gc->player.auto_walk_dir = 0;
      s_gc->examine_x = s_touch_down_x;
      s_gc->examine_y = (int16_t)(s_touch_down_y - VIEWPORT_Y);
      vibes_short_pulse();
      set_console("EXAMINE: Drag to pan room, tap NPC/item to Pense/inspect. BACK exits.");
    }
  }
}

static void cancel_long_press(void) {
  if (s_long_press_timer) {
    app_timer_cancel(s_long_press_timer);
    s_long_press_timer = NULL;
  }
}

// Forward declarations for shared touch/button directional actions
static void perform_up_action(void);
static void perform_down_action(void);
static void perform_select_action(void);

static void cancel_pending_walk(void) {
  if (s_pending_walk_timer) {
    app_timer_cancel(s_pending_walk_timer);
    s_pending_walk_timer = NULL;
  }
  s_pending_walk_dir = 0;
}

static void pending_walk_callback(void *context) {
  s_pending_walk_timer = NULL;
  int8_t dir = s_pending_walk_dir;
  s_pending_walk_dir = 0;
  if (dir == 0 || !s_gc || s_gc->mode != MODE_PLAYING) return;
  PlayerState *p = &s_gc->player;
  if (p->motion == PSTATE_IDLE && p->auto_walk_dir == 0 && p->facing == dir) {
    p->auto_walk_dir = dir;
    p->is_running = false;
  }
}

static void start_player_jump(bool forward) {
  cancel_pending_walk();
  s_turn_tap_count = 0;
  PlayerState *p = &s_gc->player;
  // Calibrated to exact 1984 DOS 2-tile (16px) peak jump height:
  //   2 frames crouch launch (frame 11/13) + 6 frames parabolic rise (-3,-3,-3,-3,-2,-2 = -16px)
  //   + hang frames FLAT (0/2/4 by stamina) + 6 frames descent (+2,+2,+3,+3,+3,+3 = +16px)
  //   Total forward distance: <20 stam -> 36px (4.5 tiles), 20..29 -> 42px (5.25 tiles), 30+ -> 48px (6 tiles).
  uint8_t hang = (s_gc->stats.stamina >= 30) ? 4 :
                 (s_gc->stats.stamina >= 20) ? 2 : 0;
  p->motion = PSTATE_JUMPING;
  p->vy = -JUMP_STEP_VY_Q;
  p->y_sub = 0;
  p->glide_x_sub = 0;
  p->jump_hang_frames = hang;
  p->jump_arc_frames = (uint8_t)(14 + hang); // 2 launch + 6 up + hang + 6 down
  p->jumped_forward = forward;
  p->stop_on_land = false;
  p->fall_accum_px = 0;
  if (s_gc->mode != MODE_DEMO) {
    apply_exertion(5); // Exact BTROOT.EXE 0x10A5 jump exertion
    vibes_short_pulse();
  }
  audio_play_sfx(SFX_JUMP);
}

// Authentic BTROOT.EXE 0x0F3E..0x0F53 Shuba deploy rules:
// Must carry Shuba, NOT tumbling from a mid-air wall bonk, and ONLY while
// falling >= SHUBA_MIN_FALL_PX (never during a normal jump arc!).
static void try_deploy_shuba(int8_t dir_override) {
  PlayerState *p = &s_gc->player;
  if (p->motion != PSTATE_FALLING || p->shuba_deployed) return;
  if (!player_carries_item(ITEM_SHUBA)) {
    audio_play_sfx(SFX_ERROR);
    set_console("You don't have a Shuba!");
    return;
  }
  if (p->bonked_in_air) {
    set_console("You're tumbling from that impact!");
    return;
  }
  if (p->fall_accum_px < SHUBA_MIN_FALL_PX) {
    return; // Exact BTROOT.EXE 0x0F3E: must fall at least 2 tiles before Shuba catches air
  }
  cancel_pending_walk();
  s_turn_tap_count = 0;
  p->shuba_deployed = true;
  if (dir_override != 0) {
    p->facing = dir_override;
    p->auto_walk_dir = dir_override;
  } else {
    p->auto_walk_dir = p->facing;
  }
  p->jump_arc_frames = 0;
  p->jump_hang_frames = 0;
  p->jumped_forward = false;
  p->stop_on_land = false;
  p->motion = PSTATE_GLIDING;
  p->vy = GLIDE_VY_Q;
  p->y_sub = 0;
  p->glide_x_sub = 0;
  p->fall_accum_px = 0;
  audio_play_sfx(SFX_SHUBA);
  if (s_gc->mode != MODE_DEMO) {
    vibes_short_pulse();
    set_console("SHUBA deployed! Tap L/R to steer glide.");
  }
}

static void touch_handler(const TouchEvent *event, void *context) {
  keep_backlight_awake();
  // Forward touch events to active RPG MenuLayer / Quester Selector when open!
  if (menu_overlay_handle_touch(event)) return;
  if (window_stack_get_top_window() != s_window) return;

  switch (event->type) {
    case TouchEvent_Touchdown:
      s_touch_active = true;
      s_touch_down_x = event->x;
      s_touch_down_y = event->y;
      s_touch_last_x = event->x;
      s_touch_last_y = event->y;
      s_touch_dragged = false;
      s_long_press_fired = false;
      cancel_long_press();
      if (s_gc->mode != MODE_TITLE && s_gc->mode != MODE_DEMO) {
        s_long_press_timer = app_timer_register(LONG_PRESS_MS, long_press_callback, NULL);
      }
      break;

    case TouchEvent_PositionUpdate: {
      if (!s_touch_active) break;
      int dx_total = event->x - s_touch_down_x;
      int dy_total = event->y - s_touch_down_y;
      if (dx_total < 0) dx_total = -dx_total;
      if (dy_total < 0) dy_total = -dy_total;
      if (dx_total > DRAG_THRESHOLD_PX || dy_total > DRAG_THRESHOLD_PX) {
        s_touch_dragged = true;
        cancel_long_press();
      }
      if (s_gc->mode == MODE_EXAMINING && s_touch_dragged) {
        int16_t step_x = event->x - s_touch_last_x;
        int16_t step_y = event->y - s_touch_last_y;
        s_gc->cam_manual = true;
        s_gc->cam_x = clamp_cam_val((int16_t)(s_gc->cam_x - step_x));
        s_gc->cam_target_x = s_gc->cam_x;
        if (s_gc->smooth_scroll) {
          s_gc->cam_y = clamp_cam_y_val((int16_t)(s_gc->cam_y - step_y));
          s_gc->cam_target_y = s_gc->cam_y;
        }
        s_gc->examine_x = event->x;
        int16_t vy = (int16_t)(event->y - VIEWPORT_Y);
        if (vy < 0) vy = 0;
        if (vy >= VIEWPORT_H) vy = VIEWPORT_H - 1;
        s_gc->examine_y = vy;
      } else if (s_gc->mode == MODE_KINIPORT_BODY && s_touch_dragged) {
        // Kiniport Body only targets places on the visible screen (never pans off-screen!)
        int16_t vx = event->x;
        if (vx < 0) vx = 0;
        if (vx >= VIEWPORT_W) vx = VIEWPORT_W - 1;
        int16_t vy = (int16_t)(event->y - VIEWPORT_Y);
        if (vy < 0) vy = 0;
        if (vy >= VIEWPORT_H) vy = VIEWPORT_H - 1;
        s_gc->examine_x = vx;
        s_gc->examine_y = vy;
      }
      s_touch_last_x = event->x;
      s_touch_last_y = event->y;
      break;
    }

    case TouchEvent_Liftoff: {
      cancel_long_press();
      if (!s_touch_active) break;
      s_touch_active = false;
      if (s_long_press_fired || s_touch_dragged) break;

      if (s_gc->mode == MODE_TITLE) {
        handle_title_start(false);
        break;
      }
      if (s_gc->mode == MODE_DEMO) {
        exit_demo_to_start(false);
        break;
      }

      // Tap anywhere on the bottom console bar to page through longer dialogue/messages!
      if (s_gc->console_page_count > 1 && event->y >= CONSOLE_Y) {
        advance_console_page();
        break;
      }

      uint32_t t_now = now_ms();
      bool is_double_tap = (t_now - s_last_tap_ms) < DOUBLE_TAP_MS;
      s_last_tap_ms = t_now;

      if (s_gc->mode == MODE_RESTING) {
        exit_special_mode();
        break;
      }

      if (s_gc->mode == MODE_EXAMINING) {
        if (is_double_tap) {
          exit_special_mode();
        } else if (event->y >= VIEWPORT_Y && event->y < CONSOLE_Y) {
          s_gc->examine_x = event->x;
          s_gc->examine_y = (int16_t)(event->y - VIEWPORT_Y);
          examine_at_point(s_gc->examine_x, s_gc->examine_y);
        }
        break;
      }

      if (s_gc->mode == MODE_KINIPORT_BODY) {
        if (event->y >= VIEWPORT_Y && event->y < CONSOLE_Y) {
          s_gc->examine_x = event->x;
          s_gc->examine_y = (int16_t)(event->y - VIEWPORT_Y);
          kiniport_body_to_point(s_gc->examine_x, s_gc->examine_y);
        }
        break;
      }

      // Authentic 1984 BTROOT.TXT Keyboard Control Model mapped to 5-Zone Touch (emery & gabbro):
      // - Top (<TOUCH_TOP_Y): Enter Door / Climb-Up / Stand Up / Jump
      // - Middle-Bottom (y >= TOUCH_BOT_Y, x TOUCH_LEFT_X..TOUCH_RIGHT_X): Crouch / Climb-Down / Retract Shuba
      // - Left (<TOUCH_LEFT_X) / Right (>TOUCH_RIGHT_X) anywhere below Top:
      //     * While Falling (no Shuba): Deploy Shuba & glide in that direction!
      //     * While Gliding: Steer glide in that direction!
      //     * While Climbing: Hop/step off vine in that direction!
      //     * While Idle: Start Walking in that direction (quick 2nd tap -> Jump!)
      //     * While Walking/Running SAME direction: JUMP (and land running!)
      //     * While Walking/Running OPPOSITE direction: STOP (exact 1984 control!)
      // - Middle Center: Falling/Gliding = Shuba, Moving = Stop, Idle = Interact
      PlayerState *p = &s_gc->player;
      if (p->motion == PSTATE_HURT) break;

      if (event->y < TOUCH_TOP_Y) {
        cancel_pending_walk();
        s_turn_tap_count = 0;
        s_gc->cam_manual = false;
        perform_up_action();
      } else if (event->y >= TOUCH_BOT_Y && event->x >= TOUCH_LEFT_X && event->x <= TOUCH_RIGHT_X) {
        cancel_pending_walk();
        s_turn_tap_count = 0;
        s_gc->cam_manual = false;
        perform_down_action();
      } else if (event->x < TOUCH_LEFT_X || event->x > TOUCH_RIGHT_X) {
        s_gc->cam_manual = false;
        int8_t tap_dir = (event->x < TOUCH_LEFT_X) ? -1 : 1;

        if (p->motion == PSTATE_GLIDING) {
          cancel_pending_walk();
          s_turn_tap_count = 0;
          // Already gliding with Shuba -> steer glide left/right
          p->facing = tap_dir;
          p->auto_walk_dir = tap_dir;
        } else if (p->motion == PSTATE_FALLING) {
          cancel_pending_walk();
          s_turn_tap_count = 0;
          // Pure falling (>= SHUBA_MIN_FALL_PX) -> deploy Shuba gliding in tap_dir
          try_deploy_shuba(tap_dir);
        } else if (p->motion == PSTATE_JUMPING) {
          cancel_pending_walk();
          s_turn_tap_count = 0;
          // Authentic 1984 BTROOT: pressing opposite direction mid-jump does NOT deploy Shuba
          // and does NOT air-steer — instead, the quester stops standing upon landing!
          if (tap_dir == -p->facing) {
            p->stop_on_land = true;
          }
        } else if (p->motion == PSTATE_CLIMBING) {
          cancel_pending_walk();
          s_turn_tap_count = 0;
          // Jump/step off ladder or vine to Left/Right (BTROOT.TXT: hop above ground, step underground)
          p->climb_dir = 0;
          p->facing = tap_dir;
          p->auto_walk_dir = tap_dir;
          p->is_running = false;
          p->px_x = (int16_t)(p->px_x + tap_dir * 4);
          if (!s_gc->room.is_underground && !has_support_at(p->px_x, p->px_y, false)) {
            start_player_jump(true);
          } else {
            p->motion = has_support_at(p->px_x, p->px_y, false) ? PSTATE_WALKING : PSTATE_FALLING;
            p->vy = 0;
          }
        } else if (p->motion == PSTATE_CROUCHING) {
          cancel_pending_walk();
          s_turn_tap_count = 0;
          // Crawling left/right; tapping opposite stops crawl; idle opposite turns around first
          if (p->auto_walk_dir == -tap_dir) {
            p->auto_walk_dir = 0;
          } else if (p->auto_walk_dir == 0 && p->facing != tap_dir) {
            p->facing = tap_dir;
            p->sprite_frame = (tap_dir < 0) ? 17 : 20;
          } else {
            p->auto_walk_dir = tap_dir;
            p->facing = tap_dir;
          }
        } else {
          // Standing or Walking/Running on ground:
          if (p->auto_walk_dir == tap_dir) {
            // Tapping FORWARD while already walking/running -> JUMP immediately!
            cancel_pending_walk();
            s_turn_tap_count = 0;
            p->facing = tap_dir;
            start_player_jump(true);
          } else if (p->auto_walk_dir == -tap_dir) {
            // Tapping OPPOSITE direction while moving -> STOP (authentic 1984 control!)
            cancel_pending_walk();
            s_turn_tap_count = 0;
            p->auto_walk_dir = 0;
            p->is_running = false;
          } else if (s_pending_walk_dir == tap_dir) {
            // Quick 2nd tap in the facing direction BEFORE the walk timer fires ->
            // JUMP IMMEDIATELY with zero steps taken!
            cancel_pending_walk();
            s_turn_tap_count = 0;
            p->facing = tap_dir;
            p->auto_walk_dir = tap_dir;
            p->is_running = false;
            start_player_jump(true);
          } else if (p->facing != tap_dir) {
            // Standing idle facing opposite direction -> turn around in place first!
            // Rapid presses 1..3 just turn/hold facing; 4th rapid press jumps.
            cancel_pending_walk();
            p->facing = tap_dir;
            p->sprite_frame = (tap_dir < 0) ? 0 : 3;
            s_turn_tap_dir = tap_dir;
            s_turn_tap_count = 1;
            s_turn_tap_ms = t_now;
          } else if (s_turn_tap_count > 0 && s_turn_tap_dir == tap_dir &&
                     (t_now - s_turn_tap_ms) < RAPID_TURN_WINDOW_MS) {
            // Continued rapid presses right after turning around:
            // Press 2 & 3 stay facing tap_dir; Press 4 jumps!
            cancel_pending_walk();
            s_turn_tap_ms = t_now;
            s_turn_tap_count++;
            if (s_turn_tap_count >= 4) {
              s_turn_tap_count = 0;
              p->auto_walk_dir = tap_dir;
              p->is_running = false;
              start_player_jump(true);
            }
          } else {
            // Normal single tap while idle facing tap_dir: wait briefly (PENDING_WALK_MS)
            // so a quick 2nd tap jumps immediately without taking a step first!
            s_turn_tap_count = 0;
            cancel_pending_walk();
            s_pending_walk_dir = tap_dir;
            s_pending_walk_timer = app_timer_register(PENDING_WALK_MS, pending_walk_callback, NULL);
          }
        }
      } else {
        cancel_pending_walk();
        s_turn_tap_count = 0;
        if (p->motion == PSTATE_JUMPING) {
          // Authentic 1984 BTROOT: cannot deploy Shuba mid-jump (only once falling!)
        } else if (p->motion == PSTATE_FALLING || p->motion == PSTATE_GLIDING) {
          perform_select_action(); // Deploy/retract Shuba right from center screen!
        } else if (p->motion == PSTATE_CLIMBING && p->climb_dir != 0) {
          p->climb_dir = 0; // Center tap pauses climbing on vine
        } else if (p->auto_walk_dir != 0) {
          p->auto_walk_dir = 0;
          p->is_running = false;
        } else if (p->motion == PSTATE_IDLE || p->motion == PSTATE_CROUCHING) {
          if (s_gc->cam_manual) {
            s_gc->cam_manual = false; // Center tap while peeking smoothly snaps view back to player
          } else {
            try_interact_grounded();
          }
        }
      }
      break;
    }

    default:
      break;
  }
}

static void perform_up_action(void) {
  if (s_gc->mode == MODE_TITLE) {
    handle_title_start(false);
    return;
  }
  if (s_gc->mode != MODE_PLAYING && s_gc->mode != MODE_DEMO) return;
  PlayerState *p = &s_gc->player;
  if (p->motion == PSTATE_HURT) return;

  // Walking or running -> UP stops the quester immediately (never jumps!)
  if (p->motion == PSTATE_WALKING || (p->motion == PSTATE_IDLE && p->auto_walk_dir != 0)) {
    p->auto_walk_dir = 0;
    p->is_running = false;
    p->motion = PSTATE_IDLE;
    p->sprite_frame = (p->facing < 0) ? 0 : 3;
    return;
  }

  // Right after Speak/Pense (or any multi-page message before moving away), UP advances pages cleanly!
  if (s_gc->console_page_count > 1 && s_console_scroll_active && p->motion != PSTATE_CLIMBING) {
    advance_console_page();
    return;
  }

  // Crouching/crawling: if crouched still at a doorway, enter it; otherwise stand up & stop!
  if (p->motion == PSTATE_CROUCHING) {
    if (p->auto_walk_dir == 0 && find_door_at_player() >= 0) {
      try_enter_door();
      return;
    }
    p->auto_walk_dir = 0;
    p->is_running = false;
    p->motion = PSTATE_IDLE;
    p->sprite_frame = (p->facing < 0) ? 0 : 3;
    return;
  }

  if (p->motion == PSTATE_IDLE && find_door_at_player() >= 0) {
    try_enter_door();
    return;
  }

  // Continuous climbing UP on vine/rope (authentic 1984: no mid-air snagging unless Debug option enabled!)
  bool can_grab_climb = s_gc->debug_air_vine_grab ||
                        (p->motion != PSTATE_JUMPING && p->motion != PSTATE_GLIDING && p->motion != PSTATE_FALLING);
  int vine_cx = 0;
  int col = p->px_x / 8;
  int row_above = (p->px_y - 4) / 8;
  uint8_t t_up = room_get_tile(&s_gc->room, col, row_above);
  if (p->motion == PSTATE_CLIMBING || (can_grab_climb && tile_is_climbable(t_up))) {
    if (p->motion == PSTATE_CLIMBING && p->climb_dir == -1) {
      p->climb_dir = 0; // Pause on vine
    } else {
      if (p->motion != PSTATE_CLIMBING) {
        if (is_on_climbable(p->px_x, p->px_y - 4, &vine_cx)) {
          p->px_x = (int16_t)vine_cx;
        }
        p->sprite_frame = 8;
        p->climb_px_accum = 0;
      }
      p->motion = PSTATE_CLIMBING;
      p->climb_dir = -1;
      p->auto_walk_dir = 0;
      p->is_running = false;
      p->shuba_deployed = false;
      p->vy = 0;
      p->y_sub = 0;
      p->glide_x_sub = 0;
      p->jump_arc_frames = 0;
      p->jump_hang_frames = 0;
      p->jumped_forward = false;
      p->stop_on_land = false;
      p->fall_accum_px = 0;
      p->bonked_in_air = false;
    }
    return;
  }

  // Idle away from doors and vines -> UP also scrolls through multi-page console messages!
  if (s_gc->console_page_count > 1 && p->motion != PSTATE_CLIMBING) {
    advance_console_page();
    return;
  }
}

static void perform_down_action(void) {
  if (s_gc->mode == MODE_TITLE) {
    handle_title_start(true); // New Quest -> 5-Quester selector
    return;
  }
  if (s_gc->mode != MODE_PLAYING && s_gc->mode != MODE_DEMO) return;
  PlayerState *p = &s_gc->player;
  if (p->motion == PSTATE_HURT) return;

  // Continuous climbing DOWN on vine/rope (authentic 1984: no mid-air snagging unless Debug option enabled!)
  bool can_grab_climb = s_gc->debug_air_vine_grab ||
                        (p->motion != PSTATE_JUMPING && p->motion != PSTATE_GLIDING && p->motion != PSTATE_FALLING);
  int vine_cx = 0;
  int col = p->px_x / 8;
  int row_below = p->px_y / 8;
  uint8_t t_down = room_get_tile(&s_gc->room, col, row_below);
  if (p->motion == PSTATE_CLIMBING || (can_grab_climb && tile_is_climbable(t_down))) {
    if (p->motion == PSTATE_CLIMBING && p->climb_dir == 1) {
      p->climb_dir = 0; // Pause on vine
    } else {
      if (p->motion != PSTATE_CLIMBING) {
        if (is_on_climbable(p->px_x, p->px_y + 4, &vine_cx)) {
          p->px_x = (int16_t)vine_cx;
        }
        p->sprite_frame = 8;
        p->climb_px_accum = 0;
      }
      p->motion = PSTATE_CLIMBING;
      p->climb_dir = 1;
      p->auto_walk_dir = 0;
      p->is_running = false;
      p->shuba_deployed = false;
      p->vy = 0;
      p->y_sub = 0;
      p->glide_x_sub = 0;
      p->jump_arc_frames = 0;
      p->jump_hang_frames = 0;
      p->jumped_forward = false;
      p->stop_on_land = false;
      p->fall_accum_px = 0;
      p->bonked_in_air = false;
    }
    return;
  }

  if (p->motion == PSTATE_IDLE || p->motion == PSTATE_WALKING) {
    p->auto_walk_dir = 0;
    p->is_running = false;
    p->motion = PSTATE_CROUCHING;
    p->sprite_frame = (p->facing < 0) ? 17 : 20;
    audio_play_sfx(SFX_CROUCH);
  } else if (p->motion == PSTATE_CROUCHING) {
    p->motion = PSTATE_IDLE;
  } else if (p->shuba_deployed) {
    p->shuba_deployed = false;
    p->motion = PSTATE_FALLING;
  }
}

static void perform_select_action(void) {
  if (s_gc->mode == MODE_TITLE) {
    handle_title_start(false);
    return;
  }
  if (s_gc->mode == MODE_DEMO) {
    exit_demo_to_start(false);
    return;
  }
  if (s_gc->mode == MODE_EXAMINING) {
    examine_at_point(s_gc->examine_x, s_gc->examine_y);
    return;
  }
  if (s_gc->mode == MODE_KINIPORT_BODY) {
    kiniport_body_to_point(s_gc->examine_x, s_gc->examine_y);
    return;
  }
  if (s_gc->mode == MODE_RESTING) {
    exit_special_mode();
    return;
  }

  PlayerState *p = &s_gc->player;
  if (p->motion == PSTATE_HURT) return;
  if (p->motion == PSTATE_JUMPING) {
    // Allow physical SELECT button to deploy Shuba once descending from jump arc
    if (p->jump_arc_frames <= 6) {
      try_deploy_shuba(0);
    }
    return;
  }
  if (p->motion == PSTATE_FALLING) {
    try_deploy_shuba(0);
    return;
  }
  if (p->motion == PSTATE_GLIDING) {
    p->shuba_deployed = false;
    p->motion = PSTATE_FALLING;
    return;
  }

  try_interact_grounded();
}

static void perform_smart_spirit_action(void) {
  if (s_gc->mode == MODE_TITLE) {
    handle_title_start(false);
    return;
  }
  if (s_gc->mode == MODE_DEMO) {
    exit_demo_to_start(false);
    return;
  }
  if (s_gc->mode == MODE_RESTING) {
    exit_special_mode();
    return;
  }
  if (s_gc->mode != MODE_PLAYING && s_gc->mode != MODE_DEMO) return;
  if (s_gc->player.motion == PSTATE_HURT) return;

  // 1. Pitch-dark cave: immediately light a Honeylamp if carrying one
  if (s_gc->room.is_dark) {
    for (uint8_t i = 0; i < s_gc->stats.inventory_count; i++) {
      if (s_gc->stats.inventory[i] == ITEM_HONEYLAMP) {
        use_inventory_item(i);
        return;
      }
    }
    vibes_short_pulse();
    set_console("Pitch dark! You have no Honeylamp to light.");
    return;
  }

  // 2. NPC in room: Pense (1 Spirit) if unlocked
  if (s_gc->room.npc.active) {
    vibes_short_pulse();
    speak_with_npc(true);
    return;
  }

  // 3. Visible loose item on screen: Kiniport Tools (5 Spirit) if unlocked
  if ((s_gc->stats.spirit_skills & SKILL_KINIPORT_TOOLS) && world_find_visible_object(s_gc) >= 0) {
    cast_kiniport();
    return;
  }

  // 4. Grunspreke (2 Spirit) if unlocked
  if (s_gc->stats.spirit_skills & SKILL_GRUNSPREKE) {
    cast_grunspreke();
    return;
  }

  audio_play_sfx(SFX_ERROR);
  set_console("YOU LACK THE SPIRIT SKILL");
}

static void start_manual_pan(int8_t dir) {
  if (s_gc->mode == MODE_TITLE) {
    handle_title_start(dir > 0); // UP = Continue/Start, DOWN = New Quest
    return;
  }
  if (s_gc->mode == MODE_DEMO) {
    exit_demo_to_start(dir > 0);
    return;
  }
  if (s_gc->mode == MODE_RESTING) {
    exit_special_mode();
    return;
  }
  if (s_gc->mode != MODE_PLAYING && s_gc->mode != MODE_EXAMINING) return;

  uint32_t t = now_ms();
  bool is_double = (dir == s_last_cam_btn_dir) && ((t - s_last_cam_btn_ms) <= BTN_DOUBLE_PRESS_MS);
  s_last_cam_btn_dir = is_double ? 0 : dir;
  s_last_cam_btn_ms = t;

  if (is_double) {
    int16_t edge = (dir < 0) ? 0 : MAX_CAM_X;
    if (s_gc->cam_manual && s_gc->cam_x == edge && s_gc->cam_target_x == edge) {
      // Already at that edge: double-press smoothly recenters back on player!
      s_gc->cam_manual = false;
    } else {
      // Snap smoothly all the way to far-left (0) or far-right (120) edge
      s_gc->cam_manual = true;
      s_gc->cam_target_x = edge;
    }
    s_cam_hold_dir = 0;
    s_cam_hold_ticks = 0;
    return;
  }

  if (!s_gc->cam_manual) {
    s_gc->cam_target_x = s_gc->cam_x;
  }
  s_gc->cam_manual = true;
  // Immediate crisp 40px step on press; holding smoothly glides continuously until released!
  s_gc->cam_target_x = clamp_cam_val((int16_t)(s_gc->cam_target_x + dir * 40));
  s_cam_hold_dir = dir;
  s_cam_hold_ticks = 0;
}

static void up_raw_down_handler(ClickRecognizerRef recognizer, void *context) {
  keep_backlight_awake();
  start_manual_pan(-1); // UP button scrolls active room LEFT (double-press: far-left / recenter)
}

static void down_raw_down_handler(ClickRecognizerRef recognizer, void *context) {
  keep_backlight_awake();
  start_manual_pan(1); // DOWN button scrolls active room RIGHT (double-press: far-right / recenter)
}

static void cam_raw_up_handler(ClickRecognizerRef recognizer, void *context) {
  if (s_cam_hold_ticks >= 5) {
    // Stop cleanly right where user released a continuous hold-pan
    s_gc->cam_target_x = s_gc->cam_x;
  }
  s_cam_hold_dir = 0;
  s_cam_hold_ticks = 0;
}

static void select_click_handler(ClickRecognizerRef recognizer, void *context) {
  keep_backlight_awake();
  perform_select_action();
}

static void select_long_click_handler(ClickRecognizerRef recognizer, void *context) {
  keep_backlight_awake();
  perform_smart_spirit_action();
}

static void back_click_handler(ClickRecognizerRef recognizer, void *context) {
  keep_backlight_awake();
  s_cam_hold_dir = 0;
  s_cam_hold_ticks = 0;
  if (s_gc->mode == MODE_TITLE) {
    window_stack_pop(true);
    return;
  }
  if (s_gc->mode == MODE_DEMO) {
    show_title_screen();
    return;
  }
  if (s_gc->mode != MODE_PLAYING) {
    exit_special_mode();
    return;
  }
  // Open full RPG MenuLayer overlay (Actions, Spirit, Inventory, Save/Quit)
  s_gc->player.auto_walk_dir = 0;
  s_gc->player.climb_dir = 0;
  menu_overlay_open_rpg(s_gc, on_rpg_menu_action);
}

static void click_config_provider(void *context) {
  window_raw_click_subscribe(BUTTON_ID_UP, up_raw_down_handler, cam_raw_up_handler, NULL);
  window_raw_click_subscribe(BUTTON_ID_DOWN, down_raw_down_handler, cam_raw_up_handler, NULL);
  window_single_click_subscribe(BUTTON_ID_SELECT, select_click_handler);
  window_long_click_subscribe(BUTTON_ID_SELECT, 500, select_long_click_handler, NULL);
  window_single_click_subscribe(BUTTON_ID_BACK, back_click_handler);
}

static void snap_to_connecting_stair(int px_x) {
  // When crossing a room boundary on sloped stairs/branches, align feet smoothly
  // onto the connecting stair tile (within +/- 1 tile) so we never embed or drop!
  PlayerState *p = &s_gc->player;
  if (p->motion != PSTATE_IDLE && p->motion != PSTATE_WALKING && p->motion != PSTATE_CROUCHING) {
    return;
  }
  int col = px_x / 8;
  int row_at = p->px_y / 8;
  int row_in = (p->px_y - 4) / 8;
  // If feet landed embedded inside a rising stair tile, step up onto it!
  if (row_in >= 1 && tile_is_solid(room_get_tile(&s_gc->room, col, row_in), false) &&
      !tile_is_solid(room_get_tile(&s_gc->room, col, row_in - 1), false)) {
    p->px_y = (int16_t)(row_in * 8);
    return;
  }
  // If directly supported at current row, we're already aligned!
  if (has_support_at(px_x, p->px_y, false)) return;
  // If stair continues 1 tile lower on the other side of the seam, step cleanly onto it
  if (row_at + 1 < ROOM_ROWS && has_support_at(px_x, (row_at + 1) * 8, false)) {
    p->px_y = (int16_t)((row_at + 1) * 8);
  }
}

static void try_horizontal_room_transition(int dir, int next_x_world) {
  // Authentic BTROOT.EXE: ALL rooms (exterior, multi-room interiors like 0x04A->0x04B,
  // 0x0BE->0x0BF, Vine Palace, Temple, and the entire Underground 0x180..0x1FF) share the 32x16 grid!
  uint16_t row = s_gc->room.room_id / WORLD_COLS;
  uint16_t col = s_gc->room.room_id % WORLD_COLS;
  uint16_t next_col = (uint16_t)((col + WORLD_COLS + dir) % WORLD_COLS);
  uint16_t next_room = (uint16_t)(row * WORLD_COLS + next_col);
  if (s_gc->room.is_interior && !world_can_scroll_to_room(s_gc, next_room)) {
    s_gc->player.px_x = (dir < 0) ? 4 : (ROOM_PX_W - 4);
    s_gc->player.auto_walk_dir = 0;
    s_gc->player.is_running = false;
    return;
  }
  int new_x = next_x_world - dir * ROOM_PX_W;
  if (new_x < 0) new_x = 0;
  if (new_x >= ROOM_PX_W) new_x = ROOM_PX_W - 1;
  int16_t prev_cx = s_gc->cam_x;
  int16_t prev_cy = s_gc->cam_y;
  bool keep_smooth = s_gc->smooth_scroll && !s_gc->cam_manual;
  if (keep_smooth) {
    world_cache_current_room(s_gc);
  }
  enter_room_ex(next_room, s_gc->room.is_interior, new_x, s_gc->player.px_y, false, !keep_smooth);
  snap_to_connecting_stair(new_x);
  if (keep_smooth) {
    s_gc->cam_x = clamp_cam_val((int16_t)(prev_cx - dir * ROOM_PX_W));
    s_gc->cam_target_x = s_gc->cam_x;
    s_gc->cam_y = clamp_cam_y_val(prev_cy);
    s_gc->cam_target_y = s_gc->cam_y;
    world_sync_smooth_cache(s_gc);
  }
}

static void try_vertical_room_transition(int dir) {
  int row = (int)(s_gc->room.room_id / WORLD_COLS) + dir;
  if (row < 0 || row >= WORLD_ROWS) {
    s_gc->player.px_y = (dir < 0) ? 8 : (ROOM_PX_H - 4);
    s_gc->player.vy = 0;
    return;
  }
  uint16_t col = s_gc->room.room_id % WORLD_COLS;
  uint16_t next_room = (uint16_t)(row * WORLD_COLS + col);
  if (s_gc->room.is_interior && !world_can_scroll_to_room(s_gc, next_room)) {
    s_gc->player.px_y = (dir < 0) ? 8 : (ROOM_PX_H - 4);
    s_gc->player.vy = 0;
    return;
  }
  // Exact 20-row (160px) vertical stride matching every 40x20 screen
  int new_y = (int)s_gc->player.px_y - dir * ROOM_SCROLL_H;
  if (dir > 0) {
    if (new_y < 0) new_y = 0;
    if (new_y > 16) new_y = 8;
  } else {
    if (new_y > ROOM_PX_H - 1) new_y = ROOM_PX_H - 2;
    if (new_y < ROOM_PX_H - 24) new_y = ROOM_PX_H - 8;
  }
  int16_t prev_cx = s_gc->cam_x;
  int16_t prev_cy = s_gc->cam_y;
  bool keep_smooth = s_gc->smooth_scroll && !s_gc->cam_manual;
  if (keep_smooth) {
    world_cache_current_room(s_gc);
  }
  enter_room_ex(next_room, s_gc->room.is_interior, s_gc->player.px_x, new_y, false, !keep_smooth);
  // If a ladder/vine ends right under a solid floor on row 19 of the upper room (e.g. 0x020 -> 0x000),
  // step off onto row 19 instead of falling under it
  if (dir < 0 && s_gc->player.motion == PSTATE_CLIMBING &&
      !is_on_climbable(s_gc->player.px_x, ROOM_PX_H - 4, NULL) &&
      has_solid_floor_at(s_gc->player.px_x, ROOM_PX_H - 8, false)) {
    s_gc->player.px_y = ROOM_PX_H - 8;
    s_gc->player.climb_dir = 0;
    s_gc->player.motion = PSTATE_IDLE;
    s_gc->player.sprite_frame = (s_gc->player.facing < 0) ? 0 : 3;
  }
  // Only snap to y=0 for solid floors (NOT climbable ladders, so climbing down never bounces back up!)
  if (dir > 0 && s_gc->player.motion != PSTATE_CLIMBING &&
      has_solid_floor_at(s_gc->player.px_x, 0, false)) {
    s_gc->player.px_y = 0;
  }
  snap_to_connecting_stair(s_gc->player.px_x);
  if (keep_smooth) {
    s_gc->cam_x = clamp_cam_val(prev_cx);
    s_gc->cam_target_x = s_gc->cam_x;
    s_gc->cam_y = clamp_cam_y_val((int16_t)(prev_cy - dir * ROOM_SCROLL_H));
    s_gc->cam_target_y = s_gc->cam_y;
    world_sync_smooth_cache(s_gc);
  }
}

static void advance_world_clock(void) {
  if (s_gc->mode == MODE_TITLE || s_gc->mode == MODE_DEMO ||
      s_gc->mode == MODE_EXAMINING || s_gc->mode == MODE_KINIPORT_BODY) return;
  RpgStats *st = &s_gc->stats;
  uint16_t step = (s_gc->mode == MODE_RESTING) ? 6 : 1;
  st->period_ticks = (uint16_t)(st->period_ticks + step);
  if (st->period_ticks < TICKS_PER_PERIOD) return;

  st->period_ticks = 0;
  st->time_period++;
  if (st->time_period >= 8) {
    st->time_period = 0;
    st->current_day++;
    if (st->current_day > 50) {
      st->current_day = 50;
      set_console("Day 50! The green light pales... Hurry to complete your quest!");
      vibes_long_pulse();
    }
  }

  // Exact BTROOT.EXE 0x338E period tick: food--, rest-- (unless resting), spirit += 5
  if (s_gc->debug_god_mode) {
    st->food = st->food_max;
    st->rest = st->rest_max;
    st->stamina = st->stamina_max;
    st->spirit = st->spirit_max;
    return;
  }
  if (st->food > 0) st->food--;
  if (s_gc->mode != MODE_RESTING && st->rest > 0) st->rest--;
  uint8_t new_sp = (uint8_t)(st->spirit + 5);
  st->spirit = (new_sp > st->spirit_max) ? st->spirit_max : new_sp;

  if (st->food == 0) {
    if (st->stamina > 1) st->stamina--;
    set_console("You are hungry! Open Menu (BACK) -> Inventory to eat.");
    vibes_short_pulse();
  } else if (st->rest == 0 && s_gc->mode != MODE_RESTING) {
    // Authentic BTROOT.EXE 0x591F: collapsing from exhaustion returns you to Home Nid!
    uint16_t nid_room = 0x03D;
    uint8_t sx = 22, sy = 9;
    world_get_quester_start(st->quester_id, &nid_room, &sx, &sy);
    st->time_period = (uint8_t)(st->time_period + 4);
    if (st->time_period >= 8) {
      st->time_period = (uint8_t)(st->time_period - 8);
      if (st->current_day < 50) st->current_day++;
    }
    st->rest = (st->rest_max > 1) ? (uint8_t)(st->rest_max - 1) : 1;
    st->stamina = st->stamina_max;
    PlayerState *p = &s_gc->player;
    p->auto_walk_dir = 0;
    p->is_running = false;
    p->climb_dir = 0;
    p->shuba_deployed = false;
    p->vy = 0;
    p->motion = PSTATE_IDLE;
    enter_room(nid_room, true, sx * 8 + 4, (sy + 1) * 8, true);
    vibes_double_pulse();
    audio_play_sfx(SFX_HURT);
    set_console("YOU WERE FOUND UNCONSCIOUS. TIME HAS PASSED.");
  }
}

static void handle_hostile_encounter(uint8_t flag) {
  PlayerState *p = &s_gc->player;
  p->auto_walk_dir = 0;
  p->is_running = false;
  p->climb_dir = 0;
  p->shuba_deployed = false;
  p->vy = 0;
  p->y_sub = 0;
  p->fall_accum_px = 0;
  p->bonked_in_air = false;
  p->motion = PSTATE_IDLE;
  p->sprite_frame = (p->facing < 0) ? 0 : 3;

  // Authentic BTROOT.EXE 0x2ADF..0x2B49 kidnap/attack outcomes!
  audio_play_sfx(SFX_HURT);
  if (flag == 0xE0) {
    // Kidnapped by D'ol Salaat's followers -> prison room 0x001C at (21, 15)
    enter_room(0x001C, true, 0x15 * 8 + 4, (0x0F + 1) * 8, true);
    vibes_long_pulse();
    set_console("You were kidnapped by the followers of D'ol Salaat!");
  } else if (flag == 0xE2) {
    // Kidnapped by the Nekom -> prison room 0x003B at (19, 15)
    enter_room(0x003B, true, 0x13 * 8 + 4, (0x0F + 1) * 8, true);
    vibes_long_pulse();
    set_console("You were kidnapped by the Nekom!");
  } else {
    // Attacked by Salaat (0xE1) or Nekom (0xE3) -> knocked out, sent home, time passes!
    uint16_t nid_room = 0x03D;
    uint8_t sx = 22, sy = 9;
    world_get_quester_start(s_gc->stats.quester_id, &nid_room, &sx, &sy);
    s_gc->stats.time_period = (uint8_t)(s_gc->stats.time_period + 4);
    if (s_gc->stats.time_period >= 8) {
      s_gc->stats.time_period = (uint8_t)(s_gc->stats.time_period - 8);
      if (s_gc->stats.current_day < 50) s_gc->stats.current_day++;
    }
    enter_room(nid_room, true, sx * 8 + 4, (sy + 1) * 8, true);
    vibes_long_pulse();
    if (flag == 0xE1) {
      set_console("You were attacked by a follower of D'ol Salaat. Time has passed.");
    } else {
      set_console("You were attacked by a member of the Nekom. Time has passed.");
    }
  }
}

static void update_npc(void) {
  NpcState *npc = &s_gc->room.npc;
  if (!npc->active || (s_gc->mode != MODE_PLAYING && s_gc->mode != MODE_DEMO)) return;

  int dx = s_gc->player.px_x - npc->px_x;
  int abs_dx = (dx < 0) ? -dx : dx;
  int dy = s_gc->player.px_y - npc->px_y;
  int abs_dy = (dy < 0) ? -dy : dy;
  bool hostile = (s_gc->mode == MODE_PLAYING) && !s_gc->debug_no_sentries &&
                 ((s_gc->room.lock_flag & 0xF0) == 0xE0);
  bool is_creature = (s_gc->mode == MODE_PLAYING) && (npc->sprite_type == 8 || npc->sprite_type == 9); // snake / spider

  // 1. Hostile Salaat / Nekom patrol (BTROOT.EXE 0x70D5): kidnaps or attacks on contact!
  if (hostile && abs_dx <= 20 && abs_dy <= 18) {
    handle_hostile_encounter(s_gc->room.lock_flag);
    return;
  }

  // 2. Snake / spider knockdown (BTROOT.EXE 0x6F65..0x6FE3)
  if (is_creature && s_gc->player.motion != PSTATE_HURT && abs_dx <= 16 && abs_dy <= 14) {
    trigger_hurt_bonk("Ouch! A forest creature knocked you down!", 36, 2);
    return;
  }

  // 3. Friendly / neutral NPC stops, faces you, and waits when you approach (BTROOT.EXE 0x6F76..0x6FA9)!
  if (!hostile && !is_creature && abs_dx <= 28 && abs_dy <= 20) {
    npc->facing = (dx >= 0) ? 1 : -1;
    npc->anim_frame = 0; // Stand calmly facing player
    return;
  }

  if (npc->pause_timer > 0) {
    npc->pause_timer--;
    npc->anim_frame = 0;
    return;
  }

  npc->anim_tick++;
  if ((npc->anim_tick & 1) != 0) return; // Smooth ~15 px/s pacing

  if (npc->max_x > npc->min_x) {
    if (npc->dir == 0) npc->dir = 1;
    npc->facing = npc->dir;
    int old_col = npc->px_x / 8;
    int next_x = npc->px_x + npc->dir;
    int next_col = next_x / 8;

    if (next_col != old_col) {
      // Follow sloped stairs & arched branches (+/- 1 tile) and never walk out into mid-air!
      int cur_row = npc->px_y / 8;
      if (cur_row > 0 &&
          tile_is_solid(room_get_tile(&s_gc->room, next_col, cur_row - 1), false) &&
          !(cur_row > 1 && tile_is_solid(room_get_tile(&s_gc->room, next_col, cur_row - 2), false))) {
        npc->px_x = (int16_t)next_x;
        npc->px_y = (int16_t)((cur_row - 1) * 8);
      } else if (has_support_at(next_x, npc->px_y, false)) {
        npc->px_x = (int16_t)next_x;
      } else if (cur_row + 1 < ROOM_ROWS && has_support_at(next_x, npc->px_y + 8, false)) {
        npc->px_x = (int16_t)next_x;
        npc->px_y = (int16_t)((cur_row + 1) * 8);
      } else {
        // Reached a cliff edge before bound -> pause & turn around cleanly!
        npc->dir = (int8_t)(-npc->dir);
        npc->facing = npc->dir;
        npc->pause_timer = 14;
        npc->anim_frame = 0;
        return;
      }
    } else {
      npc->px_x = (int16_t)next_x;
    }

    if (npc->px_x >= npc->max_x) {
      npc->px_x = npc->max_x;
      npc->dir = -1;
      npc->pause_timer = 14; // Brief natural pause before turning back
    } else if (npc->px_x <= npc->min_x) {
      npc->px_x = npc->min_x;
      npc->dir = 1;
      npc->pause_timer = 14;
    }
    if ((npc->anim_tick & 3) == 0) {
      npc->anim_frame = (uint8_t)((npc->anim_frame + 1) % NPC_FRAMES);
    }
  }
}

static void update_player(void) {
  PlayerState *p = &s_gc->player;
  bool crouching = (p->motion == PSTATE_CROUCHING);

  if (s_gc->mode == MODE_RESTING) {
    p->anim_tick++;
    if ((p->anim_tick % 24) == 0) {
      if (s_gc->stats.rest < s_gc->stats.rest_max) s_gc->stats.rest++;
      if (s_gc->stats.spirit < s_gc->stats.spirit_max) s_gc->stats.spirit++;
      if (s_gc->stats.stamina < s_gc->stats.stamina_max) s_gc->stats.stamina++;
    }
    return;
  }

  if (s_gc->mode != MODE_PLAYING && s_gc->mode != MODE_DEMO) return;

  // Walking/jumping/climbing away from a dialog clears UP-arrow page-lock so doors/vines work normally
  if (p->auto_walk_dir != 0 || p->motion == PSTATE_CLIMBING ||
      p->motion == PSTATE_JUMPING || p->motion == PSTATE_FALLING || p->motion == PSTATE_GLIDING) {
    s_console_scroll_active = false;
  }

  // Hurt / stunned animation after hard landing (BTROOT.EXE 0x10D0: frames 15 & 16 rubbing head!)
  if (p->motion == PSTATE_HURT) {
    p->auto_walk_dir = 0;
    if (p->hurt_timer > 0) {
      p->hurt_timer--;
      if (p->hurt_timer > 6) {
        p->sprite_frame = ((p->hurt_timer >> 2) & 1) ? 15 : 16;
      } else {
        // Brief crouch recovery before standing up (0x1124: frame 11 left / 13 right)
        p->sprite_frame = (p->facing < 0) ? 11 : 13;
      }
    } else {
      p->motion = PSTATE_IDLE;
      p->sprite_frame = (p->facing < 0) ? 0 : 3;
    }
    return;
  }

  if (p->motion == PSTATE_CLIMBING) {
    p->fall_accum_px = 0;
    // Tapping Left/Right dismounts the vine smoothly
    if (p->auto_walk_dir != 0) {
      p->climb_dir = 0;
      p->px_x += p->auto_walk_dir * WALK_SPEED_PX;
      p->motion = has_support_at(p->px_x, p->px_y, false) ? PSTATE_WALKING : PSTATE_FALLING;
      p->sprite_frame = (p->facing < 0) ? 0 : 3;
      p->vy = 0;
      return;
    }

    if (p->climb_dir != 0) {
      // Exact BTROOT.EXE 0x0E74/0x0EB7 & 0x13E2: walk speed (2 px/frame), hand-over-hand
      // pose flip (frame 8 <-> 9), rung SFX, and exertion=1 strictly every 8px tile!
      int next_y = p->px_y + p->climb_dir * CLIMB_SPEED_PX;
      p->climb_px_accum = (uint8_t)(p->climb_px_accum + CLIMB_SPEED_PX);
      if (p->climb_px_accum >= 8) {
        p->climb_px_accum = (uint8_t)(p->climb_px_accum - 8);
        p->sprite_frame = (p->sprite_frame == 8) ? 9 : 8;
        apply_exertion(1);
        audio_play_sfx((p->climb_dir < 0) ? SFX_CLIMB_UP : SFX_CLIMB_DOWN);
      } else if (p->sprite_frame != 8 && p->sprite_frame != 9) {
        p->sprite_frame = 8;
      }
      if (p->climb_dir < 0 && next_y < 0) {
        p->px_y = (int16_t)next_y;
        try_vertical_room_transition(-1);
        return;
      }
      if (p->climb_dir > 0 && next_y >= ROOM_PX_H) {
        p->px_y = (int16_t)next_y;
        try_vertical_room_transition(1);
        return;
      }

      if (p->climb_dir > 0) {
        // Climbing down: stop & stand cleanly on solid floor top when vine ends
        int land_row = next_y / 8;
        if (land_row < ROOM_ROWS &&
            !tile_is_climbable(room_get_tile(&s_gc->room, p->px_x / 8, land_row)) &&
            has_solid_floor_at(p->px_x, land_row * 8, false)) {
          p->px_y = (int16_t)(land_row * 8);
          p->climb_dir = 0;
          p->motion = PSTATE_IDLE;
          p->sprite_frame = (p->facing < 0) ? 0 : 3;
          return;
        }
        p->px_y = (int16_t)next_y;
        // If climbed past bottom of hanging vine into open air, let go and fall
        if (!is_on_climbable(p->px_x, p->px_y, NULL) &&
            !is_on_climbable(p->px_x, p->px_y - 8, NULL)) {
          p->climb_dir = 0;
          p->motion = PSTATE_FALLING;
          p->vy = 0;
          return;
        }
      } else {
        // Climbing up: once feet rise above the top climbable rung, stand up in walking/idle pose!
        int tile_above = (next_y - 2) / 8;
        bool vine_above = tile_is_climbable(room_get_tile(&s_gc->room, p->px_x / 8, tile_above));
        if (!vine_above) {
          // Snap feet cleanly onto the top edge of the top vine/loft row
          p->px_y = (int16_t)((tile_above + 1) * 8);
          p->climb_dir = 0;
          p->motion = PSTATE_IDLE;
          p->sprite_frame = (p->facing < 0) ? 0 : 3;
          return;
        }
        p->px_y = (int16_t)next_y;
      }
    }

    return;
  }

  // Horizontal motion:
  // During pure falling (after jump arc ends or walking off a ledge without Shuba),
  // drop STRAIGHT DOWN until Shuba is deployed (matching 1984 BTROOT!).
  int move_dir = p->auto_walk_dir;
  if (p->shuba_deployed) {
    if (move_dir == 0) move_dir = p->facing;
  } else if (p->motion == PSTATE_FALLING) {
    move_dir = 0; // Straight vertical drop!
  } else if (p->motion == PSTATE_JUMPING) {
    if (p->jump_arc_frames == 0) {
      // Exact BTROOT.EXE 0x101A: jump arc finished without landing -> drop straight down!
      p->motion = PSTATE_FALLING;
      p->vy = MAX_FALL_VY_Q;
      move_dir = 0;
    }
  }

  if (move_dir != 0) {
    p->facing = (int8_t)move_dir;
    int speed;
    if (p->shuba_deployed) {
      // Exact BTROOT.EXE 0x13C7/0x142F: gentle 1.5 px/f horizontal step in 1:1 lockstep with GLIDE_VY_Q=6
      p->glide_x_sub = (int16_t)(p->glide_x_sub + GLIDE_STEP_Q);
      speed = p->glide_x_sub / 4;
      p->glide_x_sub = (int16_t)(p->glide_x_sub - speed * 4);
    } else if (p->motion == PSTATE_JUMPING) {
      // Brief 2-frame crouch launch before springing horizontally
      speed = (p->jump_arc_frames > (uint8_t)(12 + p->jump_hang_frames)) ? 0 : JUMP_SPEED_PX;
    } else if (crouching) {
      speed = CRAWL_SPEED_PX;
    } else {
      speed = p->is_running ? RUN_SPEED_PX : WALK_SPEED_PX;
    }
    int next_x = p->px_x + move_dir * speed;

    if (next_x < 0) {
      // Jumping, walking, or gliding past col 0 transitions cleanly into room to the left!
      try_horizontal_room_transition(-1, next_x);
      return;
    } else if (next_x >= ROOM_PX_W) {
      try_horizontal_room_transition(1, next_x);
      return;
    }

    // Exact BTROOT.EXE 0x141F..0x14B5 & 0x130C collision rules:
    // - ONLY hard walls (0x07/0x08/0x52) at (next_col, feet_row) or (next_col, feet_row - 3)
    //   and brambles (0x1C) at (next_col, feet_row) block horizontal movement.
    // - Regular solid tiles (0x01..0x06, 0x19..0x1B, 0x75, 0xDF) are ONE-WAY PLATFORMS:
    //   they NEVER block horizontal movement or jumping up through a floor/staircase!
    int old_col = p->px_x / 8;
    int next_col = next_x / 8;
    if (next_col < 0) next_col = 0;
    if (next_col >= ROOM_COLS) next_col = ROOM_COLS - 1;

    int feet_row = (p->px_y - 2) / 8;
    int step_row = feet_row - 1;
    // Tucked mid-air jump hitbox is 2 tiles tall (matching BTROOT.EXE 0x0F9D loft/cave clearance!)
    int head_row = (p->motion == PSTATE_JUMPING) ? (feet_row - 2) : (feet_row - 3);

    uint8_t t_feet = room_get_tile(&s_gc->room, next_col, feet_row);
    uint8_t t_step = room_get_tile(&s_gc->room, next_col, step_row);
    uint8_t t_head = room_get_tile(&s_gc->room, next_col, head_row);

    bool hard_wall_block = !s_gc->debug_noclip &&
                           (tile_is_hard_wall(t_feet) ||
                            (!crouching && head_row >= 0 && tile_is_hard_wall(t_head)));
    // Exact BTROOT.EXE 0x1429: brambles (0x1C) at feet are passable while gliding or falling >= 16px
    bool bush_block = !s_gc->debug_noclip && !p->shuba_deployed &&
                      !(p->motion == PSTATE_FALLING && p->fall_accum_px >= SHUBA_MIN_FALL_PX) &&
                      tile_is_bush(t_feet);

    bool hit_feet = tile_is_solid(t_feet, crouching);
    bool hit_step = tile_is_solid(t_step, crouching);
    bool airborne = (p->motion == PSTATE_JUMPING || p->motion == PSTATE_FALLING || p->motion == PSTATE_GLIDING);

    if (hard_wall_block) {
      p->px_x = (int16_t)(p->px_x - move_dir * 2);
      if (p->shuba_deployed) {
        // Exact BTROOT.EXE 0x1472: gliding into a hard wall collapses Shuba & sends you tumbling!
        p->shuba_deployed = false;
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->motion = PSTATE_FALLING;
        p->bonked_in_air = true;
        p->fall_accum_px = HARD_FALL_PX;
        vibes_short_pulse();
        set_console("Oof! Your Shuba hit a wall!");
      } else if (airborne) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->motion = PSTATE_FALLING;
        p->jump_arc_frames = 0;
        p->jump_hang_frames = 0;
        p->bonked_in_air = true;
        vibes_short_pulse();
      } else if (!crouching) {
        apply_exertion(16);
        trigger_hurt_bonk("Ouch! You bumped into a wall!", 34, 0);
        return;
      } else {
        p->auto_walk_dir = 0;
        p->is_running = false;
      }
    } else if (bush_block) {
      p->px_x = (int16_t)(p->px_x - move_dir * 2);
      if (airborne) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->motion = PSTATE_FALLING;
        p->jump_arc_frames = 0;
        p->jump_hang_frames = 0;
        p->bonked_in_air = true;
        vibes_short_pulse();
      } else if (!crouching) {
        apply_exertion(16);
        trigger_hurt_bonk("Ouch! Brambles block the way! (Use Trencher Beak)", 34, 0);
        return;
      } else {
        p->auto_walk_dir = 0;
        p->is_running = false;
      }
    } else {
      // Unblocked horizontally: regular solid tiles are one-way platforms (never block sideways!)
      p->px_x = (int16_t)next_x;
      if (!airborne) {
        // Exact BTROOT.EXE 0x1326: stepping into a new column with a solid tile at feet steps UP 1 tile!
        if (next_col != old_col && hit_feet) {
          p->px_y = (int16_t)(feet_row * 8);
          if (p->px_y <= 0) {
            try_vertical_room_transition(-1);
            return;
          }
        }
      } else if (p->shuba_deployed && hit_feet && !hit_step) {
        // Shuba contacted stair/branch -> land immediately unscathed & stand!
        p->px_y = (int16_t)(feet_row * 8);
        p->shuba_deployed = false;
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->vy = 0;
        p->y_sub = 0;
        p->glide_x_sub = 0;
        p->fall_accum_px = 0;
        p->bonked_in_air = false;
        p->motion = PSTATE_IDLE;
        p->sprite_frame = (p->facing < 0) ? 0 : 3;
        audio_play_sfx(SFX_LAND_SOFT);
        return;
      }
    }
  }

  // Water check after horizontal movement
  if (check_water_hazard()) return;

  bool grounded = has_support_at(p->px_x, p->px_y, crouching);
  if (p->motion == PSTATE_IDLE || p->motion == PSTATE_WALKING || p->motion == PSTATE_CROUCHING) {
    if (!grounded) {
      if (p->px_y + 8 >= ROOM_PX_H) {
        // Walking down stairs right off row 19 (e.g. 0x0F6 -> 0x116):
        // Transition smoothly into the room below while staying grounded!
        try_vertical_room_transition(1);
        return;
      } else if (has_support_at(p->px_x, p->px_y + 8, crouching)) {
        p->px_y += 8;
      } else {
        // Exact BTROOT.EXE 0x0DD3 / 0x11E7: stepping off a 2+ tile drop into a vertical fall
        // clears horizontal walk momentum so landing stops cleanly instead of marching into walls!
        p->motion = PSTATE_FALLING;
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->vy = 0;
        p->y_sub = 0;
        p->jump_arc_frames = 0;
        p->jump_hang_frames = 0;
        p->jumped_forward = false;
        p->fall_accum_px = 0;
      }
    } else {
      p->motion = crouching ? PSTATE_CROUCHING :
                  (p->auto_walk_dir != 0 ? PSTATE_WALKING : PSTATE_IDLE);
    }
  } else {
    int dy = 0;
    if (p->shuba_deployed) {
      p->vy = GLIDE_VY_Q;
      p->motion = PSTATE_GLIDING;
      p->jump_hang_frames = 0;
      p->fall_accum_px = 0;
      p->y_sub += p->vy;
      dy = p->y_sub / 4;
      p->y_sub -= dy * 4;
    } else if (p->motion == PSTATE_JUMPING && p->jump_arc_frames > 0) {
      // Exact 1984 DOS 2-tile (16px) piecewise jump vertical curve:
      //   rem > 12 + hang : 2-frame crouch launch (0 px/f)
      //   rem > 6 + hang  : 6-frame parabolic rise (-3,-3,-3,-3,-2,-2 = -16px = 2 tiles)
      //   rem > 6         : flat peak hang (0 px/f, 0/2/4 frames by stamina)
      //   rem 1..6        : 6-frame parabolic descent (+2,+2,+3,+3,+3,+3 = +16px)
      uint8_t rem = p->jump_arc_frames;
      if (rem > (uint8_t)(12 + p->jump_hang_frames)) {
        dy = 0;
      } else if (rem > (uint8_t)(6 + p->jump_hang_frames)) {
        uint8_t step = (uint8_t)(rem - (6 + p->jump_hang_frames));
        dy = (step <= 2) ? -2 : -3;
      } else if (rem > 6) {
        dy = 0;
      } else {
        dy = (rem >= 5) ? 2 : 3;
      }
      p->jump_arc_frames--;
      p->y_sub = 0;
    } else {
      p->motion = PSTATE_FALLING;
      p->vy += GRAVITY_Q;
      if (p->vy > MAX_FALL_VY_Q) {
        p->vy = MAX_FALL_VY_Q;
      }
      p->y_sub += p->vy;
      dy = p->y_sub / 4;
      p->y_sub -= dy * 4;
    }

    bool in_peak_hang = (p->motion == PSTATE_JUMPING &&
                         p->jump_arc_frames <= (uint8_t)(6 + p->jump_hang_frames));
    if (dy > 0 || (dy == 0 && (p->motion != PSTATE_JUMPING || in_peak_hang))) {
      // Exact BTROOT.EXE 0x0FBA (peak & descent landing): jumping & gliding land ONLY on solid tiles
      bool solid_only = (p->motion == PSTATE_JUMPING || p->shuba_deployed);
      for (int step = 0; step <= dy; step++) {
        if (step > 0) {
          p->px_y++;
          // Exact BTROOT.EXE 0x0DDC: only count fall distance during pure falling (not jump arc or glide!)
          if (p->motion == PSTATE_FALLING && !p->shuba_deployed) {
            p->fall_accum_px++;
          }
        }
        if (check_water_hazard()) return;
        if (p->px_y >= ROOM_PX_H) {
          try_vertical_room_transition(1);
          return;
        }
        // Zero-tunneling floor/stair landing check:
        // Catch BOTH exact tile tops (px_y % 8 == 0) AND any horizontal entry
        // into a 1-tile stair/grass block when the tile directly above is open!
        int cur_row = p->px_y / 8;
        int sub_y = p->px_y & 7;
        bool on_top = (sub_y == 0) && has_landing_at(p->px_x, p->px_y, solid_only);
        bool caught_edge = (sub_y > 0) &&
                           has_landing_at(p->px_x, cur_row * 8, solid_only) &&
                           !has_solid_floor_at(p->px_x, (cur_row - 1) * 8, false);
        // Also match BTROOT.EXE 0x13D4: if Shuba-gliding and tile directly AT feet row is solid, lift & land!
        bool shuba_foot_hit = p->shuba_deployed && cur_row > 0 &&
                              has_solid_floor_at(p->px_x, (cur_row - 1) * 8, false) &&
                              !has_solid_floor_at(p->px_x, (cur_row - 2) * 8, false);
        if (on_top || caught_edge || shuba_foot_hit) {
          if (shuba_foot_hit && !on_top && !caught_edge) {
            p->px_y = (int16_t)((cur_row - 1) * 8);
          } else {
            p->px_y = (int16_t)(cur_row * 8);
          }
          int fall_dist = p->fall_accum_px;
          bool landed_with_shuba = p->shuba_deployed;
          bool had_air_bonk = p->bonked_in_air;
          bool stop_on_land = p->stop_on_land;
          bool auto_run = p->jumped_forward && !stop_on_land && (fall_dist <= 16) && (p->auto_walk_dir != 0);
          p->vy = 0;
          p->y_sub = 0;
          p->glide_x_sub = 0;
          p->jump_arc_frames = 0;
          p->jump_hang_frames = 0;
          p->jumped_forward = false;
          p->stop_on_land = false;
          p->fall_accum_px = 0;
          p->bonked_in_air = false;
          if (landed_with_shuba) {
            // Landing with Shuba deployed is ALWAYS 100% unscathed and stops standing!
            p->shuba_deployed = false;
            p->auto_walk_dir = 0;
            p->is_running = false;
            p->motion = PSTATE_IDLE;
            p->sprite_frame = (p->facing < 0) ? 0 : 3;
            audio_play_sfx(SFX_LAND_SOFT);
          } else if (!s_gc->debug_noclip && fall_dist >= HARD_FALL_PX) {
            // Exact BTROOT.EXE 0x0ED7 (>= 6 tiles = 48px) & 0x1369 (exertion cost 0x40 -> drains Food/Rest!)
            apply_exertion(64);
            // Authentic BTROOT.EXE 0x136E..0x137F: 1-in-16 chance (rand_byte >= 0xF0) your Shuba tears!
            bool shuba_tore = false;
            if (p->has_shuba && !s_gc->debug_god_mode && ((rand() & 0xFF) >= 0xF0)) {
              for (int i = (int)s_gc->stats.inventory_count - 1; i >= 0; i--) {
                if (s_gc->stats.inventory[i] == ITEM_SHUBA) {
                  world_remove_inventory_item(s_gc, (uint8_t)i);
                  shuba_tore = true;
                  break;
                }
              }
            }
            if (shuba_tore) {
              trigger_hurt_bonk("Oof! Hard landing—YOUR SHUBA HAS TORN!", 54, 0);
              vibes_long_pulse();
            } else {
              trigger_hurt_bonk("Oof! Hard landing! Tap L/R while falling for Shuba.", 48, 0);
            }
          } else if (had_air_bonk) {
            apply_exertion(32);
            trigger_hurt_bonk("Ouch! You slammed into an obstacle!", 36, 0);
          } else {
            // Authentic 1984 BTROOT.TXT: landing cleanly from a forward jump starts RUNNING;
            // landing from a pure vertical fall stops cleanly (BTROOT.EXE 0x11E7)!
            p->shuba_deployed = false;
            audio_play_sfx(SFX_LAND_SOFT);
            if (auto_run) {
              p->is_running = true;
              p->motion = PSTATE_WALKING;
            } else if (stop_on_land || p->motion == PSTATE_FALLING) {
              p->auto_walk_dir = 0;
              p->is_running = false;
              p->motion = PSTATE_IDLE;
            } else {
              p->motion = (p->auto_walk_dir != 0) ? PSTATE_WALKING : PSTATE_IDLE;
            }
            if (p->px_y <= 0) {
              try_vertical_room_transition(-1);
              return;
            }
          }
          break;
        }
      }
    } else if (dy < 0) {
      for (int step = 0; step < -dy; step++) {
        p->px_y--;
        if (p->px_y < 0) {
          try_vertical_room_transition(-1);
          return;
        }
        // Exact BTROOT.EXE 0x0F9D: ONLY hard walls/roofs (0x07/0x08/0x52) at chest (Y-2 = 16px) block
        // upward jumps — regular floors & platforms (0x75/0x19/0x01..0x06) are one-way pass-through!
        int head_row = (p->px_y - 16) / 8;
        if (!s_gc->debug_noclip && head_row >= 0 &&
            tile_is_hard_wall(room_get_tile(&s_gc->room, p->px_x / 8, head_row))) {
          p->vy = 0;
          if (p->motion == PSTATE_JUMPING && p->jump_arc_frames > 6) {
            p->jump_arc_frames = 6; // Hard roof/wall bonk ends rise/hang and drops cleanly
            p->jump_hang_frames = 0;
          }
          break;
        }
      }
    }
  }

  // Authentic BTROOT.EXE 0x1563..0x157B: Spirit Bell chimes underground near ANY hidden door (0xBA/0xBB/0xBC)!
  if (s_gc->room.room_id >= 0x180 && player_carries_item(ITEM_SPIRIT_BELL)) {
    static int16_t s_last_bell_col = -1;
    static uint16_t s_last_bell_room = 0xFFFF;
    int bcol = p->px_x / 8;
    int brow = (p->px_y - 8) / 8;
    if (tile_door_slot(room_get_tile(&s_gc->room, bcol, brow)) >= 0) {
      if (s_last_bell_room != s_gc->room.room_id || s_last_bell_col != bcol) {
        s_last_bell_room = s_gc->room.room_id;
        s_last_bell_col = bcol;
        vibes_short_pulse();
        audio_play_sfx(SFX_SPIRIT_BELL);
        set_console("THE SPIRIT BELL RINGS! (A hidden doorway is right here!)");
      }
    } else if (s_last_bell_room == s_gc->room.room_id && s_last_bell_col != bcol) {
      s_last_bell_col = -1;
    }
  }

  p->anim_tick++;
  if (p->motion == PSTATE_HURT) {
    p->sprite_frame = 15;
  } else if (p->shuba_deployed) {
    p->sprite_frame = (p->facing < 0) ? 6 : 7;
  } else if (p->motion == PSTATE_JUMPING) {
    if (p->jump_arc_frames > (uint8_t)(12 + p->jump_hang_frames)) {
      // Authentic 1984 2-frame pre-jump crouch launch pose!
      p->sprite_frame = (p->facing < 0) ? 11 : 13;
    } else if (!p->jumped_forward) {
      // Authentic 1984 vertical straight-up reach jump pose!
      p->sprite_frame = 10;
    } else {
      p->sprite_frame = (p->facing < 0) ? 12 : 14;
    }
  } else if (p->motion == PSTATE_FALLING) {
    // Jump animation ended -> upright straight-down drop pose until Shuba deployed!
    p->sprite_frame = (p->facing < 0) ? 0 : 3;
  } else if (p->motion == PSTATE_CROUCHING) {
    if (p->auto_walk_dir != 0) {
      uint8_t phase = (p->anim_tick >> 2) % 3;
      p->sprite_frame = (uint8_t)((p->facing < 0 ? 17 : 20) + phase);
      if ((p->anim_tick & 7) == 0) {
        audio_play_sfx(SFX_CROUCH);
      }
    } else {
      p->sprite_frame = (p->facing < 0) ? 17 : 20;
    }
  } else if (p->motion == PSTATE_WALKING) {
    uint8_t phase = (p->is_running ? (p->anim_tick >> 1) : (p->anim_tick >> 2)) % 3;
    p->sprite_frame = (uint8_t)((p->facing < 0 ? 0 : 3) + phase);
    uint8_t step_mask = p->is_running ? 3 : 7;
    if ((p->anim_tick & step_mask) == 0) {
      audio_play_sfx((p->anim_tick & (step_mask + 1)) ? SFX_STEP_A : SFX_STEP_B);
    }
  } else {
    p->sprite_frame = (p->facing < 0) ? 0 : 3;
  }
}

static void update_demo(void) {
  if (s_gc->mode != MODE_DEMO) return;
  PlayerState *p = &s_gc->player;
  s_demo_ticks++;

  // Watchdog: reset timer on room transitions; if any stage ever stalls > 14s, restart cleanly
  if (s_gc->room.room_id != s_demo_last_room) {
    s_demo_last_room = s_gc->room.room_id;
    s_demo_ticks = 0;
  }
  if (s_demo_ticks > 420) {
    if (s_gc->is_sample_quest) start_sample_quest();
    else start_demo_intro();
    return;
  }

  // Auto-advance multi-page captions smoothly during demo (especially on round gabbro)
  if (s_gc->console_page_count > 1 && (s_demo_ticks % 70) == 69) {
    s_gc->console_page = (uint8_t)((s_gc->console_page + 1) % s_gc->console_page_count);
    text_layer_set_text(s_console_layer, s_console_pages[s_gc->console_page]);
  }

  switch (s_demo_stage) {
    case 0:
      // Act 1: Stand beneath "BELOW THE ROOT" (0x09D) while Main Theme opens
      if (s_demo_ticks >= 36) {
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = false;
        s_demo_stage = 1;
        s_demo_ticks = 0;
      }
      break;

    case 1:
      // Walk right across the title clearing
      if (p->px_x >= 200) {
        p->auto_walk_dir = 0;
        p->facing = -1;
        s_demo_stage = 2;
        s_demo_ticks = 0;
      }
      break;

    case 2:
      // Brief glance back under the title banner, then run east into Room 0x09E
      if (s_demo_ticks >= 24) {
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = true;
        s_demo_stage = 3;
        s_demo_ticks = 0;
      }
      break;

    case 3:
      if (s_gc->room.room_id == 0x09E) {
        // Act 2: Green-Sky boughs & vines (Caption 2a)
        char cap[112];
        world_load_string(s_gc, META_STR_DEMO_1, cap, sizeof(cap));
        set_console(cap);
        p->auto_walk_dir = 1;
        p->is_running = true;
        s_demo_subjump_done = false;
        s_demo_stage = 4;
        s_demo_ticks = 0;
      }
      break;

    case 4:
      // Leap across the bough gap onto row 16 (cols 17..31)
      if (!s_demo_subjump_done && p->px_x >= 114 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (p->px_x >= 196 && (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        char cap[112];
        world_load_string(s_gc, META_STR_DEMO_2, cap, sizeof(cap));
        set_console(cap);
        s_demo_stage = 5;
        s_demo_ticks = 0;
      }
      break;

    case 5:
      // Pause on outer bough to read Caption 2b, then run left to the col 9 vine
      if (s_demo_ticks >= 60) {
        p->facing = -1;
        p->auto_walk_dir = -1;
        p->is_running = true;
        s_demo_stage = 6;
        s_demo_ticks = 0;
      }
      break;

    case 6:
      if (p->px_x <= 78 && (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->px_x = 76;
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->motion = PSTATE_CLIMBING;
        p->climb_dir = -1;
        p->sprite_frame = 8;
        p->climb_px_accum = 0;
        s_demo_stage = 7;
        s_demo_ticks = 0;
      }
      break;

    case 7:
      // Climb col 9 vine up to row 9, then walk left to the col 4 tall vine
      if (p->motion != PSTATE_CLIMBING) {
        p->facing = -1;
        p->auto_walk_dir = -1;
        p->is_running = false;
        s_demo_stage = 8;
        s_demo_ticks = 0;
      }
      break;

    case 8:
      if (p->px_x <= 38) {
        p->px_x = 36;
        p->auto_walk_dir = 0;
        p->motion = PSTATE_CLIMBING;
        p->climb_dir = -1;
        p->sprite_frame = 8;
        p->climb_px_accum = 0;
        s_demo_stage = 9;
        s_demo_ticks = 0;
      }
      break;

    case 9:
      // Climb up into Room 0x07E (Act 3: High Canopy!)
      if (s_gc->room.room_id == 0x07E && p->motion != PSTATE_CLIMBING) {
        audio_play_song(SONG_MOTIF_4);
        set_console("Seek everywhere, from the thin fronds of the roof-trees to the dark tunnels");
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = false;
        s_demo_subjump_done = false;
        s_demo_stage = 10;
        s_demo_ticks = 0;
      }
      break;

    case 10:
      // Jump up from row 16 onto the sweeping row 14 bough (cols 11..15)
      if (!s_demo_subjump_done && p->px_x >= 60 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (s_demo_subjump_done && p->px_x >= 112 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        set_console("that lie below the root. Escape the lurking evil of Nekom and Salite.");
        s_demo_stage = 11;
        s_demo_ticks = 0;
      }
      break;

    case 11:
      // Pause on high overlook, then leap left back onto row 16 (cols 6..8) and enter Room 0x07D
      if (s_demo_ticks >= 65) {
        p->facing = -1;
        p->auto_walk_dir = -1;
        p->is_running = true;
        s_demo_subjump_done = false;
        s_demo_stage = 12;
        s_demo_ticks = 0;
      }
      break;

    case 12:
      if (!s_demo_subjump_done && p->px_x <= 104 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (s_gc->room.room_id == 0x07D) {
        // Act 4: Shuba Gliding Finale right back down across "BELOW THE ROOT"!
        audio_play_song(SONG_VICTORY_FANFARE);
        set_console("To do this you must grow strong in body and spirit. Peace and Joy to you Quester.");
        p->facing = -1;
        p->auto_walk_dir = -1;
        p->is_running = true;
        s_demo_stage = 13;
        s_demo_ticks = 0;
      }
      break;

    case 13:
      // Leap off the row 16 cliff in 0x07D out into open Green-Sky!
      if (p->px_x <= 280 && (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        start_player_jump(true);
        s_demo_stage = 14;
        s_demo_ticks = 0;
      }
      break;

    case 14:
      // Deploy Shuba as soon as falling >= 16px -> glides diagonally down through 0x09D!
      if (p->motion == PSTATE_FALLING && !p->shuba_deployed && p->fall_accum_px >= SHUBA_MIN_FALL_PX) {
        try_deploy_shuba(-1);
      }
      if (s_gc->room.room_id == TITLE_ROOM_ID && p->motion == PSTATE_IDLE) {
        set_console("May you find the hidden secret and save Green-sky.");
        s_demo_stage = 15;
        s_demo_ticks = 0;
      }
      break;

    case 15:
      // Finish Genaa's Windham Classics credit tour:
      // - In Sample Quest mode: loop continuously right back to Neric's full Sample Quest (0x0E4)!
      // - In Demo Intro mode: advance through Herd, Pomma, and Charn character showcases!
      if (s_demo_ticks >= 60) {
        if (s_gc->is_sample_quest) {
          start_sample_quest();
        } else {
          s_demo_stage = 18;
          char bio[96];
          snprintf(bio, sizeof(bio), "%s: %s", world_quester_name(2), world_quester_traits(2));
          demo_start_quester_reel(2, 0x0CA, 30 * 8 + 4, 16 * 8, -1, SONG_MOTIF_6, bio);
          s_gc->player.auto_walk_dir = -1;
          s_gc->player.is_running = true;
        }
      }
      break;

    // ===================== AUTHENTIC 1984 SAMPLE QUEST (BTROOT.EXE Script 0: 0x0E4 -> 0x00E -> 0x09D) =====================
    case 30:
      // Step 0 (Room 0x0E4): Leap left across gap onto (9,14) & TAKE the Vine Rope!
      if (!s_demo_subjump_done && p->px_x <= 176 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (s_demo_subjump_done && p->px_x <= 122 && p->px_x >= 112 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        start_player_jump(true);
      }
      if (p->px_x <= 82 && (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        try_take_nearby(); // Takes Vine Rope at (9,14)!
        s_demo_stage = 31;
        s_demo_ticks = 0;
      }
      break;

    case 31:
      // Pause to show Vine Rope pickup, then head right back across 0x0E4 to the col 27 vine
      if (s_demo_ticks >= 40) {
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = false;
        s_demo_subjump_done = false;
        s_demo_stage = 32;
        s_demo_ticks = 0;
      }
      break;

    case 32:
      if (!s_demo_subjump_done && p->px_x >= 80 && p->px_x <= 92 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (s_demo_subjump_done && p->px_x >= 142 && p->px_x <= 156 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        start_player_jump(true);
      }
      if (p->px_x >= 216 && (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        // Grab col 27 vine and climb DOWN into Room 0x104!
        p->px_x = 220;
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->motion = PSTATE_CLIMBING;
        p->climb_dir = 1;
        p->sprite_frame = 8;
        p->climb_px_accum = 0;
        s_demo_stage = 33;
        s_demo_ticks = 0;
      }
      break;

    case 33:
      // Climb down col 27 vine into Room 0x104 until standing on row 14
      if (s_gc->room.room_id == 0x104 && p->motion != PSTATE_CLIMBING) {
        set_console("SAMPLE QUEST: Gliding down through Green-Sky with the Shuba...");
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = true;
        s_demo_stage = 34;
        s_demo_ticks = 0;
      }
      break;

    case 34:
      // Step 1 (0x104 -> 0x124 -> 0x144 -> 0x164): Leap off east edge & zig-zag Shuba glide down to 0x164!
      if (s_gc->room.room_id == 0x104 && p->px_x >= 292 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        // Step off col 36 cliff into vertical drop -> deploy Shuba gliding left!
        p->auto_walk_dir = 1;
      }
      if (p->motion == PSTATE_FALLING && !p->shuba_deployed && p->fall_accum_px >= SHUBA_MIN_FALL_PX) {
        try_deploy_shuba(-1);
      }
      if (p->shuba_deployed) {
        // Authentic BTROOT.EXE Script 0 zig-zag Shuba steering right onto Room 0x164 island (cols 18..21, x=156..164)!
        if (p->px_x > 164) {
          p->facing = -1;
          p->auto_walk_dir = -1;
        } else if (p->px_x < 156) {
          p->facing = 1;
          p->auto_walk_dir = 1;
        }
      }
      if (s_gc->room.room_id == 0x164 && p->motion == PSTATE_IDLE) {
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = false;
        s_demo_stage = 35;
        s_demo_ticks = 0;
      }
      break;

    case 35:
      // Step 1->2 (Room 0x164): Reach col 21 edge, USE Vine Rope to bridge cols 22..28, then CRAWL across!
      if (p->px_x >= 168) {
        p->auto_walk_dir = 0;
        p->facing = 1;
        for (uint8_t i = 0; i < s_gc->stats.inventory_count; i++) {
          if (s_gc->stats.inventory[i] == ITEM_VINE_ROPE) {
            use_inventory_item(i);
            break;
          }
        }
        s_demo_stage = 36;
        s_demo_ticks = 0;
      }
      break;

    case 36:
      // Crouch & CRAWL across the Vine Rope bridge (exact Script 0 Step 2: DN*1..RT*10!)
      if (s_demo_ticks == 35) {
        p->motion = PSTATE_CROUCHING;
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = false;
      }
      if (s_demo_ticks > 35 && p->px_x >= 244) {
        // Cleared the Vine Rope! Stand up & sprint east across 0x165 -> 0x166
        p->motion = PSTATE_WALKING;
        p->auto_walk_dir = 1;
        p->is_running = true;
        s_demo_stage = 37;
        s_demo_ticks = 0;
      }
      break;

    case 37:
      // Cross 0x165 into 0x166 and enter the nid doorway at col 6 (Int 0x00A)!
      if (s_gc->room.room_id == 0x166 && p->px_x >= 48) {
        p->px_x = 52;
        p->auto_walk_dir = 0;
        p->is_running = false;
        try_enter_door(); // Enters Int 0x00A!
        s_demo_stage = 38;
        s_demo_ticks = 0;
      }
      break;

    case 38:
      // Inside Int 0x00A: Walk left toward inhabitant, SPEAK, then PENSE, then TAKE Roast Lapan!
      if (s_demo_ticks == 1) {
        p->facing = -1;
        p->auto_walk_dir = -1;
        p->is_running = false;
      }
      if (p->px_x <= 180 && p->auto_walk_dir != 0) {
        p->auto_walk_dir = 0;
        speak_with_npc(false); // Real 1984 SPEAK!
        s_demo_stage = 39;
        s_demo_ticks = 0;
      }
      break;

    case 39:
      if (s_demo_ticks == 75) {
        speak_with_npc(true); // Real 1984 PENSE + random motif!
      }
      if (s_demo_ticks >= 150) {
        p->facing = -1;
        p->auto_walk_dir = -1;
        p->is_running = false;
        s_demo_stage = 40;
        s_demo_ticks = 0;
      }
      break;

    case 40:
      // Walk left to Roast Lapan@(11,12), TAKE it, then exit back onto Room 0x166!
      if (p->px_x <= 96 && p->auto_walk_dir < 0) {
        p->auto_walk_dir = 0;
        try_take_nearby(); // Takes Roast Lapan!
        s_demo_stage = 41;
        s_demo_ticks = 0;
      }
      break;

    case 41:
      if (s_demo_ticks >= 40 && p->px_x < 224 &&
          p->motion == PSTATE_IDLE && p->auto_walk_dir == 0) {
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = true;
      }
      if (s_demo_ticks > 40 && p->px_x >= 224) {
        p->px_x = 228;
        p->auto_walk_dir = 0;
        p->is_running = false;
        try_enter_door(); // Exits back to Room 0x166!
        s_demo_stage = 42;
        s_demo_ticks = 0;
      }
      break;

    case 42:
      // Sprint east from 0x166 into 0x167 & climb 2 FULL ROOMS UP (0x167 -> 0x147 -> 0x127)!
      if (s_demo_ticks == 1) {
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = true;
      }
      if (s_gc->room.room_id == 0x167 && p->px_x >= 224) {
        p->px_x = 228;
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->motion = PSTATE_CLIMBING;
        p->climb_dir = -1;
        p->sprite_frame = 8;
        p->climb_px_accum = 0;
        s_demo_stage = 43;
        s_demo_ticks = 0;
      }
      break;

    case 43:
      // Top out in Room 0x127 (row 14), then run east into Room 0x128 for Wissenberries!
      if (s_gc->room.room_id == 0x127 && p->motion != PSTATE_CLIMBING) {
        p->facing = 1;
        p->auto_walk_dir = 1;
        p->is_running = false;
        s_demo_stage = 44;
        s_demo_ticks = 0;
      }
      break;

    case 44:
      // In Room 0x128: reach Wissenberries@(7,14), EXAMINE, TAKE, & EAT Roast Lapan!
      if (s_gc->room.room_id == 0x128 && p->px_x >= 18 && p->px_x <= 28 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        start_player_jump(true);
      }
      if (s_gc->room.room_id == 0x128 && p->px_x >= 56 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        set_console("EXAMINE: It looks like Wissenberries.");
        s_demo_stage = 45;
        s_demo_ticks = 0;
      }
      break;

    case 45:
      if (s_demo_ticks == 40) {
        try_take_nearby(); // Takes Wissenberries!
      }
      if (s_demo_ticks == 85) {
        // EAT Roast Lapan!
        for (uint8_t i = 0; i < s_gc->stats.inventory_count; i++) {
          if (s_gc->stats.inventory[i] == ITEM_ROAST_LAPAN) {
            use_inventory_item(i);
            break;
          }
        }
      }
      if (s_demo_ticks >= 135) {
        // Return west into Room 0x127 & climb up to 0x0C7!
        p->facing = -1;
        p->auto_walk_dir = -1;
        p->is_running = false;
        s_demo_subjump_done = false;
        s_demo_stage = 46;
        s_demo_ticks = 0;
      }
      break;

    case 46:
      if (s_gc->room.room_id == 0x128 && !s_demo_subjump_done && p->px_x <= 56 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (s_gc->room.room_id == 0x127 && p->px_x <= 278) {
        // Grab col 34 vine & climb UP through 0x107 into 0x0E7!
        p->px_x = 276;
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->motion = PSTATE_CLIMBING;
        p->climb_dir = -1;
        p->sprite_frame = 8;
        p->climb_px_accum = 0;
        s_demo_stage = 47;
        s_demo_ticks = 0;
      }
      break;

    case 47:
      // In Room 0x0E7 (row 17): leap 1-tile col 32 gap -> col 30 vine -> row 9 -> col 23 vine -> Room 0x0C7!
      if (s_gc->room.room_id == 0x0E7 && p->motion != PSTATE_CLIMBING) {
        if (p->px_y > 100) {
          if (p->px_x > 246) {
            p->facing = -1;
            p->auto_walk_dir = -1;
            if (p->px_x >= 260 && p->px_x <= 272 &&
                (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
              start_player_jump(true);
            }
          } else {
            p->px_x = 244;
            p->auto_walk_dir = 0;
            p->is_running = false;
            p->motion = PSTATE_CLIMBING;
            p->climb_dir = -1;
            p->sprite_frame = 8;
            p->climb_px_accum = 0;
          }
        } else {
          if (p->px_x > 190) {
            p->facing = -1;
            p->auto_walk_dir = -1;
            p->is_running = false;
          } else {
            p->px_x = 188;
            p->auto_walk_dir = 0;
            p->is_running = false;
            p->motion = PSTATE_CLIMBING;
            p->climb_dir = -1;
            p->sprite_frame = 8;
            p->climb_px_accum = 0;
          }
        }
      }
      if (s_gc->room.room_id == 0x0C7 && p->motion != PSTATE_CLIMBING) {
        p->facing = -1;
        p->auto_walk_dir = -1;
        p->is_running = false;
        s_demo_stage = 48;
        s_demo_ticks = 0;
      }
      break;

    case 48:
      // Enter Int 0x00E from Room 0x0C7 doorway (col 21)!
      if (s_gc->room.room_id == 0x0C7 && p->px_x <= 174) {
        p->px_x = 172;
        p->auto_walk_dir = 0;
        try_enter_door(); // Enters Int 0x00E!
        s_demo_stage = 49;
        s_demo_ticks = 0;
      }
      break;

    case 49:
      // Inside Int 0x00E: SPEAK, PENSE, DROP item, climb loft ladder & REST in the nid!
      if (s_demo_ticks == 1) {
        p->facing = -1;
        p->auto_walk_dir = -1;
      }
      if (s_demo_ticks > 1 && s_demo_ticks < 60 && p->px_x <= 148 && p->auto_walk_dir != 0) {
        p->auto_walk_dir = 0;
        speak_with_npc(false);
      }
      if (s_demo_ticks == 75) {
        speak_with_npc(true);
      }
      if (s_demo_ticks == 145) {
        // Drop Wissenberries on the ground
        for (uint8_t i = 0; i < s_gc->stats.inventory_count; i++) {
          if (s_gc->stats.inventory[i] == ITEM_WISSENBERRY) {
            world_drop_inventory_item(s_gc, i);
            set_console("Dropped Wissenberries on the ground.");
            break;
          }
        }
      }
      if (s_demo_ticks == 180) {
        // Walk right to loft ladder (col 25) & climb up to the nid!
        p->facing = 1;
        p->auto_walk_dir = 1;
      }
      if (s_demo_ticks > 180 && p->motion != PSTATE_CLIMBING && p->px_y > 100 && p->px_x >= 200) {
        p->px_x = 204;
        p->auto_walk_dir = 0;
        p->motion = PSTATE_CLIMBING;
        p->climb_dir = -1;
        p->sprite_frame = 8;
        p->climb_px_accum = 0;
      }
      if (s_demo_ticks > 180 && p->motion != PSTATE_CLIMBING && p->px_y <= 90) {
        if (p->px_x > 136) {
          p->facing = -1;
          p->auto_walk_dir = -1;
          if (p->px_x >= 176 && p->px_x <= 186 &&
              (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
            start_player_jump(true);
          }
        } else if (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE) {
          // Rest peacefully in the nid (exact Script 0 Step 12->13 REST)!
          p->auto_walk_dir = 0;
          p->is_running = false;
          p->sprite_frame = 23;
          set_console("RESTING in nid: Recovering Rest, Spirit & Stamina...");
          s_demo_stage = 50;
          s_demo_ticks = 0;
        }
      }
      break;

    case 50:
      // Wake up from nid & transition straight into Windham Classics Title Tour (0x09D), just like Script 0's ROOM(0x9D)!
      if (s_demo_ticks >= 75) {
        bool was_sample = s_gc->is_sample_quest;
        start_demo_intro();
        s_gc->is_sample_quest = was_sample; // Keep looping Sample Quest <-> Title Tour continuously!
      }
      break;

    // ===================== REEL 2: HERD (Room 0x0CA) =====================
    case 18:
      // Run left across Herd's home bough and bound up the terraced branches (row 16 -> 15 -> 14)
      if (!s_demo_subjump_done && p->px_x <= 136 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (s_demo_subjump_done && p->px_x <= 94 && p->px_x >= 82 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        start_player_jump(true);
      }
      if (p->px_x <= 56 && (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->facing = 1;
        s_demo_stage = 19;
        s_demo_ticks = 0;
      }
      break;

    case 19:
      if (s_demo_ticks >= 45) {
        // Launch Reel 3: POMMA (Kindar Spirit-Gifted Home Tree — Room 0x0C1)
        s_demo_stage = 20;
        char bio[96];
        snprintf(bio, sizeof(bio), "%s: %s", world_quester_name(3), world_quester_traits(3));
        demo_start_quester_reel(3, 0x0C1, 15 * 8 + 4, 17 * 8, 1, SONG_MOTIF_3, bio);
        s_gc->player.auto_walk_dir = 1;
        s_gc->player.is_running = false;
      }
      break;

    // ===================== REEL 3: POMMA (Room 0x0C1) =====================
    case 20:
      // Walk & leap right across the col 29 canopy gap in Pomma's home tree
      if (!s_demo_subjump_done && p->px_x >= 216 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (p->px_x >= 282 && (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->facing = -1;
        s_demo_stage = 21;
        s_demo_ticks = 0;
      }
      break;

    case 21:
      if (s_demo_ticks >= 35) {
        p->auto_walk_dir = -1;
        p->is_running = true;
        s_demo_subjump_done = false;
        s_demo_stage = 22;
        s_demo_ticks = 0;
      }
      break;

    case 22:
      // Leap back left across col 29 and sprint across Pomma's bough
      if (!s_demo_subjump_done && p->px_x <= 252 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (p->px_x <= 64 && (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        s_demo_stage = 23;
        s_demo_ticks = 0;
      }
      break;

    case 23:
      if (s_demo_ticks >= 35) {
        // Launch Reel 4: CHARN (Erdling Boy-Child High Bough — Room 0x0B2)
        s_demo_stage = 24;
        char bio[96];
        snprintf(bio, sizeof(bio), "%s: %s", world_quester_name(4), world_quester_traits(4));
        demo_start_quester_reel(4, 0x0B2, 30 * 8 + 4, 9 * 8, -1, SONG_SOUND_TEST, bio);
        s_gc->player.auto_walk_dir = -1;
        s_gc->player.is_running = false;
      }
      break;

    // ===================== REEL 4: CHARN (Room 0x0B2) =====================
    case 24:
      // Walk & leap left up the sweeping high canopy boughs (row 9 -> 8 -> 7)
      if (!s_demo_subjump_done && p->px_x <= 136 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        s_demo_subjump_done = true;
        start_player_jump(true);
      }
      if (s_demo_subjump_done && p->px_x <= 72 &&
          (p->motion == PSTATE_WALKING || p->motion == PSTATE_IDLE)) {
        p->auto_walk_dir = 0;
        p->is_running = false;
        p->facing = 1;
        s_demo_stage = 25;
        s_demo_ticks = 0;
      }
      break;

    case 25:
      // Hold heroically on Charn's high overlook, then loop seamlessly back to Genaa / Title!
      if (s_demo_ticks >= 55) {
        start_demo_intro();
      }
      break;
  }
}

static void game_loop_handler(void *data) {
  s_game_timer = NULL;
  if (window_stack_get_top_window() == s_window) {
    if (s_gc->mode == MODE_TITLE) {
      static int8_t s_title_dir = 1;
      static uint8_t s_title_tick = 0;
      if ((++s_title_tick & 1) == 0) {
        s_gc->cam_x += s_title_dir;
        if (s_gc->cam_x >= MAX_CAM_X) { s_gc->cam_x = MAX_CAM_X; s_title_dir = -1; }
        else if (s_gc->cam_x <= 0) { s_gc->cam_x = 0; s_title_dir = 1; }
      }
    } else if (s_gc->mode == MODE_DEMO) {
      update_demo();
      update_player();
      if (s_demo_stage == 50) {
        s_gc->player.sprite_frame = 23; // Sleeping pose inside nid!
      }
      update_npc();
      update_camera();
      keep_backlight_awake();
    } else {
      advance_world_clock();
      update_player();
      update_npc();
      update_camera();

      // Keep backlight on while character is actively moving/climbing/gliding/falling;
      // gently release back to auto-off after 15s idle (or while Resting) to save battery!
      PlayerState *p = &s_gc->player;
      bool active_motion = (s_gc->mode == MODE_PLAYING &&
                            (p->motion != PSTATE_IDLE || p->auto_walk_dir != 0 || p->climb_dir != 0));
      if (active_motion) {
        keep_backlight_awake();
      } else if (s_gc->mode == MODE_RESTING) {
        release_backlight();
      } else if (s_backlight_held) {
        if (++s_idle_backlight_ticks >= BACKLIGHT_IDLE_TICKS) {
          release_backlight();
        }
      }
    }
    layer_mark_dirty(s_canvas_layer);
  } else {
    s_cam_hold_dir = 0;
    s_cam_hold_ticks = 0;
  }
  s_game_timer = app_timer_register(FRAME_INTERVAL_MS, game_loop_handler, NULL);
}

static void canvas_update_proc(Layer *layer, GContext *ctx) {
  renderer_draw_frame(s_gc, ctx);
}

static void main_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  s_gc = calloc(1, sizeof(GameContext));
  s_gc->smooth_scroll = save_system_get_smooth_scroll();
  world_data_init(s_gc, 0);

  s_canvas_layer = layer_create(bounds);
  layer_set_update_proc(s_canvas_layer, canvas_update_proc);
  layer_add_child(root, s_canvas_layer);

#if defined(PBL_ROUND)
  s_console_layer = text_layer_create(GRect(0, CONSOLE_Y + 1, SCREEN_W, CONSOLE_H - 2));
#else
  s_console_layer = text_layer_create(GRect(4, CONSOLE_Y + 2, SCREEN_W - 8, CONSOLE_H - 4));
#endif
  text_layer_set_background_color(s_console_layer, GColorClear);
  text_layer_set_text_color(s_console_layer, GColorWhite);
  text_layer_set_font(s_console_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD));
  text_layer_set_text_alignment(s_console_layer, GTextAlignmentCenter);
  layer_add_child(root, text_layer_get_layer(s_console_layer));
#if defined(PBL_ROUND)
  // Must be called AFTER layer_add_child() so PebbleOS computes circular chord insets properly!
  text_layer_enable_screen_text_flow_and_paging(s_console_layer, 10);
#endif

  audio_init();
  if (save_system_get_demo_intro()) {
    start_demo_intro();
  } else {
    show_title_screen();
  }
  keep_backlight_awake();

  if (touch_service_is_enabled()) {
    touch_service_subscribe(touch_handler, window);
    s_touch_subscribed = true;
  }

  s_game_timer = app_timer_register(FRAME_INTERVAL_MS, game_loop_handler, NULL);
}

static void main_window_unload(Window *window) {
  audio_deinit();
  release_backlight();
  cancel_long_press();
  cancel_pending_walk();
  if (s_game_timer) {
    app_timer_cancel(s_game_timer);
    s_game_timer = NULL;
  }
  if (s_has_active_quest && s_gc) {
    save_system_save_slot(SAVE_SLOT_SNAPSHOT, s_gc);
  }
  if (s_touch_subscribed) {
    touch_service_unsubscribe();
    s_touch_subscribed = false;
  }
  text_layer_destroy(s_console_layer);
  s_console_layer = NULL;
  layer_destroy(s_canvas_layer);
  s_canvas_layer = NULL;
  free(s_gc);
  s_gc = NULL;
}

static void init(void) {
  srand((unsigned)time(NULL));
  s_window = window_create();
  window_set_click_config_provider(s_window, click_config_provider);
  window_set_window_handlers(s_window, (WindowHandlers) {
    .load = main_window_load,
    .unload = main_window_unload,
  });
  window_stack_push(s_window, true);
}

static void deinit(void) {
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
