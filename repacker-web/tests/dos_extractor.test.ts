import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { strToU8, zipSync } from 'fflate';
import { describe, expect, it } from 'vitest';
import { convertSprite128To64, scrubDisconnectedUpperArtifact } from '../src/extractors/apple2';
import { detectGameFormat, extractGameAssets } from '../src/extractors/index';
import type { InputFile } from '../src/core/types';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '..');
const LOCAL_REF_ROOT = path.resolve(REPO_ROOT, '..', '..', 'below-the-root-private', 'reference');
const LOCAL_DOS_DIR = process.env.BTR_REF_DIR || path.join(LOCAL_REF_ROOT, 'BTROOT');
const LOCAL_DOS_IMG = path.join(LOCAL_REF_ROOT, 'DOS-image', 'disk01.img');
const LOCAL_C64_A = path.join(LOCAL_REF_ROOT, 'c64', 'Below_the_Root_1984_Windham_Classics_Side_A.d64');
const LOCAL_C64_B = path.join(LOCAL_REF_ROOT, 'c64', 'Below_the_Root_1984_Windham_Classics_Side_B.d64');
const LOCAL_A2_S1 = path.join(
  LOCAL_REF_ROOT,
  'AppleII',
  '372_Below_the_Root_Side_1',
  '372_Below_the_Root_Side_1.dsk'
);
const LOCAL_A2_S2 = path.join(
  LOCAL_REF_ROOT,
  'AppleII',
  '373_Below_the_Root_Side_2',
  '373_Below_the_Root_Side_2.dsk'
);
const LOCAL_PACKED_DIR = path.resolve(REPO_ROOT, '..', 'watchapp', 'resources', 'data');

describe('DOS extractor — negative and platform-rejection tests', () => {
  it('returns clear error on empty input', async () => {
    const det = await detectGameFormat([]);
    expect(det.supported).toBe(false);
    expect(det.platform).toBe('unknown');
  });

  it('rejects empty/truncated files cleanly without crashing', async () => {
    const det = await detectGameFormat([
      { name: 'BTROOT.IMG', data: new Uint8Array(512) },
    ]);
    expect(det.supported).toBe(false);
    expect(det.platform).toBe('unknown');
    await expect(
      extractGameAssets([{ name: 'BTROOT.IMG', data: new Uint8Array(512) }])
    ).rejects.toThrow(/DOS copy/i);
  });

  it('rejects random unrelated .zip archives cleanly', async () => {
    const fakeZip = zipSync({ 'hello.txt': strToU8('not a game') });
    const det = await detectGameFormat([{ name: 'random.zip', data: fakeZip }]);
    expect(det.supported).toBe(false);
    expect(det.platform).toBe('unknown');
  });

  it('detects Commodore 64 .d64 images and shows friendly unsupported message', async () => {
    const mockD64 = new Uint8Array(174848);
    const det = await detectGameFormat([{ name: 'below_the_root.d64', data: mockD64 }]);
    expect(det.supported).toBe(false);
    expect(det.platform).toBe('c64');
    expect(det.reason).toMatch(/Commodore 64/i);
  });

  it('detects Apple II .dsk images (even inside a .zip) and shows friendly unsupported message', async () => {
    const zippedDsk = zipSync({ 'btroot.dsk': new Uint8Array(143360) });
    const det = await detectGameFormat([{ name: 'apple2_bundle.zip', data: zippedDsk }]);
    expect(det.supported).toBe(false);
    expect(det.platform).toBe('apple2');
    expect(det.reason).toMatch(/Apple II/i);
  });
});

describe('DOS extractor — parity against out-of-git reference files (local only)', () => {
  const hasLocalFixture =
    fs.existsSync(path.join(LOCAL_DOS_DIR, 'BTROOT.EXE')) &&
    fs.existsSync(path.join(LOCAL_DOS_DIR, 'SPRITE.DAT'));

  it.skipIf(!hasLocalFixture)('extracts bit-identical resources from loose BTROOT.EXE + SPRITE.DAT', async () => {
    const files: InputFile[] = [
      { name: 'BTROOT.EXE', data: new Uint8Array(fs.readFileSync(path.join(LOCAL_DOS_DIR, 'BTROOT.EXE'))) },
      { name: 'SPRITE.DAT', data: new Uint8Array(fs.readFileSync(path.join(LOCAL_DOS_DIR, 'SPRITE.DAT'))) },
    ];

    const { detected, bundle } = await extractGameAssets(files);
    expect(detected.platform).toBe('dos');
    expect(detected.confidence).toBe('hash');
    expect(bundle.metadata.roomCount).toBe(512);
    expect(bundle.metadata.spriteCount).toBe(159);
    expect(bundle.metadata.stringCount).toBe(217);
    expect(bundle.metadata.songCount).toBe(10);
    expect(Buffer.from(bundle.resources.WORLD_META_BIN).includes(Buffer.from('DOS / IBM PC'))).toBe(true);

    // Check PNG signature on rendered Shuba menu icon
    expect(Array.from(bundle.resources.IMAGE_MENU_ICON.subarray(0, 8))).toEqual([
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
    ]);

    // Compare bit-for-bit against pack_pebble_assets.py outputs
    const expectedMap: Array<[string, string]> = [
      ['ROOMS_BIN', 'rooms.bin'],
      ['TILESETS_BIN', 'tilesets.bin'],
      ['SPRITES_BIN', 'sprites.bin'],
      ['WORLD_META_BIN', 'world_meta.bin'],
      ['MUSIC_BIN', 'music.bin'],
    ];
    for (const [slotName, fileName] of expectedMap) {
      const refPath = path.join(LOCAL_PACKED_DIR, fileName);
      if (fs.existsSync(refPath)) {
        const refBytes = fs.readFileSync(refPath);
        expect(Buffer.from(bundle.resources[slotName]).equals(refBytes), `${slotName} parity`).toBe(true);
      }
    }
  });

  it.skipIf(!hasLocalFixture)('reports a clear partial-file message when only BTROOT.EXE is given', async () => {
    const exeOnly: InputFile[] = [
      { name: 'BTROOT.EXE', data: new Uint8Array(fs.readFileSync(path.join(LOCAL_DOS_DIR, 'BTROOT.EXE'))) },
    ];
    const det = await detectGameFormat(exeOnly);
    expect(det.supported).toBe(false);
    expect(det.reason).toMatch(/SPRITE\.DAT is missing/i);
  });

  it.skipIf(!hasLocalFixture)('extracts identically from a .zip wrapper and a combined floppy .img layout', async () => {
    const exe = new Uint8Array(fs.readFileSync(path.join(LOCAL_DOS_DIR, 'BTROOT.EXE')));
    const spr = new Uint8Array(fs.readFileSync(path.join(LOCAL_DOS_DIR, 'SPRITE.DAT')));

    // 1. ZIP archive wrapper
    const zipped = zipSync({ 'BTROOT/BTROOT.EXE': exe, 'BTROOT/SPRITE.DAT': spr });
    const zipRes = await extractGameAssets([{ name: 'below_the_root_dos.zip', data: zipped }]);
    expect(zipRes.detected.variant).toBe('dos-zip-archive');
    expect(zipRes.detected.confidence).toBe('hash');

    // 2. Combined raw PC Booter floppy .img layout (single file containing both code & sectors)
    const floppy = new Uint8Array(368640); // 360KB floppy
    floppy.set(exe.subarray(512), 0x2400); // shifted sector offset
    floppy.set(spr.subarray(12 * 512), 0x1a000);
    const imgRes = await extractGameAssets([{ name: 'btroot_booter.img', data: floppy }]);
    expect(imgRes.detected.variant).toBe('pc-booter-floppy-img');
    expect(imgRes.detected.confidence).toBe('signature');
    expect(Buffer.from(imgRes.bundle.resources.ROOMS_BIN).equals(Buffer.from(zipRes.bundle.resources.ROOMS_BIN))).toBe(true);
    expect(Buffer.from(imgRes.bundle.resources.WORLD_META_BIN).equals(Buffer.from(zipRes.bundle.resources.WORLD_META_BIN))).toBe(true);
    expect(Buffer.from(imgRes.bundle.resources.MUSIC_BIN).equals(Buffer.from(zipRes.bundle.resources.MUSIC_BIN))).toBe(true);
  });

  const hasLocalPcBooter = hasLocalFixture && fs.existsSync(LOCAL_DOS_IMG);
  it.skipIf(!hasLocalPcBooter)('extracts bit-identical resources from real 360KB PC Booter disk01.img', async () => {
    const dosFiles: InputFile[] = [
      { name: 'BTROOT.EXE', data: new Uint8Array(fs.readFileSync(path.join(LOCAL_DOS_DIR, 'BTROOT.EXE'))) },
      { name: 'SPRITE.DAT', data: new Uint8Array(fs.readFileSync(path.join(LOCAL_DOS_DIR, 'SPRITE.DAT'))) },
    ];
    const dosRes = await extractGameAssets(dosFiles);
    const bootRes = await extractGameAssets([
      { name: 'disk01.img', data: new Uint8Array(fs.readFileSync(LOCAL_DOS_IMG)) },
    ]);

    expect(bootRes.detected.platform).toBe('dos');
    expect(bootRes.detected.variant).toBe('pc-booter-floppy-img');
    for (const key of ['ROOMS_BIN', 'TILESETS_BIN', 'SPRITES_BIN', 'WORLD_META_BIN', 'MUSIC_BIN', 'IMAGE_MENU_ICON']) {
      expect(
        Buffer.from(bootRes.bundle.resources[key]).equals(Buffer.from(dosRes.bundle.resources[key])),
        `PC-Booter ${key} bit-for-bit parity`
      ).toBe(true);
    }
  });
});

describe('Commodore 64 extractor — parity against out-of-git .d64 pair (local only)', () => {
  const hasC64 = fs.existsSync(LOCAL_C64_A) && fs.existsSync(LOCAL_C64_B);

  it.skipIf(!hasC64)('reports clear partial-disk error when only Side A is provided', async () => {
    const sideA: InputFile = { name: 'Side_A.d64', data: new Uint8Array(fs.readFileSync(LOCAL_C64_A)) };
    const det = await detectGameFormat([sideA]);
    expect(det.supported).toBe(false);
    expect(det.platform).toBe('c64');
    expect(det.reason).toMatch(/Side B is missing/i);
  });

  it.skipIf(!hasC64)('extracts full C64 game assets (512 rooms, tiles, sprites, 216 strings, 10 SID songs)', async () => {
    const files: InputFile[] = [
      { name: 'Side_A.d64', data: new Uint8Array(fs.readFileSync(LOCAL_C64_A)) },
      { name: 'Side_B.d64', data: new Uint8Array(fs.readFileSync(LOCAL_C64_B)) },
    ];
    const { detected, bundle } = await extractGameAssets(files);
    expect(detected.platform).toBe('c64');
    expect(detected.variant).toBe('c64-d64-pair');
    expect(bundle.metadata.roomCount).toBe(512);
    expect(bundle.metadata.spriteCount).toBe(159);
    expect(bundle.metadata.stringCount).toBe(217);
    expect(bundle.metadata.songCount).toBe(10);
    expect(Buffer.from(bundle.resources.WORLD_META_BIN).includes(Buffer.from('Commodore 64'))).toBe(true);
    expect(bundle.resources.ROOMS_BIN.length).toBe(131072);
    expect(bundle.resources.TILESETS_BIN.length).toBe(4608);
    expect(bundle.resources.SPRITES_BIN.length).toBe(10176);
    expect(bundle.resources.MUSIC_BIN.length).toBeGreaterThan(200);
    expect(Array.from(bundle.resources.IMAGE_MENU_ICON.subarray(0, 8))).toEqual([
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
    ]);
  });
});

describe('Apple II extractor — parity against out-of-git .dsk pair (local only)', () => {
  const hasA2 = fs.existsSync(LOCAL_A2_S1) && fs.existsSync(LOCAL_A2_S2);

  it.skipIf(!hasA2)('reports clear partial-disk error when only Side 1 is provided', async () => {
    const s1: InputFile = { name: 'Side_1.dsk', data: new Uint8Array(fs.readFileSync(LOCAL_A2_S1)) };
    const det = await detectGameFormat([s1]);
    expect(det.supported).toBe(false);
    expect(det.platform).toBe('apple2');
    expect(det.reason).toMatch(/Side 2 is missing/i);
  });

  it.skipIf(!hasA2)('extracts full Apple II game assets (512 rooms, tiles, sprites, 216 strings)', async () => {
    const files: InputFile[] = [
      { name: 'Side_1.dsk', data: new Uint8Array(fs.readFileSync(LOCAL_A2_S1)) },
      { name: 'Side_2.dsk', data: new Uint8Array(fs.readFileSync(LOCAL_A2_S2)) },
    ];
    const { detected, bundle } = await extractGameAssets(files);
    expect(detected.platform).toBe('apple2');
    expect(detected.variant).toBe('apple2-dsk-pair');
    expect(bundle.metadata.roomCount).toBe(512);
    expect(bundle.metadata.spriteCount).toBe(159);
    expect(bundle.metadata.stringCount).toBe(217);
    expect(bundle.metadata.songCount).toBe(0);
    expect(Buffer.from(bundle.resources.WORLD_META_BIN).includes(Buffer.from('Apple II'))).toBe(true);
    expect(bundle.resources.ROOMS_BIN.length).toBe(131072);
    expect(bundle.resources.TILESETS_BIN.length).toBe(4608);
    expect(bundle.resources.SPRITES_BIN.length).toBe(10176);
    expect(bundle.resources.MUSIC_BIN.length).toBe(60);
    expect(Array.from(bundle.resources.IMAGE_MENU_ICON.subarray(0, 8))).toEqual([
      0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
    ]);

    // Ensure snake (#25..#27) and spider (#28..#30) frames have no stray upper-row vertical-line artifacts
    const spr = bundle.resources.SPRITES_BIN;
    for (const idx of [25, 26, 27, 28, 29, 30]) {
      const topHalfNonZero = spr.subarray(idx * 64, idx * 64 + 32).some((b) => b !== 0);
      expect(topHalfNonZero, `Apple II sprite #${idx} top half should be blank`).toBe(false);
    }
  });

  it('scrubs disconnected upper 0x03 vertical-line artifacts while preserving normal hurt stars', () => {
    // Replicate Apple II snake #26 pattern: 0x03 vertical stripes in rows 11..23, 9 blank rows, body at 33..41
    const spr128 = new Uint8Array(128);
    spr128.fill(0x03, 33, 71);
    spr128.fill(0xff, 99, 126);
    const cleaned = scrubDisconnectedUpperArtifact(convertSprite128To64(spr128, true));
    expect(cleaned.subarray(0, 32).some((b) => b !== 0)).toBe(false);
    expect(cleaned.subarray(32, 36).some((b) => b !== 0)).toBe(false); // rows 21..23 cleared too
    expect(cleaned.subarray(50, 62).some((b) => b !== 0)).toBe(true); // body intact

    // Hurt stars separated by only 3 blank rows (rows 15..16 stars, 17..19 blank, 20..41 body) stay intact
    const hurtSpr = new Uint8Array(128);
    hurtSpr.fill(0x18, 15 * 3, 17 * 3);
    hurtSpr.fill(0x7e, 20 * 3, 63);
    hurtSpr.fill(0x7e, 64, 126);
    const untouched = convertSprite128To64(hurtSpr, true);
    const before = untouched.slice();
    scrubDisconnectedUpperArtifact(untouched);
    expect(Buffer.from(untouched).equals(Buffer.from(before))).toBe(true);
  });
});
