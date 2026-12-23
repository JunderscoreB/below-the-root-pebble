#!/usr/bin/env node
/**
 * Builds an asset-free, placeholder-only `public/template.pbw` and `public/resource_slots.json`
 * directly from the clean-room watchapp C source in `../below-the-root`.
 *
 * Uses an isolated temporary build directory so the watchapp repo's working resources are
 * never touched or overwritten, and guarantees ZERO copyrighted rooms, tiles, sprites,
 * music, or dialogue strings ever enter `public/template.pbw`.
 */

import { execFileSync } from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import zlib from 'node:zlib';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '..');
const WATCHAPP_DIR = process.env.WATCHAPP_DIR || path.resolve(REPO_ROOT, '..', 'watchapp');

function crc32Ieee(buf) {
  let c = 0xffffffff;
  for (let i = 0; i < buf.length; i++) {
    c ^= buf[i];
    for (let k = 0; k < 8; k++) {
      c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    }
  }
  return (c ^ 0xffffffff) >>> 0;
}

function pngChunk(type, data) {
  const out = Buffer.alloc(12 + data.length);
  out.writeUInt32BE(data.length, 0);
  out.write(type, 4, 4, 'ascii');
  data.copy(out, 8);
  out.writeUInt32BE(crc32Ieee(out.subarray(4, 8 + data.length)), 8 + data.length);
  return out;
}

/** Generate a clean, original 25x25 geometric emblem PNG (RGBA) for the template build. */
function makePlaceholderIconPng() {
  const w = 25;
  const h = 25;
  const raw = Buffer.alloc(h * (1 + w * 4));
  const setPx = (x, y) => {
    if (x < 0 || x >= w || y < 0 || y >= h) return;
    const off = y * (1 + w * 4) + 1 + x * 4;
    raw[off] = 0;
    raw[off + 1] = 0;
    raw[off + 2] = 0;
    raw[off + 3] = 255;
  };
  for (let y = 3; y <= 16; y++) {
    const half = y <= 10 ? y - 2 : 17 - y;
    for (let x = 12 - half; x <= 12 + half; x++) setPx(x, y);
  }
  for (let y = 17; y <= 22; y++) {
    setPx(11, y);
    setPx(12, y);
    setPx(13, y);
  }
  for (let x = 8; x <= 16; x++) setPx(x, 22);

  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(w, 0);
  ihdr.writeUInt32BE(h, 4);
  ihdr[8] = 8; // 8-bit
  ihdr[9] = 6; // RGBA

  return Buffer.concat([
    Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
    pngChunk('IHDR', ihdr),
    pngChunk('IDAT', zlib.deflateSync(raw, { level: 9 })),
    pngChunk('IEND', Buffer.alloc(0)),
  ]);
}

function copyDirRecursive(src, dst) {
  fs.mkdirSync(dst, { recursive: true });
  for (const entry of fs.readdirSync(src, { withFileTypes: true })) {
    const s = path.join(src, entry.name);
    const d = path.join(dst, entry.name);
    if (entry.isDirectory()) {
      copyDirRecursive(s, d);
    } else if (entry.isFile()) {
      fs.copyFileSync(s, d);
    }
  }
}

function main() {
  const pkgPath = path.join(WATCHAPP_DIR, 'package.json');
  if (!fs.existsSync(pkgPath)) {
    throw new Error(`Watchapp package.json not found at ${pkgPath}. Set WATCHAPP_DIR if located elsewhere.`);
  }

  const pkg = JSON.parse(fs.readFileSync(pkgPath, 'utf8'));
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), 'btr-template-'));

  try {
    fs.copyFileSync(pkgPath, path.join(tmpDir, 'package.json'));
    const wscript = path.join(WATCHAPP_DIR, 'wscript');
    if (fs.existsSync(wscript)) {
      fs.copyFileSync(wscript, path.join(tmpDir, 'wscript'));
    }
    copyDirRecursive(path.join(WATCHAPP_DIR, 'src'), path.join(tmpDir, 'src'));

    // Create minimal, strictly placeholder-only resources (ZERO copyrighted data)
    const imgDir = path.join(tmpDir, 'resources', 'images');
    const dataDir = path.join(tmpDir, 'resources', 'data');
    fs.mkdirSync(imgDir, { recursive: true });
    fs.mkdirSync(dataDir, { recursive: true });

    fs.writeFileSync(path.join(imgDir, 'menu_icon.png'), makePlaceholderIconPng());
    // Distinct tiny zero-filled dummy payloads (unique lengths so pbpack doesn't even share slots)
    fs.writeFileSync(path.join(dataDir, 'rooms.bin'), Buffer.alloc(16, 0));
    fs.writeFileSync(path.join(dataDir, 'tilesets.bin'), Buffer.alloc(17, 0));
    fs.writeFileSync(path.join(dataDir, 'sprites.bin'), Buffer.alloc(18, 0));
    fs.writeFileSync(path.join(dataDir, 'world_meta.bin'), Buffer.alloc(19, 0));
    fs.writeFileSync(path.join(dataDir, 'music.bin'), Buffer.alloc(60, 0));

    console.log(`Building asset-free template.pbw in ${tmpDir}...`);
    execFileSync('pebble', ['build'], { cwd: tmpDir, stdio: 'inherit' });

    const builtPbw = path.join(tmpDir, 'build', `${path.basename(tmpDir)}.pbw`);
    if (!fs.existsSync(builtPbw)) {
      throw new Error(`Expected built .pbw at ${builtPbw}`);
    }

    const publicDir = path.join(REPO_ROOT, 'public');
    fs.mkdirSync(publicDir, { recursive: true });
    const outTemplate = path.join(publicDir, 'template.pbw');
    fs.copyFileSync(builtPbw, outTemplate);

    // Emit canonical resource_slots.json directly from the built resource_ids.auto.h + package.json
    const media = pkg.pebble.resources.media;
    const constraintsByName = {
      IMAGE_MENU_ICON: { minBytes: 32 },
      ROOMS_BIN: { exactBytes: 131072 },
      TILESETS_BIN: { exactBytes: 4608 },
      SPRITES_BIN: { exactBytes: 10176 },
      WORLD_META_BIN: { minBytes: 1024 },
      MUSIC_BIN: { minBytes: 60 },
    };

    const slotsManifest = {
      version: 1,
      appUuid: pkg.pebble.uuid,
      appVersion: pkg.version,
      platforms: pkg.pebble.targetPlatforms,
      slots: media.map((m, idx) => ({
        name: m.name,
        fileId: idx + 1,
        type: m.type,
        required: true,
        ...(constraintsByName[m.name] || {}),
      })),
    };

    const outSlots = path.join(publicDir, 'resource_slots.json');
    fs.writeFileSync(outSlots, JSON.stringify(slotsManifest, null, 2) + '\n');

    console.log(`Wrote clean template to ${outTemplate} (${fs.statSync(outTemplate).size} bytes)`);
    console.log(`Wrote slot map to ${outSlots}`);
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
}

main();
