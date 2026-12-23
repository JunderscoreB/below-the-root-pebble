#include "audio.h"
#include <stdlib.h>

#if defined(PBL_SPEAKER)

#define AUDIO_PREF_KEY     0x42545211u
#define MUSIC_VOL          84
#define MAX_EXPANDED_NOTES 128
#define MAX_SONG_NOTES     48

typedef struct {
  uint8_t midi; // 0 = rest, else MIDI note (89 - raw_note_byte)
  uint8_t dur;  // duration in 1/4-BIOS-tick units (1 unit = 13.73 ms)
} RawNote;

// Songs are streamed on demand from RESOURCE_ID_MUSIC_BIN:
//   Header: SONG_COUNT * 6 bytes = { uint16_t v1_off, uint8_t v1_len, uint16_t v2_off, uint8_t v2_len }
//   Body:   packed RawNote[2 bytes] arrays for each voice.

// Static 3-track expansion buffers for authentic PCjr SN76496 multi-voice polyphony
// (Track 0 = Voice 1 Square lead, Track 1 = Voice 2 Square harmony, Track 2 = Voice 2 Sawtooth body)
static SpeakerNote s_track_buf[3][MAX_EXPANDED_NOTES];
static bool s_enabled = true;
static bool s_music_playing = false;

static void on_speaker_finished(SpeakerFinishReason reason, void *ctx) {
  (void)reason;
  (void)ctx;
  s_music_playing = false;
}

static uint32_t expand_voice(const RawNote *src, uint8_t count, SpeakerNote *dst,
                             SpeakerWaveform waveform, uint8_t attack_vel, uint8_t decay_vel) {
  uint32_t out = 0;
  for (uint8_t i = 0; i < count && out < MAX_EXPANDED_NOTES; i++) {
    uint16_t dur_ms = (uint16_t)(((uint32_t)src[i].dur * 1373u + 50u) / 100u);
    if (dur_ms < 20) dur_ms = 20;

    if (src[i].midi == 0) {
      dst[out++] = (SpeakerNote){
        .midi_note = 0,
        .waveform = (uint8_t)waveform,
        .duration_ms = dur_ms,
        .velocity = 0,
        .reserved = 0,
      };
      continue;
    }

    // Tiny 18 ms articulation gap between consecutive sounded notes so repeated notes
    // articulate cleanly while keeping exact total millisecond alignment across tracks.
    uint16_t gap_ms = 0;
    if ((i + 1) < count && src[i + 1].midi != 0 && dur_ms > 48 && (out + 2) < MAX_EXPANDED_NOTES) {
      gap_ms = 18;
    }
    uint16_t sound_ms = (uint16_t)(dur_ms - gap_ms);

    // Authentic PCjr SN76496 2-stage envelope (BTROOT.EXE 0x5986/0x59BA): crisp attack
    // decaying gently on held notes (>= 36 ticks / ~490 ms) so chords shimmer cleanly.
    if (sound_ms >= 420 && decay_vel < attack_vel && (out + 1 + (gap_ms ? 1 : 0)) < MAX_EXPANDED_NOTES) {
      uint16_t atk_ms = (uint16_t)((sound_ms * 4u) / 10u);
      uint16_t sus_ms = (uint16_t)(sound_ms - atk_ms);
      dst[out++] = (SpeakerNote){
        .midi_note = src[i].midi,
        .waveform = (uint8_t)waveform,
        .duration_ms = atk_ms,
        .velocity = attack_vel,
        .reserved = 0,
      };
      dst[out++] = (SpeakerNote){
        .midi_note = src[i].midi,
        .waveform = (uint8_t)waveform,
        .duration_ms = sus_ms,
        .velocity = decay_vel,
        .reserved = 0,
      };
    } else {
      dst[out++] = (SpeakerNote){
        .midi_note = src[i].midi,
        .waveform = (uint8_t)waveform,
        .duration_ms = sound_ms,
        .velocity = attack_vel,
        .reserved = 0,
      };
    }

    if (gap_ms > 0) {
      dst[out++] = (SpeakerNote){
        .midi_note = 0,
        .waveform = (uint8_t)waveform,
        .duration_ms = gap_ms,
        .velocity = 0,
        .reserved = 0,
      };
    }
  }
  return out;
}

void audio_init(void) {
  if (persist_exists(AUDIO_PREF_KEY)) {
    s_enabled = persist_read_bool(AUDIO_PREF_KEY);
  } else {
    s_enabled = true;
  }
  s_music_playing = false;
  speaker_set_finish_callback(on_speaker_finished, NULL);
}

void audio_deinit(void) {
  s_music_playing = false;
  speaker_stop();
  speaker_set_finish_callback(NULL, NULL);
}

bool audio_is_supported(void) {
  return true;
}

bool audio_is_enabled(void) {
  return s_enabled;
}

void audio_set_enabled(bool enabled) {
  s_enabled = enabled;
  persist_write_bool(AUDIO_PREF_KEY, enabled);
  if (!enabled) {
    audio_stop();
  }
}

void audio_stop(void) {
  s_music_playing = false;
  speaker_stop();
}

static bool play_tone_scaled(uint16_t freq_hz, uint32_t duration_ms, uint8_t vol,
                             SpeakerWaveform waveform) {
  bool ok = speaker_play_tone(freq_hz, duration_ms, vol, waveform);
  if (ok) {
    // Workaround for SF32LB52 audcodec (Pebble Time 2): prv_dac_powered_start() clears
    // RAMP_EN *after* prv_apply(), so the initial gain write before device start does not
    // latch. Re-applying volume once running latches the watch's system-scaled gain!
    speaker_set_volume(vol);
  }
  return ok;
}

static bool play_notes_scaled(const SpeakerNote *notes, uint32_t num_notes, uint8_t vol) {
  bool ok = speaker_play_notes(notes, num_notes, vol);
  if (ok) {
    speaker_set_volume(vol);
  }
  return ok;
}

void audio_play_song(SongId song) {
  if (!s_enabled || song >= SONG_COUNT || speaker_is_muted()) return;

  ResHandle h = resource_get_handle(RESOURCE_ID_MUSIC_BIN);
  if (!h || resource_size(h) < (size_t)(SONG_COUNT * 6)) return;

  uint8_t hdr[6] = {0};
  resource_load_byte_range(h, (uint32_t)song * 6u, hdr, 6);
  uint16_t v1_off = (uint16_t)(hdr[0] | ((uint16_t)hdr[1] << 8));
  uint8_t v1_len = hdr[2];
  uint16_t v2_off = (uint16_t)(hdr[3] | ((uint16_t)hdr[4] << 8));
  uint8_t v2_len = hdr[5];
  if (v1_len == 0 || v1_len > MAX_SONG_NOTES || v2_len > MAX_SONG_NOTES) return;

  RawNote v1_buf[MAX_SONG_NOTES];
  RawNote v2_buf[MAX_SONG_NOTES];
  resource_load_byte_range(h, v1_off, (uint8_t *)v1_buf, (size_t)v1_len * sizeof(RawNote));
  if (v2_len > 0) {
    resource_load_byte_range(h, v2_off, (uint8_t *)v2_buf, (size_t)v2_len * sizeof(RawNote));
  }

  // Authentic IBM PCjr SN76496 multi-voice polyphony:
  // - Track 0: Voice 1 (Lead)    -> crisp SN76496 Square wave with gentle held-note decay
  // - Track 1: Voice 2 (Harmony) -> authentic SN76496 Square wave (both oscillators square!)
  // - Track 2: Voice 2 Harmonic  -> subtle Sawtooth layer so Voice 2's even harmonics cut
  //                                 clearly through the tiny watch micro-speaker without clipping.
  uint32_t n1 = expand_voice(v1_buf, v1_len, s_track_buf[0], SpeakerWaveformSquare,   100, 78);
  uint32_t n2 = expand_voice(v2_buf, v2_len, s_track_buf[1], SpeakerWaveformSquare,    74, 54);
  uint32_t n3 = expand_voice(v2_buf, v2_len, s_track_buf[2], SpeakerWaveformSawtooth,  20, 14);

  SpeakerTrack tracks[3] = {
    { .notes = s_track_buf[0], .num_notes = n1, .sample = NULL },
    { .notes = s_track_buf[1], .num_notes = n2, .sample = NULL },
    { .notes = s_track_buf[2], .num_notes = n3, .sample = NULL },
  };
  s_music_playing = speaker_play_tracks(tracks, 3, MUSIC_VOL);
  if (s_music_playing) {
    speaker_set_volume(MUSIC_VOL);
  }
}

void audio_play_random_motif(void) {
  // Exact BTROOT.EXE 0x369D: (rand & 7) + 2 -> Songs 2..9
  SongId sid = (SongId)(2 + (rand() & 7));
  audio_play_song(sid);
}

void audio_play_sfx(SfxId sfx) {
  if (!s_enabled || speaker_is_muted()) return;

  // Exact BTROOT.EXE 0x4BE5 rule: while a melody is playing, footsteps and minor SFX
  // do NOT interrupt the music (only hurt/bonk and the Spirit Bell chime cut through).
  bool high_priority = (sfx == SFX_HURT || sfx == SFX_SPIRIT_BELL);
  if (s_music_playing && speaker_get_status() != SpeakerStatusIdle && !high_priority) {
    return;
  }
  if (high_priority) {
    s_music_playing = false;
  }

  switch (sfx) {
    case SFX_MENU_TICK:
      play_tone_scaled(1000, 18, 42, SpeakerWaveformTriangle);
      break;
    case SFX_MENU_CONFIRM:
      play_tone_scaled(500, 42, 58, SpeakerWaveformSquare);
      break;
    case SFX_STEP_A:
      play_tone_scaled(110, 20, 38, SpeakerWaveformSquare);
      break;
    case SFX_STEP_B:
      play_tone_scaled(132, 20, 38, SpeakerWaveformSquare);
      break;
    case SFX_CLIMB_UP:
      play_tone_scaled(165, 22, 44, SpeakerWaveformSquare);
      break;
    case SFX_CLIMB_DOWN:
      play_tone_scaled(145, 22, 44, SpeakerWaveformSquare);
      break;
    case SFX_CROUCH:
      play_tone_scaled(190, 22, 44, SpeakerWaveformSquare);
      break;
    case SFX_DOOR:
      play_tone_scaled(110, 48, 56, SpeakerWaveformSquare);
      break;
    case SFX_ERROR:
      play_tone_scaled(1792, 32, 56, SpeakerWaveformSquare);
      break;

    case SFX_JUMP: {
      // Exact BTROOT.EXE 0x4C89: 3 rising semitones (268, 284, 301 * 0.896 Hz = B3, C4, C#4)
      static const SpeakerNote s_jump[] = {
        { 59, SpeakerWaveformSquare, 26, 0, 0 },
        {  0, SpeakerWaveformSquare, 10, 0, 0 },
        { 60, SpeakerWaveformSquare, 26, 0, 0 },
        {  0, SpeakerWaveformSquare, 10, 0, 0 },
        { 61, SpeakerWaveformSquare, 28, 0, 0 },
      };
      play_notes_scaled(s_jump, ARRAY_LENGTH(s_jump), 64);
      break;
    }

    case SFX_HURT: {
      // Exact BTROOT.EXE 0x4CC6: 4 descending semitones (D4, C#4x3, C4x2, B3x3)
      static const SpeakerNote s_hurt[] = {
        { 62, SpeakerWaveformSquare, 28, 0, 0 },
        {  0, SpeakerWaveformSquare, 12, 0, 0 },
        { 61, SpeakerWaveformSquare, 72, 0, 0 },
        {  0, SpeakerWaveformSquare, 12, 0, 0 },
        { 60, SpeakerWaveformSquare, 48, 0, 0 },
        {  0, SpeakerWaveformSquare, 12, 0, 0 },
        { 59, SpeakerWaveformSquare, 72, 0, 0 },
      };
      play_notes_scaled(s_hurt, ARRAY_LENGTH(s_hurt), 76);
      break;
    }

    case SFX_LAND_SOFT: {
      // Exact BTROOT.EXE 0x4D15: 3 low rising landing steps
      static const SpeakerNote s_land[] = {
        { 45, SpeakerWaveformSquare, 22, 0, 0 },
        {  0, SpeakerWaveformSquare, 10, 0, 0 },
        { 47, SpeakerWaveformSquare, 22, 0, 0 },
        {  0, SpeakerWaveformSquare, 10, 0, 0 },
        { 48, SpeakerWaveformSquare, 24, 0, 0 },
      };
      play_notes_scaled(s_land, ARRAY_LENGTH(s_land), 50);
      break;
    }

    case SFX_SHUBA: {
      // Exact BTROOT.EXE 0x4D84: 2-step Shuba canopy open
      static const SpeakerNote s_shuba[] = {
        { 45, SpeakerWaveformSquare, 26, 0, 0 },
        {  0, SpeakerWaveformSquare, 10, 0, 0 },
        { 47, SpeakerWaveformSquare, 28, 0, 0 },
      };
      play_notes_scaled(s_shuba, ARRAY_LENGTH(s_shuba), 58);
      break;
    }

    case SFX_SPIRIT_BELL: {
      // Exact BTROOT.EXE 0x4DAF high bell chime, rendered as pure sine chime for watch speaker clarity
      static const SpeakerNote s_bell[] = {
        {  96, SpeakerWaveformSine,  90, 0, 0 },
        { 103, SpeakerWaveformSine, 150, 0, 0 },
      };
      play_notes_scaled(s_bell, ARRAY_LENGTH(s_bell), 74);
      break;
    }
  }
}

#else

// Platforms without a speaker (e.g. gabbro / Pebble Round 2): zero-overhead stubs
void audio_init(void) {}
void audio_deinit(void) {}
bool audio_is_supported(void) { return false; }
bool audio_is_enabled(void) { return false; }
void audio_set_enabled(bool enabled) { (void)enabled; }
void audio_play_song(SongId song) { (void)song; }
void audio_play_random_motif(void) {}
void audio_play_sfx(SfxId sfx) { (void)sfx; }
void audio_stop(void) {}

#endif
