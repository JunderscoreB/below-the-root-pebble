#pragma once
#include <pebble.h>

// Screen partitioning for touch-enabled PebbleOS watches:
// - emery  (Pebble Time 2):  200x228 rect  (HUD 20px, Viewport 200x160, Console 48px)
// - gabbro (Pebble Round 2): 260x260 round (HUD 50px top cap, Viewport 260x160 across equator, Console 50px bottom cap)
#define SCREEN_W          PBL_DISPLAY_WIDTH
#define SCREEN_H          PBL_DISPLAY_HEIGHT
#define HUD_Y             0
#if defined(PBL_ROUND)
  #define HUD_H           50
  #define VIEWPORT_Y      50
  #define VIEWPORT_W      260
  #define VIEWPORT_H      160
  #define CONSOLE_Y       210
  #define CONSOLE_H       50
#else
  #define HUD_H           20
  #define VIEWPORT_Y      20
  #define VIEWPORT_W      200
  #define VIEWPORT_H      160
  #define CONSOLE_Y       180
  #define CONSOLE_H       48
#endif

// Responsive 5-zone touch boundaries (symmetric on both 200x228 emery and 260x260 gabbro)
#define TOUCH_TOP_Y       (VIEWPORT_Y + 52)
#define TOUCH_BOT_Y       (VIEWPORT_Y + VIEWPORT_H - 24)
#define TOUCH_LEFT_X      (SCREEN_W / 3)
#define TOUCH_RIGHT_X     (SCREEN_W - (SCREEN_W / 3))

// Original room dimensions (40x20 tiles of 8x8px = 320x160px)
#define ROOM_COLS         40
#define ROOM_ROWS         20
#define ROOM_TILES        (ROOM_COLS * ROOM_ROWS)
#define ROOM_PX_W         (ROOM_COLS * 8)
#define ROOM_PX_H         (ROOM_ROWS * 8)
// True 20-row (160px) vertical stride across all 40x20 rooms (keeps row 0 & row 19 intact when scrolling)
#define ROOM_SCROLL_H     ROOM_PX_H
#define MAX_CAM_X         (ROOM_PX_W - VIEWPORT_W)  // 120px on emery, 60px on gabbro

#define WORLD_COLS        32
#define WORLD_ROWS        16
#define ROOM_COUNT        512
#define ROOM_RAW_SIZE     256
#define TITLE_ROOM_ID     0x09D

#define TILESET_SIZE      2304   // 256 color bytes + 256*8 bitmap bytes
#define SPRITE_SIZE       64     // 64 bytes -> 24x42px
#define QUESTER_FRAMES    25
#define NPC_FRAMES        3

#define NUM_ITEM_TYPES    15
#define MAX_WORLD_OBJECTS 255
#define INVENTORY_MAX     8

#define FRAME_INTERVAL_MS 33     // ~30 FPS
#define TICKS_PER_PERIOD  1200   // ~40 seconds per time-of-day period (~5.3 min/day)

// Item type indices (matching BTROOT.EXE 0x2011)
typedef enum {
  ITEM_SPIRIT_BELL = 0,
  ITEM_SPIRIT_LAMP = 1,
  ITEM_HONEYLAMP   = 2,
  ITEM_WAND_BEFAL  = 3,
  ITEM_ROAST_LAPAN = 4,
  ITEM_PAN_BREAD   = 5,
  ITEM_FRUITS_NUTS = 6,
  ITEM_SHUBA       = 7,
  ITEM_TOKEN       = 8,
  ITEM_TRENCHER    = 9,
  ITEM_WISSENBERRY = 10,
  ITEM_VINE_ROPE   = 11,
  ITEM_TEMPLE_KEY  = 12,
  ITEM_FALLA_KEY   = 13,
  ITEM_ELIXER      = 14,
} ItemType;

typedef enum {
  MODE_TITLE = 0,
  MODE_DEMO,
  MODE_PLAYING,
  MODE_EXAMINING,
  MODE_RESTING,
  MODE_KINIPORT_BODY,
} GameMode;

typedef enum {
  PSTATE_IDLE = 0,
  PSTATE_WALKING,
  PSTATE_JUMPING,
  PSTATE_FALLING,
  PSTATE_GLIDING,
  PSTATE_CLIMBING,
  PSTATE_CROUCHING,
  PSTATE_HURT,
} PlayerMotion;

typedef struct {
  uint16_t dest_room;
  uint8_t dest_x;
  uint8_t dest_y;
  bool dest_interior;
  bool valid;
} DoorInfo;

typedef struct {
  bool active;
  uint8_t sprite_type;       // 0..10
  uint8_t npc_id;            // unique 0..255
  int16_t px_x;              // center X in pixels
  int16_t px_y;              // feet bottom Y in pixels
  int16_t min_x;
  int16_t max_x;
  int8_t dir;                // -1 or +1
  int8_t facing;             // -1 facing left, +1 facing right
  uint8_t pause_timer;       // brief pause at patrol endpoints
  uint8_t anim_tick;
  uint8_t anim_frame;        // 0..2
  uint8_t faction;           // buf[226] low nibble: 0=checks Kindar trust, 1=checks Erdling trust
  uint8_t trust_req;         // buf[226] high nibble: required affinity (0..5)
  uint8_t kindar_speak[2];   // buf[232..233]: trusted dialogue lines 1..2
  uint8_t kindar_pense[2];   // buf[234..235]: trusted Pense emotion & message
  uint8_t erdling_speak[2];  // buf[236..237]: distrusted dialogue lines 1..2
  uint8_t erdling_pense[2];  // buf[238..239]: distrusted Pense emotion & message
  uint8_t offer_item;
  uint8_t frames[NPC_FRAMES * SPRITE_SIZE];
} NpcState;

typedef struct {
  uint16_t room_id;
  bool is_interior;
  bool is_underground;
  bool is_dark;
  bool nid_offered;          // true if inhabitant offered a nid in this room
  bool shop_paid;            // true after paying merchant 1 Token via BUY (BTROOT.EXE 0x8E42)
  bool guard_pass;           // true after bribing Guard 0x34 (0x160) or Guard 0x35 (0x020)
  uint8_t raw[ROOM_RAW_SIZE];
  uint8_t tilemap[ROOM_TILES];     // 40x20 decompressed tile IDs (with objects stamped)
  uint8_t color_overrides[4];      // [0]=77..b3, [1]=52..58, [2]=59..72, [3]=73..76
  uint8_t lock_flag;
  DoorInfo doors[3];
  NpcState npc;
} RoomState;

typedef struct {
  int16_t px_x;              // center X (0..319)
  int16_t px_y;              // feet bottom Y (8..160)
  int16_t vx;
  int16_t vy;                // 1/4 px/frame fixed-point vertical velocity
  int16_t y_sub;             // 1/4 pixel vertical accumulator
  int16_t glide_x_sub;       // 1/4 pixel horizontal glide accumulator (exact 1:1 45° lockstep)
  int8_t facing;             // -1 left, +1 right
  int8_t auto_walk_dir;      // -1 left, 0 stopped, +1 right (tap-to-walk)
  bool is_running;           // false = normal walk (2px/f), true = fast run (4px/f)
  int8_t climb_dir;          // -1 climbing up, 0 holding vine, +1 climbing down
  uint8_t climb_px_accum;    // tracks 8px climb steps for BTROOT.EXE 0x1612 exertion
  PlayerMotion motion;
  uint8_t anim_tick;
  uint8_t sprite_frame;      // 0..24 within active quester
  int16_t fall_accum_px;     // total pixels fallen since leaving ground/glide/vine
  uint8_t jump_arc_frames;   // remaining frames of horizontal jump arc before straight drop
  uint8_t jump_hang_frames;  // stamina-scaled peak hang frames (BTROOT.EXE 0x12AA)
  bool jumped_forward;       // true when player jumped horizontally -> auto-run on landing
  bool stop_on_land;         // true when opposite dir pressed mid-jump -> stop standing on landing
  uint8_t hurt_timer;        // countdown frames in PSTATE_HURT (rubbing head + stars)
  bool bonked_in_air;        // hit a wall/bush mid-jump -> rub head on landing
  bool has_shuba;
  bool shuba_deployed;
} PlayerState;

// Persistent story & progression flags stored in RpgStats::story_flags (bits 0..23)
// Bits 0..4:   5 Spiritual Leaders visited (0x3C, 0x3F, 0x48, 0x33, 0x4A)
// Bits 5..14:  10 Forest Animals pensed (0x58, 0x5B, 0x5E, 0x60, 0x61, 0x63, 0x64, 0x67, 0x69, 0x76)
enum {
  STORY_FLAG_FALLA_PERM   = (1u << 15), // Spoke to D'ol Falla (0x047) -> allowed to take Falla's Key
  STORY_FLAG_GUARD1_PERM  = (1u << 16), // Bribed Guard 0x34 twice -> permanent entry to 0x000
  STORY_FLAG_GUARD1_ONCE  = (1u << 17), // Bribed Guard 0x34 once
  STORY_DREAM_SHIFT       = 18,         // 2-bit Sky-Nid dream state: 0=none, 1=ready, 2=in dream (0x0BE/0x0BF)
  STORY_DREAM_MASK        = (3u << 18),
};

// Individual Spirit skill unlock bitmask (allows independent progression & debug toggling)
enum {
  SKILL_PENSE_EMOTION  = (1u << 0), // Spirit Limit 5  (1 Sp)
  SKILL_PENSE_MESSAGE  = (1u << 1), // Spirit Limit 10 (1 Sp)
  SKILL_HEAL           = (1u << 2), // Spirit Limit 15 (5 Sp)
  SKILL_GRUNSPREKE     = (1u << 3), // Spirit Limit 20 (2 Sp)
  SKILL_KINIPORT_TOOLS = (1u << 4), // Spirit Limit 25 (5 Sp)
  SKILL_KINIPORT_BODY  = (1u << 5), // Spirit Limit 30 (10 Sp)
  SKILL_ALL_MASK       = 0x3Fu,
};

static inline uint8_t spirit_skills_for_limit(uint8_t spirit_max) {
  uint8_t m = 0;
  if (spirit_max >= 5)  m |= SKILL_PENSE_EMOTION;
  if (spirit_max >= 10) m |= SKILL_PENSE_MESSAGE;
  if (spirit_max >= 15) m |= SKILL_HEAL;
  if (spirit_max >= 20) m |= SKILL_GRUNSPREKE;
  if (spirit_max >= 25) m |= SKILL_KINIPORT_TOOLS;
  if (spirit_max >= 30) m |= SKILL_KINIPORT_BODY;
  return m;
}

typedef struct {
  uint8_t quester_id;        // 0=Neric, 1=Genaa, 2=Herd, 3=Pomma, 4=Charn
  bool is_erdling;
  uint8_t current_day;       // 1..50
  uint8_t time_period;       // 0..7
  uint16_t period_ticks;
  uint8_t stamina;
  uint8_t stamina_max;
  uint8_t spirit;
  uint8_t spirit_max;
  uint8_t spirit_skills;     // Bitmask of unlocked SKILL_* powers
  uint8_t food;
  uint8_t food_max;
  uint8_t rest;
  uint8_t rest_max;
  uint8_t exertion;          // BTROOT.EXE 0x8ABE exertion accumulator -> drains Food/Rest on underflow
  uint8_t pense_skill;
  uint8_t kini_skill;
  uint8_t inventory_count;
  uint8_t inventory[INVENTORY_MAX]; // ItemType values (0..14)
  uint8_t lamp_fuel;         // room transitions remaining for lit Honeylamp
  uint32_t story_flags;
  bool has_spirit_lamp;
  bool has_temple_key;
  bool has_falla_key;
} RpgStats;

// Lightweight cached neighbor room for 2x2 seamless smooth scrolling (~880 bytes each)
typedef struct {
  uint16_t room_id;
  bool valid;
  bool is_dark;
  uint8_t color_overrides[4];
  uint8_t tilemap[ROOM_TILES];
  // Cached NPC preview so smooth scrolling renders NPCs/patrols before crossing room seams
  // and keeps ephemeral enemy presence locked while a room is visible on screen
  bool npc_active;
  uint8_t npc_lock_flag;
  int16_t npc_px_x;
  int16_t npc_px_y;
  int8_t npc_facing;
  uint8_t npc_frame0[SPRITE_SIZE];
} SmoothRoomSlot;

typedef struct {
  GameMode mode;
  int16_t cam_x;             // Room-relative X (0..MAX_CAM_X classic; signed in smooth mode)
  int16_t cam_target_x;      // Smooth target X for player tracking or UP/DOWN look pan
  int16_t cam_y;             // Room-relative Y (0 classic; signed in smooth mode)
  int16_t cam_target_y;      // Smooth target Y
  bool cam_manual;           // true while user is manually peeking across the room
  bool smooth_scroll;        // User setting: true = seamless 2D scrolling, false = classic flip-screen
  int16_t examine_x;         // crosshair X in viewport (0..VIEWPORT_W-1)
  int16_t examine_y;         // crosshair Y in viewport (0..VIEWPORT_H-1)
  PlayerState player;
  RpgStats stats;
  RoomState room;
  SmoothRoomSlot smooth_cache[4]; // Up to 4 neighboring rooms cached for seamless 2x2 scrolling
  uint8_t smooth_cache_next;
  // Active tileset in RAM (2,304 bytes)
  bool tileset_is_underground;
  uint8_t tile_colors[256];
  uint8_t tile_bitmaps[256 * 8];
  // Active quester's 25 frames in RAM (1,600 bytes)
  uint8_t quester_sprites[QUESTER_FRAMES * SPRITE_SIZE];
  // Runtime world object state (768 bytes, copied from world_meta.bin)
  uint8_t obj_room_lo[256];
  uint8_t obj_x[256];
  uint8_t obj_flags_y[256];
  uint8_t item_ranges[16];
  uint8_t ext_bitmap[64];
  uint16_t string_count;
  bool debug_noclip;         // Debug toggle: walk through walls, barriers & locked doors
  bool debug_god_mode;       // Debug toggle: never hungry/tired & zero health/stamina loss when hurt
  bool debug_no_sentries;    // Debug toggle: disable hostile Salaat/Nekom sentry kidnaps & attacks
  bool debug_air_vine_grab;  // Debug toggle: allow UP/DOWN to grab vines/ladders in mid-air
  bool is_sample_quest;      // True when running full 1984 Sample Quest preview
  uint8_t console_page;
  uint8_t console_page_count;
  bool console_hide_time;    // Hide persistent bottom-center time of day for dialogs / multi-line text
  char console_text[192];
} GameContext;
