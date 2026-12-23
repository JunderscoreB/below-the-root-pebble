import { RESOURCE_SLOTS, TEMPLATE_PBW_BASE64 } from 'virtual:btr-template';
import { repackPbw } from '../core/pbw_repacker';
import type { InputFile } from '../core/types';
import { extractGameAssets } from '../extractors/index';
import type { WorkerResponse } from './worker';

const OUTPUT_FILENAME = 'below-the-root-pebble.pbw';

const fileInput = document.getElementById('file-input') as HTMLInputElement;
const dropzone = document.getElementById('dropzone') as HTMLLabelElement;
const step2 = document.getElementById('step-2') as HTMLElement;
const step3 = document.getElementById('step-3') as HTMLElement;

const extractIdle = document.getElementById('extract-idle') as HTMLElement;
const extractProgress = document.getElementById('extract-progress') as HTMLElement;
const extractProgressText = document.getElementById('extract-progress-text') as HTMLElement;
const extractError = document.getElementById('extract-error') as HTMLElement;
const extractErrorMsg = document.getElementById('extract-error-msg') as HTMLElement;
const extractSuccess = document.getElementById('extract-success') as HTMLElement;
const extractWarnings = document.getElementById('extract-warnings') as HTMLElement;

const iconPreview = document.getElementById('icon-preview') as HTMLImageElement;
const detectedLabel = document.getElementById('detected-label') as HTMLElement;
const detectedFiles = document.getElementById('detected-files') as HTMLElement;
const statRooms = document.getElementById('stat-rooms') as HTMLElement;
const statSprites = document.getElementById('stat-sprites') as HTMLElement;
const statStrings = document.getElementById('stat-strings') as HTMLElement;
const statSongs = document.getElementById('stat-songs') as HTMLElement;

const buildIdle = document.getElementById('build-idle') as HTMLElement;
const buildReady = document.getElementById('build-ready') as HTMLElement;
const crcSummary = document.getElementById('crc-summary') as HTMLElement;

const btnDownload = document.getElementById('btn-download') as HTMLButtonElement;
const btnShare = document.getElementById('btn-share') as HTMLButtonElement;
const btnReset = document.getElementById('btn-reset') as HTMLButtonElement;
const btnRetry = document.getElementById('btn-retry') as HTMLButtonElement;
const webviewNotice = document.getElementById('webview-notice') as HTMLElement | null;
const btnCopyPageUrl = document.getElementById('btn-copy-page-url') as HTMLButtonElement | null;
const selectedFilesBar = document.getElementById('selected-files-bar') as HTMLElement | null;

const isInAppWebView =
  /; wv\b/i.test(navigator.userAgent || '') ||
  new URLSearchParams(window.location.search).get('inapp') === '1';

let currentPbwBytes: Uint8Array | null = null;
let currentPbwUrl: string | null = null;
let currentIconUrl: string | null = null;
let swRegistration: ServiceWorkerRegistration | null = null;
const stagedFiles = new Map<string, Uint8Array>();

function decodeBase64(b64: string): Uint8Array {
  const bin = atob(b64);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
  return out;
}

async function runRepackPipeline(files: InputFile[]): Promise<void> {
  try {
    const { detected, bundle } = await extractGameAssets(files, (m) => showWorking(m));
    showWorking('Injecting resources into Pebble .pbw and computing STM32 CRCs...');
    await new Promise((r) => setTimeout(r, 16));
    const result = repackPbw(decodeBase64(TEMPLATE_PBW_BASE64), RESOURCE_SLOTS, bundle);
    handleWorkerMessage({
      type: 'done',
      detected,
      metadata: bundle.metadata,
      iconPng: new Uint8Array(bundle.resources.IMAGE_MENU_ICON).buffer,
      pbwBuffer: new Uint8Array(result.pbwBytes).buffer,
      platforms: result.platforms,
      resourcePackSize: result.resourcePackSize,
      resourcePackCrc: result.resourcePackCrc,
      resourceContentCrc: result.resourceContentCrc,
      appVersion: RESOURCE_SLOTS.appVersion,
    });
  } catch (err) {
    handleWorkerMessage({
      type: 'error',
      message: (err as Error).message || 'Unexpected error while repacking files.',
    });
  }
}

if ('serviceWorker' in navigator && window.isSecureContext) {
  navigator.serviceWorker
    .register('./sw.js')
    .then((reg) => {
      swRegistration = reg;
    })
    .catch(() => {
      // Service worker optional; falls back cleanly to data:/blob: download
    });
}

function encodeBase64(bytes: Uint8Array): string {
  const chunks: string[] = [];
  const CHUNK = 0x8000;
  for (let i = 0; i < bytes.length; i += CHUNK) {
    chunks.push(String.fromCharCode(...bytes.subarray(i, i + CHUNK)));
  }
  return btoa(chunks.join(''));
}

function canSharePbw(bytes: Uint8Array): boolean {
  if (typeof navigator === 'undefined' || typeof navigator.share !== 'function') return false;
  if (typeof File === 'undefined') return false;
  try {
    const f = new File([bytes.slice()], OUTPUT_FILENAME, { type: 'application/octet-stream' });
    return typeof navigator.canShare === 'function' ? navigator.canShare({ files: [f] }) : true;
  } catch {
    return false;
  }
}

function updateStagedBar(): void {
  if (!selectedFilesBar) return;
  if (stagedFiles.size === 0) {
    selectedFilesBar.classList.add('hidden');
    selectedFilesBar.textContent = '';
    return;
  }
  selectedFilesBar.classList.remove('hidden');
  selectedFilesBar.textContent = `Loaded: ${Array.from(stagedFiles.keys()).join(', ')}`;
}

function revokeUrls(): void {
  if (currentPbwUrl) {
    URL.revokeObjectURL(currentPbwUrl);
    currentPbwUrl = null;
  }
  if (currentIconUrl) {
    URL.revokeObjectURL(currentIconUrl);
    currentIconUrl = null;
  }
}

function resetUi(): void {
  revokeUrls();
  currentPbwBytes = null;
  btnShare.classList.add('hidden');
  stagedFiles.clear();
  updateStagedBar();
  btnRetry.textContent = 'Choose Different Files';
  fileInput.value = '';
  step2.classList.add('card-muted');
  step3.classList.add('card-muted');
  extractIdle.classList.remove('hidden');
  extractProgress.classList.add('hidden');
  extractError.classList.add('hidden');
  extractSuccess.classList.add('hidden');
  extractWarnings.classList.add('hidden');
  buildIdle.classList.remove('hidden');
  buildReady.classList.add('hidden');
}

function showWorking(msg: string): void {
  step2.classList.remove('card-muted');
  step3.classList.add('card-muted');
  extractIdle.classList.add('hidden');
  extractError.classList.add('hidden');
  extractSuccess.classList.add('hidden');
  extractProgress.classList.remove('hidden');
  extractProgressText.textContent = msg;
  buildIdle.classList.remove('hidden');
  buildReady.classList.add('hidden');
}

function showError(msg: string): void {
  step2.classList.remove('card-muted');
  step3.classList.add('card-muted');
  extractIdle.classList.add('hidden');
  extractProgress.classList.add('hidden');
  extractSuccess.classList.add('hidden');
  extractError.classList.remove('hidden');
  extractErrorMsg.textContent = msg;
  buildIdle.classList.remove('hidden');
  buildReady.classList.add('hidden');
}

function formatVariantLabel(variant?: string, confidence?: string): string {
  const variantMap: Record<string, string> = {
    'dos-zip-archive': 'DOS Release (.zip archive)',
    'dos-exe-sprite-dat': 'DOS Release (BTROOT.EXE + SPRITE.DAT)',
    'pc-booter-floppy-img': 'IBM PC Booter Floppy Image',
  };
  const label = (variant && variantMap[variant]) || 'DOS / IBM PC Release';
  const badge = confidence === 'hash' ? 'SHA-256 Verified' : 'Signature Matched';
  return `${label} — ${badge}`;
}

function formatBytes(n: number): string {
  if (n < 1024) return `${n} B`;
  return `${(n / 1024).toFixed(1)} KB`;
}

function handleWorkerMessage(msg: WorkerResponse): void {
  if (msg.type === 'progress') {
    showWorking(msg.message);
    return;
  }

  if (msg.type === 'error') {
    if (/SPRITE\.DAT is missing/i.test(msg.message)) {
      btnRetry.textContent = 'Add SPRITE.DAT';
      showError(`${msg.message} Your first file is still loaded — tap "Add SPRITE.DAT" to finish.`);
    } else if (/BTROOT\.EXE is missing/i.test(msg.message)) {
      btnRetry.textContent = 'Add BTROOT.EXE';
      showError(`${msg.message} Your first file is still loaded — tap "Add BTROOT.EXE" to finish.`);
    } else {
      stagedFiles.clear();
      updateStagedBar();
      btnRetry.textContent = 'Choose Different Files';
      showError(msg.message);
    }
    return;
  }

  revokeUrls();

  // Populate Step 2 verification summary
  extractProgress.classList.add('hidden');
  extractError.classList.add('hidden');
  extractSuccess.classList.remove('hidden');

  const iconBlob = new Blob([msg.iconPng], { type: 'image/png' });
  currentIconUrl = URL.createObjectURL(iconBlob);
  iconPreview.src = currentIconUrl;

  detectedLabel.textContent = formatVariantLabel(msg.detected.variant, msg.detected.confidence);
  detectedFiles.textContent = msg.detected.matchedFiles?.length
    ? `Matched: ${msg.detected.matchedFiles.join(' + ')}`
    : '';

  statRooms.textContent = String(msg.metadata.roomCount);
  statSprites.textContent = String(msg.metadata.spriteCount);
  statStrings.textContent = String(msg.metadata.stringCount);
  statSongs.textContent = String(msg.metadata.songCount);

  if (msg.metadata.warnings.length > 0) {
    extractWarnings.classList.remove('hidden');
    extractWarnings.textContent = msg.metadata.warnings.join(' ');
  } else {
    extractWarnings.classList.add('hidden');
  }

  // Populate Step 3 ready-to-download .pbw
  currentPbwBytes = new Uint8Array(msg.pbwBuffer);
  const pbwBlob = new Blob([currentPbwBytes.slice()], { type: 'application/octet-stream' });
  currentPbwUrl = URL.createObjectURL(pbwBlob);

  btnShare.classList.toggle('hidden', !canSharePbw(currentPbwBytes));
  if (webviewNotice) {
    webviewNotice.classList.toggle('hidden', !isInAppWebView);
  }

  step3.classList.remove('card-muted');
  buildIdle.classList.add('hidden');
  buildReady.classList.remove('hidden');

  const platNames = msg.platforms
    .map((p) => (p === 'emery' ? 'emery (Pebble Time 2)' : p === 'gabbro' ? 'gabbro (Pebble Round 2)' : p))
    .join(', ');

  crcSummary.innerHTML = '';
  const lines = [
    ['Bundle Ready', `${OUTPUT_FILENAME} (${formatBytes(msg.pbwBuffer.byteLength)}, v${msg.appVersion})`],
    ['Target Platforms', platNames],
    [
      'Resource Pack',
      `${formatBytes(msg.resourcePackSize)} — STM32 CRC 0x${msg.resourcePackCrc.toString(16).padStart(8, '0')}`,
    ],
    [
      'Firmware Header Sync',
      `Verified (content CRC 0x${msg.resourceContentCrc.toString(16).padStart(8, '0')})`,
    ],
  ];
  for (const [k, v] of lines) {
    const row = document.createElement('div');
    const strong = document.createElement('strong');
    strong.textContent = `${k}: `;
    row.appendChild(strong);
    row.appendChild(document.createTextNode(v));
    crcSummary.appendChild(row);
  }
}

async function processSelectedFiles(fileList: FileList | File[]): Promise<void> {
  const files = Array.from(fileList);
  if (files.length === 0) return;

  const replacingAll =
    currentPbwUrl !== null ||
    files.length > 1 ||
    files.some((f) => /\.(zip|img|ima)$/i.test(f.name));
  if (replacingAll) {
    stagedFiles.clear();
  }

  showWorking(`Reading ${files.length} file${files.length > 1 ? 's' : ''} locally...`);

  try {
    for (const file of files) {
      const buffer = await file.arrayBuffer();
      stagedFiles.set(file.name, new Uint8Array(buffer));
    }
    updateStagedBar();

    const mainFiles: InputFile[] = Array.from(stagedFiles.entries()).map(([name, data]) => ({
      name,
      data,
    }));
    await new Promise((r) => setTimeout(r, 16));
    await runRepackPipeline(mainFiles);
  } catch (err) {
    showError(`Failed to read selected files: ${(err as Error).message}`);
  }
}

fileInput.addEventListener('change', () => {
  if (fileInput.files && fileInput.files.length > 0) {
    void processSelectedFiles(fileInput.files);
  }
});

dropzone.addEventListener('dragover', (ev) => {
  ev.preventDefault();
  dropzone.classList.add('dragover');
});

dropzone.addEventListener('dragleave', () => {
  dropzone.classList.remove('dragover');
});

dropzone.addEventListener('drop', (ev) => {
  ev.preventDefault();
  dropzone.classList.remove('dragover');
  if (ev.dataTransfer?.files && ev.dataTransfer.files.length > 0) {
    void processSelectedFiles(ev.dataTransfer.files);
  }
});

async function stagePbwInServiceWorker(bytes: Uint8Array): Promise<boolean> {
  if (!('serviceWorker' in navigator) || !window.isSecureContext) return false;
  let sw = navigator.serviceWorker.controller || swRegistration?.active || null;
  if (!sw) {
    try {
      const ready = await Promise.race([
        navigator.serviceWorker.ready,
        new Promise<null>((resolve) => setTimeout(() => resolve(null), 1000)),
      ]);
      sw = ready?.active || null;
    } catch {
      sw = null;
    }
  }
  if (!sw) return false;
  return new Promise<boolean>((resolve) => {
    const ch = new MessageChannel();
    const timer = setTimeout(() => resolve(false), 1000);
    ch.port1.onmessage = () => {
      clearTimeout(timer);
      resolve(true);
    };
    const copy = bytes.slice().buffer;
    sw.postMessage({ type: 'stage-pbw', filename: OUTPUT_FILENAME, buffer: copy }, [copy, ch.port2]);
  });
}

btnDownload.addEventListener('click', async () => {
  if (!currentPbwBytes) return;

  // 1. Universal HTTPS path (GitHub Pages): local Service Worker serves a real HTTP
  //    response with Content-Disposition: attachment; filename="below-the-root-pebble.pbw"
  //    so Chrome, DuckDuckGo, Firefox, Edge, and Safari all preserve the .pbw filename.
  if (await stagePbwInServiceWorker(currentPbwBytes)) {
    const a = document.createElement('a');
    a.href = `./download/${OUTPUT_FILENAME}`;
    a.download = OUTPUT_FILENAME;
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
    return;
  }

  // 2. Non-HTTPS fallback:
  //    - Native Android Chrome preserves .pbw via data: URI
  //    - DuckDuckGo / WebView browsers turn data: URIs into base64 filenames, so use blob:
  const ua = navigator.userAgent || '';
  const isNativeAndroidChrome =
    /Android/i.test(ua) &&
    /Chrome\//i.test(ua) &&
    !/DuckDuckGo|Firefox|EdgA|SamsungBrowser|OPR|wv\)|; wv\b/i.test(ua);

  const a = document.createElement('a');
  if (isNativeAndroidChrome) {
    a.href = `data:application/octet-stream;base64,${encodeBase64(currentPbwBytes)}`;
  } else if (currentPbwUrl) {
    a.href = currentPbwUrl;
  } else {
    return;
  }
  a.download = OUTPUT_FILENAME;
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);

  if (isInAppWebView && webviewNotice) {
    webviewNotice.classList.remove('hidden');
    webviewNotice.scrollIntoView({ behavior: 'smooth', block: 'nearest' });
  }
});

if (btnCopyPageUrl) {
  btnCopyPageUrl.addEventListener('click', () => {
    const cleanUrl = window.location.origin + window.location.pathname;
    const markDone = () => {
      btnCopyPageUrl.textContent = 'Copied! Paste into Chrome / Safari';
    };
    if (navigator.clipboard?.writeText) {
      navigator.clipboard.writeText(cleanUrl).then(markDone, () => {
        const ta = document.createElement('textarea');
        ta.value = cleanUrl;
        document.body.appendChild(ta);
        ta.select();
        try {
          document.execCommand('copy');
          markDone();
        } catch {
          btnCopyPageUrl.textContent = cleanUrl;
        }
        document.body.removeChild(ta);
      });
    }
  });
}

btnShare.addEventListener('click', async () => {
  if (!currentPbwBytes) return;
  try {
    const file = new File([currentPbwBytes.slice()], OUTPUT_FILENAME, {
      type: 'application/octet-stream',
    });
    await navigator.share({
      title: 'Below the Root for Pebble',
      text: 'Open with the Pebble app to install.',
      files: [file],
    });
  } catch {
    // User cancelled share sheet
  }
});

btnReset.addEventListener('click', () => resetUi());
btnRetry.addEventListener('click', () => {
  fileInput.value = '';
  fileInput.click();
});

// OS-aware sideload instruction tabs
const tabs = Array.from(document.querySelectorAll<HTMLButtonElement>('.tab'));
const panels: Record<string, HTMLElement> = {
  android: document.getElementById('panel-android') as HTMLElement,
  ios: document.getElementById('panel-ios') as HTMLElement,
  desktop: document.getElementById('panel-desktop') as HTMLElement,
};

function selectTab(os: string): void {
  for (const tab of tabs) {
    const active = tab.dataset.os === os;
    tab.setAttribute('aria-selected', String(active));
  }
  for (const [key, panel] of Object.entries(panels)) {
    panel.classList.toggle('hidden', key !== os);
  }
}

for (const tab of tabs) {
  tab.addEventListener('click', () => {
    if (tab.dataset.os) selectTab(tab.dataset.os);
  });
}

function detectInitialOs(): 'android' | 'ios' | 'desktop' {
  const ua = navigator.userAgent || '';
  if (/Android/i.test(ua)) return 'android';
  if (/iPhone|iPad|iPod/i.test(ua)) return 'ios';
  return 'desktop';
}

selectTab(detectInitialOs());
