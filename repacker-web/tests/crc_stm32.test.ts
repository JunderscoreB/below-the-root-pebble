import { describe, expect, it } from 'vitest';
import { stm32Crc32 } from '../src/core/crc_stm32';

const enc = new TextEncoder();

describe('stm32Crc32 (Pebble SDK parity)', () => {
  it('matches official Pebble SDK stm32_crc.py test vectors', () => {
    expect(stm32Crc32(enc.encode('123 567 901 34'))).toBe(0x89f3bab2);
    expect(stm32Crc32(enc.encode('123456789'))).toBe(0xaff19057);
    expect(stm32Crc32(new Uint8Array([0xfe, 0xff, 0xfe, 0xff]))).toBe(0x0519b130);
    expect(stm32Crc32(new Uint8Array([0xfe, 0xff, 0xfe, 0xff, 0x88]))).toBe(0x495e02ca);
  });

  it('handles empty buffer and unaligned lengths (1, 2, 3, 5, 7 bytes)', () => {
    expect(stm32Crc32(new Uint8Array(0))).toBe(0xffffffff);
    expect(stm32Crc32(new Uint8Array([0x00]))).toBe(0xc704dd7b);
    expect(stm32Crc32(new Uint8Array([0x01, 0x02]))).toBe(
      stm32Crc32(new Uint8Array([0x02, 0x01, 0x00, 0x00]))
    );
    expect(stm32Crc32(new Uint8Array([0x11, 0x22, 0x33]))).toBe(
      stm32Crc32(new Uint8Array([0x33, 0x22, 0x11, 0x00]))
    );
    // 5-byte buffer: word 0 = [1,2,3,4], tail = [5] -> padded [5,0,0,0]
    expect(stm32Crc32(new Uint8Array([1, 2, 3, 4, 5]))).toBe(
      stm32Crc32(new Uint8Array([1, 2, 3, 4, 5, 0, 0, 0]))
    );
    // 7-byte buffer: tail [5,6,7] -> padded [7,6,5,0]
    expect(stm32Crc32(new Uint8Array([1, 2, 3, 4, 5, 6, 7]))).toBe(
      stm32Crc32(new Uint8Array([1, 2, 3, 4, 7, 6, 5, 0]))
    );
  });

  it('returns unsigned 32-bit integers on large payloads', () => {
    const big = new Uint8Array(131072);
    for (let i = 0; i < big.length; i++) big[i] = (i * 31 + 17) & 0xff;
    const crc = stm32Crc32(big);
    expect(crc).toBeGreaterThanOrEqual(0);
    expect(crc).toBeLessThanOrEqual(0xffffffff);
  });
});
