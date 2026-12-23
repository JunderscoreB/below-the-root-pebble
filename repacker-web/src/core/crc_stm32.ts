/**
 * Exact TypeScript port of Pebble SDK's STM32 hardware-compatible CRC-32
 * (`sdk-core/pebble/common/tools/stm32_crc.py`).
 *
 * IMPORTANT: This is NOT IEEE 802.3 / zlib CRC-32.
 * - Polynomial: 0x04C11DB7 (non-reflected)
 * - Initial value: 0xFFFFFFFF, no final XOR
 * - Processes 4-byte little-endian words (bytes fed MSB-first: b[3], b[2], b[1], b[0])
 * - Final partial chunk (< 4 bytes) is left-padded with (4 - len) zero bytes BEFORE
 *   feeding chunk[0], chunk[1], ...
 */

const CRC_POLY = 0x04c11db7;

const LOOKUP_TABLE: Uint32Array = (() => {
  const table = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    let r = (i << 24) >>> 0;
    for (let bit = 0; bit < 8; bit++) {
      if ((r & 0x80000000) !== 0) {
        r = (((r << 1) >>> 0) ^ CRC_POLY) >>> 0;
      } else {
        r = (r << 1) >>> 0;
      }
    }
    table[i] = r;
  }
  return table;
})();

function feedByte(crc: number, byte: number): number {
  const idx = ((crc >>> 24) ^ (byte & 0xff)) & 0xff;
  return ((((crc << 8) >>> 0) ^ LOOKUP_TABLE[idx]) >>> 0);
}

export function stm32Crc32(buf: Uint8Array, initialCrc = 0xffffffff): number {
  let crc = initialCrc >>> 0;
  const len = buf.length;
  const fullBytes = len & ~3;

  for (let i = 0; i < fullBytes; i += 4) {
    crc = feedByte(crc, buf[i + 3]);
    crc = feedByte(crc, buf[i + 2]);
    crc = feedByte(crc, buf[i + 1]);
    crc = feedByte(crc, buf[i]);
  }

  const rem = len - fullBytes;
  if (rem > 0) {
    // Matches stm32_crc.py: data = tail[::-1] + b"\0"*(4-rem); for b in reversed(data): ...
    for (let z = 0; z < 4 - rem; z++) {
      crc = feedByte(crc, 0);
    }
    for (let j = 0; j < rem; j++) {
      crc = feedByte(crc, buf[fullBytes + j]);
    }
  }

  return crc >>> 0;
}
