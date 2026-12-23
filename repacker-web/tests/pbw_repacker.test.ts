import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { strFromU8, unzipSync } from 'fflate';
import { describe, expect, it } from 'vitest';
import { stm32Crc32 } from '../src/core/crc_stm32';
import { parsePbpack } from '../src/core/pbpack';
import { repackPbw } from '../src/core/pbw_repacker';
import { renderPlaceholderMenuIconPng } from '../src/core/png_quantize';
import type { NormalizedAssetBundle, ResourceSlotsManifest } from '../src/core/types';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '..');

function makeSyntheticBundle(): NormalizedAssetBundle {
  return {
    sourcePlatform: 'dos',
    sourceVariant: 'synthetic-test',
    resources: {
      IMAGE_MENU_ICON: renderPlaceholderMenuIconPng(),
      ROOMS_BIN: new Uint8Array(131072).fill(0x11),
      TILESETS_BIN: new Uint8Array(4608).fill(0x22),
      SPRITES_BIN: new Uint8Array(10176).fill(0x33),
      WORLD_META_BIN: new Uint8Array(2048).fill(0x44),
      MUSIC_BIN: new Uint8Array(120).fill(0x55),
    },
    metadata: {
      roomCount: 512,
      spriteCount: 159,
      stringCount: 216,
      songCount: 10,
      warnings: [],
    },
  };
}

describe('pbw_repacker', () => {
  it('repacks template.pbw with valid ZIP paths, patched pebble-app.bin headers, and matching manifest CRCs', () => {
    const templatePath = path.join(REPO_ROOT, 'public', 'template.pbw');
    const slotsPath = path.join(REPO_ROOT, 'public', 'resource_slots.json');
    if (!fs.existsSync(templatePath) || !fs.existsSync(slotsPath)) return;

    const templateBytes = new Uint8Array(fs.readFileSync(templatePath));
    const slots: ResourceSlotsManifest = JSON.parse(fs.readFileSync(slotsPath, 'utf8'));
    const bundle = makeSyntheticBundle();

    const fixedTs = 1798050000;
    const res = repackPbw(templateBytes, slots, bundle, { timestamp: fixedTs });
    expect(res.platforms).toContain('emery');

    const outEntries = unzipSync(res.pbwBytes);
    // Top-level appinfo.json with no extra wrapping folder
    expect(outEntries['appinfo.json']).toBeDefined();
    for (const k of Object.keys(outEntries)) {
      expect(k.startsWith('/')).toBe(false);
    }

    for (const plat of res.platforms) {
      const pbpackBytes = outEntries[`${plat}/app_resources.pbpack`];
      const appBin = outEntries[`${plat}/pebble-app.bin`];
      const manifest = JSON.parse(strFromU8(outEntries[`${plat}/manifest.json`]));

      const parsed = parsePbpack(pbpackBytes);
      expect(parsed.numFiles).toBe(slots.slots.length);
      expect(parsed.contentCrc).toBe(res.resourceContentCrc);

      // Verify PebbleProcessInfo header patch (0x78 = content_crc, 0x7C = timestamp)
      const appView = new DataView(appBin.buffer, appBin.byteOffset, appBin.byteLength);
      expect(appView.getUint32(0x78, true)).toBe(parsed.contentCrc);
      expect(appView.getUint32(0x7c, true)).toBe(fixedTs);

      // Verify manifest.json consistency
      expect(manifest.generatedAt).toBe(fixedTs);
      expect(manifest.resources.size).toBe(pbpackBytes.length);
      expect(manifest.resources.crc).toBe(stm32Crc32(pbpackBytes));
      expect(manifest.resources.timestamp).toBe(fixedTs);
      expect(manifest.application.size).toBe(appBin.length);
      expect(manifest.application.crc).toBe(stm32Crc32(appBin));
      expect(manifest.application.timestamp).toBe(fixedTs);
    }
  });

  it('fails loudly if a required slot is missing', () => {
    const templatePath = path.join(REPO_ROOT, 'public', 'template.pbw');
    const slotsPath = path.join(REPO_ROOT, 'public', 'resource_slots.json');
    if (!fs.existsSync(templatePath) || !fs.existsSync(slotsPath)) return;

    const templateBytes = new Uint8Array(fs.readFileSync(templatePath));
    const slots: ResourceSlotsManifest = JSON.parse(fs.readFileSync(slotsPath, 'utf8'));
    const bundle = makeSyntheticBundle();
    delete bundle.resources.ROOMS_BIN;

    expect(() => repackPbw(templateBytes, slots, bundle)).toThrow(/ROOMS_BIN/);
  });
});
