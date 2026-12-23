#pragma once
#include "game_types.h"

typedef enum {
  RPG_ACT_RESUME = 0,
  RPG_ACT_SPEAK,
  RPG_ACT_OFFER_PICK,
  RPG_ACT_OFFER_ITEM,
  RPG_ACT_TAKE,
  RPG_ACT_BUY,
  RPG_ACT_SELL_PICK,
  RPG_ACT_SELL_ITEM,
  RPG_ACT_USE_PICK,
  RPG_ACT_EAT_PICK,
  RPG_ACT_DROP_PICK,
  RPG_ACT_EXAMINE,
  RPG_ACT_DOOR,
  RPG_ACT_REST,
  RPG_ACT_RENEW,
  RPG_ACT_SAVE_MENU,
  RPG_ACT_LOAD_MENU,
  RPG_ACT_SAVE_SLOT,
  RPG_ACT_LOAD_SLOT,
  RPG_ACT_PENSE,
  RPG_ACT_GRUNSPREKE,
  RPG_ACT_HEAL,
  RPG_ACT_KINIPORT,
  RPG_ACT_KINIPORT_BODY,
  RPG_ACT_USE_ITEM,
  RPG_ACT_DROP_ITEM,
  RPG_ACT_TOGGLE_SOUND,
  RPG_ACT_TOGGLE_DEMO,
  RPG_ACT_TOGGLE_SCROLL,
  RPG_ACT_DEBUG_MENU,
  RPG_ACT_NEW_QUEST,
  RPG_ACT_SAMPLE_QUEST,
  RPG_ACT_QUIT,
} RpgMenuAction;

typedef void (*RpgMenuActionCb)(RpgMenuAction action, uint8_t param);
typedef void (*QuesterPickedCb)(uint8_t quester_id);
typedef void (*TitleSlotPickedCb)(uint8_t slot_or_cmd); // 0..4/5 = load slot, or TITLE_CMD_*

enum {
  TITLE_CMD_NEW       = 0xFF,
  TITLE_CMD_SAMPLE    = 0xF9,
  TITLE_CMD_WATCHDEMO = 0xFB,
  TITLE_CMD_QUIT      = 0xFA,
};

// Push full RPG MenuLayer overlay (Actions, Spirit, Inventory, Status)
void menu_overlay_open_rpg(GameContext *gc, RpgMenuActionCb cb);

// Push Save Quest 5-slot submenu (used from RPG Menu)
void menu_overlay_open_saves(GameContext *gc, RpgMenuActionCb cb);

// Push Load Quest submenu (Exit Snapshot + Manual Slots, used from RPG Menu)
void menu_overlay_open_loads(GameContext *gc, RpgMenuActionCb cb);

// Push Title Screen 5-slot Load / New Quest selector
void menu_overlay_open_title_saves(TitleSlotPickedCb cb);

// Push Debug submenu (No-Clip toggle, Give any of the 15 items, Full Stats, Clear Inventory)
void menu_overlay_open_debug(GameContext *gc);

// Push 5-Quester selector MenuLayer (Neric, Genaa, Herd, Pomma, Charn)
void menu_overlay_open_quester_select(QuesterPickedCb cb);

// Forward raw touch events when an overlay menu window is active (returns true if consumed)
bool menu_overlay_handle_touch(const TouchEvent *event);
