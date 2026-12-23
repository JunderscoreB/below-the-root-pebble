import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { unzipSync } from 'fflate';
import { describe, expect, it } from 'vitest';
import { stm32Crc32 } from '../src/core/crc_stm32';
import { buildPbpack, parsePbpack, PBPACK_APP_TABLE_SLOTS } from '../src/core/pbpack';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const REPO_ROOT = path.resolve(__dirname, '..');

describe('pbpack serializer & parser', () => {
  it('round-trips synthetic resources with deduplication and reverse-offset ordering', () => {
    const a = new Uint8Array([1, 2, 3, 4, 5]);
    const b = new Uint8Array([9, 8, 7]);
    // Duplicate of `a` at the end — firmware requires final entry to reach end of pack
    const built = buildPbpack([a, b, a]);
    expect(built.numFiles).toBe(3);
    expect(built.entries[0].offset).toBe(built.entries[2].offset);
    // Final entry sits at the end: offset + length === total unique content bytes (8)
    const last = built.entries[2];
    expect(last.offset + last.length).toBe(a.length + b.length);

    const parsed = parsePbpack(built.bytes);
    expect(parsed.numFiles).toBe(3);
    expect(parsed.contentCrc).toBe(built.contentCrc);
    expect(parsed.resources[0]).toEqual(a);
    expect(parsed.resources[1]).toEqual(b);
    expect(parsed.resources[2]).toEqual(a);
  });

  it('rejects corrupted content CRC', () => {
    const built = buildPbpack([new Uint8Array([10, 20, 30, 40])]);
    const bad = new Uint8Array(built.bytes);
    bad[bad.length - 1] ^= 0xff;
    expect(() => parsePbpack(bad)).toThrow(/CRC mismatch/i);
  });

  it('rejects packs exceeding 256 app slots', () => {
    const tooMany = Array.from({ length: PBPACK_APP_TABLE_SLOTS + 1 }, (_, i) => new Uint8Array([i & 0xff]));
    expect(() => buildPbpack(tooMany)).toThrow(/exceeds maximum table capacity/i);
  });

  it('achieves exact byte-for-byte round-trip parity with public/template.pbw pbpack', () => {
    const templatePath = path.join(REPO_ROOT, 'public', 'template.pbw');
    if (!fs.existsSync(templatePath)) return;

    const entries = unzipSync(new Uint8Array(fs.readFileSync(templatePath)));
    const sdkPbpack = entries['emery/app_resources.pbpack'];
    expect(sdkPbpack).toBeDefined();

    const parsed = parsePbpack(sdkPbpack);
    const rebuilt = buildPbpack(parsed.resources, { isSystem: false, timestamp: parsed.timestamp });

    expect(rebuilt.bytes.length).toBe(sdkPbpack.length);
    expect(rebuilt.contentCrc).toBe(parsed.contentCrc);
    expect(stm32Crc32(rebuilt.bytes)).toBe(stm32Crc32(sdkPbpack));
    expect(Buffer.from(rebuilt.bytes).equals(Buffer.from(sdkPbpack))).toBe(true);
  });

  it('achieves byte-for-byte parity with a real watchapp build if present locally', () => {
    const localPbw = path.resolve(REPO_ROOT, '..', 'watchapp', 'build', 'watchapp.pbw');
    if (!fs.existsSync(localPbw)) return;

    const entries = unzipSync(new Uint8Array(fs.readFileSync(localPbw)));
    const sdkPbpack = entries['emery/app_resources.pbpack'];
    const manifest = JSON.parse(new TextDecoder().decode(entries['emery/manifest.json']));

    const parsed = parsePbpack(sdkPbpack);
    const rebuilt = buildPbpack(parsed.resources, { isSystem: false, timestamp: parsed.timestamp });

    expect(Buffer.from(rebuilt.bytes).equals(Buffer.from(sdkPbpack))).toBe(true);
    expect(stm32Crc32(rebuilt.bytes)).toBe(manifest.resources.crc);
    expect(rebuilt.bytes.length).toBe(manifest.resources.size);
  });
});
