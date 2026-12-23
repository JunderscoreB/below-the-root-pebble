/// <reference lib="webworker" />

import { RESOURCE_SLOTS, TEMPLATE_PBW_BASE64 } from 'virtual:btr-template';
import { repackPbw } from '../core/pbw_repacker';
import type { DetectedFormat, ExtractionMetadata, InputFile } from '../core/types';
import { extractGameAssets } from '../extractors/index';

export interface WorkerRequest {
  type: 'repack';
  files: Array<{ name: string; buffer: ArrayBuffer }>;
}

export type WorkerResponse =
  | { type: 'progress'; message: string }
  | {
      type: 'done';
      detected: DetectedFormat;
      metadata: ExtractionMetadata;
      iconPng: ArrayBuffer;
      pbwBuffer: ArrayBuffer;
      platforms: string[];
      resourcePackSize: number;
      resourcePackCrc: number;
      resourceContentCrc: number;
      appVersion: string;
    }
  | { type: 'error'; message: string; detected?: DetectedFormat };

function decodeBase64ToUint8Array(b64: string): Uint8Array {
  const bin = atob(b64);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) {
    out[i] = bin.charCodeAt(i);
  }
  return out;
}

let cachedTemplateBytes: Uint8Array | null = null;

function getTemplateBytes(): Uint8Array {
  if (!cachedTemplateBytes) {
    cachedTemplateBytes = decodeBase64ToUint8Array(TEMPLATE_PBW_BASE64);
  }
  return cachedTemplateBytes;
}

self.onmessage = async (ev: MessageEvent<WorkerRequest>) => {
  if (ev.data?.type !== 'repack') return;

  try {
    const inputFiles: InputFile[] = ev.data.files.map((f) => ({
      name: f.name,
      data: new Uint8Array(f.buffer),
    }));

    const { detected, bundle } = await extractGameAssets(inputFiles, (message) => {
      const progress: WorkerResponse = { type: 'progress', message };
      self.postMessage(progress);
    });

    const packMsg: WorkerResponse = {
      type: 'progress',
      message: 'Injecting resources into Pebble .pbw and computing STM32 CRCs...',
    };
    self.postMessage(packMsg);

    const result = repackPbw(getTemplateBytes(), RESOURCE_SLOTS, bundle);

    const iconCopy = new Uint8Array(bundle.resources.IMAGE_MENU_ICON).buffer;
    const pbwCopy = new Uint8Array(result.pbwBytes).buffer;

    const done: WorkerResponse = {
      type: 'done',
      detected,
      metadata: bundle.metadata,
      iconPng: iconCopy,
      pbwBuffer: pbwCopy,
      platforms: result.platforms,
      resourcePackSize: result.resourcePackSize,
      resourcePackCrc: result.resourcePackCrc,
      resourceContentCrc: result.resourceContentCrc,
      appVersion: RESOURCE_SLOTS.appVersion,
    };

    self.postMessage(done, [iconCopy, pbwCopy]);
  } catch (err) {
    const errorMsg: WorkerResponse = {
      type: 'error',
      message: (err as Error).message || 'Unexpected error while repacking files.',
    };
    self.postMessage(errorMsg);
  }
};
