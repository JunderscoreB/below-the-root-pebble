import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { strToU8, zipSync } from 'fflate';
import { describe, expect, it } from 'vitest';
import { detectGameFormat, extractGameAssets } from '../src/extractors/index';
import type { InputFile } from '../src/core/types';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '..');
const LOCAL_DOS_DIR =
  process.env.BTR_REF_DIR ||
  path.resolve(REPO_ROOT, '..', '..', 'below-the-root-private', 'reference', 'BTROOT');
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
    expect(bundle.metadata.stringCount).toBe(216);
    expect(bundle.metadata.songCount).toBe(10);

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
});
