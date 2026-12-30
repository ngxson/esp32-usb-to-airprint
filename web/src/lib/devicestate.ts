// The server's live state (GET /events, /api/state; components/airprint/events.c):
// {"printers": [P0, P1], "scan": {...}, "device": {"name": ..., "name_max": 32, "host": ...}}. Plain TypeScript (no imports, no
// runes) so the node tests can load it; device.svelte.ts keeps it reactive.

export interface Supply {
  name: string;
  color: string;
  level: number; // 0..100, < 0 unknown
}

export interface Job {
  id: number;
  name: string;
  user: string;
  state: 'pending' | 'held' | 'processing' | 'canceled' | 'aborted' | 'completed';
  reason: string;
  pages: number;
  bytes: number;
  time: number; // when it was created or ended, s since 1970 (device clock)
}

// sizes in 1/100 mm
export interface Paper {
  name: string;
  pwg: string;
  w: number;
  h: number;
}

// unprintable borders, 1/100 mm
export interface HmmMargins {
  l: number;
  r: number;
  t: number;
  b: number;
}

export interface PrinterState {
  id: number; // slot
  path: string; // IPP resource: /ipp/print, /ipp/print2
  present: boolean; // the slot has a known model (a queue)
  supported: boolean; // false: a device is attached without a driver
  device: string; // the attached device's USB maker + product, '' = none
  name: string;
  model: string;
  connected: boolean;
  state: 'idle' | 'processing' | 'stopped';
  message: string;
  reasons: string[];
  supplies: Supply[];
  active: number;
  jobs: Job[];
  color: boolean;
  resolutions: number[]; // last = default
  papers: Paper[]; // first = default
  margins: HmmMargins;
  scanner: boolean; // the scanner in use is this printer's (its model has one, and it holds it)
}

export interface ScanState {
  scanner: boolean;
  state: 'idle' | 'scanning' | 'done' | 'failed' | 'canceled';
  mode: 'stream' | 'last';
  id: string;
  source: string; // web, stream, button, escl
  dpi: number;
  paper: string;
  width: number;
  height: number;
  lines: number;
  bytes: number;
  elapsed: number;
  recent: boolean; // ended in the last 10 minutes
  error: string;
  last: number; // bytes of the kept scan, 0 = none
  last_id: string;
  last_paper: string;
  last_dpi: number;
  button: { dpi: number; paper: string };
}

export interface DeviceState {
  printers: PrinterState[];
  scan: ScanState | null;
  name: string; // the device's name (printers are announced under it), '' = cannot be set
  nameMax: number; // bytes of UTF-8
  host: string; // the host name (<host>.local), '' = unknown
}

// the MG2500's (canon_bjl), for anything the server leaves out
export const CANON_PAPERS: Paper[] = [
  { name: 'A4', pwg: 'iso_a4_210x297mm', w: 21000, h: 29700 },
  { name: 'Letter', pwg: 'na_letter_8.5x11in', w: 21590, h: 27940 },
];
export const CANON_MARGINS: HmmMargins = { l: 353, r: 353, t: 318, b: 529 };

const num = (v: unknown, d: number) => (typeof v === 'number' && isFinite(v) ? v : d);

function printerOf(raw: Partial<PrinterState> | null | undefined, i: number): PrinterState {
  const r = raw || {};
  const papers = Array.isArray(r.papers) ? r.papers.filter((p) => p && p.w > 0 && p.h > 0) : [];
  const res = Array.isArray(r.resolutions) ? r.resolutions.filter((d) => d > 0) : [];
  const m = r.margins;
  return {
    id: num(r.id, i),
    path: r.path || (i ? `/ipp/print${i + 1}` : '/ipp/print'),
    present: r.present ?? !!raw,
    supported: r.supported ?? true,
    device: r.device || '',
    name: r.name || '',
    model: r.model || '',
    connected: !!r.connected,
    state: r.state || 'idle',
    message: r.message || '',
    reasons: r.reasons || [],
    supplies: r.supplies || [],
    active: r.active || 0,
    jobs: r.jobs || [],
    color: r.color ?? true,
    resolutions: res.length ? res : [300, 600],
    papers: papers.length ? papers : CANON_PAPERS,
    margins: m ? { l: num(m.l, 0), r: num(m.r, 0), t: num(m.t, 0), b: num(m.b, 0) } : CANON_MARGINS,
    scanner: !!r.scanner,
  };
}

export function parseState(
  js: {
    printers?: Partial<PrinterState>[];
    scan?: ScanState | null;
    device?: { name?: string; name_max?: number; host?: string } | null;
  } | null,
): DeviceState {
  return {
    printers: Array.isArray(js?.printers) ? js.printers.map(printerOf) : [],
    scan: js?.scan ?? null,
    name: typeof js?.device?.name === 'string' ? js.device.name : '',
    nameMax: num(js?.device?.name_max, 32),
    host: typeof js?.device?.host === 'string' ? js.device.host : '',
  };
}

// A device name as the server takes it (settings.c): trimmed, 1..max bytes
// of UTF-8, no control characters. Returns why not, or '' when it is fine.
export function nameProblem(name: string, max: number): string {
  const t = name.trim();
  if (!t) return 'Enter a name';
  if (/[\u0000-\u001f\u007f]/.test(t)) return 'The name has a character that cannot be used';
  if (new TextEncoder().encode(t).length > max) return 'The name is too long';
  return '';
}

// The host name the device takes for a name (settings_hostname in
// settings.c): ASCII letters in lower case and digits, anything else a
// hyphen, none at the ends or doubled; '' when nothing is left (the device
// then keeps the host name it has).
export function hostFor(name: string): string {
  return name
    .replace(/[^A-Za-z0-9]+/g, '-')
    .replace(/^-+|-+$/g, '')
    .toLowerCase()
    .slice(0, 63)
    .replace(/-+$/, '');
}

// Where a page opened at the device's old host name goes after a rename:
// the same page at the new name, in the form it was opened with
// (<host>.local, or the plain <host> that LLMNR / NetBIOS answer). null
// when the page was opened another way (an IP address): it stays.
export function movedUrl(
  loc: { protocol: string; hostname: string; port: string; hash: string },
  before: string,
  after: string,
): string | null {
  if (!before || !after || before.toLowerCase() === after.toLowerCase()) return null;
  const at = loc.hostname.toLowerCase();
  const b = before.toLowerCase();
  const host = at === `${b}.local` ? `${after}.local` : at === b ? after : '';
  if (!host) return null;
  return `${loc.protocol}//${host}${loc.port ? ':' + loc.port : ''}/${loc.hash}`;
}

// The queue names a device name gives (airprint_esp.c): the built-in model's
// queue (/ipp/print) is the name itself, any other model "<model> @ <name>",
// a second printer of a model " 2".
export function queueNames(printers: Pick<PrinterState, 'path' | 'model'>[], name: string): string[] {
  if (!printers.length) return [name];
  return printers.map((p) => {
    if (p.path === '/ipp/print' || !p.model) return name;
    const n = /-([2-9])$/.exec(p.path);
    return `${p.model} @ ${name}${n ? ' ' + n[1] : ''}`;
  });
}

// The address to type into Windows ("Add manually" -> "Select a shared
// printer by name"): IPP over http on port 631. A page served from another
// port (the host server, which answers IPP there too) keeps that port.
export function ippAddress(p: PrinterState, hostname: string, port: string): string {
  const host = hostname.includes(':') && !hostname.startsWith('[') ? `[${hostname}]` : hostname;
  return `http://${host}:${port && port !== '80' ? port : '631'}${p.path}`;
}

// a queue clients can print to
export function printable(p: PrinterState): boolean {
  return p.present && p.supported;
}

// what the Printer page shows: the queues, and a device we have no driver for
export function visible(list: PrinterState[]): PrinterState[] {
  return list.filter((p) => p.present || (!p.supported && !!p.device));
}

// the remembered printer if it can still print, else the first ready one,
// else the first queue; null when there is none
export function pickPrinter(list: PrinterState[], saved: string | null): PrinterState | null {
  const ok = list.filter(printable);
  return (
    ok.find((p) => p.path === saved) ||
    ok.find((p) => p.connected) ||
    ok[0] ||
    list.find((p) => p.present) ||
    null
  );
}

// the printer the scanner belongs to (the server marks it: the slot that
// holds the scanner); scans and prints exclude each other on it only
export function scannerOwner(list: PrinterState[]): PrinterState | null {
  return list.find((p) => p.present && p.connected && p.supported && p.scanner) ?? null;
}

// the server says whether a scanner is there (MODE=dev: the emulated one,
// whatever the printer); scannerOwner is only for print / scan conflicts
export function canScan(st: DeviceState): boolean {
  return !!st.scan?.scanner;
}

// one line of status, as in the navigation
export function statusLine(p: PrinterState, scanning: boolean): string {
  if (!p.supported) return `${p.device || 'This printer'}: not supported`;
  if (!p.connected) return 'Printer not connected';
  const job = p.jobs.find((j) => j.id === p.active);
  if (job && job.state === 'processing') return `Printing · page ${job.pages + 1}`;
  if (scanning && p.scanner) return 'Busy scanning';
  if (p.reasons.some((r) => r.endsWith('-error'))) return p.message;
  const low = p.supplies.find((s) => s.level >= 0 && s.level <= 10);
  return low ? `Ready · ${low.name} ${p.color ? 'ink' : 'toner'} low` : 'Ready';
}

// the navigation's line for all printers: one printer reads as before
export function summaryLine(list: PrinterState[], scanning: boolean): string {
  const v = visible(list);
  if (!v.length) return 'Unavailable';
  const owner = scannerOwner(list);
  if (v.length === 1) return statusLine(v[0], scanning && v[0] === owner);
  const lines = v.map((p) => statusLine(p, scanning && p === owner));
  if (lines.every((l) => l === 'Ready')) return `${v.length} printers ready`;
  return v.map((p, i) => `${p.name || p.device || 'Printer ' + (p.id + 1)}: ${lines[i]}`).join(' · ');
}
