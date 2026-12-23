import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { defineConfig, type Plugin } from 'vite';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const VIRTUAL_ID = 'virtual:btr-template';
const RESOLVED_VIRTUAL_ID = '\0' + VIRTUAL_ID;

/**
 * Inlines `public/template.pbw` (base64) and `public/resource_slots.json` into the
 * static bundle at build/dev time so the browser app never needs ANY fetch/XHR call
 * and can enforce a strict `connect-src 'none'` Content-Security-Policy.
 */
function inlineTemplatePlugin(): Plugin {
  const templatePath = path.resolve(__dirname, 'public', 'template.pbw');
  const slotsPath = path.resolve(__dirname, 'public', 'resource_slots.json');

  return {
    name: 'btr-inline-template',
    resolveId(id) {
      if (id === VIRTUAL_ID) return RESOLVED_VIRTUAL_ID;
      return null;
    },
    load(id) {
      if (id !== RESOLVED_VIRTUAL_ID) return null;
      const pbwBase64 = fs.readFileSync(templatePath).toString('base64');
      const slotsJson = fs.readFileSync(slotsPath, 'utf8');
      return [
        `export const TEMPLATE_PBW_BASE64 = ${JSON.stringify(pbwBase64)};`,
        `export const RESOURCE_SLOTS = ${slotsJson};`,
      ].join('\n');
    },
  };
}

/**
 * Inlines the built CSS and JS into `dist/index.html` as a single self-contained
 * page with a classic `<script>` block (no `type="module"` or external subresources),
 * ensuring 100% compatibility with both standalone browsers and mobile WebViews.
 */
function singleFileInlinePlugin(): Plugin {
  return {
    name: 'btr-single-file-inline',
    enforce: 'post',
    generateBundle(_options, bundle) {
      const htmlAsset = bundle['index.html'];
      if (!htmlAsset || htmlAsset.type !== 'asset') return;
      let html = String(htmlAsset.source);

      for (const [fileName, item] of Object.entries(bundle)) {
        if (fileName.endsWith('.css') && item.type === 'asset') {
          const escapedName = fileName.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
          const re = new RegExp(`<link[^>]+href="\\.\\/${escapedName}"[^>]*>`, 'g');
          const css = String(item.source);
          html = html.replace(re, () => `<style>${css}</style>`);
          delete bundle[fileName];
        } else if (fileName.endsWith('.js') && item.type === 'chunk' && item.isEntry) {
          const escapedName = fileName.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
          const re = new RegExp(`<script[^>]+src="\\.\\/${escapedName}"[^>]*><\\/script>`, 'g');
          const safeCode = item.code.replace(/<\/script>/gi, '<\\/script>');
          html = html.replace(re, '');
          html = html.replace('</body>', () => `<script>${safeCode}</script>\n</body>`);
          delete bundle[fileName];
        }
      }

      htmlAsset.source = html;
    },
  };
}

export default defineConfig({
  base: './',
  plugins: [inlineTemplatePlugin(), singleFileInlinePlugin()],
  preview: {
    headers: {
      'Access-Control-Allow-Origin': '*',
      'Cache-Control': 'no-store',
    },
  },
  build: {
    outDir: 'dist',
    target: 'es2019',
    sourcemap: false,
    cssCodeSplit: false,
    rollupOptions: {
      output: {
        format: 'iife',
        inlineDynamicImports: true,
      },
    },
  },
});
