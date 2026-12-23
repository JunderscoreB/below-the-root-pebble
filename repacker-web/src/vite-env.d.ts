/// <reference types="vite/client" />

declare module 'virtual:btr-template' {
  import type { ResourceSlotsManifest } from './core/types';
  export const TEMPLATE_PBW_BASE64: string;
  export const RESOURCE_SLOTS: ResourceSlotsManifest;
}
