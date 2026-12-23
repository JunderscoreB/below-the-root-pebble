/**
 * Format auto-detection and extractor registry.
 * Iteration 1 registers the DOS extractor; C64 and Apple II extractors can be
 * appended to EXTRACTORS without touching pbpack/pbw_repacker or the UI.
 */

import type {
  DetectedFormat,
  GameExtractor,
  InputFile,
  NormalizedAssetBundle,
} from '../core/types';
import { dosExtractor } from './dos';

const EXTRACTORS: GameExtractor[] = [dosExtractor];

export async function detectGameFormat(files: InputFile[]): Promise<DetectedFormat> {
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
  return (
    bestFallback ?? {
      platform: 'unknown',
      supported: false,
      confidence: 'none',
      reason: 'Unrecognized game files.',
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
