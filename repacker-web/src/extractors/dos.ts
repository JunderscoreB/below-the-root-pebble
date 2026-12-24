/**
 * Iteration 1 Extractor: DOS / IBM PC version of Below the Root (1984).
 *
 * Accepts:
 *  - A .zip archive containing the DOS files (e.g. BTROOT.EXE + SPRITE.DAT)
 *  - Multiple loose DOS files selected together (BTROOT.EXE + SPRITE.DAT)
 *  - Raw PC Booter floppy disk images (.img / .ima) containing both executable
 *    data and room/sprite sectors
 *
 * Produces normalized PebbleOS resource binaries matching `public/resource_slots.json`.
 */

import { strFromU8, strToU8, unzipSync } from 'fflate';
import { renderShubaMenuIconPng } from '../core/png_quantize';
import type {
  DetectedFormat,
  GameExtractor,
  InputFile,
  NormalizedAssetBundle,
} from '../core/types';

// Verified SHA-256 hashes of standard 1984 DOS release payloads
const KNOWN_DOS_EXE_HASHES = new Set([
  '610583ec079afdb45a0a96b21d13a2ca4ba38b90c393358b405ef286005356d9', // BTROOT.EXE (71,184 B)
]);

const KNOWN_DOS_SPRITE_HASHES = new Set([
  'f077c8f7768d16ef8f3e41a8cd410b893a7ae258d930dc97a0eedf7af24c919b', // SPRITE.DAT (157,696 B)
]);

// Compact binary structural markers (non-copyrightable numeric tables/headers)
export const ITEM_RANGES_SIG = new Uint8Array([
  0, 1, 2, 27, 28, 38, 63, 88, 108, 183, 208, 218, 248, 249, 250, 255,
]);
export const QUESTER_INDEX_SIG = new Uint8Array([13, 27, 41, 55, 69]);
export const ROOM0_HEADER_SIG = new Uint8Array([
  0x3f, 0x80, 0xff, 0x80, 0x76, 0x14, 0x05, 0x89,
  0x06, 0x04, 0x15, 0x80, 0x1a, 0x14, 0x89, 0x02,
]);
export const ROOM3D_FOOTER_SIG = new Uint8Array([0x00, 0xb6, 0x14, 0x0f, 0x0a, 0x0a, 0x03, 0x07]);

const DS_BASE = 0x07e20;
const MIN_IMG_SIZE = 0x10f89;
const ROOMS_BYTE_LEN = 512 * 256; // 131,072 bytes
const QUESTER_SPRITE_OFFSET_FROM_ROOMS = 256 * 512; // right after 512 rooms (256 sectors)
const QUESTER_SPRITE_STRIDE = 4 * 512; // 4 sectors per quester
const QUESTER_SPRITE_BYTES = 25 * 64; // 1,600 bytes per quester

const MIN_BANK_BYTES =
  QUESTER_SPRITE_OFFSET_FROM_ROOMS + 4 * QUESTER_SPRITE_STRIDE + QUESTER_SPRITE_BYTES;

interface ResolvedDosSources {
  variant: string;
  confidence: 'hash' | 'signature';
  img: Uint8Array;
  roomsAndSpritesBank: Uint8Array;
  matchedFiles: string[];
  warnings: string[];
}

function isZipBytes(data: Uint8Array): boolean {
  return (
    data.length >= 4 &&
    data[0] === 0x50 &&
    data[1] === 0x4b &&
    (data[2] === 0x03 || data[2] === 0x05) &&
    (data[3] === 0x04 || data[3] === 0x06)
  );
}

/** Expand any supplied .zip archives into a flat list of candidate files. */
export function expandInputFiles(files: InputFile[], depth = 0): InputFile[] {
  if (depth > 2) return files;
  const out: InputFile[] = [];

  for (const file of files) {
    const lower = file.name.toLowerCase();
    if (lower.endsWith('.zip') || isZipBytes(file.data)) {
      let unzipped: Record<string, Uint8Array>;
      try {
        unzipped = unzipSync(file.data);
      } catch {
        // Keep raw file so detection reports a clean error
        out.push(file);
        continue;
      }
      for (const [entryName, entryData] of Object.entries(unzipped)) {
        if (entryName.endsWith('/') || entryName.startsWith('__MACOSX/')) continue;
        if (entryData.length === 0) continue;
        const baseName = entryName.split('/').pop() || entryName;
        if (baseName.startsWith('._')) continue;
        const inner: InputFile = { name: entryName, data: entryData };
        if (baseName.toLowerCase().endsWith('.zip') && depth < 2) {
          out.push(...expandInputFiles([inner], depth + 1));
        } else {
          out.push(inner);
        }
      }
    } else {
      out.push(file);
    }
  }
  return out;
}

// Pure-JS SHA-256 fallback (used only if crypto.subtle is unavailable, e.g. plain HTTP LAN test)
const SHA256_K = new Uint32Array([
  0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
  0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
  0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
  0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
  0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
  0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
  0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
  0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
]);

function sha256FallbackHex(data: Uint8Array): string {
  const bitLen = data.length * 8;
  const paddedLen = Math.ceil((data.length + 9) / 64) * 64;
  const buf = new Uint8Array(paddedLen);
  buf.set(data);
  buf[data.length] = 0x80;
  const view = new DataView(buf.buffer);
  view.setUint32(paddedLen - 8, Math.floor(bitLen / 0x100000000), false);
  view.setUint32(paddedLen - 4, bitLen >>> 0, false);

  let h0 = 0x6a09e667, h1 = 0xbb67ae85, h2 = 0x3c6ef372, h3 = 0xa54ff53a;
  let h4 = 0x510e527f, h5 = 0x9b05688c, h6 = 0x1f83d9ab, h7 = 0x5be0cd19;
  const w = new Uint32Array(64);
  const rotr = (x: number, n: number) => ((x >>> n) | (x << (32 - n))) >>> 0;

  for (let off = 0; off < paddedLen; off += 64) {
    for (let i = 0; i < 16; i++) w[i] = view.getUint32(off + i * 4, false);
    for (let i = 16; i < 64; i++) {
      const s0 = (rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >>> 3)) >>> 0;
      const s1 = (rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >>> 10)) >>> 0;
      w[i] = (w[i - 16] + s0 + w[i - 7] + s1) >>> 0;
    }
    let a = h0, b = h1, c = h2, d = h3, e = h4, f = h5, g = h6, h = h7;
    for (let i = 0; i < 64; i++) {
      const S1 = (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) >>> 0;
      const ch = ((e & f) ^ ((~e) & g)) >>> 0;
      const t1 = (h + S1 + ch + SHA256_K[i] + w[i]) >>> 0;
      const S0 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) >>> 0;
      const maj = ((a & b) ^ (a & c) ^ (b & c)) >>> 0;
      const t2 = (S0 + maj) >>> 0;
      h = g; g = f; f = e; e = (d + t1) >>> 0;
      d = c; c = b; b = a; a = (t1 + t2) >>> 0;
    }
    h0 = (h0 + a) >>> 0; h1 = (h1 + b) >>> 0; h2 = (h2 + c) >>> 0; h3 = (h3 + d) >>> 0;
    h4 = (h4 + e) >>> 0; h5 = (h5 + f) >>> 0; h6 = (h6 + g) >>> 0; h7 = (h7 + h) >>> 0;
  }
  return [h0, h1, h2, h3, h4, h5, h6, h7]
    .map((v) => v.toString(16).padStart(8, '0'))
    .join('');
}

async function sha256Hex(data: Uint8Array): Promise<string> {
  if (globalThis.crypto?.subtle) {
    const copy = new Uint8Array(data);
    const digest = await globalThis.crypto.subtle.digest('SHA-256', copy.buffer);
    return Array.from(new Uint8Array(digest))
      .map((b) => b.toString(16).padStart(2, '0'))
      .join('');
  }
  return sha256FallbackHex(data);
}

export function findSequence(haystack: Uint8Array, needle: Uint8Array, start = 0): number {
  const limit = haystack.length - needle.length;
  outer: for (let i = start; i <= limit; i++) {
    for (let j = 0; j < needle.length; j++) {
      if (haystack[i + j] !== needle[j]) continue outer;
    }
    return i;
  }
  return -1;
}

export function matchesAt(haystack: Uint8Array, offset: number, needle: Uint8Array): boolean {
  if (offset < 0 || offset + needle.length > haystack.length) return false;
  for (let i = 0; i < needle.length; i++) {
    if (haystack[offset + i] !== needle[i]) return false;
  }
  return true;
}

/**
 * Convert a 1984 IBM PC Booter 360 KB (9 sectors/track) or 320 KB (8 sectors/track)
 * raw floppy dump into a reconstructed contiguous DOS image + rooms/sprites bank.
 */
function resolvePcBooterFloppy(
  data: Uint8Array
): { img: Uint8Array; bank: Uint8Array } | null {
  let t8: Uint8Array;
  if (data.length === 368640) {
    // 80 tracks x 9 sectors x 512 B -> strip unused 9th sector per track (native 8-sector layout)
    t8 = new Uint8Array(80 * 8 * 512);
    for (let trk = 0; trk < 80; trk++) {
      const srcOff = trk * 9 * 512;
      t8.set(data.subarray(srcOff, srcOff + 8 * 512), trk * 8 * 512);
    }
  } else if (data.length === 327680) {
    t8 = data;
  } else {
    return null;
  }

  const bank = locateRoomsAndSpritesBank(t8);
  if (!bank) return null;

  // Locate split executable low segment (contains item_ranges at +0x1FE6) and high segment (quester_idx at +0x3290)
  const itemHit = findSequence(t8, ITEM_RANGES_SIG);
  const qHit = findSequence(t8, QUESTER_INDEX_SIG);
  if (itemHit < 0 || qHit < 0) return null;

  const loBase = itemHit - 0x1fe6;
  const hiBase = qHit - 0x3290;
  const SPLIT_OFFSET = 0x21b0;
  const FULL_IMG_LEN = 0x11410;

  if (
    loBase < 0 ||
    loBase + SPLIT_OFFSET > t8.length ||
    hiBase + SPLIT_OFFSET < 0 ||
    hiBase + FULL_IMG_LEN > t8.length
  ) {
    return null;
  }

  const img = new Uint8Array(FULL_IMG_LEN);
  img.set(t8.subarray(loBase, loBase + SPLIT_OFFSET), 0);
  img.set(t8.subarray(hiBase + SPLIT_OFFSET, hiBase + FULL_IMG_LEN), SPLIT_OFFSET);
  return { img, bank };
}

/** Locate the DOS executable image base (such that img + 0x1FE6 holds item_ranges). */
function locateDosImageSlice(data: Uint8Array): Uint8Array | null {
  // Fast path: standard MZ executable (512-byte header)
  if (data.length >= 512 + MIN_IMG_SIZE) {
    const fastImg = data.subarray(512);
    if (
      matchesAt(fastImg, 0x1fe6, ITEM_RANGES_SIG) &&
      matchesAt(fastImg, 0x3290, QUESTER_INDEX_SIG)
    ) {
      return fastImg;
    }
  }

  // Structural scan (handles PC Booter floppy .img/.ima or alternate EXE header sizes)
  let pos = 0;
  while (pos >= 0 && pos < data.length) {
    const hit = findSequence(data, ITEM_RANGES_SIG, pos);
    if (hit < 0) break;
    const base = hit - 0x1fe6;
    if (
      base >= 0 &&
      base + MIN_IMG_SIZE <= data.length &&
      matchesAt(data, base + 0x3290, QUESTER_INDEX_SIG)
    ) {
      return data.subarray(base);
    }
    pos = hit + 1;
  }
  return null;
}

/** Locate the 512-room + 5-quester sprite bank (standard SPRITE.DAT or floppy sector image). */
function locateRoomsAndSpritesBank(data: Uint8Array): Uint8Array | null {
  // Fast path: standard SPRITE.DAT (rooms begin at sector 12 = 0x1800)
  const stdOff = 12 * 512;
  if (
    data.length >= stdOff + MIN_BANK_BYTES &&
    matchesAt(data, stdOff, ROOM0_HEADER_SIG) &&
    matchesAt(data, stdOff + 0x03d * 256 + 248, ROOM3D_FOOTER_SIG)
  ) {
    return data.subarray(stdOff);
  }

  // Sector scan for raw floppy images (.img / .ima)
  let pos = 0;
  while (pos >= 0 && pos < data.length) {
    const hit = findSequence(data, ROOM0_HEADER_SIG, pos);
    if (hit < 0) break;
    if (
      hit + MIN_BANK_BYTES <= data.length &&
      matchesAt(data, hit + 0x03d * 256 + 248, ROOM3D_FOOTER_SIG)
    ) {
      return data.subarray(hit);
    }
    pos = hit + 1;
  }
  return null;
}

async function resolveDosSources(
  rawFiles: InputFile[]
): Promise<{ sources?: ResolvedDosSources; partial?: 'exe-only' | 'data-only'; expanded: InputFile[] }> {
  const expanded = expandInputFiles(rawFiles);
  let img: Uint8Array | null = null;
  let bank: Uint8Array | null = null;
  let exeFileName = '';
  let bankFileName = '';
  let exeHashMatched = false;
  let bankHashMatched = false;
  const warnings: string[] = [];

  for (const file of expanded) {
    if (file.data.length < 16384) continue;
    const hash = await sha256Hex(file.data);

    // Check raw 360 KB / 320 KB IBM PC Booter floppy image first
    if (!img && !bank) {
      const booter = resolvePcBooterFloppy(file.data);
      if (booter) {
        return {
          expanded,
          sources: {
            variant: 'pc-booter-floppy-img',
            confidence: 'signature',
            img: booter.img,
            roomsAndSpritesBank: booter.bank,
            matchedFiles: [file.name],
            warnings: [],
          },
        };
      }
    }

    if (!img) {
      const candidateImg = locateDosImageSlice(file.data);
      if (candidateImg) {
        img = candidateImg;
        exeFileName = file.name;
        exeHashMatched = KNOWN_DOS_EXE_HASHES.has(hash);
      }
    }

    if (!bank) {
      const candidateBank = locateRoomsAndSpritesBank(file.data);
      if (candidateBank) {
        bank = candidateBank;
        bankFileName = file.name;
        bankHashMatched = KNOWN_DOS_SPRITE_HASHES.has(hash);
      }
    }
  }

  if (img && bank) {
    const sameFile = exeFileName === bankFileName;
    const hashVerified = exeHashMatched && bankHashMatched;
    let variant = 'dos-exe-sprite-dat';
    if (sameFile) {
      variant = 'pc-booter-floppy-img';
    } else if (rawFiles.some((f) => f.name.toLowerCase().endsWith('.zip') || isZipBytes(f.data))) {
      variant = 'dos-zip-archive';
    }
    if (!hashVerified) {
      warnings.push(
        'Matched via structural DOS signatures (hash differs from the reference release — double-check rooms after sideloading).'
      );
    }
    return {
      expanded,
      sources: {
        variant,
        confidence: hashVerified ? 'hash' : 'signature',
        img,
        roomsAndSpritesBank: bank,
        matchedFiles: sameFile ? [exeFileName] : [exeFileName, bankFileName],
        warnings,
      },
    };
  }

  if (img && !bank) return { expanded, partial: 'exe-only' };
  if (!img && bank) return { expanded, partial: 'data-only' };
  return { expanded };
}

function titleWord(w: string): string {
  if (!w) return w;
  const upper = w.toUpperCase();
  if (upper === "D'OL") return "D'ol";
  if (upper === 'OF') return 'of';
  if (w.includes("'")) {
    const parts = w.split("'");
    return (
      parts[0].slice(0, 1).toUpperCase() +
      parts[0].slice(1).toLowerCase() +
      "'" +
      parts
        .slice(1)
        .map((p) => p.toLowerCase())
        .join("'")
    );
  }
  return w.slice(0, 1).toUpperCase() + w.slice(1).toLowerCase();
}

export function formatTitleCase(s: string): string {
  return s
    .trim()
    .split(/\s+/)
    .filter(Boolean)
    .map(titleWord)
    .join(' ');
}

export function formatTraitLine(raw: Uint8Array): string {
  const txt = strFromU8(raw, true).trim();
  return txt
    .split('--')
    .map((p) => p.trim())
    .filter(Boolean)
    .map(formatTitleCase)
    .join('\u2014');
}

export function formatItemName(raw: Uint8Array): string {
  let txt = strFromU8(raw, true).trim();
  const upper = txt.toUpperCase();
  for (const prefix of ['A ', 'AN ', 'THE ']) {
    if (upper.startsWith(prefix)) {
      txt = txt.slice(prefix.length).trim();
      break;
    }
  }
  return formatTitleCase(txt);
}

export function splitByByte(buf: Uint8Array, delim: number): Uint8Array[] {
  const out: Uint8Array[] = [];
  let start = 0;
  for (let i = 0; i < buf.length; i++) {
    if (buf[i] === delim) {
      out.push(buf.subarray(start, i));
      start = i + 1;
    }
  }
  if (start <= buf.length) {
    out.push(buf.subarray(start));
  }
  return out;
}

function trimAscii(buf: Uint8Array): string {
  return strFromU8(buf, true).trim();
}

function extractMusicBin(img: Uint8Array): { bytes: Uint8Array; songCount: number } {
  const view = new DataView(img.buffer, img.byteOffset, img.byteLength);
  const ptrs: number[] = [];
  for (let i = 0; i < 10; i++) {
    ptrs.push(view.getUint16(0x10f75 + i * 2, true));
  }

  const headerSize = 10 * 6;
  const header = new Uint8Array(headerSize);
  const headerView = new DataView(header.buffer);
  const bodyChunks: number[] = [];

  for (let si = 0; si < 10; si++) {
    const start = DS_BASE + ptrs[si];
    const end = si < 9 ? DS_BASE + ptrs[si + 1] : 0x10f75;
    const raw = img.subarray(start, end);

    const v1: Array<[number, number]> = [];
    const v2: Array<[number, number]> = [];
    let i = 0;
    let t1 = 0;
    let t2 = 0;

    while (i < raw.length) {
      if (raw[i] === 0xff) break;
      if (raw[i] === 0x63) {
        i++;
        continue;
      }
      if (i + 1 >= raw.length) break;
      const n = raw[i];
      const d = raw[i + 1];
      i += 2;
      const midi = n === 0 ? 0 : (89 - n) & 0xff;
      if (t1 <= t2) {
        v1.push([midi, d]);
        t1 += d;
      } else {
        v2.push([midi, d]);
        t2 += d;
      }
    }

    const v1Off = headerSize + bodyChunks.length;
    for (const [m, d] of v1) {
      bodyChunks.push(m & 0xff, d & 0xff);
    }
    const v2Off = headerSize + bodyChunks.length;
    for (const [m, d] of v2) {
      bodyChunks.push(m & 0xff, d & 0xff);
    }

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

function extractExtraUiStrings(img: Uint8Array): Uint8Array[] {
  // 5 quester traits (IDs 188..192)
  const traitsRaw = splitByByte(img.subarray(0x7905, 0x79c0), 0xff)
    .filter((s) => trimAscii(s).length > 0)
    .slice(0, 5);
  if (traitsRaw.length !== 5) {
    throw new Error('Failed to locate character trait strings inside DOS executable.');
  }
  const traits = traitsRaw.map((s) => strToU8(formatTraitLine(s)));

  // 5 quester names (IDs 193..197)
  const namesRaw = splitByByte(img.subarray(0x3480, 0x349f), 0xff)
    .filter((s) => trimAscii(s).length > 0)
    .slice(0, 5);
  if (namesRaw.length !== 5) {
    throw new Error('Failed to locate character names inside DOS executable.');
  }
  const names = namesRaw.map((s) => strToU8(formatTitleCase(strFromU8(s, true))));

  // 15 item names (IDs 198..212) — starts right after x86 RET (0xC3) at 0x2010
  const itemsRaw = splitByByte(img.subarray(0x2011, 0x2110), 0xff)
    .filter((s) => trimAscii(s).length > 0)
    .slice(0, 15);
  if (itemsRaw.length !== 15) {
    throw new Error('Failed to locate item names inside DOS executable.');
  }
  const items = itemsRaw.map((s) => strToU8(formatItemName(s)));

  // Copyright banner (ID 213)
  const cpSeg = strFromU8(img.subarray(0x110, 0x185), true);
  const cpMatch = /Windham Classics.*?All Rights Reserved/.exec(cpSeg);
  const cpStr = cpMatch ? 'Windham Classics  (C) 1984  All Rights Reserved' : '';

  // Demo captions 1 & 2 (IDs 214, 215)
  const demoParts = splitByByte(img.subarray(0x43dd, 0x4490), 0xff).slice(0, 2);
  const dFull = demoParts
    .map((p) => strFromU8(p, true).trim().replace(/\s+/g, ' '))
    .join(' ');
  const splitAt = dFull.indexOf('Set forth');
  const demo1 = splitAt > 0 ? dFull.slice(0, splitAt).trim() : dFull;
  const demo2 = splitAt > 0 ? dFull.slice(splitAt).trim() : '';

  // Victory text (ID 216)
  const vicNeedle = strToU8('I AM RAAMO');
  const vicRegion = img.subarray(0x4ed0, 0x4f00);
  const vicRel = findSequence(vicRegion, vicNeedle);
  if (vicRel < 0) {
    throw new Error('Failed to locate victory string inside DOS executable.');
  }
  const vicStart = 0x4ed0 + vicRel;
  const vicParts = splitByByte(img.subarray(vicStart, vicStart + 0xa0), 0xff).slice(0, 4);
  const victory = vicParts
    .map((p) => strFromU8(p, true).trim().replace(/\s+/g, ' '))
    .join(' ');

  return [
    ...traits,
    ...names,
    ...items,
    strToU8(cpStr),
    strToU8(demo1),
    strToU8(demo2),
    strToU8(victory),
    strToU8('DOS / IBM PC'),
  ];
}

export const dosExtractor: GameExtractor = {
  id: 'dos',

  async detect(files: InputFile[]): Promise<DetectedFormat> {
    if (files.length === 0) {
      return {
        platform: 'unknown',
        supported: false,
        confidence: 'none',
        reason: 'No files selected. Choose your DOS copy of Below the Root (.zip, .img, or BTROOT.EXE + SPRITE.DAT).',
      };
    }

    const { sources, partial } = await resolveDosSources(files);

    if (sources) {
      return {
        platform: 'dos',
        variant: sources.variant,
        supported: true,
        confidence: sources.confidence,
        matchedFiles: sources.matchedFiles,
      };
    }

    if (partial === 'exe-only') {
      return {
        platform: 'dos',
        variant: 'incomplete-missing-sprite-dat',
        supported: false,
        confidence: 'signature',
        reason:
          'Found BTROOT.EXE, but SPRITE.DAT is missing. Please select BOTH BTROOT.EXE and SPRITE.DAT together (or a .zip archive containing both).',
      };
    }

    if (partial === 'data-only') {
      return {
        platform: 'dos',
        variant: 'incomplete-missing-btroot-exe',
        supported: false,
        confidence: 'signature',
        reason:
          'Found SPRITE.DAT, but BTROOT.EXE is missing. Please select BOTH BTROOT.EXE and SPRITE.DAT together (or a .zip archive containing both).',
      };
    }

    return {
      platform: 'unknown',
      supported: false,
      confidence: 'none',
      reason:
        'Could not recognize a DOS copy of Below the Root (1984) in the selected files. Provide a .zip archive, raw floppy .img/.ima, or both BTROOT.EXE and SPRITE.DAT.',
    };
  },

  async extract(
    files: InputFile[],
    onProgress?: (msg: string) => void
  ): Promise<NormalizedAssetBundle> {
    onProgress?.('Scanning and validating DOS game files...');
    const { sources } = await resolveDosSources(files);
    if (!sources) {
      const det = await this.detect(files);
      throw new Error(det.reason || 'Unrecognized DOS game files.');
    }

    const { img, roomsAndSpritesBank } = sources;

    // 1. ROOMS_BIN: 512 rooms x 256 bytes = 131,072 bytes
    onProgress?.('Extracting 512 Green-Sky & Below the Root rooms...');
    const roomsBin = roomsAndSpritesBank.slice(0, ROOMS_BYTE_LEN);

    // 2. TILESETS_BIN: above-ground (2304 B) + underground/interior (2304 B) = 4,608 bytes
    onProgress?.('Extracting above-ground and underground tilesets...');
    const tsAbove = img.subarray(DS_BASE + 0x53e7, DS_BASE + 0x53e7 + 0x900);
    const tsBelow = img.subarray(DS_BASE + 0x5ce7, DS_BASE + 0x5ce7 + 0x900);
    const tilesetsBin = new Uint8Array(4608);
    tilesetsBin.set(tsAbove, 0);
    tilesetsBin.set(tsBelow, 2304);

    // 3. SPRITES_BIN: 34 NPC/creature frames + 5 questers x 25 frames = 159 x 64 B = 10,176 bytes
    onProgress?.('Extracting 159 character, creature, and NPC sprite frames...');
    const spritesBin = new Uint8Array(159 * 64);
    spritesBin.set(img.subarray(DS_BASE + 0x68e7, DS_BASE + 0x68e7 + 34 * 64), 0);
    for (let q = 0; q < 5; q++) {
      const srcOff = QUESTER_SPRITE_OFFSET_FROM_ROOMS + q * QUESTER_SPRITE_STRIDE;
      spritesBin.set(
        roomsAndSpritesBank.subarray(srcOff, srcOff + QUESTER_SPRITE_BYTES),
        34 * 64 + q * QUESTER_SPRITE_BYTES
      );
    }

    // 4. WORLD_META_BIN: bitmap, initial objects, item ranges, quester stats, 216 strings
    onProgress?.('Extracting world metadata, object placements, and 216 strings...');
    const extBitmap = img.subarray(0x1df8, 0x1df8 + 64);
    const initObjects = img.subarray(DS_BASE + 0x65e7, DS_BASE + 0x65e7 + 768);
    const itemRanges = img.subarray(0x1fe6, 0x1fe6 + 16);

    const qStats = new Uint8Array(5 * 14);
    for (let q = 0; q < 5; q++) {
      const endIdx = img[0x3290 + q];
      const srcStart = 0x3296 + endIdx - 13;
      qStats.set(img.subarray(srcStart, srcStart + 14), q * 14);
    }

    const gameStrings = splitByByte(img.subarray(DS_BASE + 0x4320, DS_BASE + 0x53e7), 0xff).filter(
      (s) => s.length > 0
    );
    if (gameStrings.length !== 187) {
      throw new Error(
        `Unexpected game string table count (${gameStrings.length}, expected 187). File may be corrupted.`
      );
    }
    const allStrings = [...gameStrings, ...extractExtraUiStrings(img)];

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

    // 5. MUSIC_BIN: 10 2-voice PCjr songs
    onProgress?.('Decoding 10 two-voice PCjr music compositions...');
    const { bytes: musicBin, songCount } = extractMusicBin(img);

    // 6. IMAGE_MENU_ICON: 25x25 Shuba icon rendered from extracted sprites.bin
    onProgress?.('Rendering Pebble watch menu icon...');
    const menuIconPng = renderShubaMenuIconPng(spritesBin);

    return {
      sourcePlatform: 'dos',
      sourceVariant: sources.variant,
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
        warnings: sources.warnings,
      },
    };
  },
};
