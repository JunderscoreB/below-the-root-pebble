/**
 * Minimal dependency-free PNG encoder for PebbleOS menu icons (emery / gabbro).
 * Generates exact 1-bit grayscale + tRNS PNGs matching Pebble SDK `bitmapgen.py`.
 */

import { zlibSync } from 'fflate';

const PNG_SIGNATURE = new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

// Standard IEEE 802.3 CRC-32 table (used exclusively for PNG chunk CRCs)
const IEEE_CRC_TABLE: Uint32Array = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n++) {
    let c = n;
    for (let k = 0; k < 8; k++) {
      c = (c & 1) !== 0 ? (0xedb88320 ^ (c >>> 1)) >>> 0 : (c >>> 1);
    }
    table[n] = c >>> 0;
  }
  return table;
})();

function ieeeCrc32(data: Uint8Array): number {
  let c = 0xffffffff;
  for (let i = 0; i < data.length; i++) {
    c = IEEE_CRC_TABLE[(c ^ data[i]) & 0xff] ^ (c >>> 8);
  }
  return (c ^ 0xffffffff) >>> 0;
}

function makePngChunk(type: string, data: Uint8Array): Uint8Array {
  const chunk = new Uint8Array(12 + data.length);
  const view = new DataView(chunk.buffer);
  view.setUint32(0, data.length, false);
  for (let i = 0; i < 4; i++) {
    chunk[4 + i] = type.charCodeAt(i);
  }
  chunk.set(data, 8);
  const crc = ieeeCrc32(chunk.subarray(4, 8 + data.length));
  view.setUint32(8 + data.length, crc, false);
  return chunk;
}

/**
 * Encode a 1-bit grayscale PNG with optional transparent-white tRNS chunk
 * (identical format to Pebble SDK bitmapgen output for 1-bit monochrome icons:
 * bit 0 = opaque black foreground, bit 1 = transparent background).
 */
export function encodePebbleMonoIconPng(
  width: number,
  height: number,
  opaqueMask: Uint8Array
): Uint8Array {
  if (opaqueMask.length !== width * height) {
    throw new Error(`Mask size ${opaqueMask.length} does not match ${width}x${height}.`);
  }

  const ihdr = new Uint8Array(13);
  const ihdrView = new DataView(ihdr.buffer);
  ihdrView.setUint32(0, width, false);
  ihdrView.setUint32(4, height, false);
  ihdr[8] = 1; // bit depth = 1
  ihdr[9] = 0; // color type = 0 (grayscale)
  ihdr[10] = 0; // compression = deflate
  ihdr[11] = 0; // filter = adaptive
  ihdr[12] = 0; // interlace = none

  // tRNS for grayscale: 2-byte big-endian gray value 0x0001 = white (transparent)
  const trns = new Uint8Array([0x00, 0x01]);

  const rowBytes = Math.ceil(width / 8);
  const rawScanlines = new Uint8Array(height * (1 + rowBytes));

  for (let y = 0; y < height; y++) {
    const rowStart = y * (1 + rowBytes);
    rawScanlines[rowStart] = 0; // filter type 0 (None)
    for (let b = 0; b < rowBytes; b++) {
      let byteVal = 0xff; // default all white (transparent)
      for (let bit = 0; bit < 8; bit++) {
        const x = b * 8 + bit;
        if (x < width && opaqueMask[y * width + x] !== 0) {
          byteVal &= ~(1 << (7 - bit)); // 0 = black (opaque)
        }
      }
      rawScanlines[rowStart + 1 + b] = byteVal;
    }
  }

  const compressed = zlibSync(rawScanlines, { level: 9 });

  const chunks = [
    PNG_SIGNATURE,
    makePngChunk('IHDR', ihdr),
    makePngChunk('tRNS', trns),
    makePngChunk('IDAT', compressed),
    makePngChunk('IEND', new Uint8Array(0)),
  ];

  const totalLen = chunks.reduce((sum, c) => sum + c.length, 0);
  const out = new Uint8Array(totalLen);
  let pos = 0;
  for (const c of chunks) {
    out.set(c, pos);
    pos += c.length;
  }
  return out;
}

/**
 * Render the authentic 25x25 Shuba gliding silhouette menu icon directly from the
 * user's extracted `sprites.bin` (Quester 0, frame 7 = Shuba gliding right, using
 * the exact BTROOT 64-byte nibble-packed 24x42 sprite format scaled cleanly into 25x25).
 */
export function renderShubaMenuIconPng(spritesBin: Uint8Array): Uint8Array {
  // sprites.bin layout: 34 NPC frames + 5 questers * 25 frames, each 64 bytes
  // (2 halves x 21 rows x 3 nibbles = 12 horizontal bits expanded 2x -> 24x42px).
  // Quester 0, frame 7 (index 34 + 7 = 41) is the authentic Shuba gliding sprite.
  const SPRITE_SIZE = 64;
  const frameIndex = 34 + 7;
  const base = frameIndex * SPRITE_SIZE;

  if (base + SPRITE_SIZE > spritesBin.length) {
    return renderPlaceholderMenuIconPng();
  }

  // Decode full 24x42 1-bit sprite grid (matching watchapp/src/c/renderer.c blit_sprite_24x42)
  const srcW = 24;
  const srcH = 42;
  const grid = new Uint8Array(srcW * srcH);
  let minY = srcH;
  let maxY = -1;

  for (let half = 0; half < 2; half++) {
    const baseN = half * 64;
    for (let row = 0; row < 21; row++) {
      const sy = half * 21 + row;
      for (let col = 0; col < 3; col++) {
        const nidx = baseN + row * 3 + col;
        const byteVal = spritesBin[base + (nidx >>> 1)];
        const nib = (nidx & 1) !== 0 ? (byteVal & 0x0f) : ((byteVal >>> 4) & 0x0f);
        if (nib === 0) continue;
        if (sy < minY) minY = sy;
        if (sy > maxY) maxY = sy;
        for (let bit = 0; bit < 4; bit++) {
          if ((nib & (8 >>> bit)) !== 0) {
            const sx = (col * 4 + bit) * 2;
            grid[sy * srcW + sx] = 1;
            grid[sy * srcW + sx + 1] = 1;
          }
        }
      }
    }
  }

  if (maxY < minY) {
    return renderPlaceholderMenuIconPng();
  }

  // Fit active vertical span [minY..maxY] cleanly into 25x25
  const activeH = maxY - minY + 1;
  const mask = new Uint8Array(25 * 25);
  for (let dy = 0; dy < 25; dy++) {
    const sy = minY + Math.floor((dy * activeH) / 25);
    for (let dx = 0; dx < 24; dx++) {
      if (grid[sy * srcW + dx] !== 0) {
        mask[dy * 25 + dx] = 1;
      }
    }
  }

  return encodePebbleMonoIconPng(25, 25, mask);
}

/**
 * Clean, original 25x25 geometric canopy/tree emblem used ONLY in the asset-free
 * `public/template.pbw` placeholder build.
 */
export function renderPlaceholderMenuIconPng(): Uint8Array {
  const mask = new Uint8Array(25 * 25);
  const setPx = (x: number, y: number) => {
    if (x >= 0 && x < 25 && y >= 0 && y < 25) mask[y * 25 + x] = 1;
  };

  // Stylized geometric leaf / canopy diamond + trunk
  for (let y = 3; y <= 16; y++) {
    const half = y <= 10 ? y - 2 : 17 - y;
    for (let x = 12 - half; x <= 12 + half; x++) {
      setPx(x, y);
    }
  }
  for (let y = 17; y <= 22; y++) {
    setPx(11, y);
    setPx(12, y);
    setPx(13, y);
  }
  for (let x = 8; x <= 16; x++) {
    setPx(x, 22);
  }

  return encodePebbleMonoIconPng(25, 25, mask);
}
