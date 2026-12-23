/**
 * Pebble `app_resources.pbpack` binary serializer and parser.
 * Ported directly from Pebble SDK `sdk-core/pebble/common/tools/pbpack.py`.
 */

import { stm32Crc32 } from './crc_stm32';

export const PBPACK_MANIFEST_SIZE = 12;
export const PBPACK_TABLE_ENTRY_SIZE = 16;
export const PBPACK_APP_TABLE_SLOTS = 256;
export const PBPACK_SYSTEM_TABLE_SLOTS = 768;

export interface PbpackEntry {
  fileId: number;
  offset: number;
  length: number;
  crc: number;
  contentIndex: number;
}

export interface BuiltPbpack {
  bytes: Uint8Array;
  numFiles: number;
  contentCrc: number;
  timestamp: number;
  entries: PbpackEntry[];
}

export interface ParsedPbpack {
  numFiles: number;
  contentCrc: number;
  timestamp: number;
  entries: PbpackEntry[];
  resources: Uint8Array[];
}

function bytesEqual(a: Uint8Array, b: Uint8Array): boolean {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    if (a[i] !== b[i]) return false;
  }
  return true;
}

export function buildPbpack(
  resources: Uint8Array[],
  options?: { isSystem?: boolean; timestamp?: number }
): BuiltPbpack {
  const isSystem = options?.isSystem ?? false;
  const timestamp = (options?.timestamp ?? 0) >>> 0;
  const tableSlots = isSystem ? PBPACK_SYSTEM_TABLE_SLOTS : PBPACK_APP_TABLE_SLOTS;

  if (resources.length > tableSlots) {
    throw new Error(
      `Resource count (${resources.length}) exceeds maximum table capacity (${tableSlots}).`
    );
  }

  const uniqueContents: Uint8Array[] = [];
  const entries: PbpackEntry[] = [];

  for (let i = 0; i < resources.length; i++) {
    const content = resources[i];
    let contentIndex = -1;
    for (let j = 0; j < uniqueContents.length; j++) {
      if (bytesEqual(uniqueContents[j], content)) {
        contentIndex = j;
        break;
      }
    }
    if (contentIndex === -1) {
      contentIndex = uniqueContents.length;
      uniqueContents.push(content);
    }

    entries.push({
      fileId: i + 1,
      offset: -1,
      length: content.length,
      crc: stm32Crc32(content),
      contentIndex,
    });
  }

  // Assign offsets in reverse order (exact pbpack.py finalize() behavior) so the
  // last entry always sits at the end of the content section.
  let totalContentBytes = 0;
  for (const c of uniqueContents) {
    totalContentBytes += c.length;
  }

  let currentOffset = totalContentBytes;
  for (let i = entries.length - 1; i >= 0; i--) {
    const entry = entries[i];
    if (entry.offset === -1) {
      currentOffset -= entry.length;
      for (const other of entries) {
        if (other.contentIndex === entry.contentIndex) {
          other.offset = currentOffset;
        }
      }
    }
  }

  // Serialize content ordered by ascending offset, deduplicated by contentIndex
  const contentBuf = new Uint8Array(totalContentBytes);
  const sortedEntries = [...entries].sort((a, b) => a.offset - b.offset);
  const writtenIndexes = new Set<number>();
  let cursor = 0;
  for (const entry of sortedEntries) {
    if (writtenIndexes.has(entry.contentIndex)) continue;
    writtenIndexes.add(entry.contentIndex);
    const data = uniqueContents[entry.contentIndex];
    contentBuf.set(data, cursor);
    cursor += data.length;
  }

  const contentCrc = stm32Crc32(contentBuf);

  const contentStart = PBPACK_MANIFEST_SIZE + tableSlots * PBPACK_TABLE_ENTRY_SIZE;
  const out = new Uint8Array(contentStart + totalContentBytes);
  const view = new DataView(out.buffer, out.byteOffset, out.byteLength);

  // 12-byte manifest: <III (num_files, content_crc, timestamp)
  view.setUint32(0, entries.length, true);
  view.setUint32(4, contentCrc, true);
  view.setUint32(8, timestamp, true);

  // Table entries: <IIII (file_id, offset, length, crc)
  for (let i = 0; i < entries.length; i++) {
    const base = PBPACK_MANIFEST_SIZE + i * PBPACK_TABLE_ENTRY_SIZE;
    const e = entries[i];
    view.setUint32(base, e.fileId, true);
    view.setUint32(base + 4, e.offset, true);
    view.setUint32(base + 8, e.length, true);
    view.setUint32(base + 12, e.crc, true);
  }
  // Remaining slots stay zero-initialized

  out.set(contentBuf, contentStart);

  return {
    bytes: out,
    numFiles: entries.length,
    contentCrc,
    timestamp,
    entries,
  };
}

export function parsePbpack(data: Uint8Array, isSystem = false): ParsedPbpack {
  const tableSlots = isSystem ? PBPACK_SYSTEM_TABLE_SLOTS : PBPACK_APP_TABLE_SLOTS;
  const contentStart = PBPACK_MANIFEST_SIZE + tableSlots * PBPACK_TABLE_ENTRY_SIZE;

  if (data.length < contentStart) {
    throw new Error(`Invalid pbpack: size ${data.length} is smaller than header+table (${contentStart}).`);
  }

  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const numFiles = view.getUint32(0, true);
  const contentCrc = view.getUint32(4, true);
  const timestamp = view.getUint32(8, true);

  if (numFiles > tableSlots) {
    throw new Error(`Invalid pbpack: numFiles (${numFiles}) exceeds table capacity (${tableSlots}).`);
  }

  const entries: PbpackEntry[] = [];
  const resources: Uint8Array[] = [];

  for (let i = 0; i < numFiles; i++) {
    const base = PBPACK_MANIFEST_SIZE + i * PBPACK_TABLE_ENTRY_SIZE;
    const fileId = view.getUint32(base, true);
    const offset = view.getUint32(base + 4, true);
    const length = view.getUint32(base + 8, true);
    const crc = view.getUint32(base + 12, true);

    if (fileId !== i + 1) {
      throw new Error(`Invalid pbpack: expected file_id ${i + 1}, got ${fileId}.`);
    }

    const start = contentStart + offset;
    const end = start + length;
    if (end > data.length) {
      throw new Error(`Invalid pbpack: entry ${fileId} range [${start}, ${end}) exceeds pack size ${data.length}.`);
    }

    const payload = data.slice(start, end);
    const calcCrc = stm32Crc32(payload);
    if (calcCrc !== crc) {
      throw new Error(
        `Invalid pbpack: entry ${fileId} CRC mismatch (expected 0x${crc.toString(16)}, got 0x${calcCrc.toString(16)}).`
      );
    }

    entries.push({ fileId, offset, length, crc, contentIndex: i });
    resources.push(payload);
  }

  const actualContentCrc = stm32Crc32(data.subarray(contentStart));
  if (actualContentCrc !== contentCrc) {
    throw new Error(
      `Invalid pbpack: content CRC mismatch (expected 0x${contentCrc.toString(16)}, got 0x${actualContentCrc.toString(16)}).`
    );
  }

  return {
    numFiles,
    contentCrc,
    timestamp,
    entries,
    resources,
  };
}
