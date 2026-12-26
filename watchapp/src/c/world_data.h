#pragma once
#include "game_types.h"

// Initialize static metadata and setup a new quest for quester_id (0..4)
void world_data_init(GameContext *gc, uint8_t quester_id);

// Reload active quester sprites (used after loading a saved game)
void world_load_quester_sprites(GameContext *gc, uint8_t quester_id);

// Get starting Nid room & (x,y) tile for quester_id (0..4)
void world_get_quester_start(uint8_t quester_id, uint16_t *out_room,
                             uint8_t *out_x, uint8_t *out_y);

// Check if an exterior room exists on the 32x16 Green-Sky world grid (0x1E38)
bool world_exterior_room_exists(const GameContext *gc, uint16_t room_id);

// Load, decompress, stamp objects, and spawn NPC for room_id (0..511)
void world_load_room(GameContext *gc, uint16_t room_id, bool is_interior);

// Refresh room darkness flag based on Spirit Lamp / lit Honeylamp
void world_update_room_lighting(GameContext *gc);

// Tile collision rules from BTROOT.EXE 0x0BD6, 0x1422, 0x14A9, 0x0EE9, 0x698A
bool tile_is_solid(uint8_t tid, bool is_crouching);
bool tile_is_hard_wall(uint8_t tid); // 0x07, 0x08, 0x52 (BTROOT.EXE 0x16A9)
bool tile_is_bush(uint8_t tid);      // 0x1C bramble/bush (BTROOT.EXE 0x161F)
bool tile_is_wall(uint8_t tid);
bool tile_is_water(uint8_t tid);
bool tile_is_bed(uint8_t tid);
bool tile_is_climbable(uint8_t tid);
int8_t tile_door_slot(uint8_t tid); // returns 0..2 if doorway (0xBA..0xBC), else -1

// Helper to query tile at (col, row) safely
uint8_t room_get_tile(const RoomState *room, int col, int row);

// Lookup item type (0..14) from object ID (0..254)
int8_t world_object_item_type(const GameContext *gc, uint8_t obj_id);

// Human-readable names
const char *world_item_name(uint8_t item_type);
const char *world_quester_name(uint8_t quester_id);
const char *world_quester_traits(uint8_t quester_id);
const char *world_quester_summary(uint8_t quester_id);
const char *world_time_period_name(uint8_t period);

// Extra UI/lore string IDs stored at the end of WORLD_META_BIN (after the 187 game strings)
#define META_STR_TRAIT_BASE   188 // 188..192 (5 quester trait lines)
#define META_STR_QUESTER_BASE 193 // 193..197 (5 quester names)
#define META_STR_ITEM_BASE    198 // 198..212 (15 item names)
#define META_STR_COPYRIGHT    213
#define META_STR_DEMO_1       214
#define META_STR_DEMO_2       215
#define META_STR_VICTORY      216
#define META_STR_SOURCE       217 // Source platform label written by the repacker (e.g. "Commodore 64")

// Original 1984 platform the game assets were repacked from
typedef enum {
  SOURCE_DOS = 0,
  SOURCE_C64,
  SOURCE_APPLE2,
} SourcePlatform;

const char *world_source_platform_name(void);
SourcePlatform world_source_platform(void);

// Load one of the strings (1..216) from flash into buf
void world_load_string(const GameContext *gc, uint8_t str_id, char *buf, size_t buf_size);

// Find a visible world object near tile (tx, ty) in current room; returns obj_id or -1
int16_t world_find_object_near(const GameContext *gc, int tx, int ty, int radius);

// Find ANY visible world object in current room (for Kiniport); returns obj_id or -1
int16_t world_find_any_object_in_room(const GameContext *gc);

// Find a world object strictly visible inside the current viewport (active room + visible smooth neighbors)
int16_t world_find_visible_object(const GameContext *gc);

// Smooth scrolling room bounds & 2x2 neighbor cache
void world_get_scroll_bounds(const GameContext *gc, int *min_c, int *max_c,
                             int *min_r, int *max_r, bool *wrap_x);
bool world_can_scroll_to_room(const GameContext *gc, uint16_t target_room);
void world_sync_smooth_cache(GameContext *gc);
void world_cache_current_room(GameContext *gc);
void world_refresh_hostile_on_save(GameContext *gc);
void world_refresh_ephemeral_npcs(GameContext *gc);
const SmoothRoomSlot *world_find_smooth_slot(const GameContext *gc, uint16_t room_id);
void world_invalidate_smooth_cache(GameContext *gc);

// Pick up object obj_id from current room into inventory; returns true if taken
bool world_take_object(GameContext *gc, uint8_t obj_id);

// Drop inventory slot idx into the current room at player's feet; returns true if dropped
bool world_drop_inventory_item(GameContext *gc, uint8_t inv_idx);

// Consume/remove inventory slot idx (after eating, lighting lamp, or using rope)
void world_remove_inventory_item(GameContext *gc, uint8_t inv_idx);

// Sync boolean item flags (has_shuba, has_spirit_lamp, keys) from inventory[]
void world_sync_inventory_flags(GameContext *gc);
