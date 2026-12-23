# Below the Root (1984) for PebbleOS

A clean-room native C port of *Below the Root* (1984) for modern touch-enabled PebbleOS smartwatches (**Pebble Time 2 / `emery`** and **Pebble Round 2 / `gabbro`**), paired with a **100% client-side Bring-Your-Own-Assets (BYOA) `.pbw` Repacker**.

> **Zero Copyrighted Assets Hosted:** This repository contains **zero** copyrighted rooms, tiles, sprites, dialogue, music, or disk images from *Below the Root* (1984). Players supply their own copy of the 1984 DOS / IBM PC version locally in their browser to build a personal, ready-to-sideload `.pbw`.

---

## Repository Structure

```text
below-the-root-pebble/
├── watchapp/          # Clean-room native C PebbleOS game engine (no copyrighted assets)
├── repacker-web/      # 100% client-side Vite + TypeScript browser repacker & Node CLI -> GitHub Pages
│   └── public/
│       ├── template.pbw         # Asset-free compiled watchapp/ engine (dummy placeholders only)
│       └── resource_slots.json  # Canonical 1-based RESOURCE_ID slot map
└── store-companion/   # Optional Pebble App Store companion ("Below the Root Repacker")
```

| Component | Watch Display Name | UUID | Purpose |
|---|---|---|---|
| **Sideloaded Game** (`watchapp/` + `repacker-web/`) | **Below the Root** | `0c4a4772-8d99-43e7-9319-38f4323a286d` | Playable watchapp built locally from your DOS copy (with Shuba menu icon) |
| **App Store Companion** (`store-companion/`) | **Below the Root Repacker** | `7b3e9c14-5f2a-4d88-a61e-29c4b08e1f53` | App Store discovery helper linking to GitHub Pages; safe to delete after installing the game |

---

## Using the Browser Repacker (GitHub Pages)
1. Open **`https://junderscoreb.github.io/below-the-root-pebble/`** in **Chrome** (Android) or **Safari** (iOS).
   * Runs **100% locally in your browser** (enforced by `connect-src 'none'` CSP; single self-contained HTML bundle). Zero files ever leave your device.
2. Select your own 1984 DOS copy of *Below the Root* (a `.zip` archive, raw PC Booter `.img`/`.ima`, or `BTROOT.EXE` + `SPRITE.DAT`).
   * *Iteration 1 supports DOS / IBM PC; Commodore 64 and Apple II extractors are planned.*
3. Download **`below-the-root-pebble.pbw`** (or tap **Share Directly to Pebble** on supported mobile browsers).
4. Sideload onto your watch:
   * **Android:** Tap `below-the-root-pebble.pbw` in Chrome Downloads / Files and choose **Open with Pebble** (or use **Sideload Helper by Rebble**).
   * **iOS:** Save `below-the-root-pebble.pbw` to **Files**, then tap **Share → Pebble**.
5. If you installed **Below the Root Repacker** from the Pebble App Store, you can now safely delete it from your watch.

---

## Local CLI & Development Workflow

### Repack via CLI
```bash
cd repacker-web
npm install
npm run repack -- /path/to/your/dos-copy-or.zip -o /tmp/below-the-root-pebble.pbw
pebble install --emulator emery /tmp/below-the-root-pebble.pbw
```

### Update the Game Engine (`watchapp/`) & Rebuild `template.pbw`
Whenever you edit C code in `watchapp/src/c/`:
```bash
cd repacker-web
npm run sync-template   # Compiles ../watchapp with empty placeholders -> public/template.pbw
npm run hygiene         # Verifies zero copyrighted files/hashes/strings exist anywhere in the repo
npm test                # Runs STM32 CRC, pbpack round-trip, repacker, and extractor tests
npm run build           # Produces single-file static site in repacker-web/dist/
```

### Build the App Store Companion (`store-companion/`)
```bash
cd store-companion
pebble build            # Outputs build/below-the-root-repacker.pbw
```

---

## License, Credits & Legal Notice
* **License:** All original code, game engine C source, extraction logic, build tooling, web UI, and placeholder scaffolding in this repository are released under the [MIT License](./LICENSE) (Copyright © 2026 JunderscoreB).
* **Scope:** The MIT License applies **solely** to this repository's original source code and tooling, and grants **no rights** to *Below the Root* (1984), its audiovisual assets, room layouts, dialogue, music, trademarks, or the *Green-Sky* novels. See [NOTICE.md](./NOTICE.md) for the full notice.
* **Disclaimer:** Unofficial, non-commercial fan adaptation and utility; not affiliated with, sponsored by, or endorsed by any rights holder.
* **Original Creators:**
  * **Original novel trilogy (*Green-Sky*):** Zilpha Keatley Snyder
  * **1984 game design & development:** Dale Disharoon, with programmers Jim Graham, Leonard Lebow, and Vince Mills, and artist Bill Groetzinger
  * **Original publisher:** Windham Classics (Spinnaker Software Corp.)
* **Rights-Holder Contact:** If you are a rights holder and have any concerns or takedown requests, please open an issue on this repository's GitHub Issues page for prompt, good-faith resolution.
