/**
 * Explicit detection stubs for upcoming platforms (Commodore 64 & Apple II) so users
 * receive friendly, actionable errors instead of generic failures.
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
      return {
        platform: 'c64',
        variant: `c64-${ext.slice(1)}`,
        supported: false,
        confidence: 'extension',
        matchedFiles: [f.name],
        reason:
          `Commodore 64 file detected (${f.name}) — only the DOS / IBM PC version of Below the Root is supported in this first release. C64 support is planned for a future update.`,
      };
    }
    if (APPLE2_EXTENSIONS.has(ext)) {
      return {
        platform: 'apple2',
        variant: `apple2-${ext.slice(1)}`,
        supported: false,
        confidence: 'extension',
        matchedFiles: [f.name],
        reason:
          `Apple II disk image detected (${f.name}) — only the DOS / IBM PC version of Below the Root is supported in this first release. Apple II support is planned for a future update.`,
      };
    }
  }
  return null;
}
