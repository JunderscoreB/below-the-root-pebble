/**
 * Commodore 64 Extractor: Below the Root (1984) Side A + Side B (.d64).
 *
 * Accepts:
 *  - Both C64 1541 disk images (Side A + Side B) selected together or staged one at a time
 *  - A .zip archive containing both C64 .d64 images
 *
 * Produces normalized PebbleOS resource binaries matching `public/resource_slots.json`,
 * including native 8x8 C64 tilesets, 24x42 VIC-II sprites, all 512 rooms, all 216 strings,
 * and all 10 original two-voice SID music compositions.
 */

import { strFromU8, strToU8 } from 'fflate';
import { renderShubaMenuIconPng } from '../core/png_quantize';
import type {
  DetectedFormat,
  GameExtractor,
  InputFile,
  NormalizedAssetBundle,
} from '../core/types';
import { convertSprite128To64 } from './apple2';
import {
  ITEM_RANGES_SIG,
  QUESTER_INDEX_SIG,
  ROOM0_HEADER_SIG,
  ROOM3D_FOOTER_SIG,
  expandInputFiles,
  formatItemName,
  formatTitleCase,
  formatTraitLine,
  matchesAt,
  splitByByte,
} from './dos';

const D64_STD_SIZE = 174848; // 683 sectors x 256 B (35 tracks)
const D64_ERR_SIZE = 175531; // 683 sectors + 683 error bytes
const ROOMS_BYTE_LEN = 512 * 256;

// Standard Commodore 1541 sectors-per-track layout (tracks 1..35)
const SECS_PER_TRACK = [
  0,
  21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, // T01..T17
  19, 19, 19, 19, 19, 19, 19, // T18..T24
  18, 18, 18, 18, 18, 18, // T25..T30
  17, 17, 17, 17, 17, // T31..T35
];

const TRACK_OFFSETS: number[] = (() => {
  const offs = [0];
  let acc = 0;
  for (let t = 1; t <= 35; t++) {
    offs.push(acc);
    acc += SECS_PER_TRACK[t] * 256;
  }
  return offs;
})();

interface ResolvedC64Sources {
  sideAFile: InputFile;
  sideBFile: InputFile;
  ram: Uint8Array;
  playerPrgs: Uint8Array[]; // 5 x PLAYER0..PLAYER4 payloads (3071+ B each)
  variant: string;
}

function isD64Size(len: number): boolean {
  return len === D64_STD_SIZE || len === D64_ERR_SIZE;
}

function d64Sector(disk: Uint8Array, track: number, sector: number): Uint8Array {
  const off = TRACK_OFFSETS[track] + sector * 256;
  return disk.subarray(off, off + 256);
}

/** Read all PRG files from a Commodore 1541 .d64 directory (Track 18). */
function readD64Directory(disk: Uint8Array): Map<string, { loadAddr: number; payload: Uint8Array }> {
  const files = new Map<string, { loadAddr: number; payload: Uint8Array }>();
  if (!isD64Size(disk.length)) return files;

  const bam = d64Sector(disk, 18, 0);
  let t = bam[0];
  let s = bam[1];
  const visitedDir = new Set<number>();

  while (t >= 1 && t <= 35 && s < SECS_PER_TRACK[t]) {
    const dKey = t * 32 + s;
    if (visitedDir.has(dKey)) break;
    visitedDir.add(dKey);

    const blk = d64Sector(disk, t, s);
    for (let i = 0; i < 8; i++) {
      const ent = blk.subarray(i * 32, (i + 1) * 32);
      const ftype = ent[2];
      if ((ftype & 7) !== 2) continue; // PRG files only

      let name = '';
      for (let c = 5; c < 21; c++) {
        const ch = ent[c];
        if (ch === 0xa0) break;
        if (ch >= 32 && ch < 127) name += String.fromCharCode(ch);
      }
      name = name.trim();

      let ct = ent[3];
      let cs = ent[4];
      const chunks: Uint8Array[] = [];
      const visitedChain = new Set<number>();
      let totalLen = 0;

      while (ct >= 1 && ct <= 35 && cs < SECS_PER_TRACK[ct]) {
        const cKey = ct * 32 + cs;
        if (visitedChain.has(cKey)) break;
        visitedChain.add(cKey);
        const cb = d64Sector(disk, ct, cs);
        const nt = cb[0];
        const ns = cb[1];
        const slice = nt === 0 ? cb.subarray(2, Math.min(256, ns + 1)) : cb.subarray(2, 256);
        chunks.push(slice);
        totalLen += slice.length;
        ct = nt;
        cs = ns;
      }

      if (totalLen < 2) continue;
      const raw = new Uint8Array(totalLen);
      let pos = 0;
      for (const ch of chunks) {
        raw.set(ch, pos);
        pos += ch.length;
      }
      const loadAddr = raw[0] | (raw[1] << 8);
      files.set(name, { loadAddr, payload: raw.subarray(2) });
    }

    t = blk[0];
    s = blk[1];
  }
  return files;
}

/**
 * Decrunch the 1984 Windham / Action-Replay C64 `BELOW` PRG snapshot into full 64 KB RAM.
 * Matches the exact 6502 decruncher stub at $080D -> $05AB -> $003E.
 */
function decrunchBelowPrg(prgPayload: Uint8Array): Uint8Array | null {
  if (prgPayload.length < 0x500) return null;

  // Check if payload starts with the $0801 SYS 2061 wrapper (copy $0859 -> $039C)
  let body: Uint8Array;
  if (
    prgPayload[0] === 0x0b &&
    prgPayload[1] === 0x08 &&
    prgPayload[0x0c] === 0x78 &&
    prgPayload[0x29] === 0xa2 &&
    prgPayload[0x2a] === 0x9c
  ) {
    body = prgPayload.subarray(0x58);
  } else if (prgPayload[0] === 0x9a && prgPayload[1] === 0xa0) {
    // Direct `1BELOW THE ROOT` body (already starts at $039C + 2)
    body = new Uint8Array(prgPayload.length + 2);
    body[0] = 0xa2;
    body[1] = 0xff;
    body.set(prgPayload, 2);
  } else {
    return null;
  }

  const mem = new Uint8Array(65536);
  if (0x039c + body.length > 65536) return null;
  mem.set(body, 0x039c);
  const endPtr = 0x039c + body.length;

  // Stage 1 ($05AB): relocate compressed stream backwards from endPtr..$0A00 -> $FFFF downwards
  let b0 = 0xffff;
  let srcP = endPtr;
  while ((srcP >>> 8) !== 0x09) {
    mem[b0] = mem[srcP];
    srcP = (srcP - 1) & 0xffff;
    b0 = (b0 - 1) & 0xffff;
  }

  let src = (b0 + 1) & 0xffff;
  let dst = mem[0x0704] | (mem[0x0705] << 8);
  const ram = new Uint8Array(mem);

  // Stage 2 ($003E): RLE / literal decrunch into $0100..$FEFF
  let guard = 0;
  while ((dst >>> 8) !== 0xff && src <= 0xffff && guard < 100000) {
    guard++;
    const ctrl = mem[src];
    src = (src + 1) & 0xffff;
    if (ctrl & 0x80) {
      const cnt = (ctrl & 0x3f) + 1;
      if (ctrl & 0x40) {
        for (let i = 0; i < cnt; i++) {
          ram[dst] = mem[src];
          src = (src + 1) & 0xffff;
          dst = (dst + 1) & 0xffff;
        }
      } else {
        const val = mem[src];
        src = (src + 1) & 0xffff;
        for (let i = 0; i < cnt; i++) {
          ram[dst] = val;
          dst = (dst + 1) & 0xffff;
        }
      }
    } else if (ctrl & 0x40) {
      for (let i = 0; i < 256; i++) {
        ram[dst] = mem[src];
        src = (src + 1) & 0xffff;
        dst = (dst + 1) & 0xffff;
      }
    } else {
      const cnt = (ctrl & 0x3f) + 1;
      for (let i = 0; i < cnt; i++) {
        ram[dst] = (dst & 0xff) ^ ((dst >>> 8) & 0xff);
        dst = (dst + 1) & 0xffff;
      }
    }
  }

  if (
    matchesAt(ram, 0xa7a0, ITEM_RANGES_SIG) &&
    matchesAt(ram, 0x9ca3, QUESTER_INDEX_SIG)
  ) {
    return ram;
  }
  return null;
}

function tryParseC64SideA(
  disk: Uint8Array
): { ram: Uint8Array; playerPrgs: Uint8Array[] } | null {
  if (!isD64Size(disk.length)) return null;
  const dir = readD64Directory(disk);

  const playerPrgs: Uint8Array[] = [];
  for (let q = 0; q < 5; q++) {
    const p = dir.get(`PLAYER${q}`);
    if (!p || p.payload.length < 24 * 128 - 4) return null;
    // Pad to 24 * 128 = 3072 B if last trailing 0 byte was omitted
    const full = new Uint8Array(24 * 128);
    full.set(p.payload.subarray(0, Math.min(p.payload.length, 24 * 128)));
    playerPrgs.push(full);
  }

  const below = dir.get('BELOW') ?? dir.get('1BELOW THE ROOT');
  if (!below) return null;
  const ram = decrunchBelowPrg(below.payload);
  if (!ram) return null;

  return { ram, playerPrgs };
}

function isC64SideB(disk: Uint8Array): boolean {
  if (!isD64Size(disk.length)) return false;
  const r0 = d64Sector(disk, 2, 0);
  const r3d = d64Sector(disk, 5, 7);
  return matchesAt(r0, 0, ROOM0_HEADER_SIG) && matchesAt(r3d, 248, ROOM3D_FOOTER_SIG);
}

function resolveC64Sources(rawFiles: InputFile[]): {
  sources?: ResolvedC64Sources;
  partial?: 'side-a-only' | 'side-b-only';
  matchedName?: string;
} {
  const expanded = expandInputFiles(rawFiles);
  let sideAFile: InputFile | null = null;
  let sideAData: { ram: Uint8Array; playerPrgs: Uint8Array[] } | null = null;
  let sideBFile: InputFile | null = null;

  for (const f of expanded) {
    if (!isD64Size(f.data.length)) continue;
    if (!sideAFile) {
      const parsed = tryParseC64SideA(f.data);
      if (parsed) {
        sideAFile = f;
        sideAData = parsed;
        continue;
      }
    }
    if (!sideBFile && isC64SideB(f.data)) {
      sideBFile = f;
    }
  }

  if (sideAFile && sideAData && sideBFile) {
    const fromZip = rawFiles.some((f) => f.name.toLowerCase().endsWith('.zip'));
    return {
      sources: {
        sideAFile,
        sideBFile,
        ram: sideAData.ram,
        playerPrgs: sideAData.playerPrgs,
        variant: fromZip ? 'c64-zip-archive' : 'c64-d64-pair',
      },
    };
  }
  if (sideAFile) return { partial: 'side-a-only', matchedName: sideAFile.name };
  if (sideBFile) return { partial: 'side-b-only', matchedName: sideBFile.name };
  return {};
}

/**
 * Decode all 10 original two-voice C64 SID songs ($2844/$284F pointer tables -> $28D2..$2B36)
 * into our Pebble watchapp MUSIC_BIN format by simulating the exact 6502 timer loop at $285A.
 */
function extractC64MusicBin(ram: Uint8Array): { bytes: Uint8Array; songCount: number } {
  const headerSize = 10 * 6;
  const header = new Uint8Array(headerSize);
  const headerView = new DataView(header.buffer);
  const bodyChunks: number[] = [];

  for (let si = 0; si < 10; si++) {
    let ptr = ram[0x2844 + si] | (ram[0x284f + si] << 8);
    const v1: Array<[number, number]> = [];
    const v2: Array<[number, number]> = [];

    let t1 = 1;
    let t2 = 1;
    let guard = 0;
    let done = false;

    while (!done && ptr < 0x2b37 && guard < 200) {
      guard++;
      const step = Math.min(t1, t2);
      t1 -= step;
      t2 -= step;

      if (t1 === 0) {
        const note = ram[ptr];
        if (note & 0x80) {
          done = true;
          break;
        }
        const dur = ram[ptr + 1];
        ptr += 2;
        const midi = note === 0x27 || note === 0 ? 0 : (89 - note) & 0xff;
        v1.push([midi, dur]);
        t1 = dur > 0 ? dur : 1;
      }

      if (t2 === 0 && !done) {
        const note = ram[ptr];
        if (note & 0x80) {
          done = true;
          break;
        }
        const dur = ram[ptr + 1];
        ptr += 2;
        const midi = note === 0x27 || note === 0 ? 0 : (89 - note) & 0xff;
        v2.push([midi, dur]);
        t2 = dur > 0 ? dur : 1;
      }
    }

    const v1Off = headerSize + bodyChunks.length;
    for (const [m, d] of v1) bodyChunks.push(m & 0xff, d & 0xff);
    const v2Off = headerSize + bodyChunks.length;
    for (const [m, d] of v2) bodyChunks.push(m & 0xff, d & 0xff);

    const hb = si * 6;
    headerView.setUint16(hb, v1Off, true);
    header[hb + 2] = v1.length & 0xff;
    headerView.setUint16(hb + 3, v2Off, true);
    header[hb + 5] = v2.length & 0xff;
  }

  const out = new Uint8Array(headerSize + bodyChunks.length);
  out.set(header, 0);
  out.set(bodyChunks, headerSize);
  return { bytes: out, songCount: 10 };
}

function niceSentence(s: string): string {
  return s
    .replace(/\s+/g, ' ')
    .trim()
    .toLowerCase()
    .replace(/(^|[.!?]\s+)([a-z])/g, (_m, p1: string, p2: string) => p1 + p2.toUpperCase())
    .replace(/\bgreen-sky\b/gi, 'Green-Sky')
    .replace(/\berdling\b/gi, 'Erdling')
    .replace(/\bkindar\b/gi, 'Kindar')
    .replace(/\braamo\b/gi, 'Raamo')
    .replace(/\bi am\b/gi, 'I am');
}

function extractC64ExtraStrings(ram: Uint8Array): Uint8Array[] {
  // Parse 5 quester names + 5 original trait blurbs from $34B0..$3760
  const lines: string[] = [];
  for (const chunk of splitByByte(ram.subarray(0x34b0, 0x3760), 0xff)) {
    const marker = chunk.indexOf(0xc3);
    if (marker < 0) continue;
    const text = strFromU8(chunk.subarray(marker + 1), true).trim();
    if (text.length >= 4) lines.push(text);
  }

  // Lines repeat in groups of 3 per quester: [NAME, DESC, TRAITS]
  const names: Uint8Array[] = [];
  const traits: Uint8Array[] = [];
  for (let q = 0; q < 5; q++) {
    const idx = lines.findIndex((ln) => ln.includes('--'));
    if (idx >= 2) {
      names.push(strToU8(formatTitleCase(lines[idx - 2])));
      traits.push(strToU8(formatTraitLine(strToU8(lines[idx]))));
      lines.splice(0, idx + 1);
    }
  }
  if (names.length !== 5 || traits.length !== 5) {
    throw new Error('Failed to locate character names and traits inside C64 program.');
  }

  // 15 item names (IDs 198..212): 15 fixed 16-byte entries at $AFF7..$B0E6
  const items: Uint8Array[] = [];
  for (let i = 0; i < 15; i++) {
    const rawItem = ram.subarray(0xaff7 + i * 16, 0xaff7 + (i + 1) * 16);
    items.push(strToU8(formatItemName(rawItem)));
  }

  // Copyright banner (ID 213)
  const cpSeg = strFromU8(ram.subarray(0x2c10, 0x2c60), true);
  const cpStr = cpSeg.includes('WINDHAM')
    ? 'Windham Classics  (C) 1984  All Rights Reserved'
    : '';

  // Demo captions 1 & 2 (IDs 214, 215) at $2C60..$2D30
  const demoChunks = splitByByte(ram.subarray(0x2c5a, 0x2d35), 0xff);
  const demoEntry = demoChunks.find((c) => strFromU8(c, true).includes('CHOOSE TO BE'));
  let demo1 = '';
  let demo2 = '';
  if (demoEntry) {
    const m = demoEntry.indexOf(0xc3);
    const full = strFromU8(demoEntry.subarray(m >= 0 ? m + 1 : 0), true)
      .replace(/\s+/g, ' ')
      .trim();
    const splitAt = full.toUpperCase().indexOf('SET FORTH');
    demo1 = niceSentence(splitAt > 0 ? full.slice(0, splitAt) : full);
    demo2 = niceSentence(splitAt > 0 ? full.slice(splitAt) : '');
  }

  // Victory text (ID 216) at $9E10..$9EA5
  const winChunks = splitByByte(ram.subarray(0x9e10, 0x9eb0), 0xff)
    .slice(0, 2)
    .map((c) => {
      const m = c.indexOf(0xc3);
      return strFromU8(c.subarray(m >= 0 ? m + 1 : 0), true).trim();
    })
    .filter(Boolean);
  const victory = niceSentence(winChunks.join(' '));

  return [
    ...traits,
    ...names,
    ...items,
    strToU8(cpStr),
    strToU8(demo1),
    strToU8(demo2),
    strToU8(victory),
    strToU8('Commodore 64'),
  ];
}

export const c64Extractor: GameExtractor = {
  id: 'c64',

  async detect(files: InputFile[]): Promise<DetectedFormat> {
    if (files.length === 0) {
      return { platform: 'unknown', supported: false, confidence: 'none' };
    }

    const { sources, partial, matchedName } = resolveC64Sources(files);
    if (sources) {
      return {
        platform: 'c64',
        variant: sources.variant,
        supported: true,
        confidence: 'signature',
        matchedFiles: [sources.sideAFile.name, sources.sideBFile.name],
      };
    }

    if (partial === 'side-a-only') {
      return {
        platform: 'c64',
        variant: 'c64-missing-side-b',
        supported: false,
        confidence: 'signature',
        matchedFiles: matchedName ? [matchedName] : undefined,
        reason:
          'Found Commodore 64 Side A, but Side B is missing. Please select BOTH Side A and Side B (.d64) together (or a .zip containing both).',
      };
    }

    if (partial === 'side-b-only') {
      return {
        platform: 'c64',
        variant: 'c64-missing-side-a',
        supported: false,
        confidence: 'signature',
        matchedFiles: matchedName ? [matchedName] : undefined,
        reason:
          'Found Commodore 64 Side B, but Side A is missing. Please select BOTH Side A and Side B (.d64) together (or a .zip containing both).',
      };
    }

    return { platform: 'unknown', supported: false, confidence: 'none' };
  },

  async extract(
    files: InputFile[],
    onProgress?: (msg: string) => void
  ): Promise<NormalizedAssetBundle> {
    onProgress?.('Scanning and decrunching Commodore 64 Side A + Side B...');
    const { sources } = resolveC64Sources(files);
    if (!sources) {
      const det = await this.detect(files);
      throw new Error(det.reason || 'Unrecognized Commodore 64 disk images.');
    }

    const { sideBFile, ram, playerPrgs, variant } = sources;
    const sb = sideBFile.data;

    // 1. ROOMS_BIN: 512 rooms from Side B (track = 2 + floor(rid / 18), sector = rid % 18)
    onProgress?.('Extracting 512 Green-Sky & Below the Root rooms from Side B...');
    const roomsBin = new Uint8Array(ROOMS_BYTE_LEN);
    for (let rid = 0; rid < 512; rid++) {
      if (rid === 288) continue; // T18 S00 is 1541 BAM header; room 0x120 is unused
      const track = 2 + Math.floor(rid / 18);
      const sector = rid % 18;
      roomsBin.set(d64Sector(sb, track, sector), rid * 256);
    }

    // 2. TILESETS_BIN: native 8x8 C64 Hi-Res tilesets ($C700/$C800 above, $B700/$B800 below)
    onProgress?.('Extracting native C64 above-ground and underground tilesets...');
    const tilesetsBin = new Uint8Array(4608);
    tilesetsBin.set(ram.subarray(0xc700, 0xc800), 0);
    tilesetsBin.set(ram.subarray(0xc800, 0xd000), 256);
    tilesetsBin.set(ram.subarray(0xb700, 0xb800), 2304);
    tilesetsBin.set(ram.subarray(0xb800, 0xc000), 2304 + 256);

    // 3. SPRITES_BIN: 34 NPC/creature sprites ($E000..$F0FF) + 5 questers (PLAYER0..PLAYER4)
    onProgress?.('Converting 159 Commodore 64 VIC-II character & NPC sprite frames...');
    const spritesBin = new Uint8Array(159 * 64);
    for (let i = 0; i < 34; i++) {
      const spr128 = ram.subarray(0xe000 + i * 128, 0xe000 + (i + 1) * 128);
      spritesBin.set(convertSprite128To64(spr128, false), i * 64);
    }
    for (let q = 0; q < 5; q++) {
      const prg = playerPrgs[q];
      for (let f = 0; f < 24; f++) {
        const spr128 = prg.subarray(f * 128, (f + 1) * 128);
        spritesBin.set(convertSprite128To64(spr128, false), (34 + q * 25 + f) * 64);
      }
    }

    // 4. WORLD_META_BIN: bitmap (word-swapped), init_objects, item_ranges, quester stats, 216 strings
    onProgress?.('Extracting C64 world metadata and 216 strings...');
    const extBitmap = new Uint8Array(64);
    for (let i = 0; i < 64; i++) {
      extBitmap[i] = ram[0xa6bb + (i ^ 1)];
    }
    const initObjects = ram.subarray(0xc400, 0xc400 + 768);
    const itemRanges = ram.subarray(0xa7a0, 0xa7a0 + 16);

    const qStats = new Uint8Array(5 * 14);
    for (let q = 0; q < 5; q++) {
      const endIdx = ram[0x9ca3 + q];
      const srcStart = 0x9ca9 + endIdx - 13;
      qStats.set(ram.subarray(srcStart, srcStart + 14), q * 14);
    }

    const gameStrings = splitByByte(ram.subarray(0x4500, 0x55c8), 0xff).filter(
      (s) => s.length > 0
    );
    if (gameStrings.length !== 187) {
      throw new Error(
        `Unexpected C64 string table count (${gameStrings.length}, expected 187). Disk image may be corrupted.`
      );
    }
    const extraStrings = extractC64ExtraStrings(ram);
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

    // 5. MUSIC_BIN: 10 two-voice SID compositions!
    onProgress?.('Decoding 10 two-voice Commodore 64 SID music compositions...');
    const { bytes: musicBin, songCount } = extractC64MusicBin(ram);

    // 6. IMAGE_MENU_ICON: 25x25 Shuba gliding icon rendered from Quester 0 frame 7
    onProgress?.('Rendering Pebble watch menu icon...');
    const menuIconPng = renderShubaMenuIconPng(spritesBin);

    return {
      sourcePlatform: 'c64',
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
        songCount,
        warnings: [],
      },
    };
  },
};
