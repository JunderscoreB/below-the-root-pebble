/**
 * Friendly fallback messages when a user selects an unrecognized or non-standard
 * Commodore 64 / Apple II image format (e.g., .g64, .woz, .nib, or non-BTR .d64/.dsk).
 */

import type { DetectedFormat, InputFile } from '../core/types';

const C64_EXTENSIONS = new Set(['.d64', '.g64', '.t64', '.prg', '.crt', '.tap']);
const APPLE2_EXTENSIONS = new Set(['.dsk', '.do', '.po', '.nib', '.woz', '.2mg']);

function getExtension(name: string): string {
  const idx = name.lastIndexOf('.');
  return idx >= 0 ? name.slice(idx).toLowerCase() : '';
}

export function detectUnsupportedPlatform(files: InputFile[]): DetectedFormat | null {
  for (const f of files) {
    const ext = getExtension(f.name);
    if (C64_EXTENSIONS.has(ext)) {
      const hint =
        ext === '.d64'
          ? `Commodore 64 disk image detected (${f.name}), but it was not recognized as Below the Root Side A or Side B. Select BOTH Side A and Side B (.d64) of Below the Root.`
          : `Commodore 64 file detected (${f.name}) — please supply standard 174 KB .d64 images (Side A + Side B) of Below the Root.`;
      return {
        platform: 'c64',
        variant: `c64-${ext.slice(1)}`,
        supported: false,
        confidence: 'extension',
        matchedFiles: [f.name],
        reason: hint,
      };
    }
    if (APPLE2_EXTENSIONS.has(ext)) {
      const hint =
        ext === '.dsk' || ext === '.do'
          ? `Apple II disk image detected (${f.name}), but it was not recognized as Below the Root Side 1 or Side 2. Select BOTH Side 1 and Side 2 (.dsk) of Below the Root.`
          : `Apple II image detected (${f.name}) — please supply standard 140 KB .dsk images (Side 1 + Side 2) of Below the Root.`;
      return {
        platform: 'apple2',
        variant: `apple2-${ext.slice(1)}`,
        supported: false,
        confidence: 'extension',
        matchedFiles: [f.name],
        reason: hint,
      };
    }
  }
  return null;
}
