// Live device state: the JSON snapshot the server pushes on GET /events
// (components/airprint/events.c) whenever something changes.

import {
  canScan,
  scannerOwner,
  parseState,
  pickPrinter,
  printable,
  visible,
  type PrinterState,
  type ScanState,
} from './devicestate';

export type { Job, Paper, PrinterState, ScanState, Supply } from './devicestate';

// the chosen printer by its IPP path, which follows the printer's model (its
// USB slot depends on the order the hub reports the printers); v1 kept the
// slot number and is ignored
const CHOICE = 'printer.v2';

function savedChoice(): string | null {
  try {
    return localStorage.getItem(CHOICE);
  } catch {
    return null;
  }
}

export const device = $state({
  online: false, // the event stream is up
  loaded: false,
  dav: null as { enabled: number; auto: number; busy: number; last: number } | null,
  printers: [] as PrinterState[],
  scan: null as ScanState | null,
  name: '', // the device's name, '' = the server cannot change it
  nameMax: 32,
  host: '', // <host>.local
  chosen: savedChoice(), // the printer picked in the print dialog
});

// the printers worth showing (queues, unsupported devices) and those that print
export const visiblePrinters = () => visible(device.printers);
export const printablePrinters = () => device.printers.filter(printable);
// the print dialog's printer: the chosen one, else the first ready one
export const currentPrinter = () => pickPrinter(device.printers, device.chosen);
// the one with the scanner (scans and prints exclude each other on it)
export const scannerPrinter = () => scannerOwner(device.printers);

// a scanner is attached and belongs to a known printer
export const scanAvailable = () => canScan(device);

export function selectPrinter(path: string) {
  device.chosen = path;
  try {
    localStorage.setItem(CHOICE, path);
  } catch {
    /* private mode */
  }
}

type Listener = (prev: { printers: PrinterState[]; scan: ScanState | null }) => void;
const listeners: Listener[] = [];

// called after every snapshot with the previous one
export function onState(fn: Listener): () => void {
  listeners.push(fn);
  return () => listeners.splice(listeners.indexOf(fn), 1);
}

function apply(js: unknown) {
  const prev = { printers: device.printers, scan: device.scan };
  const st = parseState(js as Parameters<typeof parseState>[0]);
  device.printers = st.printers;
  device.scan = st.scan;
  device.name = st.name;
  device.nameMax = st.nameMax;
  device.host = st.host;
  device.dav = (js as { webdav?: typeof device.dav }).webdav ?? null;
  device.loaded = true;
  for (const fn of [...listeners]) fn(prev);
}

let es: EventSource | null = null;
let retry: ReturnType<typeof setTimeout> | undefined;

export function connect() {
  clearTimeout(retry);
  es?.close();
  es = new EventSource('/events');
  es.addEventListener('state', (e) => {
    device.online = true;
    try {
      apply(JSON.parse((e as MessageEvent).data));
    } catch {
      /* a corrupt event: the next one fixes it */
    }
  });
  es.onerror = () => {
    device.online = false;
    // EventSource retries by itself unless the server refused the stream
    if (es?.readyState === EventSource.CLOSED) retry = setTimeout(connect, 3000);
  };
}

// a phone page coming back from the background may have lost the stream
document.addEventListener('visibilitychange', () => {
  if (document.visibilityState === 'visible' && (!es || es.readyState === EventSource.CLOSED)) connect();
});

export async function refresh() {
  try {
    const r = await fetch('/api/state', { cache: 'no-store' });
    if (r.ok) apply(await r.json());
  } catch {
    /* offline */
  }
}

export function inkSummary(p: PrinterState | null): string {
  if (!p || !p.supplies.length) return '';
  return p.supplies.map((s) => `${s.name} ${s.level >= 0 ? s.level + '%' : '?'}`).join(' · ');
}

// Renames the device: its printers are announced under the new name at once.
// The host name follows the name: a page opened at the old <host>.local has
// to move to the new one.
export async function setDeviceName(name: string): Promise<string> {
  const r = await fetch('/api/name', { method: 'POST', headers: { 'Content-Type': 'text/plain' }, body: name.trim() });
  const js = (await r.json().catch(() => null)) as { ok?: boolean; name?: string; host?: string; error?: string } | null;
  if (!r.ok || !js?.ok) throw new Error(js?.error || `HTTP ${r.status}`);
  device.name = js.name || name.trim();
  if (js.host) device.host = js.host;
  return device.name;
}
