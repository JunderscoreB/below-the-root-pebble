#include "save_system.h"
#include "world_data.h"
#include <string.h>

// Slot 0 keeps the exact legacy key 0x42545201u so existing single-slot saves migrate seamlessly to Slot 1!
#define SAVE_SLOT_KEY_BASE   0x42545201u
#define SAVE_ACTIVE_SLOT_KEY 0x42545210u
#define SAVE_MAGIC           0x42545231u // "BTR1"
#define SAVE_VERSION         1

// Compact packed save payload strictly <= PERSIST_DATA_MAX_LENGTH (256 bytes)
typedef struct __attribute__((packed)) {
  uint32_t magic;
  uint8_t version;
  uint8_t quester_id;
  uint16_t room_id;
  uint8_t is_interior;
  int16_t px_x;
  int16_t px_y;
  int8_t facing;
  uint8_t current_day;
  uint8_t time_period;
  uint16_t period_ticks;
  uint8_t stamina;
  uint8_t stamina_max;
  uint8_t spirit;
  uint8_t spirit_max;
  uint8_t food;
  uint8_t food_max;
  uint8_t rest;
  uint8_t rest_max;
  uint8_t pense_skill;
  uint8_t kini_skill;
  uint8_t inventory_count;
  uint8_t inventory[INVENTORY_MAX];
  uint8_t lamp_fuel;
  uint32_t story_flags;
  // 256-bit mask of world objects removed/taken from their initial locations (32 bytes)
  uint8_t taken_mask[32];
} SavePayload;

_Static_assert(sizeof(SavePayload) <= PERSIST_DATA_MAX_LENGTH,
               "SavePayload must fit inside Pebble 256-byte persist limit");

static uint8_t s_active_slot = 0;
static bool s_active_slot_loaded = false;

static inline bool slot_is_valid(uint8_t slot) {
  return (slot < SAVE_SLOT_COUNT) || (slot == SAVE_SLOT_SNAPSHOT);
}

static inline uint32_t slot_key(uint8_t slot) {
  return SAVE_SLOT_KEY_BASE + (uint32_t)slot;
}

static bool read_slot_payload(uint8_t slot, SavePayload *sp) {
  if (!slot_is_valid(slot)) return false;
  uint32_t key = slot_key(slot);
  if (!persist_exists(key)) return false;
  if (persist_read_data(key, sp, sizeof(*sp)) != (int)sizeof(*sp)) {
    return false;
  }
  return (sp->magic == SAVE_MAGIC && sp->version == SAVE_VERSION && sp->quester_id < 5);
}

bool save_system_get_slot_info(uint8_t slot, SaveSlotInfo *out_info) {
  if (out_info) memset(out_info, 0, sizeof(*out_info));
  SavePayload sp;
  if (!read_slot_payload(slot, &sp)) return false;
  if (out_info) {
    out_info->occupied = true;
    out_info->quester_id = sp.quester_id;
    out_info->current_day = sp.current_day;
    out_info->time_period = sp.time_period;
    out_info->room_id = sp.room_id;
    out_info->is_interior = (sp.is_interior != 0);
  }
  return true;
}

bool save_system_has_any_save(void) {
  if (save_system_get_slot_info(SAVE_SLOT_SNAPSHOT, NULL)) return true;
  for (uint8_t s = 0; s < SAVE_SLOT_COUNT; s++) {
    if (save_system_get_slot_info(s, NULL)) return true;
  }
  return false;
}

uint8_t save_system_find_empty_slot(void) {
  for (uint8_t s = 0; s < SAVE_SLOT_COUNT; s++) {
    if (!save_system_get_slot_info(s, NULL)) return s;
  }
  return SAVE_SLOT_NONE;
}

uint8_t save_system_get_active_slot(void) {
  if (!s_active_slot_loaded) {
    s_active_slot_loaded = true;
    if (persist_exists(SAVE_ACTIVE_SLOT_KEY)) {
      int v = persist_read_int(SAVE_ACTIVE_SLOT_KEY);
      if (v >= 0 && v < SAVE_SLOT_COUNT) {
        s_active_slot = (uint8_t)v;
      } else {
        s_active_slot = SAVE_SLOT_NONE;
      }
    } else {
      s_active_slot = 0;
    }
  }
  return s_active_slot;
}

void save_system_set_active_slot(uint8_t slot) {
  s_active_slot_loaded = true;
  s_active_slot = (slot < SAVE_SLOT_COUNT) ? slot : SAVE_SLOT_NONE;
  if (s_active_slot < SAVE_SLOT_COUNT) {
    persist_write_int(SAVE_ACTIVE_SLOT_KEY, (int)s_active_slot);
  }
}

bool save_system_save_slot(uint8_t slot, const GameContext *gc) {
  if (!slot_is_valid(slot)) return false;
  SavePayload sp;
  memset(&sp, 0, sizeof(sp));
  sp.magic = SAVE_MAGIC;
  sp.version = SAVE_VERSION;
  sp.quester_id = gc->stats.quester_id;
  sp.room_id = gc->room.room_id;
  sp.is_interior = gc->room.is_interior ? 1 : 0;
  sp.px_x = gc->player.px_x;
  sp.px_y = gc->player.px_y;
  sp.facing = gc->player.facing;
  sp.current_day = gc->stats.current_day;
  sp.time_period = gc->stats.time_period;
  sp.period_ticks = gc->stats.period_ticks;
  sp.stamina = gc->stats.stamina;
  sp.stamina_max = gc->stats.stamina_max;
  sp.spirit = gc->stats.spirit;
  sp.spirit_max = gc->stats.spirit_max;
  sp.food = gc->stats.food;
  sp.food_max = gc->stats.food_max;
  sp.rest = gc->stats.rest;
  sp.rest_max = gc->stats.rest_max;
  sp.pense_skill = gc->stats.pense_skill;
  sp.kini_skill = gc->stats.kini_skill;
  sp.inventory_count = gc->stats.inventory_count;
  memcpy(sp.inventory, gc->stats.inventory, INVENTORY_MAX);
  sp.lamp_fuel = gc->stats.lamp_fuel;
  // Pack 6-bit spirit_skills + custom marker in upper byte of story_flags (keeps SavePayload size identical!)
  sp.story_flags = (gc->stats.story_flags & 0x00FFFFFFu) | (1u << 30) |
                   (((uint32_t)(gc->stats.spirit_skills & SKILL_ALL_MASK)) << 24);

  for (int oid = 0; oid < MAX_WORLD_OBJECTS; oid++) {
    if (gc->obj_flags_y[oid] & 0x20) {
      sp.taken_mask[oid >> 3] |= (uint8_t)(1u << (oid & 7));
    }
  }

  bool ok = (persist_write_data(slot_key(slot), &sp, sizeof(sp)) == (int)sizeof(sp));
  if (ok && slot < SAVE_SLOT_COUNT) {
    save_system_set_active_slot(slot);
  }
  return ok;
}

bool save_system_load_slot(uint8_t slot, GameContext *gc) {
  SavePayload sp;
  if (!read_slot_payload(slot, &sp)) return false;

  world_data_init(gc, sp.quester_id);

  gc->stats.current_day = sp.current_day;
  gc->stats.time_period = sp.time_period;
  gc->stats.period_ticks = sp.period_ticks;
  gc->stats.stamina = sp.stamina;
  gc->stats.stamina_max = sp.stamina_max;
  gc->stats.spirit = sp.spirit;
  gc->stats.spirit_max = sp.spirit_max;
  gc->stats.food = sp.food;
  gc->stats.food_max = sp.food_max;
  gc->stats.rest = sp.rest;
  gc->stats.rest_max = sp.rest_max;
  gc->stats.pense_skill = sp.pense_skill;
  gc->stats.kini_skill = sp.kini_skill;
  gc->stats.inventory_count = (sp.inventory_count <= INVENTORY_MAX) ? sp.inventory_count : INVENTORY_MAX;
  memcpy(gc->stats.inventory, sp.inventory, INVENTORY_MAX);
  gc->stats.lamp_fuel = sp.lamp_fuel;
  gc->stats.story_flags = sp.story_flags & 0x00FFFFFFu;
  if (sp.story_flags & (1u << 30)) {
    gc->stats.spirit_skills = (uint8_t)((sp.story_flags >> 24) & SKILL_ALL_MASK);
  } else {
    gc->stats.spirit_skills = spirit_skills_for_limit(gc->stats.spirit_max);
  }

  // Reapply taken object flags
  for (int oid = 0; oid < MAX_WORLD_OBJECTS; oid++) {
    if (sp.taken_mask[oid >> 3] & (uint8_t)(1u << (oid & 7))) {
      gc->obj_flags_y[oid] = (uint8_t)((gc->obj_flags_y[oid] | 0x20) & ~0x40);
    }
  }

  world_sync_inventory_flags(gc);
  gc->player.px_x = sp.px_x;
  gc->player.px_y = sp.px_y;
  gc->player.facing = (sp.facing < 0) ? -1 : 1;
  gc->player.auto_walk_dir = 0;
  gc->player.shuba_deployed = false;
  gc->player.vy = 0;
  gc->player.motion = PSTATE_IDLE;
  world_load_room(gc, sp.room_id, sp.is_interior != 0);
  if (slot < SAVE_SLOT_COUNT) {
    save_system_set_active_slot(slot);
  }
  return true;
}

#define DEMO_INTRO_PREF_KEY    0x42545212u
#define SMOOTH_SCROLL_PREF_KEY 0x42545213u

bool save_system_get_demo_intro(void) {
  if (persist_exists(DEMO_INTRO_PREF_KEY)) {
    return persist_read_bool(DEMO_INTRO_PREF_KEY);
  }
  return true;
}

void save_system_set_demo_intro(bool enabled) {
  persist_write_bool(DEMO_INTRO_PREF_KEY, enabled);
}

bool save_system_get_smooth_scroll(void) {
  if (persist_exists(SMOOTH_SCROLL_PREF_KEY)) {
    return persist_read_bool(SMOOTH_SCROLL_PREF_KEY);
  }
  return true;
}

void save_system_set_smooth_scroll(bool enabled) {
  persist_write_bool(SMOOTH_SCROLL_PREF_KEY, enabled);
}

void save_system_clear_slot(uint8_t slot) {
  if (!slot_is_valid(slot)) return;
  persist_delete(slot_key(slot));
  if (slot < SAVE_SLOT_COUNT && save_system_get_active_slot() == slot) {
    save_system_set_active_slot(SAVE_SLOT_NONE);
  }
}
