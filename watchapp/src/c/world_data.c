#include "world_data.h"
#include <string.h>

// Offsets inside WORLD_META_BIN (see tools/pack_pebble_assets.py)
#define META_OFF_EXT_BITMAP   0
#define META_OFF_INIT_OBJECTS 64
#define META_OFF_ITEM_RANGES  832
#define META_OFF_QUESTER_STAT 848
#define META_OFF_STR_COUNT    918
#define META_OFF_STR_OFFSETS  920

static const uint8_t s_overlay_table[8] = {
  0x01, 0xB4, 0xB7, 0x01, 0xBA, 0xBB, 0xBC, 0x01
};

static const char *s_time_names[8] = {
  "Early Morning",
  "Late Morning",
  "Early Afternoon",
  "Late Afternoon",
  "Early Evening",
  "Late Evening",
  "Midnight",
  "Late Night",
};

// Small rotating buffer for flash-backed UI metadata strings (item/quester names, traits, stats)
static char s_meta_str_ring[4][72];
static uint8_t s_meta_str_ring_idx = 0;

static const char *load_meta_str_cached(uint8_t str_id, const char *fallback) {
  char *slot = s_meta_str_ring[s_meta_str_ring_idx & 3];
  s_meta_str_ring_idx = (uint8_t)((s_meta_str_ring_idx + 1) & 3);
  slot[0] = '\0';
  world_load_string(NULL, str_id, slot, sizeof(s_meta_str_ring[0]));
  if (slot[0] == '\0') {
    snprintf(slot, sizeof(s_meta_str_ring[0]), "%s", fallback);
  }
  return slot;
}

static void load_tileset(GameContext *gc, bool underground) {
  ResHandle h = resource_get_handle(RESOURCE_ID_TILESETS_BIN);
  uint32_t offset = underground ? TILESET_SIZE : 0;
  resource_load_byte_range(h, offset, gc->tile_colors, 256);
  resource_load_byte_range(h, offset + 256, gc->tile_bitmaps, 256 * 8);
  gc->tileset_is_underground = underground;
}

void world_load_quester_sprites(GameContext *gc, uint8_t quester_id) {
  if (quester_id > 4) quester_id = 0;
  ResHandle h = resource_get_handle(RESOURCE_ID_SPRITES_BIN);
  uint32_t offset = (uint32_t)(34 + (uint32_t)quester_id * QUESTER_FRAMES) * SPRITE_SIZE;
  resource_load_byte_range(h, offset, gc->quester_sprites, QUESTER_FRAMES * SPRITE_SIZE);
}

// Scrub stray disconnected upper-row artifacts (e.g. leftover 0x03 fill in Apple II snake/spider)
// separated from the animal sprite body by >= 5 blank rows.
static void scrub_creature_upper_artifact(uint8_t *spr64) {
  bool seen_body = false;
  int blank_run = 0;
  for (int gr = 41; gr >= 0; gr--) {
    int half = (gr < 21) ? 0 : 1;
    int row = (half == 0) ? gr : (gr - 21);
    int base_n = half * 64 + row * 3;
    bool row_nz = false;
    for (int col = 0; col < 3; col++) {
      int nidx = base_n + col;
      uint8_t bv = spr64[nidx >> 1];
      uint8_t nib = (nidx & 1) ? (bv & 0x0F) : ((bv >> 4) & 0x0F);
      if (nib != 0) {
        row_nz = true;
        break;
      }
    }
    if (row_nz) {
      seen_body = true;
      blank_run = 0;
    } else if (seen_body) {
      blank_run++;
      if (blank_run >= 5) {
        for (int cr = 0; cr <= gr; cr++) {
          int ch = (cr < 21) ? 0 : 1;
          int crow = (ch == 0) ? cr : (cr - 21);
          int cbase = ch * 64 + crow * 3;
          for (int col = 0; col < 3; col++) {
            int cn = cbase + col;
            if (cn & 1) spr64[cn >> 1] &= 0xF0;
            else spr64[cn >> 1] &= 0x0F;
          }
        }
        break;
      }
    }
  }
}

static void load_npc_sprites(NpcState *npc, uint8_t sprite_type) {
  if (sprite_type > 10) sprite_type = 0;
  uint32_t sprite_idx = 1 + (uint32_t)sprite_type * 3;
  ResHandle h = resource_get_handle(RESOURCE_ID_SPRITES_BIN);
  resource_load_byte_range(h, sprite_idx * SPRITE_SIZE, npc->frames, NPC_FRAMES * SPRITE_SIZE);
  if (sprite_type >= 6 && sprite_type <= 9) {
    for (int f = 0; f < NPC_FRAMES; f++) {
      scrub_creature_upper_artifact(&npc->frames[f * SPRITE_SIZE]);
    }
  }
}

void world_get_quester_start(uint8_t quester_id, uint16_t *out_room,
                             uint8_t *out_x, uint8_t *out_y) {
  if (quester_id > 4) quester_id = 0;
  ResHandle meta = resource_get_handle(RESOURCE_ID_WORLD_META_BIN);
  uint8_t qblk[14];
  resource_load_byte_range(meta, META_OFF_QUESTER_STAT + quester_id * 14, qblk, 14);
  if (out_room) *out_room = (uint16_t)(qblk[10] | ((uint16_t)qblk[11] << 8));
  if (out_x) *out_x = qblk[12];
  if (out_y) *out_y = qblk[13];
}

void world_sync_inventory_flags(GameContext *gc) {
  gc->player.has_shuba = false;
  gc->stats.has_spirit_lamp = false;
  gc->stats.has_temple_key = false;
  gc->stats.has_falla_key = false;
  for (uint8_t i = 0; i < gc->stats.inventory_count; i++) {
    uint8_t t = gc->stats.inventory[i];
    if (t == ITEM_SHUBA) gc->player.has_shuba = true;
    else if (t == ITEM_SPIRIT_LAMP) gc->stats.has_spirit_lamp = true;
    else if (t == ITEM_TEMPLE_KEY) gc->stats.has_temple_key = true;
    else if (t == ITEM_FALLA_KEY) gc->stats.has_falla_key = true;
  }
}

void world_data_init(GameContext *gc, uint8_t quester_id) {
  if (quester_id > 4) quester_id = 0;
  ResHandle meta = resource_get_handle(RESOURCE_ID_WORLD_META_BIN);

  resource_load_byte_range(meta, META_OFF_EXT_BITMAP, gc->ext_bitmap, 64);
  resource_load_byte_range(meta, META_OFF_INIT_OBJECTS, gc->obj_room_lo, 256);
  resource_load_byte_range(meta, META_OFF_INIT_OBJECTS + 256, gc->obj_x, 256);
  resource_load_byte_range(meta, META_OFF_INIT_OBJECTS + 512, gc->obj_flags_y, 256);
  resource_load_byte_range(meta, META_OFF_ITEM_RANGES, gc->item_ranges, 16);

  uint8_t cnt_buf[2] = {0, 0};
  resource_load_byte_range(meta, META_OFF_STR_COUNT, cnt_buf, 2);
  gc->string_count = (uint16_t)(cnt_buf[0] | ((uint16_t)cnt_buf[1] << 8));

  uint8_t qblk[14];
  resource_load_byte_range(meta, META_OFF_QUESTER_STAT + quester_id * 14, qblk, 14);

  RpgStats *st = &gc->stats;
  memset(st, 0, sizeof(*st));
  st->quester_id = quester_id;
  // Per BTROOT.TXT: Herd (2) and Charn (4) are Erdlings; Neric (0), Genaa (1), Pomma (3) are Kindar
  st->is_erdling = (quester_id == 2 || quester_id == 4);
  st->current_day = 1;
  st->time_period = 0;
  st->period_ticks = 0;
  st->spirit = qblk[0];
  st->food = qblk[1];
  st->rest = qblk[2];
  st->stamina = qblk[3];
  st->stamina_max = qblk[3];
  st->spirit_max = qblk[4];
  st->spirit_skills = spirit_skills_for_limit(st->spirit_max);
  st->pense_skill = qblk[5];
  st->kini_skill = qblk[6];
  st->food_max = qblk[7];
  st->rest_max = qblk[8];
  st->exertion = 255;

  // Authentic 1984 BTROOT: questers start with an EMPTY inventory!
  // Your starting Shuba, Food, and 3 Tokens are placed right inside your Home Nid to pick up.
  st->inventory_count = 0;
  world_sync_inventory_flags(gc);

  load_tileset(gc, false);
  world_load_quester_sprites(gc, quester_id);
}

bool world_exterior_room_exists(const GameContext *gc, uint16_t room_id) {
  if (room_id >= ROOM_COUNT) return false;
  uint16_t word_idx = room_id >> 4;
  uint16_t word = (uint16_t)(gc->ext_bitmap[word_idx * 2] |
                             ((uint16_t)gc->ext_bitmap[word_idx * 2 + 1] << 8));
  uint16_t mask = (uint16_t)(0x8000u >> (room_id & 0x0F));
  return (word & mask) != 0;
}

int8_t world_object_item_type(const GameContext *gc, uint8_t obj_id) {
  for (int i = 0; i < NUM_ITEM_TYPES; i++) {
    if (obj_id >= gc->item_ranges[i] && obj_id < gc->item_ranges[i + 1]) {
      return (int8_t)i;
    }
  }
  return -1;
}

const char *world_item_name(uint8_t item_type) {
  if (item_type >= NUM_ITEM_TYPES) return "Item";
  return load_meta_str_cached((uint8_t)(META_STR_ITEM_BASE + item_type), "Item");
}

const char *world_quester_name(uint8_t quester_id) {
  if (quester_id >= 5) return "Quester";
  return load_meta_str_cached((uint8_t)(META_STR_QUESTER_BASE + quester_id), "Quester");
}

// Builds repacked before the source label existed were DOS-only, so default to DOS.
const char *world_source_platform_name(void) {
  return load_meta_str_cached(META_STR_SOURCE, "DOS / IBM PC");
}

SourcePlatform world_source_platform(void) {
  const char *name = world_source_platform_name();
  if (strncmp(name, "Commodore", 9) == 0) return SOURCE_C64;
  if (strncmp(name, "Apple", 5) == 0) return SOURCE_APPLE2;
  return SOURCE_DOS;
}

const char *world_quester_traits(uint8_t quester_id) {
  if (quester_id >= 5) return "";
  return load_meta_str_cached((uint8_t)(META_STR_TRAIT_BASE + quester_id), "");
}

const char *world_quester_summary(uint8_t quester_id) {
  if (quester_id >= 5) return "";
  char *slot = s_meta_str_ring[s_meta_str_ring_idx & 3];
  s_meta_str_ring_idx = (uint8_t)((s_meta_str_ring_idx + 1) & 3);
  ResHandle meta = resource_get_handle(RESOURCE_ID_WORLD_META_BIN);
  if (!meta || resource_size(meta) < META_OFF_QUESTER_STAT + 5 * 14) {
    slot[0] = '\0';
    return slot;
  }
  uint8_t qblk[14] = {0};
  resource_load_byte_range(meta, META_OFF_QUESTER_STAT + (uint32_t)quester_id * 14u, qblk, 14);
  const char *kind = (quester_id == 2 || quester_id == 4) ? "Erdling" : "Kindar";
  snprintf(slot, sizeof(s_meta_str_ring[0]),
           "%s | Stam %u | Food %u | Rest %u | Spir %u | Trust K:%u E:%u",
           kind, (unsigned)qblk[3], (unsigned)qblk[1], (unsigned)qblk[2],
           (unsigned)qblk[0], (unsigned)qblk[5], (unsigned)qblk[6]);
  return slot;
}

const char *world_time_period_name(uint8_t period) {
  return s_time_names[period & 7];
}

void world_load_string(const GameContext *gc, uint8_t str_id, char *buf, size_t buf_size) {
  if (buf_size == 0) return;
  buf[0] = '\0';
  if (str_id == 0) return;
  ResHandle meta = resource_get_handle(RESOURCE_ID_WORLD_META_BIN);
  if (!meta || resource_size(meta) < META_OFF_STR_OFFSETS) return;

  uint16_t str_count = 0;
  if (gc && gc->string_count > 0) {
    str_count = gc->string_count;
  } else {
    uint8_t cnt_buf[2] = {0, 0};
    resource_load_byte_range(meta, META_OFF_STR_COUNT, cnt_buf, 2);
    str_count = (uint16_t)(cnt_buf[0] | ((uint16_t)cnt_buf[1] << 8));
  }
  if (str_id > str_count) return;

  uint16_t idx = (uint16_t)(str_id - 1);
  uint8_t off_buf[2] = {0, 0};
  resource_load_byte_range(meta, META_OFF_STR_OFFSETS + idx * 2, off_buf, 2);
  uint16_t rel_off = (uint16_t)(off_buf[0] | ((uint16_t)off_buf[1] << 8));
  uint32_t blob_start = META_OFF_STR_OFFSETS + (uint32_t)str_count * 2;
  size_t to_read = buf_size - 1;
  resource_load_byte_range(meta, blob_start + rel_off, (uint8_t *)buf, to_read);
  buf[to_read] = '\0';
}

static void stamp_objects_into_tilemap(const GameContext *gc, uint16_t room_id, uint8_t *tilemap) {
  for (int oid = 0; oid < MAX_WORLD_OBJECTS; oid++) {
    uint8_t b3 = gc->obj_flags_y[oid];
    if (!(b3 & 0x40) || (b3 & 0x20)) continue;
    uint16_t r = (uint16_t)gc->obj_room_lo[oid] | (uint16_t)((b3 & 0x80) << 1);
    if (r != room_id) continue;
    uint8_t ox = gc->obj_x[oid];
    uint8_t oy = b3 & 0x1F;
    int pos = (int)oy * ROOM_COLS + (int)ox;
    if (pos < 0 || pos + 1 >= ROOM_TILES) continue;
    int8_t itype = world_object_item_type(gc, (uint8_t)oid);
    if (itype < 0) continue;
    uint8_t tile_base = (uint8_t)(0xFD - (uint8_t)itype * 2);
    tilemap[pos] = tile_base;
    tilemap[pos + 1] = (uint8_t)(tile_base + 1);
  }
}

static void stamp_room_objects(GameContext *gc) {
  stamp_objects_into_tilemap(gc, gc->room.room_id, gc->room.tilemap);
}

static void decode_raw_tilemap(const uint8_t *raw, uint8_t *tilemap) {
  memset(tilemap, 0, ROOM_TILES);
  // Stage 1: RLE base tilemap (BTROOT.EXE 0x0471)
  int si = 1;
  int di = 0;
  while (di < ROOM_TILES && si < ROOM_RAW_SIZE) {
    uint8_t b = raw[si++];
    if ((b & 0x80) == 0) {
      tilemap[di++] = b;
      if (si < ROOM_RAW_SIZE && raw[si] == 0xE0) break;
    } else {
      uint8_t tile = b & 0x7F;
      if (si >= ROOM_RAW_SIZE) break;
      int count = (int)raw[si++] + 1;
      for (int k = 0; k < count && di < ROOM_TILES; k++) {
        tilemap[di++] = tile;
      }
      if (di >= ROOM_TILES) break;
    }
  }
  // Stage 2: Overlay stamps (BTROOT.EXE 0x03BB)
  while (si < ROOM_RAW_SIZE) {
    uint8_t cmd = raw[si++];
    if (cmd == 0xE0) break;
    uint8_t count = cmd & 0x1F;
    uint8_t op = cmd & 0xE0;
    if (op == 0xE0) break;
    if (si + 2 > ROOM_RAW_SIZE) break;
    uint16_t addr = (uint16_t)(raw[si] | ((uint16_t)raw[si + 1] << 8));
    si += 2;
    uint16_t pos = (uint16_t)(addr - 0xC000u);
    if (op == 0x60) {
      for (uint8_t k = 0; k < count && si < ROOM_RAW_SIZE; k++) {
        uint8_t t = raw[si++];
        if (pos < ROOM_TILES) tilemap[pos] = t;
        if ((uint16_t)(pos + 1) < ROOM_TILES) tilemap[pos + 1] = (uint8_t)(t + 1);
        pos = (uint16_t)(pos + 2);
      }
    } else {
      uint8_t base_tile = s_overlay_table[op >> 5];
      bool inc_col = ((int8_t)base_tile < (int8_t)0xBA);
      for (uint8_t r = 0; r < count; r++) {
        uint8_t t = base_tile;
        for (int c = 0; c < 3; c++) {
          if (pos < ROOM_TILES) tilemap[pos] = t;
          pos++;
          if (inc_col) t++;
        }
        pos = (uint16_t)(pos + 37);
      }
    }
  }
}

void world_invalidate_smooth_cache(GameContext *gc) {
  for (int i = 0; i < 4; i++) {
    gc->smooth_cache[i].valid = false;
  }
}

typedef enum {
  COMPLEX_NONE = 0,
  COMPLEX_UG_ENTRANCE,  // 0x000, 0x020 (col 0, rows 0..1)
  COMPLEX_NID_0C,       // 0x00C, 0x00D (cols 12..13, row 0)
  COMPLEX_HOUSE_11,     // 0x011, 0x012 (cols 17..18, row 0)
  COMPLEX_SHOP_39,      // 0x039, 0x03A (cols 25..26, row 1)
  COMPLEX_VINE_PALACE,  // 0x047..0x049 (cols 7..9, row 2)
  COMPLEX_FORGOTTEN,    // 0x04A, 0x04B (cols 10..11, row 2)
  COMPLEX_GRAND_HALL,   // 0x05B..0x05F (cols 27..31, row 2)
  COMPLEX_TEMPLE,       // 0x073..0x075 (row 3) + 0x092..0x095 (row 4)
  COMPLEX_CLOUD_DREAM,  // 0x0BE, 0x0BF (cols 30..31, row 5)
  COMPLEX_RAAMO_CAVERN, // 0x1D0 (col 16, row 14) + 0x1EE..0x1F0 (cols 14..16, row 15)
} InteriorComplexId;

static InteriorComplexId get_interior_complex(uint16_t rid) {
  switch (rid) {
    case 0x000: case 0x020: return COMPLEX_UG_ENTRANCE;
    case 0x00C: case 0x00D: return COMPLEX_NID_0C;
    case 0x011: case 0x012: return COMPLEX_HOUSE_11;
    case 0x039: case 0x03A: return COMPLEX_SHOP_39;
    case 0x047: case 0x048: case 0x049: return COMPLEX_VINE_PALACE;
    case 0x04A: case 0x04B: return COMPLEX_FORGOTTEN;
    case 0x05B: case 0x05C: case 0x05D: case 0x05E: case 0x05F: return COMPLEX_GRAND_HALL;
    case 0x073: case 0x074: case 0x075:
    case 0x092: case 0x093: case 0x094: case 0x095: return COMPLEX_TEMPLE;
    case 0x0BE: case 0x0BF: return COMPLEX_CLOUD_DREAM;
    case 0x1D0: case 0x1EE: case 0x1EF: case 0x1F0: return COMPLEX_RAAMO_CAVERN;
    default: return COMPLEX_NONE;
  }
}

bool world_can_scroll_to_room(const GameContext *gc, uint16_t target_room) {
  if (target_room >= ROOM_COUNT) return false;
  uint16_t cur = gc->room.room_id;
  if (cur == TITLE_ROOM_ID) {
    return (target_room == TITLE_ROOM_ID || target_room == 0x09E);
  }
  if (cur == 0x09E || cur == 0x07E || cur == 0x07D) {
    return (target_room == TITLE_ROOM_ID || target_room == 0x09E ||
            target_room == 0x07E || target_room == 0x07D);
  }
  if (!gc->room.is_interior) {
    return (target_room / WORLD_COLS) <= 11;
  }
  InteriorComplexId cid = get_interior_complex(cur);
  if (cur >= 0x180 && cid == COMPLEX_NONE) {
    if (world_exterior_room_exists(gc, cur)) {
      return (target_room >= 0x180 && get_interior_complex(target_room) == COMPLEX_NONE);
    }
    return (target_room == cur);
  }
  if (cid == COMPLEX_NONE) return (target_room == cur);
  return (get_interior_complex(target_room) == cid);
}

void world_get_scroll_bounds(const GameContext *gc, int *min_c, int *max_c,
                             int *min_r, int *max_r, bool *wrap_x) {
  uint16_t rid = gc->room.room_id;
  int cur_c = (int)(rid % WORLD_COLS);
  int cur_r = (int)(rid / WORLD_COLS);

  // Default: single room (smooth pan inside house, clamped cleanly at house walls!)
  int lc = cur_c, rc = cur_c, tr = cur_r, br = cur_r;
  bool wx = false;

  if (rid == TITLE_ROOM_ID) {
    // Title/Intro banner (0x09D): lock vertically to 0 (no leaking row below/above!),
    // allow smooth horizontal transition right into credit act 2 (0x09E)
    lc = cur_c; rc = 30;
    tr = cur_r; br = cur_r;
    wx = false;
  } else if (rid == 0x09E || rid == 0x07E || rid == 0x07D) {
    // 2x2 intro tour block (cols 29..30, rows 3..4) — never leaks unrelated rooms below/above!
    lc = 29; rc = 30;
    tr = 3; br = 4;
    wx = false;
  } else if (!gc->room.is_interior) {
    // Exterior Green-Sky (rows 0..11, seamless horizontal globe wrap)
    lc = 0; rc = WORLD_COLS - 1;
    tr = 0; br = 11;
    wx = true;
  } else {
    InteriorComplexId cid = get_interior_complex(rid);
    switch (cid) {
      case COMPLEX_UG_ENTRANCE:
        lc = 0; rc = 0; tr = 0; br = 1;
        break;
      case COMPLEX_NID_0C:
        lc = 12; rc = 13; tr = 0; br = 0;
        break;
      case COMPLEX_HOUSE_11:
        lc = 17; rc = 18; tr = 0; br = 0;
        break;
      case COMPLEX_SHOP_39:
        lc = 25; rc = 26; tr = 1; br = 1;
        break;
      case COMPLEX_VINE_PALACE:
        lc = 7; rc = 9; tr = 2; br = 2;
        break;
      case COMPLEX_FORGOTTEN:
        lc = 10; rc = 11; tr = 2; br = 2;
        break;
      case COMPLEX_GRAND_HALL:
        lc = 27; rc = 31; tr = 2; br = 2;
        break;
      case COMPLEX_TEMPLE:
        // 7-room L-shaped Temple: top 115..117 (cols 19..21, row 3), bottom 146..149 (cols 18..21, row 4)
        if (rid == 0x092) {
          lc = 18; rc = 21; tr = 4; br = 4;
        } else if (cur_r == 3) {
          lc = 19; rc = 21; tr = 3; br = 4;
        } else {
          lc = 18; rc = 21; tr = 3; br = 4;
        }
        break;
      case COMPLEX_CLOUD_DREAM:
        lc = 30; rc = 31; tr = 5; br = 5;
        break;
      case COMPLEX_RAAMO_CAVERN:
        if (rid == 0x1D0) {
          lc = 16; rc = 16; tr = 14; br = 15;
        } else if (rid == 0x1F0) {
          lc = 14; rc = 16; tr = 14; br = 15;
        } else {
          lc = 14; rc = 16; tr = 15; br = 15;
        }
        break;
      default:
        if (rid >= 0x180 && world_exterior_room_exists(gc, rid)) {
          // Main Below the Root underground caverns (rows 12..15)
          lc = 0; rc = WORLD_COLS - 1;
          tr = 12; br = 15;
          wx = true;
        }
        break;
    }
  }

  if (min_c) *min_c = lc;
  if (max_c) *max_c = rc;
  if (min_r) *min_r = tr;
  if (max_r) *max_r = br;
  if (wrap_x) *wrap_x = wx;
}

const SmoothRoomSlot *world_find_smooth_slot(const GameContext *gc, uint16_t room_id) {
  for (int i = 0; i < 4; i++) {
    if (gc->smooth_cache[i].valid && gc->smooth_cache[i].room_id == room_id) {
      return &gc->smooth_cache[i];
    }
  }
  return NULL;
}

// Ephemeral Salaat / Nekom hostile patrols (lock_flag 0xE0..0xE3) appear only during
// certain time periods (matching 1984 BTROOT behavior where patrols come and go over time).
static bool should_spawn_room_npc(const GameContext *gc, uint16_t room_id, uint8_t lock_flag) {
  if ((lock_flag & 0xF0) != 0xE0) return true;
  if (gc->debug_no_sentries) return false;
  if (gc->mode == MODE_DEMO || gc->mode == MODE_TITLE) return false;
  return ((((uint32_t)room_id + (uint32_t)(room_id >> 2) +
            (uint32_t)gc->stats.time_period + (uint32_t)gc->stats.current_day) & 1u) == 0u);
}

static void parse_npc_spawn_pos(const uint8_t *raw, int16_t *out_x, int16_t *out_y,
                                int16_t *out_min_x, int16_t *out_max_x) {
  uint8_t base_x = raw[228];
  uint8_t base_y = raw[229];
  uint8_t span = (raw[227] >> 4) & 0x0F;
  uint8_t bound_a = raw[230]; // BTROOT.EXE 0x6FEE: patrol endpoints 0x7A55 / 0x7A56
  uint8_t bound_b = raw[231];
  if (base_x >= ROOM_COLS) base_x = 16;
  if (base_y >= ROOM_ROWS) base_y = 14;
  int16_t min_x, max_x;
  if (bound_a < ROOM_COLS && bound_b < ROOM_COLS && (bound_a > 0 || bound_b > 0)) {
    uint8_t lo = (bound_a < bound_b) ? bound_a : bound_b;
    uint8_t hi = (bound_a < bound_b) ? bound_b : bound_a;
    min_x = (int16_t)lo * 8 + 4;
    max_x = (int16_t)hi * 8 + 4;
  } else {
    min_x = (int16_t)base_x * 8 + 4;
    max_x = (int16_t)(base_x + span) * 8 + 4;
  }
  if (max_x > ROOM_PX_W - 14) max_x = ROOM_PX_W - 14;
  if (min_x < 14) min_x = 14;
  if (max_x < min_x) max_x = min_x;
  int16_t px = (int16_t)base_x * 8 + 4;
  if (px < min_x) px = min_x;
  if (px > max_x) px = max_x;
  if (out_x) *out_x = px;
  if (out_y) *out_y = (int16_t)(base_y + 1) * 8;
  if (out_min_x) *out_min_x = min_x;
  if (out_max_x) *out_max_x = max_x;
}

static void snap_npc_y_to_ground(const uint8_t *tilemap, int16_t px_x, int16_t *io_y) {
  int col = px_x / 8;
  if (col < 0 || col >= ROOM_COLS) return;
  int row = (*io_y) / 8;
  // Search nearest solid/climbable floor around initial row (handles sloped patrol endpoints!)
  for (int delta = 0; delta <= 4; delta++) {
    int r_down = row + delta;
    if (r_down >= 0 && r_down < ROOM_ROWS) {
      uint8_t t = tilemap[r_down * ROOM_COLS + col];
      if (tile_is_solid(t, false) || tile_is_climbable(t)) {
        *io_y = (int16_t)(r_down * 8);
        return;
      }
    }
    if (delta > 0) {
      int r_up = row - delta;
      if (r_up >= 0 && r_up < ROOM_ROWS) {
        uint8_t t = tilemap[r_up * ROOM_COLS + col];
        if (tile_is_solid(t, false) || tile_is_climbable(t)) {
          *io_y = (int16_t)(r_up * 8);
          return;
        }
      }
    }
  }
}

void world_cache_current_room(GameContext *gc) {
  if (!gc->smooth_scroll || gc->mode == MODE_TITLE) return;
  uint16_t rid = gc->room.room_id;
  int dst = -1;
  for (int i = 0; i < 4; i++) {
    if (gc->smooth_cache[i].valid && gc->smooth_cache[i].room_id == rid) {
      dst = i;
      break;
    }
  }
  if (dst < 0) {
    for (int i = 0; i < 4; i++) {
      if (!gc->smooth_cache[i].valid) { dst = i; break; }
    }
  }
  if (dst < 0) {
    dst = gc->smooth_cache_next & 3;
    gc->smooth_cache_next = (uint8_t)((gc->smooth_cache_next + 1) & 3);
  }
  SmoothRoomSlot *slot = &gc->smooth_cache[dst];
  slot->room_id = rid;
  slot->valid = true;
  slot->is_dark = gc->room.is_dark;
  memcpy(slot->tilemap, gc->room.tilemap, ROOM_TILES);
  memcpy(slot->color_overrides, gc->room.color_overrides, 4);
  slot->npc_active = gc->room.npc.active;
  slot->npc_lock_flag = gc->room.lock_flag;
  slot->npc_px_x = gc->room.npc.px_x;
  slot->npc_px_y = gc->room.npc.px_y;
  slot->npc_facing = gc->room.npc.facing;
  if (gc->room.npc.active) {
    memcpy(slot->npc_frame0, gc->room.npc.frames, SPRITE_SIZE);
  }
}

static void load_smooth_slot(GameContext *gc, uint16_t room_id, uint16_t keep_ids[3], int keep_cnt) {
  if (world_find_smooth_slot(gc, room_id)) return;

  // Choose an unused slot or one not in keep_ids[]
  int victim = -1;
  for (int i = 0; i < 4; i++) {
    if (!gc->smooth_cache[i].valid) { victim = i; break; }
  }
  if (victim < 0) {
    for (int i = 0; i < 4; i++) {
      bool needed = false;
      for (int k = 0; k < keep_cnt; k++) {
        if (gc->smooth_cache[i].room_id == keep_ids[k]) { needed = true; break; }
      }
      if (!needed) { victim = i; break; }
    }
  }
  if (victim < 0) {
    victim = gc->smooth_cache_next & 3;
    gc->smooth_cache_next = (uint8_t)((gc->smooth_cache_next + 1) & 3);
  }

  SmoothRoomSlot *slot = &gc->smooth_cache[victim];
  memset(slot, 0, sizeof(*slot));
  slot->room_id = room_id;
  slot->valid = true;
  slot->is_dark = (room_id >= 0x180) && (!gc->stats.has_spirit_lamp && gc->stats.lamp_fuel == 0);

  if (!world_can_scroll_to_room(gc, room_id)) {
    // Outside active building/L-shape boundary (e.g. empty sky beside Temple dome) -> keep clean black!
    return;
  }

  bool is_credit_room = (room_id == TITLE_ROOM_ID || room_id == 0x09E ||
                         room_id == 0x07E || room_id == 0x07D);
  bool check_bitmap = (!gc->room.is_interior) ||
                      (gc->room.room_id >= 0x180 && world_exterior_room_exists(gc, gc->room.room_id));
  if (check_bitmap && !is_credit_room && !world_exterior_room_exists(gc, room_id)) {
    // Unallocated sky room or hidden underground chamber -> keep clean empty tiles!
    return;
  }

  uint8_t raw[ROOM_RAW_SIZE];
  ResHandle rooms_h = resource_get_handle(RESOURCE_ID_ROOMS_BIN);
  resource_load_byte_range(rooms_h, (uint32_t)room_id * ROOM_RAW_SIZE, raw, ROOM_RAW_SIZE);
  decode_raw_tilemap(raw, slot->tilemap);
  slot->color_overrides[0] = raw[252];
  slot->color_overrides[1] = raw[253];
  slot->color_overrides[2] = raw[254];
  slot->color_overrides[3] = raw[255];
  stamp_objects_into_tilemap(gc, room_id, slot->tilemap);

  // Pre-evaluate & cache neighbor room's NPC while scrolling into view so NPCs & patrols
  // never suddenly pop in when crossing a room seam!
  slot->npc_lock_flag = raw[242];
  if (room_id != TITLE_ROOM_ID && raw[225] != 0 &&
      should_spawn_room_npc(gc, room_id, raw[242])) {
    slot->npc_active = true;
    parse_npc_spawn_pos(raw, &slot->npc_px_x, &slot->npc_px_y, NULL, NULL);
    snap_npc_y_to_ground(slot->tilemap, slot->npc_px_x, &slot->npc_px_y);
    slot->npc_facing = 1;
    uint8_t sprite_type = (raw[225] >> 4) & 0x0F;
    if (sprite_type > 10) sprite_type = 0;
    uint32_t sprite_idx = 1 + (uint32_t)sprite_type * 3;
    ResHandle spr_h = resource_get_handle(RESOURCE_ID_SPRITES_BIN);
    resource_load_byte_range(spr_h, sprite_idx * SPRITE_SIZE, slot->npc_frame0, SPRITE_SIZE);
    if (sprite_type >= 6 && sprite_type <= 9) {
      scrub_creature_upper_artifact(slot->npc_frame0);
    }
  } else {
    slot->npc_active = false;
  }
}

void world_sync_smooth_cache(GameContext *gc) {
  if (!gc->smooth_scroll || gc->mode == MODE_TITLE) return;

  int dc = (gc->cam_x < 0) ? -1 : ((gc->cam_x > MAX_CAM_X) ? 1 : 0);
  int dr = (gc->cam_y < 0) ? -1 : ((gc->cam_y > 0) ? 1 : 0);
  if (dc == 0 && dr == 0) return;

  int min_c, max_c, min_r, max_r;
  bool wrap_x;
  world_get_scroll_bounds(gc, &min_c, &max_c, &min_r, &max_r, &wrap_x);

  int cur_c = (int)(gc->room.room_id % WORLD_COLS);
  int cur_r = (int)(gc->room.room_id / WORLD_COLS);

  int offsets[3][2] = { {dc, 0}, {0, dr}, {dc, dr} };
  uint16_t want[3];
  int want_cnt = 0;

  for (int i = 0; i < 3; i++) {
    int odc = offsets[i][0];
    int odr = offsets[i][1];
    if (odc == 0 && odr == 0) continue;
    int tc = cur_c + odc;
    int tr = cur_r + odr;
    if (wrap_x) {
      tc = (tc + WORLD_COLS) % WORLD_COLS;
    } else if (tc < min_c || tc > max_c) {
      continue;
    }
    if (tr < min_r || tr > max_r) continue;
    uint16_t rid = (uint16_t)(tr * WORLD_COLS + tc);
    bool dup = false;
    for (int k = 0; k < want_cnt; k++) if (want[k] == rid) dup = true;
    if (!dup) want[want_cnt++] = rid;
  }

  for (int i = 0; i < want_cnt; i++) {
    load_smooth_slot(gc, want[i], want, want_cnt);
  }
  // Keep darkness flag synced on cached underground slots
  for (int i = 0; i < 4; i++) {
    if (gc->smooth_cache[i].valid && gc->smooth_cache[i].room_id >= 0x180) {
      gc->smooth_cache[i].is_dark = (!gc->stats.has_spirit_lamp && gc->stats.lamp_fuel == 0);
    }
  }
}

void world_update_room_lighting(GameContext *gc) {
  // Underground caverns (rooms >= 0x180) are pitch dark without Spirit Lamp or lit Honeylamp
  if (gc->room.room_id >= 0x180) {
    gc->room.is_dark = (!gc->stats.has_spirit_lamp && gc->stats.lamp_fuel == 0);
  } else {
    gc->room.is_dark = false;
  }
}

void world_load_room(GameContext *gc, uint16_t room_id, bool is_interior) {
  RoomState *rm = &gc->room;
  memset(rm, 0, sizeof(*rm));
  rm->room_id = room_id;
  rm->is_interior = is_interior;
  rm->is_underground = (room_id != TITLE_ROOM_ID) && (is_interior || (room_id >= 0x180));

  if (gc->tileset_is_underground != rm->is_underground) {
    load_tileset(gc, rm->is_underground);
    world_invalidate_smooth_cache(gc);
  }

  // Burn 1 fuel of lit Honeylamp on underground room transition (matches BTROOT.EXE 0x1688)
  if (room_id >= 0x180 && gc->stats.lamp_fuel > 0) {
    gc->stats.lamp_fuel--;
  }
  world_update_room_lighting(gc);

  bool is_credit_room = (room_id == TITLE_ROOM_ID || room_id == 0x09E ||
                         room_id == 0x07E || room_id == 0x07D);
  if (!is_credit_room && !is_interior && !world_exterior_room_exists(gc, room_id)) {
    return;
  }

  ResHandle rooms_h = resource_get_handle(RESOURCE_ID_ROOMS_BIN);
  resource_load_byte_range(rooms_h, (uint32_t)room_id * ROOM_RAW_SIZE, rm->raw, ROOM_RAW_SIZE);

  decode_raw_tilemap(rm->raw, rm->tilemap);

  rm->color_overrides[0] = rm->raw[252];
  rm->color_overrides[1] = rm->raw[253];
  rm->color_overrides[2] = rm->raw[254];
  rm->color_overrides[3] = rm->raw[255];
  rm->lock_flag = rm->raw[242];

  for (int slot = 0; slot < 3; slot++) {
    uint8_t d0 = rm->raw[243 + slot * 3];
    uint8_t d1 = rm->raw[244 + slot * 3];
    uint8_t d2 = rm->raw[245 + slot * 3];
    uint16_t dest = (uint16_t)d0 | (uint16_t)((d1 & 0x80) << 1);
    if (d0 || d1 || d2) {
      rm->doors[slot].valid = true;
      rm->doors[slot].dest_room = dest;
      rm->doors[slot].dest_x = d1 & 0x3F;
      rm->doors[slot].dest_y = d2 & 0x1F;
      rm->doors[slot].dest_interior = (d2 & 0x80) != 0;
    }
  }

  stamp_room_objects(gc);

  // Preserve exact NPC visibility if this room was already visible in smooth_cache[]
  // so an ephemeral enemy NEVER pops into existence while the player is already looking at it!
  const SmoothRoomSlot *cached_slot = gc->smooth_scroll ? world_find_smooth_slot(gc, room_id) : NULL;
  bool spawn_npc = false;
  if (room_id != TITLE_ROOM_ID && rm->raw[225] != 0) {
    if (cached_slot) {
      spawn_npc = cached_slot->npc_active;
    } else {
      spawn_npc = should_spawn_room_npc(gc, room_id, rm->lock_flag);
    }
  }

  if (spawn_npc) {
    NpcState *npc = &rm->npc;
    npc->active = true;
    npc->sprite_type = (rm->raw[225] >> 4) & 0x0F;
    npc->npc_id = rm->raw[241];
    parse_npc_spawn_pos(rm->raw, &npc->px_x, &npc->px_y, &npc->min_x, &npc->max_x);
    if (cached_slot && cached_slot->npc_active) {
      npc->px_x = cached_slot->npc_px_x;
      npc->px_y = cached_slot->npc_px_y;
    }
    snap_npc_y_to_ground(rm->tilemap, npc->px_x, &npc->px_y);
    npc->dir = 1;
    npc->facing = (cached_slot && cached_slot->npc_active) ? cached_slot->npc_facing : 1;
    npc->pause_timer = 0;
    npc->faction = rm->raw[226] & 0x0F;
    npc->trust_req = (rm->raw[226] >> 4) & 0x0F;
    npc->kindar_speak[0] = rm->raw[232];
    npc->kindar_speak[1] = rm->raw[233];
    npc->kindar_pense[0] = rm->raw[234];
    npc->kindar_pense[1] = rm->raw[235];
    npc->erdling_speak[0] = rm->raw[236];
    npc->erdling_speak[1] = rm->raw[237];
    npc->erdling_pense[0] = rm->raw[238];
    npc->erdling_pense[1] = rm->raw[239];
    npc->offer_item = rm->raw[240];
    load_npc_sprites(npc, npc->sprite_type);
  }
}

static void spawn_hostile_npc_safe(GameContext *gc) {
  RoomState *rm = &gc->room;
  NpcState *npc = &rm->npc;
  npc->active = true;
  npc->sprite_type = (rm->raw[225] >> 4) & 0x0F;
  npc->npc_id = rm->raw[241];
  parse_npc_spawn_pos(rm->raw, &npc->px_x, &npc->px_y, &npc->min_x, &npc->max_x);
  // Place at the patrol endpoint furthest from the player so it's never an unfair instant grab
  int d_min = gc->player.px_x - npc->min_x;
  if (d_min < 0) d_min = -d_min;
  int d_max = gc->player.px_x - npc->max_x;
  if (d_max < 0) d_max = -d_max;
  npc->px_x = (d_max >= d_min) ? npc->max_x : npc->min_x;
  snap_npc_y_to_ground(rm->tilemap, npc->px_x, &npc->px_y);
  npc->dir = (npc->px_x >= gc->player.px_x) ? -1 : 1;
  npc->facing = npc->dir;
  npc->pause_timer = 18;
  npc->faction = rm->raw[226] & 0x0F;
  npc->trust_req = (rm->raw[226] >> 4) & 0x0F;
  npc->kindar_speak[0] = rm->raw[232];
  npc->kindar_speak[1] = rm->raw[233];
  npc->kindar_pense[0] = rm->raw[234];
  npc->kindar_pense[1] = rm->raw[235];
  npc->erdling_speak[0] = rm->raw[236];
  npc->erdling_speak[1] = rm->raw[237];
  npc->erdling_pense[0] = rm->raw[238];
  npc->erdling_pense[1] = rm->raw[239];
  npc->offer_item = rm->raw[240];
  load_npc_sprites(npc, npc->sprite_type);
}

void world_refresh_hostile_on_save(GameContext *gc) {
  // Authentic 1984 behavior: ephemeral hostile patrols never appear mid-screen on their own,
  // EXCEPT saving on a patrol screen can trigger a patrol appearance (placed away from player).
  RoomState *rm = &gc->room;
  if ((rm->lock_flag & 0xF0) != 0xE0 || rm->raw[225] == 0 || rm->npc.active) return;
  spawn_hostile_npc_safe(gc);
}

void world_refresh_ephemeral_npcs(GameContext *gc) {
  // Debug time-of-day change: immediately re-evaluate & respawn/despawn ephemeral patrols
  // in the current room and invalidate/refresh the smooth-scroll neighbor cache.
  RoomState *rm = &gc->room;
  if ((rm->lock_flag & 0xF0) == 0xE0 && rm->raw[225] != 0) {
    if (should_spawn_room_npc(gc, rm->room_id, rm->lock_flag)) {
      spawn_hostile_npc_safe(gc);
    } else {
      rm->npc.active = false;
    }
  }
  world_invalidate_smooth_cache(gc);
  if (gc->smooth_scroll) {
    world_sync_smooth_cache(gc);
    world_cache_current_room(gc);
  }
}

bool tile_is_solid(uint8_t tid, bool is_crouching) {
  if (tid >= 0x01 && tid <= 0x06) return true;
  if (tid >= 0x19 && tid <= 0x1B) return true;
  if (tid == 0x75 || tid == 0xDF) return true;
  if (tid == 0xE0 && is_crouching) return true;
  return false;
}

// Explicit hard wall / house-wall blocker tiles from BTROOT.EXE 0x16A9
bool tile_is_hard_wall(uint8_t tid) {
  return (tid == 0x07 || tid == 0x08 || tid == 0x52);
}

// Bramble / bush obstacle tile from BTROOT.EXE 0x161F (passable while gliding/falling >= 2 tiles)
bool tile_is_bush(uint8_t tid) {
  return (tid == 0x1C);
}

bool tile_is_wall(uint8_t tid) {
  return tile_is_hard_wall(tid) || tile_is_bush(tid);
}

// Water hazard tile from BTROOT.EXE 0x0EE9 (drowning rescues player home to Nid)
bool tile_is_water(uint8_t tid) {
  return (tid == 0x20);
}

// Bed / Nid tiles from BTROOT.EXE 0x698A (0x3C, 0x3D)
bool tile_is_bed(uint8_t tid) {
  return (tid == 0x3C || tid == 0x3D);
}

bool tile_is_climbable(uint8_t tid) {
  return (tid >= 0xB4 && tid <= 0xB9);
}

int8_t tile_door_slot(uint8_t tid) {
  if (tid >= 0xBA && tid <= 0xBC) return (int8_t)(tid - 0xBA);
  return -1;
}

uint8_t room_get_tile(const RoomState *room, int col, int row) {
  if (col < 0 || col >= ROOM_COLS || row < 0 || row >= ROOM_ROWS) return 0;
  return room->tilemap[row * ROOM_COLS + col];
}

int16_t world_find_object_near(const GameContext *gc, int tx, int ty, int radius) {
  int best_id = -1;
  int best_dist = 999;
  for (int oid = 0; oid < MAX_WORLD_OBJECTS; oid++) {
    uint8_t b3 = gc->obj_flags_y[oid];
    if (!(b3 & 0x40) || (b3 & 0x20)) continue;
    uint16_t r = (uint16_t)gc->obj_room_lo[oid] | (uint16_t)((b3 & 0x80) << 1);
    if (r != gc->room.room_id) continue;
    int ox = (int)gc->obj_x[oid];
    int oy = (int)(b3 & 0x1F);
    int dx = ox - tx;
    if (dx < 0) dx = -dx;
    int dy = oy - ty;
    if (dy < 0) dy = -dy;
    // Allow generous vertical reach (+1 tile) for items sitting on Nid shelves/tables
    if (dx <= radius && dy <= radius + 1 && (dx + dy) < best_dist) {
      best_dist = dx + dy;
      best_id = oid;
    }
  }
  return (int16_t)best_id;
}

int16_t world_find_any_object_in_room(const GameContext *gc) {
  for (int oid = 0; oid < MAX_WORLD_OBJECTS; oid++) {
    uint8_t b3 = gc->obj_flags_y[oid];
    if (!(b3 & 0x40) || (b3 & 0x20)) continue;
    uint16_t r = (uint16_t)gc->obj_room_lo[oid] | (uint16_t)((b3 & 0x80) << 1);
    if (r == gc->room.room_id) return (int16_t)oid;
  }
  return -1;
}

// Find closest object strictly visible inside the current viewport [0, VIEWPORT_W) x [0, VIEWPORT_H)
int16_t world_find_visible_object(const GameContext *gc) {
  if (gc->room.is_dark) return -1;
  int min_c, max_c, min_r, max_r;
  bool wrap_x;
  world_get_scroll_bounds(gc, &min_c, &max_c, &min_r, &max_r, &wrap_x);

  int cur_c = (int)(gc->room.room_id % WORLD_COLS);
  int cur_r = (int)(gc->room.room_id / WORLD_COLS);

  int dc_lo = (gc->smooth_scroll && gc->cam_x < 0) ? -1 : 0;
  int dc_hi = (gc->smooth_scroll && gc->cam_x > MAX_CAM_X) ? 1 : 0;
  int dr_lo = (gc->smooth_scroll && gc->cam_y < 0) ? -1 : 0;
  int dr_hi = (gc->smooth_scroll && gc->cam_y > 0) ? 1 : 0;

  int best_id = -1;
  int best_dist = 100000;

  for (int dr = dr_lo; dr <= dr_hi; dr++) {
    int tr = cur_r + dr;
    if (tr < min_r || tr > max_r) continue;
    for (int dc = dc_lo; dc <= dc_hi; dc++) {
      int tc = cur_c + dc;
      if (wrap_x) tc = (tc + WORLD_COLS) % WORLD_COLS;
      else if (tc < min_c || tc > max_c) continue;
      uint16_t rid = (uint16_t)(tr * WORLD_COLS + tc);
      if (rid != gc->room.room_id) {
        const SmoothRoomSlot *sl = world_find_smooth_slot(gc, rid);
        if (!sl || sl->is_dark) continue;
      }

      for (int oid = 0; oid < MAX_WORLD_OBJECTS; oid++) {
        uint8_t b3 = gc->obj_flags_y[oid];
        if (!(b3 & 0x40) || (b3 & 0x20)) continue;
        uint16_t r = (uint16_t)gc->obj_room_lo[oid] | (uint16_t)((b3 & 0x80) << 1);
        if (r != rid) continue;
        int ox = (int)gc->obj_x[oid] * 8 + 8 + dc * ROOM_PX_W;
        int oy = (int)(b3 & 0x1F) * 8 + 4 + dr * ROOM_SCROLL_H;
        int sx = ox - gc->cam_x;
        int sy = oy - gc->cam_y;
        if (sx < 0 || sx >= VIEWPORT_W || sy < 0 || sy >= VIEWPORT_H) continue;
        int dx = ox - gc->player.px_x;
        int dy = oy - (gc->player.px_y - 12);
        int dist = dx * dx + dy * dy;
        if (dist < best_dist) {
          best_dist = dist;
          best_id = oid;
        }
      }
    }
  }
  return (int16_t)best_id;
}

bool world_take_object(GameContext *gc, uint8_t obj_id) {
  if (gc->stats.inventory_count >= INVENTORY_MAX) return false;
  int8_t itype = world_object_item_type(gc, obj_id);
  if (itype < 0) return false;

  uint8_t old_b3 = gc->obj_flags_y[obj_id];
  uint16_t obj_room = (uint16_t)gc->obj_room_lo[obj_id] | (uint16_t)((old_b3 & 0x80) << 1);

  gc->obj_flags_y[obj_id] = (uint8_t)((old_b3 | 0x20) & ~0x40);
  gc->stats.inventory[gc->stats.inventory_count++] = (uint8_t)itype;
  world_sync_inventory_flags(gc);
  world_update_room_lighting(gc);

  int ox = (int)gc->obj_x[obj_id];
  int oy = (int)(old_b3 & 0x1F);
  int pos = oy * ROOM_COLS + ox;
  if (obj_room == gc->room.room_id && pos >= 0 && pos + 1 < ROOM_TILES) {
    gc->room.tilemap[pos] = 0;
    gc->room.tilemap[pos + 1] = 0;
  } else {
    world_invalidate_smooth_cache(gc);
  }
  return true;
}

void world_remove_inventory_item(GameContext *gc, uint8_t inv_idx) {
  if (inv_idx >= gc->stats.inventory_count) return;
  for (uint8_t i = inv_idx; i + 1 < gc->stats.inventory_count; i++) {
    gc->stats.inventory[i] = gc->stats.inventory[i + 1];
  }
  gc->stats.inventory_count--;
  world_sync_inventory_flags(gc);
  world_update_room_lighting(gc);
}

bool world_drop_inventory_item(GameContext *gc, uint8_t inv_idx) {
  if (inv_idx >= gc->stats.inventory_count) return false;
  uint8_t itype = gc->stats.inventory[inv_idx];
  if (itype >= NUM_ITEM_TYPES) return false;

  // Find a carried/unused world object slot of this type to place in current room
  int chosen_oid = -1;
  uint8_t lo = gc->item_ranges[itype];
  uint8_t hi = gc->item_ranges[itype + 1];
  for (int oid = lo; oid < hi; oid++) {
    if (!(gc->obj_flags_y[oid] & 0x40)) {
      chosen_oid = oid;
      break;
    }
  }

  int tx = gc->player.px_x / 8;
  int ty = (gc->player.px_y - 2) / 8;
  if (tx < 1) tx = 1;
  if (tx > ROOM_COLS - 3) tx = ROOM_COLS - 3;
  if (ty < 1) ty = 1;
  if (ty >= ROOM_ROWS) ty = ROOM_ROWS - 1;

  if (chosen_oid >= 0) {
    uint8_t r_hi = (gc->room.room_id & 0x100) ? 0x80 : 0x00;
    gc->obj_room_lo[chosen_oid] = (uint8_t)(gc->room.room_id & 0xFF);
    gc->obj_x[chosen_oid] = (uint8_t)tx;
    gc->obj_flags_y[chosen_oid] = (uint8_t)(r_hi | 0x40 | (ty & 0x1F));

    int pos = ty * ROOM_COLS + tx;
    uint8_t tile_base = (uint8_t)(0xFD - itype * 2);
    gc->room.tilemap[pos] = tile_base;
    gc->room.tilemap[pos + 1] = (uint8_t)(tile_base + 1);
  }

  world_remove_inventory_item(gc, inv_idx);
  return true;
}
