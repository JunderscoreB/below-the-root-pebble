#pragma once
#include "game_types.h"

#define SAVE_SLOT_COUNT    5    // Manual save slots 0..4
#define SAVE_SLOT_SNAPSHOT 5    // Dedicated auto-save snapshot written on app exit
#define SAVE_SLOT_NONE     0xFF

typedef struct {
  bool occupied;
  uint8_t quester_id;
  uint8_t current_day;
  uint8_t time_period;
  uint16_t room_id;
  bool is_interior;
} SaveSlotInfo;

// Check if at least one valid saved quest exists across the 5 slots
bool save_system_has_any_save(void);

// Inspect metadata for slot (0..SAVE_SLOT_COUNT-1) without modifying GameContext
bool save_system_get_slot_info(uint8_t slot, SaveSlotInfo *out_info);

// Find first empty slot (0..4), or SAVE_SLOT_NONE if all 5 slots are occupied
uint8_t save_system_find_empty_slot(void);

// Get/set currently active save slot (0..4, or SAVE_SLOT_NONE if unsaved)
uint8_t save_system_get_active_slot(void);
void save_system_set_active_slot(uint8_t slot);

// Serialize active quest state (< 256 bytes) into slot (0..4)
bool save_system_save_slot(uint8_t slot, const GameContext *gc);

// Restore saved quest from slot (0..4) into gc
bool save_system_load_slot(uint8_t slot, GameContext *gc);

// Delete saved quest in slot (0..4)
void save_system_clear_slot(uint8_t slot);

// Persisted 1984 Demo Intro toggle (defaults to true / ON)
bool save_system_get_demo_intro(void);
void save_system_set_demo_intro(bool enabled);

// Persisted Smooth Scrolling toggle (defaults to true / Smooth)
bool save_system_get_smooth_scroll(void);
void save_system_set_smooth_scroll(bool enabled);
