#include "menu_overlay.h"
#include "world_data.h"
#include "save_system.h"
#include "audio.h"
#include <stdio.h>

#define HDR_H              22
#define ROW_H              48
#define MENU_PAD_Y         PBL_IF_ROUND_ELSE(28, 0)
#define DRAG_THRESH_PX     6
#define MENU_LONG_PRESS_MS 500
#define MOMENTUM_TICK_MS   20    // 50 FPS silky-smooth inertial scrolling
#define VEL_SCALE          16    // 1/16 px per frame fixed-point velocity
#define MAX_VEL_Q          (56 * VEL_SCALE)
#define MIN_LAUNCH_VEL_Q   20
#define STOP_VEL_Q         10
#define COAST_FRICTION_NUM 91
#define COAST_FRICTION_DEN 100

// ===================== FLAT LIST MODEL FOR CLEAN TOUCH SCROLLING =====================

typedef enum {
  ENTRY_HEADER = 0,
  ENTRY_ROW,
} EntryKind;

typedef enum {
  OVERLAY_RPG = 0,
  OVERLAY_QUESTER,
  OVERLAY_DEBUG,
  OVERLAY_SAVE_WRITE,
  OVERLAY_SAVE_LOAD,
  OVERLAY_TITLE_LOAD,
  OVERLAY_ITEM_PICK,
} OverlayKind;

typedef enum {
  PICK_OFFER = 0,
  PICK_SELL,
  PICK_USE,
  PICK_EAT,
  PICK_DROP,
} ItemPickMode;

enum {
  DBG_TOGGLE_NOCLIP   = 0xF0,
  DBG_FULL_STATS      = 0xF1,
  DBG_CLEAR_INV       = 0xF2,
  DBG_NEXT_SONG       = 0xF3,
  DBG_CLOSE           = 0xF4,
  DBG_NEXT_TIME       = 0xF5,
  DBG_TOGGLE_GOD      = 0xF6,
  DBG_TOGGLE_SENTRIES = 0xF7,
  DBG_TOGGLE_AIR_GRAB = 0xF8,
  DBG_SKILL_BASE      = 0xE0, // 0xE0..0xE5 -> Individual spirit skill toggles
  DBG_TIME_BASE       = 0xD0, // 0xD0..0xD7 -> Direct time-of-day selection (0..7)
};

static uint8_t s_jukebox_song = 0;
static ItemPickMode s_pick_mode = PICK_USE;

enum {
  SAVE_CMD_CLOSE   = 0xFE,
  TITLE_CMD_SOUND  = 0xFD,
  TITLE_CMD_DEMO   = 0xFC,
  TITLE_CMD_SCROLL = 0xF8,
  TITLE_CMD_NOOP   = 0xF7,
};

typedef struct {
  EntryKind kind;
  RpgMenuAction action;
  uint8_t param;
  bool can_drop;
  char title[32];
  char sub[96];
} MenuEntry;

#define MAX_MENU_ENTRIES 48

static Window *s_win;
static Layer *s_layer;
static OverlayKind s_kind;
static GameContext *s_gc;
static RpgMenuActionCb s_rpg_cb;
static QuesterPickedCb s_q_cb;
static TitleSlotPickedCb s_title_cb;

static MenuEntry s_entries[MAX_MENU_ENTRIES];
static int16_t s_entry_y[MAX_MENU_ENTRIES];
static int16_t s_entry_h[MAX_MENU_ENTRIES];
static int s_entry_count;
static int16_t s_content_h;
static int16_t s_scroll_y;

// Selection is hidden (-1) until user taps a row or uses UP/DOWN buttons
static int s_highlight_idx = -1;
static int s_quester_prev_hi = -1;

// Horizontal marquee state for long subtitle stats (e.g., Choose Your Quester)
#define MARQUEE_TICK_MS    45
#define MARQUEE_STEP_PX    2
#define MARQUEE_START_WAIT 18
#define MARQUEE_END_WAIT   26
static AppTimer *s_marquee_timer;
static int16_t s_marquee_px;
static int16_t s_marquee_max_px;
static int16_t s_marquee_sub_max_px;
static int16_t s_marquee_trait_max_px;
static uint8_t s_marquee_wait;

// Touch & momentum scroll tracking
static bool s_touch_active;
static int16_t s_down_x;
static int16_t s_down_y;
static int16_t s_last_y;
static bool s_dragged;
static bool s_long_fired;
static bool s_stopped_coast;
static AppTimer *s_long_timer;
static AppTimer *s_momentum_timer;
static int32_t s_scroll_vel_q;
static int32_t s_scroll_sub_q;
static int32_t s_track_vel_q;
static uint32_t s_last_move_ms;

static uint32_t menu_now_ms(void) {
  time_t sec;
  uint16_t ms;
  time_ms(&sec, &ms);
  return (uint32_t)(sec * 1000u + ms);
}

static void cancel_long_timer(void) {
  if (s_long_timer) {
    app_timer_cancel(s_long_timer);
    s_long_timer = NULL;
  }
}

static void stop_momentum(void) {
  if (s_momentum_timer) {
    app_timer_cancel(s_momentum_timer);
    s_momentum_timer = NULL;
  }
  s_scroll_vel_q = 0;
  s_scroll_sub_q = 0;
}

static void stop_marquee(void) {
  if (s_marquee_timer) {
    app_timer_cancel(s_marquee_timer);
    s_marquee_timer = NULL;
  }
  s_marquee_px = 0;
  s_marquee_max_px = 0;
  s_marquee_sub_max_px = 0;
  s_marquee_trait_max_px = 0;
  s_marquee_wait = 0;
}

static void marquee_timer_cb(void *data) {
  s_marquee_timer = NULL;
  if (!s_win || window_stack_get_top_window() != s_win ||
      s_kind != OVERLAY_QUESTER || s_highlight_idx < 0 || s_marquee_max_px <= 0) {
    return;
  }
  if (s_marquee_wait > 0) {
    s_marquee_wait--;
    if (s_marquee_wait == 0 && s_marquee_px >= s_marquee_max_px) {
      s_marquee_px = 0;
      s_marquee_wait = MARQUEE_START_WAIT;
      if (s_layer) layer_mark_dirty(s_layer);
    }
  } else {
    s_marquee_px = (int16_t)(s_marquee_px + MARQUEE_STEP_PX);
    if (s_marquee_px >= s_marquee_max_px) {
      s_marquee_px = s_marquee_max_px;
      s_marquee_wait = MARQUEE_END_WAIT;
    }
    if (s_layer) layer_mark_dirty(s_layer);
  }
  s_marquee_timer = app_timer_register(MARQUEE_TICK_MS, marquee_timer_cb, NULL);
}

static void start_marquee_for_highlight(void) {
  stop_marquee();
  if (s_kind != OVERLAY_QUESTER || s_highlight_idx < 0 || s_highlight_idx >= s_entry_count) {
    return;
  }
  const MenuEntry *e = &s_entries[s_highlight_idx];
  if (e->kind != ENTRY_ROW) return;

  GFont f_title = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  GFont f_trait = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
  GFont f_sub = fonts_get_system_font(FONT_KEY_GOTHIC_18);
  int pad_x = PBL_IF_ROUND_ELSE(28, 8);
  int avail_w = SCREEN_W - pad_x * 2;

  if (e->sub[0]) {
    GSize sz = graphics_text_layout_get_content_size(
        e->sub, f_sub, GRect(0, 0, 1200, 24), GTextOverflowModeFill, GTextAlignmentLeft);
    if (sz.w > avail_w) {
      s_marquee_sub_max_px = (int16_t)(sz.w - avail_w + 10);
    }
  }

  const char *traits = world_quester_traits(e->param);
  if (traits && traits[0]) {
    GSize name_sz = graphics_text_layout_get_content_size(
        e->title, f_title, GRect(0, 0, 160, 28), GTextOverflowModeFill, GTextAlignmentLeft);
    int trait_avail = avail_w - (name_sz.w + 6);
    GSize tr_sz = graphics_text_layout_get_content_size(
        traits, f_trait, GRect(0, 0, 1200, 20), GTextOverflowModeFill, GTextAlignmentLeft);
    if (trait_avail > 16 && tr_sz.w > trait_avail) {
      s_marquee_trait_max_px = (int16_t)(tr_sz.w - trait_avail + 10);
    }
  }

  s_marquee_max_px = (s_marquee_sub_max_px > s_marquee_trait_max_px)
                     ? s_marquee_sub_max_px : s_marquee_trait_max_px;
  if (s_marquee_max_px > 0) {
    s_marquee_px = 0;
    s_marquee_wait = MARQUEE_START_WAIT;
    s_marquee_timer = app_timer_register(MARQUEE_TICK_MS, marquee_timer_cb, NULL);
  }
}

static void add_header(const char *text) {
  if (s_entry_count >= MAX_MENU_ENTRIES) return;
  MenuEntry *e = &s_entries[s_entry_count];
  e->kind = ENTRY_HEADER;
  e->action = RPG_ACT_RESUME;
  e->param = 0;
  e->can_drop = false;
  snprintf(e->title, sizeof(e->title), "%s", text);
  e->sub[0] = '\0';
  s_entry_y[s_entry_count] = s_content_h;
  s_entry_h[s_entry_count] = HDR_H;
  s_content_h = (int16_t)(s_content_h + HDR_H);
  s_entry_count++;
}

static void add_row(const char *title, const char *sub, RpgMenuAction act,
                    uint8_t param, bool can_drop) {
  if (s_entry_count >= MAX_MENU_ENTRIES) return;
  MenuEntry *e = &s_entries[s_entry_count];
  e->kind = ENTRY_ROW;
  e->action = act;
  e->param = param;
  e->can_drop = can_drop;
  snprintf(e->title, sizeof(e->title), "%s", title);
  snprintf(e->sub, sizeof(e->sub), "%s", sub ? sub : "");
  s_entry_y[s_entry_count] = s_content_h;
  s_entry_h[s_entry_count] = ROW_H;
  s_content_h = (int16_t)(s_content_h + ROW_H);
  s_entry_count++;
}

static const char *item_action_hint(uint8_t item_type) {
  switch (item_type) {
    case ITEM_ROAST_LAPAN:
    case ITEM_PAN_BREAD:
    case ITEM_FRUITS_NUTS: return "Tap: Eat | Hold: Drop";
    case ITEM_WISSENBERRY: return "Tap: Offer/Eat (Dizzy!)";
    case ITEM_ELIXER:      return "Tap: Drink (+5 Stam/F/R)";
    case ITEM_HONEYLAMP:   return "Tap: Light (8 rooms)";
    case ITEM_SPIRIT_LAMP: return "Shines forever below root";
    case ITEM_SHUBA:       return "Press SEL while falling";
    case ITEM_VINE_ROPE:   return "Tap: Throw bridge (crawl!)";
    case ITEM_TRENCHER:    return "Tap: Cut brambles ahead";
    case ITEM_TEMPLE_KEY:  return "Tap: Unlock Temple gates";
    case ITEM_FALLA_KEY:   return "Tap: Unlock Forgotten gates";
    case ITEM_TOKEN:       return "Tap: Offer | Hold: Drop";
    case ITEM_SPIRIT_BELL: return "Rings near hidden doors";
    case ITEM_WAND_BEFAL:  return "Tap: Cut brambles (unbreakable)";
    default:               return "Tap: Use | Hold: Drop";
  }
}

static bool item_is_edible(uint8_t item_type) {
  return (item_type == ITEM_ROAST_LAPAN || item_type == ITEM_PAN_BREAD ||
          item_type == ITEM_FRUITS_NUTS || item_type == ITEM_WISSENBERRY ||
          item_type == ITEM_ELIXER);
}

// Exact BTROOT.EXE 0x3FB8 sellable item table (Honeylamp, food, Shuba, Trencher, Berries, Vine Rope)
static bool item_is_sellable(uint8_t item_type) {
  switch (item_type) {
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

static void build_rpg_entries(void) {
  s_entry_count = 0;
  s_content_h = 0;
  const RpgStats *st = &s_gc->stats;
  bool has_merchant = (s_gc->room.lock_flag == 0x80);
  char buf1[36], buf2[44];

  add_header("ACTIONS");
  add_row("Resume Quest", "Unpause & return to Green-Sky", RPG_ACT_RESUME, 0, false);
  add_row("Speak", s_gc->room.npc.active ? "Talk to inhabitant" : "No one nearby", RPG_ACT_SPEAK, 0, false);
  add_row("Offer", s_gc->room.npc.active ? "Offer carried item to NPC" : "No one nearby", RPG_ACT_OFFER_PICK, 0, false);
  add_row("Take", s_gc->room.shop_paid ? "Take purchased item!" : "Pick up nearby object", RPG_ACT_TAKE, 0, false);
  add_row("Buy", has_merchant ? "Pay 1 Token to merchant" : "No merchant here", RPG_ACT_BUY, 0, false);
  add_row("Sell", has_merchant ? "Sell food or tool for Token" : "No merchant here", RPG_ACT_SELL_PICK, 0, false);
  add_row("Use", "Use carried tool or lamp", RPG_ACT_USE_PICK, 0, false);
  add_row("Eat", "Eat carried food or berries", RPG_ACT_EAT_PICK, 0, false);
  add_row("Drop", "Drop an item on the ground", RPG_ACT_DROP_PICK, 0, false);
  add_row("Examine", "Inspect room, NPCs & items", RPG_ACT_EXAMINE, 0, false);
  add_row("Enter Doorway", "Step through doorway", RPG_ACT_DOOR, 0, false);
  add_row("Rest", "Sleep in your nid or offered nid", RPG_ACT_REST, 0, false);
  add_row("Renew", "Return to Home Nid (costs 1 day)", RPG_ACT_RENEW, 0, false);

  snprintf(buf1, sizeof(buf1), "SPIRIT (%u/%u)", (unsigned)st->spirit, (unsigned)st->spirit_max);
  add_header(buf1);
  if ((st->spirit_skills & SKILL_ALL_MASK) == 0) {
    add_row("(No Spirit Skills)", "Raise Spirit Limit to 5+", RPG_ACT_RESUME, 0, false);
  } else {
    if (st->spirit_skills & (SKILL_PENSE_EMOTION | SKILL_PENSE_MESSAGE)) {
      add_row("Pense (1 Sp)",
              (st->spirit_skills & SKILL_PENSE_MESSAGE) ? "Read NPC emotion & message" : "Read NPC emotion only",
              RPG_ACT_PENSE, 0, false);
    }
    if (st->spirit_skills & SKILL_HEAL) {
      add_row("Heal (5 Sp)", "Restore Food, Rest & Stamina", RPG_ACT_HEAL, 0, false);
    }
    if (st->spirit_skills & SKILL_GRUNSPREKE) {
      add_row("Grunspreke (2 Sp)", "Grow living tree limb ahead", RPG_ACT_GRUNSPREKE, 0, false);
    }
    if (st->spirit_skills & SKILL_KINIPORT_TOOLS) {
      add_row("Kiniport Tools (5 Sp)", "Pull room item to hands", RPG_ACT_KINIPORT, 0, false);
    }
    if (st->spirit_skills & SKILL_KINIPORT_BODY) {
      add_row("Kiniport Body (10 Sp)", "Aim crosshair & teleport body", RPG_ACT_KINIPORT_BODY, 0, false);
    }
  }

  snprintf(buf1, sizeof(buf1), "INVENTORY (%u/%u) Hold:Drop",
           (unsigned)st->inventory_count, (unsigned)INVENTORY_MAX);
  add_header(buf1);
  if (st->inventory_count == 0) {
    add_row("(Empty)", "Find items across Green-Sky", RPG_ACT_RESUME, 0, false);
  } else {
    for (uint8_t i = 0; i < st->inventory_count; i++) {
      uint8_t itype = st->inventory[i];
      add_row(world_item_name(itype), item_action_hint(itype), RPG_ACT_USE_ITEM, i, true);
    }
  }

  add_header("QUEST & STATUS (v0.9b)");
  snprintf(buf1, sizeof(buf1), "%s - Day %u/50",
           world_quester_name(st->quester_id), (unsigned)st->current_day);
  snprintf(buf2, sizeof(buf2), "%s | Rm #%u",
           world_time_period_name(st->time_period), (unsigned)s_gc->room.room_id);
  add_row(buf1, buf2, RPG_ACT_RESUME, 0, false);
  add_row("Save Quest", "Save to Manual Slots 1-5", RPG_ACT_SAVE_MENU, 0, false);
  add_row("Load Quest", "Load Snapshot or Slots 1-5", RPG_ACT_LOAD_MENU, 0, false);

  snprintf(buf2, sizeof(buf2), "F:%u/%u R:%u/%u S:%u/%u",
           (unsigned)st->food, (unsigned)st->food_max,
           (unsigned)st->rest, (unsigned)st->rest_max,
           (unsigned)st->stamina, (unsigned)st->stamina_max);
  add_row("New Quest", buf2, RPG_ACT_NEW_QUEST, 0, false);
  add_row("Sample Quest", "Watch questers explore Green-Sky", RPG_ACT_SAMPLE_QUEST, 0, false);
  if (audio_is_supported()) {
    SourcePlatform src = world_source_platform();
    const char *snd_on = (src == SOURCE_C64) ? "Sound: ON (SID)" :
                         (src == SOURCE_APPLE2) ? "Sound: ON (SFX)" :
                         "Sound: ON (PCjr)";
    const char *snd_sub = (src == SOURCE_C64) ? "Multi-voice C64 SID music & SFX" :
                          (src == SOURCE_APPLE2) ? "Sound effects active (Apple II)" :
                          "Multi-voice PCjr music & SFX";
    add_row(audio_is_enabled() ? snd_on : "Sound: OFF",
            audio_is_enabled() ? snd_sub : "Muted (tap to enable audio)",
            RPG_ACT_TOGGLE_SOUND, 0, false);
  }
  {
    bool demo_on = save_system_get_demo_intro();
    add_row(demo_on ? "Demo Intro: ON" : "Demo Intro: OFF",
            demo_on ? "1984 intro demo plays on launch" : "Skip straight to title screen",
            RPG_ACT_TOGGLE_DEMO, 0, false);
  }
  {
    bool smooth_on = save_system_get_smooth_scroll();
    add_row(smooth_on ? "Scroll: Smooth" : "Scroll: Classic",
            smooth_on ? "Seamless 2D scrolling across rooms" : "Classic flip-screen room transitions",
            RPG_ACT_TOGGLE_SCROLL, 0, false);
  }
  snprintf(buf1, sizeof(buf1), "Source: %s", world_source_platform_name());
  add_row(buf1, "1984 repacked assets (v0.9b)", RPG_ACT_RESUME, 0, false);
  add_row("Debug Tools",
          s_gc->debug_god_mode ? "God Mode: ON" :
          (s_gc->debug_noclip ? "No-Clip: ON | Give Items" : "God Mode, Sentries, Items"),
          RPG_ACT_DEBUG_MENU, 0, false);
  add_row("Quit (Save Snapshot)", "Auto-saves Exit Snapshot & exits", RPG_ACT_QUIT, 0, false);
}

static void build_item_pick_entries(void) {
  s_entry_count = 0;
  s_content_h = 0;
  const RpgStats *st = &s_gc->stats;

  const char *hdr = "USE WHAT?";
  RpgMenuAction act = RPG_ACT_USE_ITEM;
  if (s_pick_mode == PICK_OFFER) { hdr = "OFFER WHAT?"; act = RPG_ACT_OFFER_ITEM; }
  else if (s_pick_mode == PICK_SELL) { hdr = "WHAT WILL YOU SELL?"; act = RPG_ACT_SELL_ITEM; }
  else if (s_pick_mode == PICK_EAT) { hdr = "WHAT WILL YOU EAT?"; act = RPG_ACT_USE_ITEM; }
  else if (s_pick_mode == PICK_DROP) { hdr = "WHAT WILL YOU DROP?"; act = RPG_ACT_DROP_ITEM; }

  add_header(hdr);
  int shown = 0;
  for (uint8_t i = 0; i < st->inventory_count; i++) {
    uint8_t itype = st->inventory[i];
    if (s_pick_mode == PICK_EAT && !item_is_edible(itype)) continue;
    if (s_pick_mode == PICK_USE && item_is_edible(itype)) continue;
    const char *sub = item_action_hint(itype);
    if (s_pick_mode == PICK_OFFER) sub = "Tap to offer to inhabitant";
    else if (s_pick_mode == PICK_SELL) sub = item_is_sellable(itype) ? "Sell for 1 Token" : "Merchant won't buy this";
    else if (s_pick_mode == PICK_DROP) sub = "Tap to drop on ground";
    add_row(world_item_name(itype), sub, act, i, false);
    shown++;
  }
  if (shown == 0) {
    add_row("(Nothing carried)", "No matching items in inventory", RPG_ACT_RESUME, SAVE_CMD_CLOSE, false);
  }
  add_row("Cancel", "Return to game", RPG_ACT_RESUME, SAVE_CMD_CLOSE, false);
}

static void build_debug_entries(void) {
  s_entry_count = 0;
  s_content_h = 0;
  char hdr[36];

  add_header("DEBUG CHEATS");
  add_row("God Mode",
          s_gc->debug_god_mode ? "ON (Infinite stats, spirit & 0 dmg)" : "OFF (Normal hunger, spirit & hurt)",
          RPG_ACT_RESUME, DBG_TOGGLE_GOD, false);
  add_row("Sentries (Kidnap)",
          s_gc->debug_no_sentries ? "OFF (No Salaat/Nekom sentries)" : "ON (Normal sentry patrols)",
          RPG_ACT_RESUME, DBG_TOGGLE_SENTRIES, false);
  add_row("Mid-Air Vine Grab",
          s_gc->debug_air_vine_grab ? "ON (Can snag vines mid-jump/fall)" : "OFF (Authentic 1984 behavior)",
          RPG_ACT_RESUME, DBG_TOGGLE_AIR_GRAB, false);
  add_row("No-Clip Walls",
          s_gc->debug_noclip ? "ON (Walk thru walls & locks)" : "OFF (Normal collision)",
          RPG_ACT_RESUME, DBG_TOGGLE_NOCLIP, false);
  add_row("Max Stats & Spirit", "Full Food, Rest, Stam & 30 Sp",
          RPG_ACT_RESUME, DBG_FULL_STATS, false);
  snprintf(hdr, sizeof(hdr), "%s | Tap: Next",
           world_time_period_name(s_gc->stats.time_period));
  add_row("Cycle Time of Day", hdr, RPG_ACT_RESUME, DBG_NEXT_TIME, false);
  snprintf(hdr, sizeof(hdr), "Clear Inventory (%u/%u)",
           (unsigned)s_gc->stats.inventory_count, (unsigned)INVENTORY_MAX);
  add_row("Clear Inventory", hdr, RPG_ACT_RESUME, DBG_CLEAR_INV, false);
  if (audio_is_supported()) {
    snprintf(hdr, sizeof(hdr), "Tap: Play 1984 Song #%u/10", (unsigned)(s_jukebox_song + 1));
    add_row("Music Jukebox", hdr, RPG_ACT_RESUME, DBG_NEXT_SONG, false);
  }
  add_row("Done (Back to Game)", "Close Debug Tools", RPG_ACT_RESUME, DBG_CLOSE, false);

  add_header("TOGGLE SPIRIT SKILLS");
  {
    static const char *s_skill_names[6] = {
      "Pense Emotions",
      "Pense Messages",
      "Heal Yourself",
      "Grunspreke",
      "Kiniport Tools",
      "Kiniport Body",
    };
    for (uint8_t i = 0; i < 6; i++) {
      bool has_it = ((s_gc->stats.spirit_skills & (1u << i)) != 0);
      add_row(s_skill_names[i],
              has_it ? "UNLOCKED | Tap to lock" : "Locked | Tap to unlock",
              RPG_ACT_RESUME, (uint8_t)(DBG_SKILL_BASE + i), false);
    }
  }

  add_header("SET TIME OF DAY");
  for (uint8_t t = 0; t < 8; t++) {
    bool is_cur = ((s_gc->stats.time_period & 7) == t);
    add_row(world_time_period_name(t),
            is_cur ? "CURRENT" : "Tap to set time of day",
            RPG_ACT_RESUME, (uint8_t)(DBG_TIME_BASE + t), false);
  }

  snprintf(hdr, sizeof(hdr), "GIVE ITEM (%u/%u)",
           (unsigned)s_gc->stats.inventory_count, (unsigned)INVENTORY_MAX);
  add_header(hdr);

  // Order most-needed playtest items at the top of the Give list
  static const uint8_t s_give_order[NUM_ITEM_TYPES] = {
    ITEM_SHUBA,
    ITEM_SPIRIT_LAMP,
    ITEM_HONEYLAMP,
    ITEM_VINE_ROPE,
    ITEM_TEMPLE_KEY,
    ITEM_FALLA_KEY,
    ITEM_SPIRIT_BELL,
    ITEM_WAND_BEFAL,
    ITEM_TOKEN,
    ITEM_ROAST_LAPAN,
    ITEM_PAN_BREAD,
    ITEM_FRUITS_NUTS,
    ITEM_WISSENBERRY,
    ITEM_ELIXER,
    ITEM_TRENCHER,
  };
  for (int i = 0; i < NUM_ITEM_TYPES; i++) {
    uint8_t itype = s_give_order[i];
    add_row(world_item_name(itype),
            (s_gc->stats.inventory_count < INVENTORY_MAX) ? "Tap to add to inventory" : "Inventory full!",
            RPG_ACT_RESUME, itype, false);
  }
}

static void build_quester_entries(void) {
  s_entry_count = 0;
  s_content_h = 0;
  add_header("CHOOSE YOUR QUESTER");
  for (uint8_t q = 0; q < 5; q++) {
    add_row(world_quester_name(q), world_quester_summary(q), RPG_ACT_RESUME, q, false);
  }
}

static void build_save_write_entries(void) {
  s_entry_count = 0;
  s_content_h = 0;
  char tbuf[32], sbuf[44];

  add_header("SAVE QUEST (Slots 1-5)");
  for (uint8_t s = 0; s < SAVE_SLOT_COUNT; s++) {
    SaveSlotInfo info;
    if (save_system_get_slot_info(s, &info)) {
      snprintf(tbuf, sizeof(tbuf), "Slot %u: %s",
               (unsigned)(s + 1), world_quester_name(info.quester_id));
      snprintf(sbuf, sizeof(sbuf), "Day %u | Rm #%u | Tap:Overwrite",
               (unsigned)info.current_day, (unsigned)info.room_id);
    } else {
      snprintf(tbuf, sizeof(tbuf), "Slot %u: (Empty)", (unsigned)(s + 1));
      snprintf(sbuf, sizeof(sbuf), "Tap to save manually");
    }
    add_row(tbuf, sbuf, RPG_ACT_SAVE_SLOT, s, false);
  }
  add_row("Back to Game", "Close Save Quest menu", RPG_ACT_RESUME, SAVE_CMD_CLOSE, false);
}

static void build_save_load_entries(void) {
  s_entry_count = 0;
  s_content_h = 0;
  char tbuf[32], sbuf[44];

  add_header("LOAD QUEST (Hold:Del)");
  int load_cnt = 0;
  {
    SaveSlotInfo snap;
    if (save_system_get_slot_info(SAVE_SLOT_SNAPSHOT, &snap)) {
      snprintf(tbuf, sizeof(tbuf), "Snapshot: %s", world_quester_name(snap.quester_id));
      snprintf(sbuf, sizeof(sbuf), "Exit Auto-Save | Day %u | Rm #%u",
               (unsigned)snap.current_day, (unsigned)snap.room_id);
      add_row(tbuf, sbuf, RPG_ACT_LOAD_SLOT, SAVE_SLOT_SNAPSHOT, true);
      load_cnt++;
    }
  }
  for (uint8_t s = 0; s < SAVE_SLOT_COUNT; s++) {
    SaveSlotInfo info;
    if (save_system_get_slot_info(s, &info)) {
      snprintf(tbuf, sizeof(tbuf), "Slot %u: %s",
               (unsigned)(s + 1), world_quester_name(info.quester_id));
      snprintf(sbuf, sizeof(sbuf), "Day %u | %s | Rm #%u",
               (unsigned)info.current_day,
               world_time_period_name(info.time_period),
               (unsigned)info.room_id);
      add_row(tbuf, sbuf, RPG_ACT_LOAD_SLOT, s, true); // can_drop=true -> long-press deletes slot!
      load_cnt++;
    }
  }
  if (load_cnt == 0) {
    add_row("(No saved quests)", "Use Save Quest to save first", RPG_ACT_RESUME, SAVE_CMD_CLOSE, false);
  }
  add_row("Back to Game", "Close Load Quest menu", RPG_ACT_RESUME, SAVE_CMD_CLOSE, false);
}

static void build_title_load_entries(void) {
  s_entry_count = 0;
  s_content_h = 0;
  char tbuf[32], sbuf[44];

  SaveSlotInfo snap;
  if (save_system_get_slot_info(SAVE_SLOT_SNAPSHOT, &snap)) {
    add_header("EXIT SNAPSHOT (Hold:Del)");
    snprintf(tbuf, sizeof(tbuf), "Resume: %s", world_quester_name(snap.quester_id));
    snprintf(sbuf, sizeof(sbuf), "Day %u/50 | Rm #%u | Auto-saved",
             (unsigned)snap.current_day, (unsigned)snap.room_id);
    add_row(tbuf, sbuf, RPG_ACT_LOAD_SLOT, SAVE_SLOT_SNAPSHOT, true);
  }

  int manual_count = 0;
  for (uint8_t s = 0; s < SAVE_SLOT_COUNT; s++) {
    if (save_system_get_slot_info(s, NULL)) manual_count++;
  }
  if (manual_count > 0) {
    add_header("MANUAL SAVES (Hold:Del)");
    for (uint8_t s = 0; s < SAVE_SLOT_COUNT; s++) {
      SaveSlotInfo info;
      if (save_system_get_slot_info(s, &info)) {
        snprintf(tbuf, sizeof(tbuf), "Slot %u: %s",
                 (unsigned)(s + 1), world_quester_name(info.quester_id));
        snprintf(sbuf, sizeof(sbuf), "Day %u/50 | Rm #%u",
                 (unsigned)info.current_day, (unsigned)info.room_id);
        add_row(tbuf, sbuf, RPG_ACT_LOAD_SLOT, s, true); // long-press deletes slot
      }
    }
  }

  add_header("BEGIN ANEW");
  add_row("New Quest", "Choose from 5 Questers", RPG_ACT_NEW_QUEST, TITLE_CMD_NEW, false);
  add_row("Sample Quest", "Watch questers explore Green-Sky", RPG_ACT_SAMPLE_QUEST, TITLE_CMD_SAMPLE, false);

  add_header("QUEST & STATUS (v0.9b)");
  {
    char src_buf[36];
    snprintf(src_buf, sizeof(src_buf), "Source: %s", world_source_platform_name());
    add_row(src_buf, "1984 repacked assets", RPG_ACT_RESUME, TITLE_CMD_NOOP, false);
  }
  if (audio_is_supported()) {
    SourcePlatform src = world_source_platform();
    const char *snd_on = (src == SOURCE_C64) ? "Sound: ON (SID)" :
                         (src == SOURCE_APPLE2) ? "Sound: ON (SFX)" :
                         "Sound: ON (PCjr)";
    const char *snd_sub = (src == SOURCE_C64) ? "Multi-voice C64 SID music & SFX" :
                          (src == SOURCE_APPLE2) ? "Sound effects active (Apple II)" :
                          "Multi-voice PCjr music & SFX";
    add_row(audio_is_enabled() ? snd_on : "Sound: OFF",
            audio_is_enabled() ? snd_sub : "Muted (tap to enable audio)",
            RPG_ACT_TOGGLE_SOUND, TITLE_CMD_SOUND, false);
  }
  {
    bool demo_on = save_system_get_demo_intro();
    add_row(demo_on ? "Demo Intro: ON" : "Demo Intro: OFF",
            demo_on ? "1984 intro demo plays on launch" : "Skip straight to title screen",
            RPG_ACT_TOGGLE_DEMO, TITLE_CMD_DEMO, false);
  }
  {
    bool smooth_on = save_system_get_smooth_scroll();
    add_row(smooth_on ? "Scroll: Smooth" : "Scroll: Classic",
            smooth_on ? "Seamless 2D scrolling across rooms" : "Classic flip-screen room transitions",
            RPG_ACT_TOGGLE_SCROLL, TITLE_CMD_SCROLL, false);
  }
  add_row("Watch Title Intro", "Replay animated attract intro",
          RPG_ACT_RESUME, TITLE_CMD_WATCHDEMO, false);
  add_row("Quit Below the Root", "Exit app", RPG_ACT_QUIT, TITLE_CMD_QUIT, false);
}

static void clamp_scroll(void) {
  int16_t max_scroll = (int16_t)(s_content_h + MENU_PAD_Y * 2 - SCREEN_H);
  if (max_scroll < 0) max_scroll = 0;
  if (s_scroll_y < 0) s_scroll_y = 0;
  if (s_scroll_y > max_scroll) s_scroll_y = max_scroll;
}

static void momentum_timer_cb(void *data) {
  s_momentum_timer = NULL;
  if (!s_win || window_stack_get_top_window() != s_win || s_touch_active) {
    s_scroll_vel_q = 0;
    s_scroll_sub_q = 0;
    return;
  }

  s_scroll_sub_q += s_scroll_vel_q;
  int16_t step = (int16_t)(s_scroll_sub_q / VEL_SCALE);
  s_scroll_sub_q -= (int32_t)step * VEL_SCALE;

  int16_t max_scroll = (int16_t)(s_content_h + MENU_PAD_Y * 2 - SCREEN_H);
  if (max_scroll < 0) max_scroll = 0;

  int16_t next_y = (int16_t)(s_scroll_y + step);
  bool hit_edge = false;
  if (next_y <= 0) {
    next_y = 0;
    hit_edge = (s_scroll_vel_q < 0);
  } else if (next_y >= max_scroll) {
    next_y = max_scroll;
    hit_edge = (s_scroll_vel_q > 0);
  }
  s_scroll_y = next_y;

  if (s_layer) layer_mark_dirty(s_layer);

  if (hit_edge) {
    s_scroll_vel_q = 0;
    s_scroll_sub_q = 0;
    return;
  }

  s_scroll_vel_q = (s_scroll_vel_q * COAST_FRICTION_NUM) / COAST_FRICTION_DEN;
  if (s_scroll_vel_q > 0) s_scroll_vel_q -= 2;
  else if (s_scroll_vel_q < 0) s_scroll_vel_q += 2;

  if (s_scroll_vel_q >= STOP_VEL_Q || s_scroll_vel_q <= -STOP_VEL_Q) {
    s_momentum_timer = app_timer_register(MOMENTUM_TICK_MS, momentum_timer_cb, NULL);
  } else {
    s_scroll_vel_q = 0;
    s_scroll_sub_q = 0;
  }
}

static int hit_test_entry(int16_t screen_y) {
  int16_t cy = (int16_t)(screen_y + s_scroll_y - MENU_PAD_Y);
  for (int i = 0; i < s_entry_count; i++) {
    if (cy >= s_entry_y[i] && cy < s_entry_y[i] + s_entry_h[i]) {
      return (s_entries[i].kind == ENTRY_ROW) ? i : -1;
    }
  }
  return -1;
}

static void open_overlay_window(OverlayKind kind);

static void trigger_entry(int idx, bool is_drop) {
  if (idx < 0 || idx >= s_entry_count) return;
  const MenuEntry *e = &s_entries[idx];
  if (e->kind != ENTRY_ROW) return;

  cancel_long_timer();
  stop_momentum();
  s_touch_active = false;
  vibes_short_pulse();
  audio_play_sfx(SFX_MENU_CONFIRM);

  if (s_kind == OVERLAY_QUESTER) {
    uint8_t qid = e->param;
    QuesterPickedCb cb = s_q_cb;
    window_stack_pop(true);
    if (cb) cb(qid);
  } else if (s_kind == OVERLAY_TITLE_LOAD) {
    uint8_t slot = e->param;
    if (slot == TITLE_CMD_NOOP) {
      return;
    }
    if (slot == TITLE_CMD_SOUND) {
      bool next_on = !audio_is_enabled();
      audio_set_enabled(next_on);
      if (next_on) audio_play_sfx(SFX_MENU_CONFIRM);
      build_title_load_entries();
      clamp_scroll();
      if (s_layer) layer_mark_dirty(s_layer);
      return;
    }
    if (slot == TITLE_CMD_DEMO) {
      bool next_on = !save_system_get_demo_intro();
      save_system_set_demo_intro(next_on);
      build_title_load_entries();
      clamp_scroll();
      if (s_layer) layer_mark_dirty(s_layer);
      return;
    }
    if (slot == TITLE_CMD_SCROLL) {
      bool next_on = !save_system_get_smooth_scroll();
      save_system_set_smooth_scroll(next_on);
      if (s_gc) s_gc->smooth_scroll = next_on;
      build_title_load_entries();
      clamp_scroll();
      if (s_layer) layer_mark_dirty(s_layer);
      return;
    }
    if (is_drop && (slot < SAVE_SLOT_COUNT || slot == SAVE_SLOT_SNAPSHOT)) {
      save_system_clear_slot(slot);
      build_title_load_entries();
      clamp_scroll();
      if (s_layer) layer_mark_dirty(s_layer);
      return;
    }
    TitleSlotPickedCb cb = s_title_cb;
    if (slot != TITLE_CMD_NEW) {
      window_stack_pop(true);
    }
    if (cb) cb(slot);
  } else if (s_kind == OVERLAY_SAVE_WRITE || s_kind == OVERLAY_SAVE_LOAD) {
    RpgMenuAction act = e->action;
    uint8_t param = e->param;
    if (param == SAVE_CMD_CLOSE) {
      window_stack_pop(true);
      return;
    }
    if (is_drop && act == RPG_ACT_LOAD_SLOT && (param < SAVE_SLOT_COUNT || param == SAVE_SLOT_SNAPSHOT)) {
      save_system_clear_slot(param);
      build_save_load_entries();
      clamp_scroll();
      if (s_layer) layer_mark_dirty(s_layer);
      return;
    }
    RpgMenuActionCb cb = s_rpg_cb;
    window_stack_pop(true);
    if (cb) cb(act, param);
  } else if (s_kind == OVERLAY_ITEM_PICK) {
    RpgMenuAction act = e->action;
    uint8_t param = e->param;
    if (param == SAVE_CMD_CLOSE) {
      window_stack_pop(true);
      return;
    }
    RpgMenuActionCb cb = s_rpg_cb;
    window_stack_pop(true);
    if (cb) cb(act, param);
  } else if (s_kind == OVERLAY_DEBUG) {
    uint8_t cmd = e->param;
    if (cmd == DBG_CLOSE) {
      window_stack_pop(true);
      return;
    } else if (cmd == DBG_TOGGLE_GOD) {
      s_gc->debug_god_mode = !s_gc->debug_god_mode;
      if (s_gc->debug_god_mode) {
        s_gc->stats.stamina = s_gc->stats.stamina_max;
        s_gc->stats.food = s_gc->stats.food_max;
        s_gc->stats.rest = s_gc->stats.rest_max;
        s_gc->stats.spirit = s_gc->stats.spirit_max;
      }
    } else if (cmd == DBG_TOGGLE_SENTRIES) {
      s_gc->debug_no_sentries = !s_gc->debug_no_sentries;
      world_refresh_ephemeral_npcs(s_gc);
    } else if (cmd == DBG_TOGGLE_AIR_GRAB) {
      s_gc->debug_air_vine_grab = !s_gc->debug_air_vine_grab;
    } else if (cmd == DBG_TOGGLE_NOCLIP) {
      s_gc->debug_noclip = !s_gc->debug_noclip;
    } else if (cmd == DBG_FULL_STATS) {
      if (s_gc->stats.spirit_max < 30) s_gc->stats.spirit_max = 30;
      s_gc->stats.spirit = s_gc->stats.spirit_max;
      s_gc->stats.spirit_skills = SKILL_ALL_MASK;
      s_gc->stats.stamina = s_gc->stats.stamina_max;
      s_gc->stats.food = s_gc->stats.food_max;
      s_gc->stats.rest = s_gc->stats.rest_max;
    } else if (cmd >= DBG_SKILL_BASE && cmd < DBG_SKILL_BASE + 6) {
      static const uint8_t s_skill_min_sp[6] = { 1, 1, 5, 2, 5, 10 };
      uint8_t idx = (uint8_t)(cmd - DBG_SKILL_BASE);
      uint8_t bit = (uint8_t)(1u << idx);
      if (s_gc->stats.spirit_skills & bit) {
        s_gc->stats.spirit_skills = (uint8_t)(s_gc->stats.spirit_skills & ~bit);
      } else {
        s_gc->stats.spirit_skills = (uint8_t)(s_gc->stats.spirit_skills | bit);
        uint8_t need = s_skill_min_sp[idx];
        if (s_gc->stats.spirit_max < need) s_gc->stats.spirit_max = need;
        if (s_gc->stats.spirit < need) s_gc->stats.spirit = s_gc->stats.spirit_max;
      }
    } else if (cmd == DBG_NEXT_TIME) {
      s_gc->stats.time_period = (uint8_t)((s_gc->stats.time_period + 1) & 7);
      s_gc->stats.period_ticks = 0;
      world_refresh_ephemeral_npcs(s_gc);
    } else if (cmd >= DBG_TIME_BASE && cmd < DBG_TIME_BASE + 8) {
      s_gc->stats.time_period = (uint8_t)(cmd - DBG_TIME_BASE);
      s_gc->stats.period_ticks = 0;
      world_refresh_ephemeral_npcs(s_gc);
    } else if (cmd == DBG_CLEAR_INV) {
      s_gc->stats.inventory_count = 0;
      world_sync_inventory_flags(s_gc);
      world_update_room_lighting(s_gc);
    } else if (cmd == DBG_NEXT_SONG) {
      audio_play_song((SongId)s_jukebox_song);
      s_jukebox_song = (uint8_t)((s_jukebox_song + 1) % SONG_COUNT);
    } else if (cmd < NUM_ITEM_TYPES) {
      if (s_gc->stats.inventory_count < INVENTORY_MAX) {
        s_gc->stats.inventory[s_gc->stats.inventory_count++] = cmd;
        world_sync_inventory_flags(s_gc);
        world_update_room_lighting(s_gc);
      }
    }
    // Stay in Debug Tools so user can toggle/give multiple items quickly!
    build_debug_entries();
    clamp_scroll();
    if (s_layer) layer_mark_dirty(s_layer);
  } else {
    RpgMenuAction act = is_drop ? RPG_ACT_DROP_ITEM : e->action;
    uint8_t param = e->param;
    // Submenu / in-place toggles stay inside the open overlay without pop race!
    if (act == RPG_ACT_TOGGLE_SOUND) {
      bool next_on = !audio_is_enabled();
      audio_set_enabled(next_on);
      if (next_on) audio_play_sfx(SFX_MENU_CONFIRM);
      build_rpg_entries();
      clamp_scroll();
      if (s_layer) layer_mark_dirty(s_layer);
      return;
    }
    if (act == RPG_ACT_TOGGLE_DEMO) {
      bool next_on = !save_system_get_demo_intro();
      save_system_set_demo_intro(next_on);
      build_rpg_entries();
      clamp_scroll();
      if (s_layer) layer_mark_dirty(s_layer);
      return;
    }
    if (act == RPG_ACT_TOGGLE_SCROLL) {
      bool next_on = !save_system_get_smooth_scroll();
      save_system_set_smooth_scroll(next_on);
      if (s_gc) {
        s_gc->smooth_scroll = next_on;
        if (!next_on) {
          s_gc->cam_y = 0;
          s_gc->cam_target_y = 0;
          if (s_gc->cam_x < 0) s_gc->cam_x = 0;
          if (s_gc->cam_x > MAX_CAM_X) s_gc->cam_x = MAX_CAM_X;
          s_gc->cam_target_x = s_gc->cam_x;
        }
      }
      build_rpg_entries();
      clamp_scroll();
      if (s_layer) layer_mark_dirty(s_layer);
      return;
    }
    if (act == RPG_ACT_DEBUG_MENU) {
      open_overlay_window(OVERLAY_DEBUG);
      return;
    }
    if (act == RPG_ACT_SAVE_MENU) {
      open_overlay_window(OVERLAY_SAVE_WRITE);
      return;
    }
    if (act == RPG_ACT_LOAD_MENU) {
      open_overlay_window(OVERLAY_SAVE_LOAD);
      return;
    }
    if (act == RPG_ACT_OFFER_PICK) {
      if (!s_gc->room.npc.active) {
        RpgMenuActionCb cb = s_rpg_cb;
        window_stack_pop(true);
        if (cb) cb(RPG_ACT_OFFER_PICK, 0);
        return;
      }
      s_pick_mode = PICK_OFFER;
      open_overlay_window(OVERLAY_ITEM_PICK);
      return;
    }
    if (act == RPG_ACT_SELL_PICK) {
      if (s_gc->room.lock_flag != 0x80) {
        RpgMenuActionCb cb = s_rpg_cb;
        window_stack_pop(true);
        if (cb) cb(RPG_ACT_SELL_PICK, 0);
        return;
      }
      s_pick_mode = PICK_SELL;
      open_overlay_window(OVERLAY_ITEM_PICK);
      return;
    }
    if (act == RPG_ACT_USE_PICK || act == RPG_ACT_EAT_PICK || act == RPG_ACT_DROP_PICK) {
      s_pick_mode = (act == RPG_ACT_EAT_PICK) ? PICK_EAT :
                    (act == RPG_ACT_DROP_PICK) ? PICK_DROP : PICK_USE;
      open_overlay_window(OVERLAY_ITEM_PICK);
      return;
    }
    RpgMenuActionCb cb = s_rpg_cb;
    if (act != RPG_ACT_NEW_QUEST) {
      window_stack_pop(true);
    }
    if (cb) cb(act, param);
  }
}

static void menu_draw_proc(Layer *layer, GContext *ctx) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);

  GFont f_hdr = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  GFont f_title = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  GFont f_sub = fonts_get_system_font(FONT_KEY_GOTHIC_18);

  GColor accent = (s_kind == OVERLAY_QUESTER || s_kind == OVERLAY_TITLE_LOAD ||
                   s_kind == OVERLAY_SAVE_WRITE || s_kind == OVERLAY_SAVE_LOAD)
                  ? GColorCobaltBlue
                  : (s_kind == OVERLAY_DEBUG ? GColorPurple : GColorIslamicGreen);

  GTextAlignment align = PBL_IF_ROUND_ELSE(GTextAlignmentCenter, GTextAlignmentLeft);
  int pad_x = PBL_IF_ROUND_ELSE(28, 8);
  int hdr_pad_x = PBL_IF_ROUND_ELSE(32, 6);

  for (int i = 0; i < s_entry_count; i++) {
    int16_t sy = (int16_t)(s_entry_y[i] + MENU_PAD_Y - s_scroll_y);
    int16_t h = s_entry_h[i];
    if (sy + h <= 0 || sy >= bounds.size.h) continue;

    const MenuEntry *e = &s_entries[i];
    if (e->kind == ENTRY_HEADER) {
      const char *hdr_txt = e->title;
      if (s_kind == OVERLAY_QUESTER && s_highlight_idx >= 0) {
        hdr_txt = "TAP AGAIN / SEL: START";
      }
      graphics_context_set_fill_color(ctx, GColorOxfordBlue);
      graphics_fill_rect(ctx, GRect(0, sy, bounds.size.w, h), 0, GCornerNone);
      graphics_context_set_text_color(ctx, GColorBrightGreen);
      graphics_draw_text(ctx, hdr_txt, f_hdr, GRect(hdr_pad_x, sy - 1, bounds.size.w - hdr_pad_x * 2, h),
                         GTextOverflowModeTrailingEllipsis, align, NULL);
    } else {
      bool hi = (i == s_highlight_idx);
      if (hi) {
        graphics_context_set_fill_color(ctx, accent);
        graphics_fill_rect(ctx, GRect(0, sy, bounds.size.w, h), 0, GCornerNone);
      }
      if (s_kind == OVERLAY_QUESTER) {
        GFont f_trait = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
        const char *traits = world_quester_traits(e->param);
        GSize name_sz = graphics_text_layout_get_content_size(
            e->title, f_title, GRect(0, 0, 160, 28), GTextOverflowModeFill, GTextAlignmentLeft);
        int trait_x = pad_x + name_sz.w + 6;
        int trait_w = bounds.size.w - pad_x - trait_x;
        if (traits && traits[0] && trait_w > 16) {
          graphics_context_set_text_color(ctx, hi ? GColorPastelYellow : GColorLightGray);
          if (hi && s_marquee_trait_max_px > 0) {
            int16_t t_off = (s_marquee_px < s_marquee_trait_max_px) ? s_marquee_px : s_marquee_trait_max_px;
            graphics_draw_text(ctx, traits, f_trait,
                               GRect(trait_x - t_off, sy + 6, bounds.size.w + s_marquee_trait_max_px + 32, 18),
                               GTextOverflowModeFill, GTextAlignmentLeft, NULL);
            graphics_context_set_fill_color(ctx, accent);
            graphics_fill_rect(ctx, GRect(0, sy, trait_x, 24), 0, GCornerNone);
            graphics_fill_rect(ctx, GRect(bounds.size.w - pad_x, sy, pad_x, 24), 0, GCornerNone);
          } else {
            graphics_draw_text(ctx, traits, f_trait, GRect(trait_x, sy + 6, trait_w, 18),
                               GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
          }
        }
        graphics_context_set_text_color(ctx, GColorWhite);
        graphics_draw_text(ctx, e->title, f_title, GRect(pad_x, sy - 2, name_sz.w + 4, 28),
                           GTextOverflowModeFill, GTextAlignmentLeft, NULL);
      } else {
        graphics_context_set_text_color(ctx, GColorWhite);
        graphics_draw_text(ctx, e->title, f_title, GRect(pad_x, sy - 2, bounds.size.w - pad_x * 2, 28),
                           GTextOverflowModeTrailingEllipsis, align, NULL);
      }
      if (e->sub[0]) {
        graphics_context_set_text_color(ctx, hi ? GColorWhite : GColorLightGray);
        if (hi && s_kind == OVERLAY_QUESTER && s_marquee_sub_max_px > 0) {
          int16_t s_off = (s_marquee_px < s_marquee_sub_max_px) ? s_marquee_px : s_marquee_sub_max_px;
          // Smooth horizontal marquee clipped cleanly inside [pad_x, bounds.size.w - pad_x]
          graphics_draw_text(ctx, e->sub, f_sub,
                             GRect(pad_x - s_off, sy + 23, bounds.size.w + s_marquee_sub_max_px + 32, 22),
                             GTextOverflowModeFill, GTextAlignmentLeft, NULL);
          graphics_context_set_fill_color(ctx, accent);
          graphics_fill_rect(ctx, GRect(0, sy + 23, pad_x, 22), 0, GCornerNone);
          graphics_fill_rect(ctx, GRect(bounds.size.w - pad_x, sy + 23, pad_x, 22), 0, GCornerNone);
        } else {
          graphics_draw_text(ctx, e->sub, f_sub, GRect(pad_x, sy + 23, bounds.size.w - pad_x * 2, 22),
                             GTextOverflowModeTrailingEllipsis,
                             (s_kind == OVERLAY_QUESTER) ? GTextAlignmentLeft : align, NULL);
        }
      }
      graphics_context_set_stroke_color(ctx, GColorDarkGray);
      graphics_draw_line(ctx, GPoint(0, sy + h - 1), GPoint(bounds.size.w - 1, sy + h - 1));
    }
  }

#if !defined(PBL_ROUND)
  // Subtle right-edge scroll bar when scrollable (rectangular displays)
  if (s_content_h > bounds.size.h) {
    int bar_h = (int)bounds.size.h * bounds.size.h / s_content_h;
    if (bar_h < 16) bar_h = 16;
    int max_scroll = s_content_h - bounds.size.h;
    int bar_y = (int)s_scroll_y * (bounds.size.h - bar_h) / max_scroll;
    graphics_context_set_fill_color(ctx, GColorLightGray);
    graphics_fill_rect(ctx, GRect(bounds.size.w - 3, bar_y, 2, bar_h), 1, GCornersAll);
  }
#endif
}

static void ensure_highlight_visible(void) {
  if (s_highlight_idx < 0 || s_highlight_idx >= s_entry_count) return;
  int16_t top = (int16_t)(s_entry_y[s_highlight_idx] + MENU_PAD_Y);
  int16_t bot = (int16_t)(top + s_entry_h[s_highlight_idx]);
  if (top - HDR_H - MENU_PAD_Y < s_scroll_y) {
    s_scroll_y = (int16_t)(top - HDR_H - MENU_PAD_Y);
  } else if (bot + MENU_PAD_Y > s_scroll_y + SCREEN_H) {
    s_scroll_y = (int16_t)(bot + MENU_PAD_Y - SCREEN_H);
  }
  clamp_scroll();
}

static void move_button_selection(int dir) {
  stop_momentum();
  if (s_highlight_idx < 0) {
    // First button press selects first visible row
    for (int i = 0; i < s_entry_count; i++) {
      if (s_entries[i].kind == ENTRY_ROW && s_entry_y[i] >= s_scroll_y) {
        s_highlight_idx = i;
        break;
      }
    }
    if (s_highlight_idx < 0) s_highlight_idx = 1;
  } else {
    int idx = s_highlight_idx + dir;
    while (idx >= 0 && idx < s_entry_count && s_entries[idx].kind != ENTRY_ROW) {
      idx += dir;
    }
    if (idx >= 0 && idx < s_entry_count) {
      s_highlight_idx = idx;
    }
  }
  ensure_highlight_visible();
  if (s_kind == OVERLAY_QUESTER) {
    start_marquee_for_highlight();
  }
  audio_play_sfx(SFX_MENU_TICK);
  if (s_layer) layer_mark_dirty(s_layer);
}

static void jump_menu_section(int dir) {
  stop_momentum();
  if (s_entry_count == 0) return;

  int cur = s_highlight_idx;
  if (cur < 0) {
    for (int i = 0; i < s_entry_count; i++) {
      if (s_entries[i].kind == ENTRY_ROW && s_entry_y[i] >= s_scroll_y) {
        cur = i;
        break;
      }
    }
    if (cur < 0) cur = 0;
  }

  int target_hdr = -1;
  if (dir > 0) {
    for (int i = cur + 1; i < s_entry_count; i++) {
      if (s_entries[i].kind == ENTRY_HEADER) {
        target_hdr = i;
        break;
      }
    }
  } else {
    int cur_hdr = -1;
    for (int i = cur; i >= 0; i--) {
      if (s_entries[i].kind == ENTRY_HEADER) {
        cur_hdr = i;
        break;
      }
    }
    for (int i = cur_hdr - 1; i >= 0; i--) {
      if (s_entries[i].kind == ENTRY_HEADER) {
        target_hdr = i;
        break;
      }
    }
  }

  if (target_hdr >= 0) {
    int row = target_hdr + 1;
    while (row < s_entry_count && s_entries[row].kind != ENTRY_ROW) row++;
    if (row < s_entry_count) {
      s_highlight_idx = row;
    }
    s_scroll_y = s_entry_y[target_hdr];
    clamp_scroll();
  } else if (dir < 0) {
    // Already in first section -> jump cleanly to very top
    for (int i = 0; i < s_entry_count; i++) {
      if (s_entries[i].kind == ENTRY_ROW) {
        s_highlight_idx = i;
        break;
      }
    }
    s_scroll_y = 0;
  } else {
    // Already in last section -> jump cleanly to bottom row
    for (int i = s_entry_count - 1; i >= 0; i--) {
      if (s_entries[i].kind == ENTRY_ROW) {
        s_highlight_idx = i;
        break;
      }
    }
    ensure_highlight_visible();
  }

  if (s_kind == OVERLAY_QUESTER) {
    start_marquee_for_highlight();
  }
  vibes_short_pulse();
  if (s_layer) layer_mark_dirty(s_layer);
}

static void btn_up(ClickRecognizerRef r, void *ctx) {
  move_button_selection(-1);
}

static void btn_up_long(ClickRecognizerRef r, void *ctx) {
  jump_menu_section(-1);
}

static void btn_down(ClickRecognizerRef r, void *ctx) {
  move_button_selection(1);
}

static void btn_down_long(ClickRecognizerRef r, void *ctx) {
  jump_menu_section(1);
}

static void btn_select(ClickRecognizerRef r, void *ctx) {
  if (s_highlight_idx < 0) {
    move_button_selection(1);
    return;
  }
  trigger_entry(s_highlight_idx, false);
}

static void btn_select_long(ClickRecognizerRef r, void *ctx) {
  if (s_highlight_idx >= 0 && s_entries[s_highlight_idx].can_drop) {
    trigger_entry(s_highlight_idx, true);
  }
}

static void menu_click_config(void *ctx) {
  window_single_click_subscribe(BUTTON_ID_UP, btn_up);
  window_long_click_subscribe(BUTTON_ID_UP, 400, btn_up_long, NULL);
  window_single_click_subscribe(BUTTON_ID_DOWN, btn_down);
  window_long_click_subscribe(BUTTON_ID_DOWN, 400, btn_down_long, NULL);
  window_single_click_subscribe(BUTTON_ID_SELECT, btn_select);
  window_long_click_subscribe(BUTTON_ID_SELECT, 500, btn_select_long, NULL);
}

static void menu_long_press_cb(void *data) {
  s_long_timer = NULL;
  if (!s_touch_active || s_dragged || !s_win) return;
  if (window_stack_get_top_window() != s_win) return;
  int idx = hit_test_entry(s_down_y);
  if (idx >= 0 && s_entries[idx].can_drop) {
    s_long_fired = true;
    trigger_entry(idx, true);
  }
}

bool menu_overlay_handle_touch(const TouchEvent *event) {
  if (!s_win || window_stack_get_top_window() != s_win) return false;

  switch (event->type) {
    case TouchEvent_Touchdown:
      s_stopped_coast = (s_scroll_vel_q != 0);
      stop_momentum();
      s_touch_active = true;
      s_down_x = event->x;
      s_down_y = event->y;
      s_last_y = event->y;
      s_last_move_ms = menu_now_ms();
      s_track_vel_q = 0;
      s_dragged = false;
      s_long_fired = false;
      cancel_long_timer();
      if (!s_stopped_coast) {
        s_quester_prev_hi = s_highlight_idx;
        // Only show highlight while finger is pressing a row (not when arresting a fast coast)
        s_highlight_idx = hit_test_entry(event->y);
        if (s_kind == OVERLAY_QUESTER && s_highlight_idx != s_quester_prev_hi) {
          stop_marquee();
        }
        if (s_layer) layer_mark_dirty(s_layer);
        if (s_highlight_idx >= 0 && s_entries[s_highlight_idx].can_drop) {
          s_long_timer = app_timer_register(MENU_LONG_PRESS_MS, menu_long_press_cb, NULL);
        }
      } else {
        s_quester_prev_hi = -1;
        s_highlight_idx = -1;
        stop_marquee();
      }
      break;

    case TouchEvent_PositionUpdate: {
      if (!s_touch_active) break;
      int dx = event->x - s_down_x;
      int dy = event->y - s_down_y;
      if (dx < 0) dx = -dx;
      if (dy < 0) dy = -dy;
      if (!s_dragged && (dx > DRAG_THRESH_PX || dy > DRAG_THRESH_PX)) {
        s_dragged = true;
        s_highlight_idx = -1; // Hide selection highlight during scroll!
        stop_marquee();
        cancel_long_timer();
      }
      if (s_dragged) {
        int16_t delta_y = (int16_t)(event->y - s_last_y);
        if (delta_y != 0) {
          uint32_t t = menu_now_ms();
          int32_t dt = (int32_t)(t - s_last_move_ms);
          if (dt > 100) {
            s_track_vel_q = 0;
            dt = 40;
          }
          if (dt < 8) dt = 8;

          s_scroll_y = (int16_t)(s_scroll_y - delta_y); // Smooth 1:1 natural touch scroll!
          clamp_scroll();

          int32_t inst_vel_q = ((int32_t)(-delta_y) * MOMENTUM_TICK_MS * VEL_SCALE) / dt;
          if (s_track_vel_q == 0) {
            s_track_vel_q = inst_vel_q;
          } else {
            s_track_vel_q = (s_track_vel_q * 2 + inst_vel_q * 3) / 5;
          }
          if (s_track_vel_q > MAX_VEL_Q) s_track_vel_q = MAX_VEL_Q;
          if (s_track_vel_q < -MAX_VEL_Q) s_track_vel_q = -MAX_VEL_Q;

          s_last_move_ms = t;
          s_last_y = event->y;
          if (s_layer) layer_mark_dirty(s_layer);
        }
      }
      break;
    }

    case TouchEvent_Liftoff: {
      cancel_long_timer();
      if (!s_touch_active) break;
      s_touch_active = false;
      if (s_long_fired) break;

      if (s_dragged) {
        s_highlight_idx = -1;
        if (s_layer) layer_mark_dirty(s_layer);
        // Optional swipe-right from left edge closes menu
        int abs_dy = event->y - s_down_y;
        if (abs_dy < 0) abs_dy = -abs_dy;
        if (s_down_x < PBL_IF_ROUND_ELSE(55, 35) && (event->x - s_down_x) > 60 && abs_dy < 50) {
          stop_momentum();
          window_stack_pop(true);
          break;
        }
        // Launch inertial momentum glide if finger was moving on liftoff
        uint32_t idle_ms = menu_now_ms() - s_last_move_ms;
        if (idle_ms <= 90) {
          int32_t launch_vel = (s_track_vel_q * 5) / 4;
          if (launch_vel > MAX_VEL_Q) launch_vel = MAX_VEL_Q;
          if (launch_vel < -MAX_VEL_Q) launch_vel = -MAX_VEL_Q;
          if (launch_vel >= MIN_LAUNCH_VEL_Q || launch_vel <= -MIN_LAUNCH_VEL_Q) {
            s_scroll_vel_q = launch_vel;
            s_scroll_sub_q = 0;
            s_momentum_timer = app_timer_register(MOMENTUM_TICK_MS, momentum_timer_cb, NULL);
          }
        }
        break;
      }

      if (s_stopped_coast) {
        s_stopped_coast = false;
        break;
      }

      int idx = hit_test_entry(event->y);
      if (s_kind == OVERLAY_QUESTER) {
        if (idx >= 0) {
          if (idx == s_quester_prev_hi) {
            // Second tap on already-highlighted quester starts the quest!
            stop_marquee();
            s_highlight_idx = -1;
            trigger_entry(idx, false);
          } else {
            // First tap highlights this quester & marquees all of their starting stats!
            s_highlight_idx = idx;
            start_marquee_for_highlight();
            audio_play_sfx(SFX_MENU_TICK);
            if (s_layer) layer_mark_dirty(s_layer);
          }
        } else {
          stop_marquee();
          s_highlight_idx = -1;
          if (s_layer) layer_mark_dirty(s_layer);
        }
        break;
      }
      s_highlight_idx = -1;
      if (idx >= 0) {
        trigger_entry(idx, false);
      } else if (s_layer) {
        layer_mark_dirty(s_layer);
      }
      break;
    }

    default:
      break;
  }
  return true;
}

static void win_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  s_scroll_y = 0;
  s_highlight_idx = -1; // No cursor until tapped or UP/DOWN pressed!
  s_layer = layer_create(bounds);
  layer_set_update_proc(s_layer, menu_draw_proc);
  layer_add_child(root, s_layer);
}

static void win_unload(Window *window) {
  cancel_long_timer();
  stop_momentum();
  stop_marquee();
  s_touch_active = false;
  s_stopped_coast = false;
  s_highlight_idx = -1;
  s_quester_prev_hi = -1;
  layer_destroy(s_layer);
  s_layer = NULL;
  window_destroy(s_win);
  s_win = NULL;
}

static void open_overlay_window(OverlayKind kind) {
  stop_momentum();
  cancel_long_timer();
  stop_marquee();
  s_kind = kind;
  if (kind == OVERLAY_QUESTER) {
    build_quester_entries();
  } else if (kind == OVERLAY_DEBUG) {
    build_debug_entries();
  } else if (kind == OVERLAY_SAVE_WRITE) {
    build_save_write_entries();
  } else if (kind == OVERLAY_SAVE_LOAD) {
    build_save_load_entries();
  } else if (kind == OVERLAY_TITLE_LOAD) {
    build_title_load_entries();
  } else if (kind == OVERLAY_ITEM_PICK) {
    build_item_pick_entries();
  } else {
    build_rpg_entries();
  }
  s_scroll_y = 0;
  s_highlight_idx = -1;
  s_quester_prev_hi = -1;
  if (s_win) {
    if (s_layer) layer_mark_dirty(s_layer);
    return;
  }
  s_win = window_create();
  window_set_click_config_provider(s_win, menu_click_config);
  window_set_window_handlers(s_win, (WindowHandlers) {
    .load = win_load,
    .unload = win_unload,
  });
  window_stack_push(s_win, true);
}

void menu_overlay_open_rpg(GameContext *gc, RpgMenuActionCb cb) {
  s_gc = gc;
  s_rpg_cb = cb;
  open_overlay_window(OVERLAY_RPG);
}

void menu_overlay_open_saves(GameContext *gc, RpgMenuActionCb cb) {
  s_gc = gc;
  s_rpg_cb = cb;
  open_overlay_window(OVERLAY_SAVE_WRITE);
}

void menu_overlay_open_loads(GameContext *gc, RpgMenuActionCb cb) {
  s_gc = gc;
  s_rpg_cb = cb;
  open_overlay_window(OVERLAY_SAVE_LOAD);
}

void menu_overlay_open_title_saves(TitleSlotPickedCb cb) {
  s_title_cb = cb;
  open_overlay_window(OVERLAY_TITLE_LOAD);
}

void menu_overlay_open_debug(GameContext *gc) {
  s_gc = gc;
  open_overlay_window(OVERLAY_DEBUG);
}

void menu_overlay_open_quester_select(QuesterPickedCb cb) {
  s_q_cb = cb;
  open_overlay_window(OVERLAY_QUESTER);
}
