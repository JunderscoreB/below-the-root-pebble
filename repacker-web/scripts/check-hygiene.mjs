#!/usr/bin/env node
/**
 * Monorepo hygiene guard (run locally or in CI).
 * Scans the ENTIRE `below-the-root-pebble` monorepo (`watchapp/`, `repacker-web/`,
 * `store-companion/`) and fails if any banned game-file extensions, ripped payloads,
 * known copyrighted SHA-256 hashes, or non-placeholder `template.pbw` files exist.
 */

import crypto from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { unzipSync } from 'fflate';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const WEB_ROOT = path.resolve(__dirname, '..');
const MONO_ROOT = path.resolve(WEB_ROOT, '..');

const BANNED_EXTENSIONS = new Set([
  '.img', '.ima', '.exe', '.com', '.dat', '.sav',
  '.d64', '.g64', '.t64', '.prg',
  '.dsk', '.do', '.po', '.nib', '.woz',
  '.bin', '.pbpack', '.resball', '.zip',
]);

const BANNED_SHA256 = new Set([
  '610583ec079afdb45a0a96b21d13a2ca4ba38b90c393358b405ef286005356d9', // BTROOT.EXE
  'f077c8f7768d16ef8f3e41a8cd410b893a7ae258d930dc97a0eedf7af24c919b', // SPRITE.DAT
  '76266437a1d8847b5b949787b5aa562c85ff670814237436c563c2a37b2b42d4', // LOADER.COM
  'b8168816bf293b9a80fd4023ea0ca37d12d6d5ed0f8f63ad9c0ec738bc7f5a0f', // QUESTS.SAV
]);

const IGNORE_DIRS = new Set(['.git', 'node_modules', 'dist', 'build', 'coverage']);

const ALLOWED_PBW_REL = path.join('repacker-web', 'public', 'template.pbw');

// Forbidden 1984 prose fragments that must NEVER appear inside template.pbw or C sources
const FORBIDDEN_STRINGS = [
  'I AM RAAMO, THE SPIRIT GIFTED',
  'Choose to be Erdling or Kindar',
  'Set forth to solve the riddle of the prophesy',
  'Windham Classics  (C) 1984',
  'DELICATE--GREATLY SPIRIT GIFTED',
];

const failures = [];

function walk(dir) {
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    if (IGNORE_DIRS.has(entry.name)) continue;
    const full = path.join(dir, entry.name);
    const rel = path.relative(MONO_ROOT, full);

    if (entry.isDirectory()) {
      walk(full);
      continue;
    }

    const ext = path.extname(entry.name).toLowerCase();
    if (BANNED_EXTENSIONS.has(ext)) {
      failures.push(`Banned file extension in monorepo: ${rel}`);
    }
    if (ext === '.pbw' && rel !== ALLOWED_PBW_REL) {
      failures.push(`Unexpected .pbw in monorepo (only ${ALLOWED_PBW_REL} allowed): ${rel}`);
    }

    const data = fs.readFileSync(full);
    const hash = crypto.createHash('sha256').update(data).digest('hex');
    if (BANNED_SHA256.has(hash)) {
      failures.push(`Known copyrighted game payload hash matched: ${rel} (${hash})`);
    }
  }
}

walk(MONO_ROOT);

// Deep-inspect repacker-web/public/template.pbw to verify it contains ONLY tiny placeholders
const templatePath = path.join(WEB_ROOT, 'public', 'template.pbw');
if (!fs.existsSync(templatePath)) {
  failures.push(`Missing asset-free template bundle: ${ALLOWED_PBW_REL}`);
} else {
  const bytes = new Uint8Array(fs.readFileSync(templatePath));
  const entries = unzipSync(bytes);
  for (const [name, content] of Object.entries(entries)) {
    if (name.endsWith('app_resources.pbpack') && content.length > 6000) {
      failures.push(
        `${ALLOWED_PBW_REL} -> ${name} is unexpectedly large (${content.length} bytes). Must contain ONLY tiny placeholders!`
      );
    }
    if (name.endsWith('pebble-app.bin') || name.endsWith('app_resources.pbpack')) {
      const latin = Buffer.from(content).toString('latin1');
      for (const forbidden of FORBIDDEN_STRINGS) {
        if (latin.includes(forbidden)) {
          failures.push(`Forbidden 1984 text inside ${ALLOWED_PBW_REL} (${name}): "${forbidden}"`);
        }
      }
    }
  }
}

if (failures.length > 0) {
  console.error('HYGIENE CHECK FAILED:');
  for (const f of failures) console.error(`  - ${f}`);
  process.exit(1);
}

console.log('Monorepo hygiene check passed: zero banned files, hashes, or copyrighted payloads found.');
