/**
 * Pebble `.pbw` bundle repacker.
 *
 * Takes an asset-free `template.pbw`, injects the user's extracted assets into
 * `app_resources.pbpack` for every platform in the template (e.g. `emery`, `gabbro`),
 * patches `pebble-app.bin`'s `PebbleProcessInfo` header (`resource_crc` at 0x78 and
 * `resource_timestamp` at 0x7C per `inject_metadata.py`), updates `manifest.json`,
 * and returns a ready-to-sideload `.pbw` archive.
 */

import { strFromU8, strToU8, unzipSync, zipSync, type Zippable } from 'fflate';
import { stm32Crc32 } from './crc_stm32';
import { buildPbpack } from './pbpack';
import type { NormalizedAssetBundle, ResourceSlotsManifest } from './types';

// Exact offsets from Pebble SDK `inject_metadata.py` (PebbleProcessInfo struct)
const PBLAPP_MAGIC = 'PBLAPP\0\0';
const RESOURCE_CRC_ADDR = 0x78;
const RESOURCE_TIMESTAMP_ADDR = 0x7c;
const MIN_PBLAPP_SIZE = 0x84;

export interface RepackResult {
  pbwBytes: Uint8Array;
  platforms: string[];
  resourcePackSize: number;
  resourcePackCrc: number;
  resourceContentCrc: number;
  timestamp: number;
  slotSummary: Array<{ fileId: number; name: string; bytes: number; crc: number }>;
}

interface PlatformManifestJson {
  manifestVersion: number;
  generatedAt: number;
  generatedBy?: string;
  debug?: Record<string, unknown>;
  type: string;
  application: {
    timestamp: number;
    sdk_version: { major: number; minor: number };
    name: string;
    size: number;
    crc: number;
  };
  resources: {
    name: string;
    timestamp: number;
    size: number;
    crc: number;
  };
  [key: string]: unknown;
}

function verifyPblAppMagic(appBin: Uint8Array, platform: string): void {
  if (appBin.length < MIN_PBLAPP_SIZE) {
    throw new Error(`Invalid ${platform}/pebble-app.bin: truncated (${appBin.length} bytes).`);
  }
  const magic = strFromU8(appBin.subarray(0, 8), true);
  if (magic !== PBLAPP_MAGIC) {
    throw new Error(`Invalid ${platform}/pebble-app.bin: unexpected header magic.`);
  }
}

export function patchPebbleAppHeader(
  appBin: Uint8Array,
  resourceContentCrc: number,
  timestamp: number,
  platform: string
): Uint8Array {
  verifyPblAppMagic(appBin, platform);
  const patched = new Uint8Array(appBin);
  const view = new DataView(patched.buffer, patched.byteOffset, patched.byteLength);
  // Note: PebbleProcessInfo app_crc (at 0x14) covers bytes from 0x82..load_size, so
  // updating 0x78 (resource_crc) and 0x7C (resource_timestamp) preserves internal app_crc!
  view.setUint32(RESOURCE_CRC_ADDR, resourceContentCrc >>> 0, true);
  view.setUint32(RESOURCE_TIMESTAMP_ADDR, timestamp >>> 0, true);
  return patched;
}

export function repackPbw(
  templatePbwBytes: Uint8Array,
  slotsManifest: ResourceSlotsManifest,
  bundle: NormalizedAssetBundle,
  options?: { timestamp?: number }
): RepackResult {
  const timestamp = (options?.timestamp ?? Math.floor(Date.now() / 1000)) >>> 0;

  let entries: Record<string, Uint8Array>;
  try {
    entries = unzipSync(templatePbwBytes);
  } catch (err) {
    throw new Error(`Failed to unzip template.pbw: ${(err as Error).message}`);
  }

  if (!entries['appinfo.json']) {
    throw new Error('Invalid template.pbw: missing top-level appinfo.json.');
  }

  // Order resources strictly by 1-based fileId from resource_slots.json
  const sortedSlots = [...slotsManifest.slots].sort((a, b) => a.fileId - b.fileId);
  const orderedResources: Uint8Array[] = [];

  for (let i = 0; i < sortedSlots.length; i++) {
    const slot = sortedSlots[i];
    if (slot.fileId !== i + 1) {
      throw new Error(
        `Invalid resource_slots.json: expected contiguous fileId ${i + 1}, got ${slot.fileId} (${slot.name}).`
      );
    }

    const payload = bundle.resources[slot.name];
    if (!payload) {
      throw new Error(`Missing required extracted resource for slot ${slot.fileId} (${slot.name}).`);
    }
    if (slot.exactBytes !== undefined && payload.length !== slot.exactBytes) {
      throw new Error(
        `Resource ${slot.name} size mismatch: expected ${slot.exactBytes} bytes, got ${payload.length}.`
      );
    }
    if (slot.minBytes !== undefined && payload.length < slot.minBytes) {
      throw new Error(
        `Resource ${slot.name} too small: expected at least ${slot.minBytes} bytes, got ${payload.length}.`
      );
    }
    orderedResources.push(payload);
  }

  // Build new app_resources.pbpack (timestamp=0 matches SDK pbpack.py behavior)
  const pbpack = buildPbpack(orderedResources, { isSystem: false, timestamp: 0 });
  const pbpackFileCrc = stm32Crc32(pbpack.bytes);

  // Discover all platform subdirectories in template.pbw (e.g. emery/, gabbro/)
  const platforms: string[] = [];
  for (const key of Object.keys(entries)) {
    const match = /^([^/]+)\/manifest\.json$/.exec(key);
    if (match) {
      platforms.push(match[1]);
    }
  }
  if (platforms.length === 0) {
    throw new Error('Invalid template.pbw: no platform directories (e.g. emery/) found.');
  }

  const outZip: Zippable = {};
  // Copy all untouched files first (appinfo.json, optional pebble-js-app.js, etc.)
  for (const [name, data] of Object.entries(entries)) {
    outZip[name] = [data, { level: 0 }];
  }

  for (const platform of platforms) {
    const appKey = `${platform}/pebble-app.bin`;
    const resKey = `${platform}/app_resources.pbpack`;
    const manKey = `${platform}/manifest.json`;

    const origApp = entries[appKey];
    const origManRaw = entries[manKey];
    if (!origApp || !origManRaw || !entries[resKey]) {
      throw new Error(`Invalid template.pbw: incomplete platform directory '${platform}/'.`);
    }

    const patchedApp = patchPebbleAppHeader(origApp, pbpack.contentCrc, timestamp, platform);
    const patchedAppCrc = stm32Crc32(patchedApp);

    const manifest: PlatformManifestJson = JSON.parse(strFromU8(origManRaw));
    manifest.generatedAt = timestamp;
    manifest.application = {
      ...manifest.application,
      timestamp,
      size: patchedApp.length,
      crc: patchedAppCrc,
    };
    manifest.resources = {
      ...manifest.resources,
      name: 'app_resources.pbpack',
      timestamp,
      size: pbpack.bytes.length,
      crc: pbpackFileCrc,
    };

    outZip[appKey] = [patchedApp, { level: 0 }];
    outZip[resKey] = [pbpack.bytes, { level: 0 }];
    outZip[manKey] = [strToU8(JSON.stringify(manifest)), { level: 0 }];
  }

  const pbwBytes = zipSync(outZip, { level: 0 });

  return {
    pbwBytes,
    platforms,
    resourcePackSize: pbpack.bytes.length,
    resourcePackCrc: pbpackFileCrc,
    resourceContentCrc: pbpack.contentCrc,
    timestamp,
    slotSummary: sortedSlots.map((slot, idx) => ({
      fileId: slot.fileId,
      name: slot.name,
      bytes: orderedResources[idx].length,
      crc: pbpack.entries[idx].crc,
    })),
  };
}
