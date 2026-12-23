#!/usr/bin/env node
/**
 * Local Node CLI reusing the exact same core & extractor modules as the browser app.
 *
 * Usage:
 *   npm run repack -- <path-to-zip-or-dir-or-files...> -o below-the-root-emery.pbw
 */

import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { repackPbw } from '../core/pbw_repacker';
import type { InputFile, ResourceSlotsManifest } from '../core/types';
import { extractGameAssets } from '../extractors/index';

function collectInputFiles(paths: string[]): InputFile[] {
  const out: InputFile[] = [];
  for (const p of paths) {
    const stat = fs.statSync(p);
    if (stat.isDirectory()) {
      for (const entry of fs.readdirSync(p)) {
        const full = path.join(p, entry);
        if (fs.statSync(full).isFile()) {
          out.push({ name: entry, data: new Uint8Array(fs.readFileSync(full)) });
        }
      }
    } else if (stat.isFile()) {
      out.push({ name: path.basename(p), data: new Uint8Array(fs.readFileSync(p)) });
    }
  }
  return out;
}

async function main(): Promise<void> {
  const args = process.argv.slice(2);
  const inputPaths: string[] = [];
  let outputPath = 'below-the-root-repacked.pbw';
  let templatePath = '';
  let slotsPath = '';

  for (let i = 0; i < args.length; i++) {
    const arg = args[i];
    if (arg === '-o' || arg === '--out') {
      outputPath = args[++i];
    } else if (arg === '--template') {
      templatePath = args[++i];
    } else if (arg === '--slots') {
      slotsPath = args[++i];
    } else if (arg === '-h' || arg === '--help') {
      console.log(
        'Usage: npm run repack -- <dos-zip-or-folder-or-files...> [-o output.pbw] [--template public/template.pbw] [--slots public/resource_slots.json]'
      );
      process.exit(0);
    } else {
      inputPaths.push(arg);
    }
  }

  if (inputPaths.length === 0) {
    console.error('Error: Please provide one or more input files, a .zip archive, or a directory.');
    process.exit(1);
  }

  const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../..');
  const resolvedTemplate = templatePath || path.join(repoRoot, 'public', 'template.pbw');
  const resolvedSlots = slotsPath || path.join(repoRoot, 'public', 'resource_slots.json');

  const inputFiles = collectInputFiles(inputPaths);
  const { detected, bundle } = await extractGameAssets(inputFiles, (msg) => {
    console.log(`  [extract] ${msg}`);
  });

  console.log(
    `Detected: ${detected.platform} (${detected.variant}, confidence: ${detected.confidence})`
  );
  console.log(
    `Extracted: ${bundle.metadata.roomCount} rooms, ${bundle.metadata.spriteCount} sprites, ` +
      `${bundle.metadata.stringCount} strings, ${bundle.metadata.songCount} songs`
  );
  for (const w of bundle.metadata.warnings) {
    console.warn(`  Warning: ${w}`);
  }

  const templateBytes = new Uint8Array(fs.readFileSync(resolvedTemplate));
  const slotsManifest: ResourceSlotsManifest = JSON.parse(fs.readFileSync(resolvedSlots, 'utf8'));

  const result = repackPbw(templateBytes, slotsManifest, bundle);
  fs.writeFileSync(outputPath, result.pbwBytes);

  console.log(`Built ${outputPath} (${result.pbwBytes.length} bytes)`);
  console.log(`  Platforms          : ${result.platforms.join(', ')}`);
  console.log(`  app_resources.pbpk : ${result.resourcePackSize} bytes (CRC 0x${result.resourcePackCrc.toString(16)})`);
  console.log(`  content CRC (0x78) : 0x${result.resourceContentCrc.toString(16)}`);
}

main().catch((err) => {
  console.error(`Error: ${(err as Error).message}`);
  process.exit(1);
});
