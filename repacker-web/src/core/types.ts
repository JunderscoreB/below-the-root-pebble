export interface InputFile {
  name: string;
  data: Uint8Array;
}

export interface DetectedFormat {
  platform: 'dos' | 'c64' | 'apple2' | 'unknown';
  variant?: string;
  supported: boolean;
  confidence: 'hash' | 'signature' | 'extension' | 'none';
  reason?: string;
  matchedFiles?: string[];
}

export interface ExtractionMetadata {
  roomCount: number;
  spriteCount: number;
  stringCount: number;
  songCount: number;
  warnings: string[];
}

export interface NormalizedAssetBundle {
  sourcePlatform: 'dos' | 'apple2' | 'c64';
  sourceVariant: string;
  /** Keys match logical resource names defined in public/resource_slots.json */
  resources: Record<string, Uint8Array>;
  metadata: ExtractionMetadata;
}

export interface ResourceSlotSpec {
  name: string;
  fileId: number;
  type: 'bitmap' | 'raw';
  required: boolean;
  minBytes?: number;
  exactBytes?: number;
}

export interface ResourceSlotsManifest {
  version: number;
  appUuid: string;
  appVersion: string;
  platforms: string[];
  slots: ResourceSlotSpec[];
}

export interface GameExtractor {
  id: 'dos' | 'apple2' | 'c64';
  detect(files: InputFile[]): Promise<DetectedFormat>;
  extract(
    files: InputFile[],
    onProgress?: (msg: string) => void
  ): Promise<NormalizedAssetBundle>;
}
