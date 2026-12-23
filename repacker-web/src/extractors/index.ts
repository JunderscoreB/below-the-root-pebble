/**
 * Format auto-detection and extractor registry.
 * Supports DOS / IBM PC (BTROOT.EXE + SPRITE.DAT or PC Booter .img),
 * Commodore 64 (Side A + Side B .d64), and Apple II (Side 1 + Side 2 .dsk).
 */

import type {
  DetectedFormat,
  GameExtractor,
  InputFile,
  NormalizedAssetBundle,
} from '../core/types';
import { apple2Extractor } from './apple2';
import { c64Extractor } from './c64';
import { dosExtractor, expandInputFiles } from './dos';
import { detectUnsupportedPlatform } from './stubs';

const EXTRACTORS: GameExtractor[] = [dosExtractor, c64Extractor, apple2Extractor];

export async function detectGameFormat(files: InputFile[]): Promise<DetectedFormat> {
  if (files.length === 0) {
    return {
      platform: 'unknown',
      supported: false,
      confidence: 'none',
      reason:
        'No files selected. Choose your DOS (.zip, .img, or BTROOT.EXE + SPRITE.DAT), Commodore 64 (Side A + B .d64), or Apple II (Side 1 + 2 .dsk) copy of Below the Root.',
    };
  }

  let bestFallback: DetectedFormat | null = null;
  for (const extractor of EXTRACTORS) {
    const result = await extractor.detect(files);
    if (result.supported) {
      return result;
    }
    if (!bestFallback || (bestFallback.platform === 'unknown' && result.platform !== 'unknown')) {
      bestFallback = result;
    }
  }

  if (bestFallback && bestFallback.platform !== 'unknown') {
    return bestFallback;
  }

  const expanded = expandInputFiles(files);
  const extHint = detectUnsupportedPlatform(expanded);
  if (extHint) {
    return extHint;
  }

  return (
    bestFallback ?? {
      platform: 'unknown',
      supported: false,
      confidence: 'none',
      reason:
        'Could not recognize a copy of Below the Root (1984) in the selected files. Provide DOS (.zip, .img, or BTROOT.EXE + SPRITE.DAT), Commodore 64 (Side A + B .d64), or Apple II (Side 1 + 2 .dsk).',
    }
  );
}

export async function extractGameAssets(
  files: InputFile[],
  onProgress?: (msg: string) => void
): Promise<{ detected: DetectedFormat; bundle: NormalizedAssetBundle }> {
  for (const extractor of EXTRACTORS) {
    const detected = await extractor.detect(files);
    if (detected.supported) {
      const bundle = await extractor.extract(files, onProgress);
      return { detected, bundle };
    }
  }
  const detected = await detectGameFormat(files);
  throw new Error(detected.reason || 'Unsupported or unrecognized game format.');
}
