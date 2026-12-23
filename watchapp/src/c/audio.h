#pragma once
#include <pebble.h>
#include <stdbool.h>
#include <stdint.h>

// Authentic 1984 Below the Root (BTROOT.EXE) 2-voice polyphonic songs (DS:0x8F10..0x9154)
typedef enum {
  SONG_MAIN_THEME      = 0, // 19.4s — Iconic Below the Root Main Theme (Title / Climax / End)
  SONG_ATTRACT_FANFARE = 1, //  2.0s — Bright Quest Start / Attract Fanfare
  SONG_VICTORY_FANFARE = 2, //  5.3s — Victory / Green-Sky Motif 2
  SONG_MOTIF_3         = 3, //  3.0s — Green-Sky Spirit Motif 3
  SONG_MOTIF_4         = 4, //  3.3s — Green-Sky Spirit Motif 4
  SONG_MOTIF_5         = 5, //  2.0s — Green-Sky Spirit Motif 5
  SONG_MOTIF_6         = 6, //  5.3s — Green-Sky Spirit Motif 6
  SONG_SOUND_TEST      = 7, //  9.6s — Title / Sound-Check Theme
  SONG_MOTIF_8         = 8, //  2.0s — Green-Sky Spirit Motif 8
  SONG_MOTIF_9         = 9, //  3.3s — Green-Sky Spirit Motif 9
  SONG_COUNT           = 10
} SongId;

// Authentic 1984 Below the Root (BTROOT.EXE 0x4BDB) Sound Effects (0..13)
typedef enum {
  SFX_MENU_TICK    = 0,  // 1000 Hz UI cursor / toggle click
  SFX_MENU_CONFIRM = 1,  //  500 Hz confirm / pickup / save
  SFX_STEP_A       = 2,  //  100 Hz footstep A
  SFX_STEP_B       = 3,  //  120 Hz alternating footstep B
  SFX_CLIMB_UP     = 4,  //  150 Hz vine climb up
  SFX_CLIMB_DOWN   = 5,  //  130 Hz vine climb down
  SFX_JUMP         = 6,  // Rising 3-note chirp (B3 -> C4 -> C#4)
  SFX_HURT         = 7,  // Descending 4-note bonk / hard landing (D4 -> C#4 -> C4 -> B3)
  SFX_LAND_SOFT    = 8,  // Soft 3-step landing thud
  SFX_CROUCH       = 9,  //  190 Hz crouch / crawl step
  SFX_DOOR         = 10, //  100 Hz doorway enter
  SFX_SHUBA        = 11, // 2-note Shuba canopy deploy
  SFX_SPIRIT_BELL  = 12, // High crystal Spirit Bell chime (underground / ring)
  SFX_ERROR        = 13, // 1792 Hz locked / invalid / error beep
} SfxId;

// Initialize audio subsystem and load persisted Sound ON/OFF preference
void audio_init(void);

// Stop any active playback and release callbacks (call on app exit)
void audio_deinit(void);

// Returns true if this watch hardware has a speaker (emery = true, gabbro = false)
bool audio_is_supported(void);

// User sound toggle (persisted across launches; defaults to ON on emery)
bool audio_is_enabled(void);
void audio_set_enabled(bool enabled);

// Play one of the 10 authentic 2-voice polyphonic melodies
void audio_play_song(SongId song);

// Play a random Green-Sky Spirit/discovery motif (Songs 2..9, matching BTROOT.EXE 0x368F)
void audio_play_random_motif(void);

// Play one of the 14 authentic sound effects (respects BTROOT.EXE rule: minor SFX never interrupt music)
void audio_play_sfx(SfxId sfx);

// Immediately stop any active music or SFX
void audio_stop(void);
