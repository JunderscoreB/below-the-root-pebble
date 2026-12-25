/**
 * Apple II Extractor: Below the Root (1984) Side 1 + Side 2 (.dsk / .do).
 *
 * Accepts:
 *  - Both Apple II 140 KB disk images (Side 1 + Side 2) selected together or staged one at a time
 *  - A .zip archive containing both Apple II .dsk/.do images
 *
 * Produces normalized PebbleOS resource binaries matching `public/resource_slots.json`.
 */

import { strFromU8, strToU8 } from 'fflate';
import { renderShubaMenuIconPng } from '../core/png_quantize';
import type {
  DetectedFormat,
  GameExtractor,
  InputFile,
  NormalizedAssetBundle,
} from '../core/types';
import {
  ITEM_RANGES_SIG,
  QUESTER_INDEX_SIG,
  ROOM0_HEADER_SIG,
  ROOM3D_FOOTER_SIG,
  expandInputFiles,
  findSequence,
  formatItemName,
  formatTitleCase,
  matchesAt,
  splitByByte,
} from './dos';

const APPLE2_DSK_SIZE = 35 * 16 * 256; // 143,360 bytes
const ROOMS_BYTE_LEN = 512 * 256; // 131,072 bytes
const SIDE2_ROOMS_OFF = 0x01000; // Track 1 Sector 0
const SIDE2_INIT_OBJ_OFF = 0x21f00; // Track 33 Sector 15 .. Track 34 Sector 1 (768 B)

interface ResolvedApple2Sources {
  side1File: InputFile;
  side2File: InputFile;
  ram: Uint8Array;
  variant: string;
}

function readSector(disk: Uint8Array, track: number, sector: number): Uint8Array {
  const off = (track * 16 + sector) * 256;
  return disk.subarray(off, off + 256);
}

/** Extract binary files from an Apple II DOS 3.3 disk catalog (VTOC at T17 S0). */
function readDos33Files(disk: Uint8Array): Map<string, { loadAddr: number; payload: Uint8Array }> {
  const files = new Map<string, { loadAddr: number; payload: Uint8Array }>();
  if (disk.length !== APPLE2_DSK_SIZE) return files;

  const vtoc = readSector(disk, 17, 0);
  let catT = vtoc[1];
  let catS = vtoc[2];
  if (catT !== 17 || catS > 15 || vtoc[3] !== 3) return files;

  const visitedCat = new Set<number>();
  while (catT > 0 && catT < 35 && catS < 16) {
    const key = catT * 16 + catS;
    if (visitedCat.has(key)) break;
    visitedCat.add(key);

    const catSec = readSector(disk, catT, catS);
    for (let i = 0; i < 7; i++) {
      const ent = catSec.subarray(11 + i * 35, 11 + (i + 1) * 35);
      const tsT = ent[0];
      const tsS = ent[1];
      if (tsT === 0 || tsT === 0xff || tsT >= 35 || tsS >= 16) continue;

      const ftype = ent[2] & 0x7f;
      if (ftype !== 4) continue; // Binary ('B') files only

      let name = '';
      for (let c = 3; c < 33; c++) name += String.fromCharCode(ent[c] & 0x7f);
      name = name.trim();

      const chunks: Uint8Array[] = [];
      const visitedTs = new Set<number>();
      let lt = tsT;
      let ls = tsS;
      while (lt > 0 && lt < 35 && ls < 16) {
        const tsKey = lt * 16 + ls;
        if (visitedTs.has(tsKey)) break;
        visitedTs.add(tsKey);
        const tsl = readSector(disk, lt, ls);
        for (let j = 0; j < 122; j++) {
          const dt = tsl[12 + j * 2];
          const ds = tsl[13 + j * 2];
          if (dt === 0 && ds === 0) continue;
          if (dt >= 35 || ds >= 16) break;
          chunks.push(readSector(disk, dt, ds));
        }
        lt = tsl[1];
        ls = tsl[2];
      }

      const raw = new Uint8Array(chunks.length * 256);
      for (let c = 0; c < chunks.length; c++) raw.set(chunks[c], c * 256);
      if (raw.length < 4) continue;

      const loadAddr = raw[0] | (raw[1] << 8);
      const binLen = raw[2] | (raw[3] << 8);
      if (4 + binLen <= raw.length) {
        files.set(name, { loadAddr, payload: raw.subarray(4, 4 + binLen) });
      }
    }

    catT = catSec[1];
    catS = catSec[2];
  }
  return files;
}

/** Attempt to load and (if XOR-obfuscated) decrypt Side 1 GAME1 + GAME2 into 64 KB RAM. */
function tryParseApple2Side1(disk: Uint8Array): Uint8Array | null {
  if (disk.length !== APPLE2_DSK_SIZE) return null;
  const dosFiles = readDos33Files(disk);
  const g1 = dosFiles.get('GAME1');
  const g2 = dosFiles.get('GAME2');
  if (!g1 || !g2) return null;

  // Try both XOR-obfuscated (standard Windham release: byte ^ ((addr + i) & 0xFF)) and plain
  for (const useXor of [true, false]) {
    const ram = new Uint8Array(65536);
    for (const part of [g1, g2]) {
      const a = part.loadAddr;
      const d = part.payload;
      if (a + d.length > 65536) continue;
      if (useXor) {
        for (let i = 0; i < d.length; i++) {
          ram[a + i] = d[i] ^ ((a + i) & 0xff);
        }
      } else {
        ram.set(d, a);
      }
    }
    if (
      matchesAt(ram, 0x7fd1, ITEM_RANGES_SIG) &&
      matchesAt(ram, 0x619d, QUESTER_INDEX_SIG)
    ) {
      return ram;
    }
  }
  return null;
}

function isApple2Side2(disk: Uint8Array): boolean {
  return (
    disk.length === APPLE2_DSK_SIZE &&
    matchesAt(disk, SIDE2_ROOMS_OFF, ROOM0_HEADER_SIG) &&
    matchesAt(disk, SIDE2_ROOMS_OFF + 0x03d * 256 + 248, ROOM3D_FOOTER_SIG)
  );
}

function resolveApple2Sources(rawFiles: InputFile[]): {
  sources?: ResolvedApple2Sources;
  partial?: 'side1-only' | 'side2-only';
  matchedName?: string;
} {
  const expanded = expandInputFiles(rawFiles);
  let side1File: InputFile | null = null;
  let side1Ram: Uint8Array | null = null;
  let side2File: InputFile | null = null;

  for (const f of expanded) {
    if (f.data.length !== APPLE2_DSK_SIZE) continue;
    if (!side1File) {
      const ram = tryParseApple2Side1(f.data);
      if (ram) {
        side1File = f;
        side1Ram = ram;
        continue;
      }
    }
    if (!side2File && isApple2Side2(f.data)) {
      side2File = f;
    }
  }

  if (side1File && side1Ram && side2File) {
    const fromZip = rawFiles.some((f) => f.name.toLowerCase().endsWith('.zip'));
    return {
      sources: {
        side1File,
        side2File,
        ram: side1Ram,
        variant: fromZip ? 'apple2-zip-archive' : 'apple2-dsk-pair',
      },
    };
  }
  if (side1File) return { partial: 'side1-only', matchedName: side1File.name };
  if (side2File) return { partial: 'side2-only', matchedName: side2File.name };
  return {};
}

/**
 * Convert an Apple II 7-bit LSB-first Hi-Res tile row byte into an 8-bit MSB-first Pebble row.
 * Duplicates rightmost pixel (bit 6) into bit 0 so solid/tiling art has zero vertical gaps.
 */
function convertA2TileByte(b: number): number {
  let out = 0;
  for (let k = 0; k < 7; k++) {
    if (b & (1 << k)) {
      out |= 0x80 >> k;
    }
  }
  if (b & 0x40) {
    out |= 0x01;
  }
  return out;
}

/**
 * Convert a 128-byte 24x42px sprite (2 halves x 64 B, 21 rows x 3 bytes/row + 1 pad byte)
 * into the watchapp's 64-byte 12x42px nibble-packed format (expanded 2x horizontally on Pebble).
 */
export function convertSprite128To64(spr128: Uint8Array, lsbFirst: boolean): Uint8Array {
  const out = new Uint8Array(64);
  const nibs = new Uint8Array(64);

  for (let half = 0; half < 2; half++) {
    let nPos = 0;
    const hOff = half * 64;
    for (let r = 0; r < 21; r++) {
      const b0 = spr128[hOff + r * 3];
      const b1 = spr128[hOff + r * 3 + 1];
      const b2 = spr128[hOff + r * 3 + 2];

      let bits12 = 0;
      if (lsbFirst) {
        const val24 = b0 | (b1 << 8) | (b2 << 16);
        for (let p = 0; p < 12; p++) {
          // Point-sample left pixel of each 2px pair so 1px dark details (eyes, limbs) stay crisp
          if ((val24 >>> (2 * p)) & 1) {
            bits12 |= 1 << (11 - p);
          }
        }
      } else {
        const val24 = (b0 << 16) | (b1 << 8) | b2;
        for (let p = 0; p < 12; p++) {
          if ((val24 >>> (23 - 2 * p)) & 1) {
            bits12 |= 1 << (11 - p);
          }
        }
      }

      nibs[nPos++] = (bits12 >>> 8) & 0x0f;
      nibs[nPos++] = (bits12 >>> 4) & 0x0f;
      nibs[nPos++] = bits12 & 0x0f;
    }
    nibs[63] = 0;
    for (let i = 0; i < 32; i++) {
      out[half * 32 + i] = (nibs[i * 2] << 4) | nibs[i * 2 + 1];
    }
  }
  return out;
}

/**
 * Scrub stray disconnected artifact rows (e.g. leftover 0x03 vertical fill lines in rows 9..25
 * of Apple II GAME2 snake frame #26 and spider frame #28) separated from the main sprite body
 * by >= 5 completely blank rows.
 */
export function scrubDisconnectedUpperArtifact(spr64: Uint8Array): Uint8Array {
  let seenBody = false;
  let blankRun = 0;

  for (let gr = 41; gr >= 0; gr--) {
    const half = gr < 21 ? 0 : 1;
    const row = half === 0 ? gr : gr - 21;
    const baseN = half * 64 + row * 3;
    let rowNonZero = false;
    for (let col = 0; col < 3; col++) {
      const nidx = baseN + col;
      const bv = spr64[nidx >> 1];
      const nib = (nidx & 1) ? (bv & 0x0f) : ((bv >> 4) & 0x0f);
      if (nib !== 0) {
        rowNonZero = true;
        break;
      }
    }

    if (rowNonZero) {
      seenBody = true;
      blankRun = 0;
    } else if (seenBody) {
      blankRun++;
      if (blankRun >= 5) {
        for (let cr = 0; cr <= gr; cr++) {
          const ch = cr < 21 ? 0 : 1;
          const crow = ch === 0 ? cr : cr - 21;
          const cbase = ch * 64 + crow * 3;
          for (let col = 0; col < 3; col++) {
            const cn = cbase + col;
            if (cn & 1) {
              spr64[cn >> 1] &= 0xf0;
            } else {
              spr64[cn >> 1] &= 0x0f;
            }
          }
        }
        break;
      }
    }
  }

  return spr64;
}

function stripHiBitAscii(bytes: Uint8Array): string {
  let out = '';
  for (let i = 0; i < bytes.length; i++) {
    const c = bytes[i] & 0x7f;
    out += c >= 32 && c < 127 ? String.fromCharCode(c) : ' ';
  }
  return out;
}

function cleanA2Sentence(bytes: Uint8Array): string {
  const raw = stripHiBitAscii(bytes).replace(/\s+/g, ' ').trim();
  if (!raw) return '';
  return raw.replace(/(^|[.!?]\s+)([A-Z])/g, (_m, p1: string, p2: string) => p1 + p2);
}

function extractApple2ExtraStrings(ram: Uint8Array, qStats: Uint8Array): Uint8Array[] {
  // 5 quester trait summaries (IDs 188..192) derived cleanly from numeric stats
  // (Apple II GAME1/GAME2 does not embed the DOS prose trait taglines)
  const traits: Uint8Array[] = [];
  for (let q = 0; q < 5; q++) {
    const kind = q === 2 || q === 4 ? 'Erdling' : 'Kindar';
    const sp = qStats[q * 14 + 0];
    const st = qStats[q * 14 + 3];
    const spiritDesc =
      sp === 0 ? 'No Spirit Skill' : sp >= 12 ? 'Greatly Spirit Gifted' : 'Moderate Spirit';
    traits.push(strToU8(`${kind}\u2014Stamina ${st}\u2014${spiritDesc}`));
  }

  // 5 quester names (IDs 193..197): 5 fixed 5-byte entries at 0x1AD0
  const names: Uint8Array[] = [];
  for (let q = 0; q < 5; q++) {
    const rawName = stripHiBitAscii(ram.subarray(0x1ad0 + q * 5, 0x1ad0 + (q + 1) * 5)).trim();
    names.push(strToU8(formatTitleCase(rawName)));
  }

  // 15 item names (IDs 198..212): 15 fixed 16-byte entries at 0x7EC0..0x7FAF
  const items: Uint8Array[] = [];
  for (let i = 0; i < 15; i++) {
    const rawItem = strToU8(
      stripHiBitAscii(ram.subarray(0x7ec0 + i * 16, 0x7ec0 + (i + 1) * 16)).trim()
    );
    items.push(strToU8(formatItemName(rawItem)));
  }

  // Copyright banner (ID 213)
  const cpText = stripHiBitAscii(ram.subarray(0x40eb, 0x4138));
  const cpStr = cpText.includes('WINDHAM')
    ? 'Windham Classics  (C) 1984  All Rights Reserved'
    : '';

  // Demo captions 1 & 2 (IDs 214, 215) at 0x413C..0x4200
  const demoSeg = cleanA2Sentence(ram.subarray(0x413c, 0x41f0));
  const splitAt = demoSeg.toUpperCase().indexOf('SET FORTH');
  const demo1Raw = splitAt > 0 ? demoSeg.slice(0, splitAt).trim() : demoSeg;
  const demo2Raw = splitAt > 0 ? demoSeg.slice(splitAt).trim() : '';
  const niceSentence = (s: string): string =>
    s
      .toLowerCase()
      .replace(/(^|[.!?]\s+)([a-z])/g, (_m, p1: string, p2: string) => p1 + p2.toUpperCase())
      .replace(/\bgreen-sky\b/gi, 'Green-Sky')
      .replace(/\berdling\b/gi, 'Erdling')
      .replace(/\bkindar\b/gi, 'Kindar')
      .replace(/\braamo\b/gi, 'Raamo')
      .replace(/\bi am\b/gi, 'I am');

  // Victory text (ID 216): located at 0x72FD ("I AM RAAMO, THE SPIRIT GIFTED...")
  const strippedWin = new Uint8Array(0x90);
  for (let i = 0; i < strippedWin.length; i++) strippedWin[i] = ram[0x72f8 + i] & 0x7f;
  const winNeedle = strToU8('I AM RAAMO');
  const winRel = findSequence(strippedWin, winNeedle);
  let victory = '';
  if (winRel >= 0) {
    const winStart = 0x72f8 + winRel;
    const chunks = splitByByte(ram.subarray(winStart, winStart + 0x90), 0xff)
      .slice(0, 2)
      .map((c) => {
        // Strip leading 6502 control bytes before ASCII text
        let start = 0;
        while (start < c.length && (c[start] & 0x80) === 0) start++;
        return stripHiBitAscii(c.subarray(start)).replace(/\s+/g, ' ').trim();
      })
      .filter(Boolean);
    victory = niceSentence(chunks.join(' '));
  }

  return [
    ...traits,
    ...names,
    ...items,
    strToU8(cpStr),
    strToU8(niceSentence(demo1Raw)),
    strToU8(niceSentence(demo2Raw)),
    strToU8(victory),
    strToU8('Apple II'),
  ];
}

export const apple2Extractor: GameExtractor = {
  id: 'apple2',

  async detect(files: InputFile[]): Promise<DetectedFormat> {
    if (files.length === 0) {
      return { platform: 'unknown', supported: false, confidence: 'none' };
    }

    const { sources, partial, matchedName } = resolveApple2Sources(files);
    if (sources) {
      return {
        platform: 'apple2',
        variant: sources.variant,
        supported: true,
        confidence: 'signature',
        matchedFiles: [sources.side1File.name, sources.side2File.name],
      };
    }

    if (partial === 'side1-only') {
      return {
        platform: 'apple2',
        variant: 'apple2-missing-side2',
        supported: false,
        confidence: 'signature',
        matchedFiles: matchedName ? [matchedName] : undefined,
        reason:
          'Found Apple II Side 1, but Side 2 is missing. Please select BOTH Side 1 and Side 2 (.dsk) together (or a .zip containing both).',
      };
    }

    if (partial === 'side2-only') {
      return {
        platform: 'apple2',
        variant: 'apple2-missing-side1',
        supported: false,
        confidence: 'signature',
        matchedFiles: matchedName ? [matchedName] : undefined,
        reason:
          'Found Apple II Side 2, but Side 1 is missing. Please select BOTH Side 1 and Side 2 (.dsk) together (or a .zip containing both).',
      };
    }

    return { platform: 'unknown', supported: false, confidence: 'none' };
  },

  async extract(
    files: InputFile[],
    onProgress?: (msg: string) => void
  ): Promise<NormalizedAssetBundle> {
    onProgress?.('Scanning and decrypting Apple II Side 1 + Side 2 disk images...');
    const { sources } = resolveApple2Sources(files);
    if (!sources) {
      const det = await this.detect(files);
      throw new Error(det.reason || 'Unrecognized Apple II disk images.');
    }

    const { side1File, side2File, ram, variant } = sources;
    const s1 = side1File.data;
    const s2 = side2File.data;

    // 1. ROOMS_BIN: 512 rooms x 256 bytes from Side 2 Tracks 1..32
    onProgress?.('Extracting 512 rooms from Apple II Side 2...');
    const roomsBin = s2.slice(SIDE2_ROOMS_OFF, SIDE2_ROOMS_OFF + ROOMS_BYTE_LEN);

    // 2. TILESETS_BIN: above-ground (2304 B) + underground/interior (2304 B)
    onProgress?.('Converting Apple II Hi-Res tilesets to Pebble 8x8 format...');
    const tilesetsBin = new Uint8Array(4608);
    // Above-ground: colors at 0x3700 (tile 0 forced to 0/black), 7-bit tiles at 0x3800..0x3FFF
    tilesetsBin.set(ram.subarray(0x3700, 0x3800), 0);
    tilesetsBin[0] = 0;
    for (let i = 0; i < 2048; i++) {
      tilesetsBin[256 + i] = convertA2TileByte(ram[0x3800 + i]);
    }
    // Below-ground: colors at 0x2E00, tiles 0x00..0xDF at 0x2F00..0x35FF, shared items 0xE0..0xFF from 0x3800+0x700
    tilesetsBin.set(ram.subarray(0x2e00, 0x2f00), 2304);
    tilesetsBin[2304] = 0;
    for (let i = 0; i < 224 * 8; i++) {
      tilesetsBin[2304 + 256 + i] = convertA2TileByte(ram[0x2f00 + i]);
    }
    for (let i = 0; i < 32 * 8; i++) {
      tilesetsBin[2304 + 256 + 224 * 8 + i] = convertA2TileByte(ram[0x3800 + 224 * 8 + i]);
    }

    // 3. SPRITES_BIN: 34 NPC/creature sprites (GAME2 0x8500) + 5 questers x 25 frames (Side 1 Tracks 5..9)
    onProgress?.('Converting 159 Apple II character & NPC sprite frames...');
    const spritesBin = new Uint8Array(159 * 64);
    for (let i = 0; i < 34; i++) {
      const spr128 = ram.subarray(0x8500 + i * 128, 0x8500 + (i + 1) * 128);
      spritesBin.set(scrubDisconnectedUpperArtifact(convertSprite128To64(spr128, true)), i * 64);
    }
    for (let q = 0; q < 5; q++) {
      const trkBase = (5 + q) * 4096;
      for (let f = 0; f < 24; f++) {
        const spr128 = s1.subarray(trkBase + f * 128, trkBase + (f + 1) * 128);
        spritesBin.set(convertSprite128To64(spr128, true), (34 + q * 25 + f) * 64);
      }
      // Frame 24 remains zeroed (matches DOS blank slot)
    }

    // 4. WORLD_META_BIN: bitmap (word-swapped), init_objects, item_ranges, quester stats, 216 strings
    onProgress?.('Extracting Apple II world metadata and 216 strings...');
    const extBitmap = new Uint8Array(64);
    for (let i = 0; i < 64; i++) {
      extBitmap[i] = ram[0x1d00 + (i ^ 1)];
    }
    const initObjects = s2.subarray(SIDE2_INIT_OBJ_OFF, SIDE2_INIT_OBJ_OFF + 768);
    const itemRanges = ram.subarray(0x7fd1, 0x7fd1 + 16);
    const qStats = ram.subarray(0x1dc0, 0x1dc0 + 70);

    // Extract 187 game strings at 0x0A00..0x1AC6 (0xFF delimited, high-bit ASCII)
    const rawGameStrs = splitByByte(ram.subarray(0x0a00, 0x1ac6), 0xff).filter(
      (s) => s.length > 0
    );
    if (rawGameStrs.length !== 187) {
      throw new Error(
        `Unexpected Apple II string table count (${rawGameStrs.length}, expected 187). Disk image may be corrupted.`
      );
    }
    const gameStrings = rawGameStrs.map((s) => {
      const clean = new Uint8Array(s.length);
      for (let i = 0; i < s.length; i++) clean[i] = s[i] & 0x7f;
      return clean;
    });
    const extraStrings = extractApple2ExtraStrings(ram, qStats);
    const allStrings = [...gameStrings, ...extraStrings];

    const strOffsets = new Uint8Array(allStrings.length * 2);
    const offView = new DataView(strOffsets.buffer);
    let blobLen = 0;
    for (let i = 0; i < allStrings.length; i++) {
      offView.setUint16(i * 2, blobLen, true);
      blobLen += allStrings[i].length + 1;
    }

    const strBlob = new Uint8Array(blobLen);
    let cursor = 0;
    for (const s of allStrings) {
      strBlob.set(s, cursor);
      cursor += s.length;
      strBlob[cursor++] = 0;
    }

    const worldMetaBin = new Uint8Array(
      64 + 768 + 16 + 70 + 2 + strOffsets.length + strBlob.length
    );
    const metaView = new DataView(worldMetaBin.buffer);
    let mPos = 0;
    worldMetaBin.set(extBitmap, mPos); mPos += 64;
    worldMetaBin.set(initObjects, mPos); mPos += 768;
    worldMetaBin.set(itemRanges, mPos); mPos += 16;
    worldMetaBin.set(qStats, mPos); mPos += 70;
    metaView.setUint16(mPos, allStrings.length, true); mPos += 2;
    worldMetaBin.set(strOffsets, mPos); mPos += strOffsets.length;
    worldMetaBin.set(strBlob, mPos);

    // 5. MUSIC_BIN: valid silent 10-song header (Apple II had a 1-bit clicker, no polyphonic scores)
    const musicBin = new Uint8Array(10 * 6);

    // 6. IMAGE_MENU_ICON: 25x25 Shuba gliding icon rendered from Quester 0 frame 7
    onProgress?.('Rendering Pebble watch menu icon...');
    const menuIconPng = renderShubaMenuIconPng(spritesBin);

    // Unused import guard check
    void strFromU8;

    return {
      sourcePlatform: 'apple2',
      sourceVariant: variant,
      resources: {
        IMAGE_MENU_ICON: menuIconPng,
        ROOMS_BIN: roomsBin,
        TILESETS_BIN: tilesetsBin,
        SPRITES_BIN: spritesBin,
        WORLD_META_BIN: worldMetaBin,
        MUSIC_BIN: musicBin,
      },
      metadata: {
        roomCount: 512,
        spriteCount: 159,
        stringCount: allStrings.length,
        songCount: 0,
        warnings: [
          'Apple II edition has no multi-voice music tracks — sound effects remain active on Pebble Time 2.',
        ],
      },
    };
  },
};
