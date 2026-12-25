import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  CANON_MARGINS,
  canScan,
  parseState,
  pickPrinter,
  printable,
  statusLine,
  summaryLine,
  visible,
} from '../src/lib/devicestate.ts';

const A4 = { name: 'A4', pwg: 'iso_a4_210x297mm', w: 21000, h: 29700 };
const LETTER = { name: 'Letter', pwg: 'na_letter_8.5x11in', w: 21590, h: 27940 };

const canon = {
  id: 0,
  path: '/ipp/print',
  present: true,
  supported: true,
  device: 'Canon MG2500 series',
  name: 'canon-mg2500',
  model: 'Canon MG2500 series',
  connected: true,
  state: 'idle',
  message: 'Ready',
  reasons: [],
  supplies: [{ name: 'Black', color: '#000000', level: 40 }],
  active: 0,
  jobs: [],
  color: true,
  resolutions: [300, 600],
  papers: [A4, LETTER],
  margins: { l: 353, r: 353, t: 318, b: 529 },
  scanner: true,
};
const brother = {
  ...canon,
  id: 1,
  path: '/ipp/print2',
  device: 'Brother HL-2140 series',
  name: 'brother-hl2140',
  model: 'Brother HL-2140',
  supplies: [],
  color: false,
  resolutions: [600],
  margins: { l: 282, r: 282, t: 564, b: 282 },
  scanner: false,
};
const empty = {
  ...brother,
  present: false,
  supported: true,
  device: '',
  name: '',
  model: '',
  connected: false,
};
const hp = { ...empty, supported: false, device: 'HP Deskjet 2540 series', connected: true };
const scan = { scanner: true, state: 'idle' };

test('one printer: the Canon in slot 0, slot 1 empty', () => {
  const st = parseState({ printers: [canon, empty], scan } as never);
  assert.equal(st.printers.length, 2);
  assert.deepEqual(visible(st.printers).map((p) => p.id), [0]);
  assert.equal(pickPrinter(st.printers, null)?.path, '/ipp/print');
  assert.equal(pickPrinter(st.printers, '/ipp/print2')?.id, 0, 'an empty slot is never picked');
  assert.equal(summaryLine(st.printers, false), 'Ready', 'reads as with a single printer');
  assert.ok(canScan(st));
  const p = st.printers[0];
  assert.deepEqual(p.margins, CANON_MARGINS);
  assert.deepEqual(p.papers.map((x) => x.name), ['A4', 'Letter']);
  assert.equal(p.color, true);
});

test('two printers', () => {
  const st = parseState({ printers: [canon, brother], scan } as never);
  assert.deepEqual(visible(st.printers).map((p) => p.path), ['/ipp/print', '/ipp/print2']);
  assert.ok(st.printers.every(printable));
  assert.equal(pickPrinter(st.printers, null)?.id, 0);
  assert.equal(pickPrinter(st.printers, '/ipp/print2')?.id, 1, 'the remembered choice, by path');
  // the same printers after the hub reported them in the other order: the choice follows the printer
  const swapped = parseState({ printers: [{ ...brother, id: 0 }, { ...canon, id: 1 }], scan } as never);
  assert.equal(pickPrinter(swapped.printers, '/ipp/print2')?.path, '/ipp/print2');
  assert.equal(pickPrinter(swapped.printers, '/ipp/print2')?.id, 0);
  const b = st.printers[1];
  assert.equal(b.color, false);
  assert.deepEqual(b.resolutions, [600]);
  assert.deepEqual(b.margins, { l: 282, r: 282, t: 564, b: 282 });
  assert.equal(summaryLine(st.printers, false), '2 printers ready');

  // a job on the Brother; the Canon disconnected: the first ready one is the default
  const busy = parseState({
    printers: [
      { ...canon, connected: false },
      { ...brother, active: 7, state: 'processing', jobs: [{ id: 7, name: 'a', user: '', state: 'processing', reason: '', pages: 1, bytes: 9, time: 0 }] },
    ],
    scan,
  } as never);
  assert.equal(pickPrinter(busy.printers, null)?.id, 1);
  assert.equal(
    summaryLine(busy.printers, false),
    'canon-mg2500: Printer not connected · brother-hl2140: Print job · Page 2',
  );
  // a scan only keeps the printer with the scanner busy
  assert.equal(statusLine(busy.printers[0], true), 'Printer not connected');
  assert.equal(statusLine({ ...busy.printers[0], connected: true }, true), 'Scan in progress');
  assert.equal(statusLine({ ...st.printers[1] }, true), 'Ready');
});

test('an attached printer without a driver', () => {
  const st = parseState({ printers: [canon, hp], scan } as never);
  const v = visible(st.printers);
  assert.deepEqual(v.map((p) => p.id), [0, 1], 'shown, so the user knows why it does not print');
  assert.equal(printable(v[1]), false);
  assert.equal(pickPrinter(st.printers, '/ipp/print2')?.id, 0, 'never chosen for printing');
  assert.equal(statusLine(v[1], false), 'HP Deskjet 2540 series: not supported');
  assert.match(summaryLine(st.printers, false), /HP Deskjet 2540 series: not supported/);
});

test('only a printer without a driver, or nothing', () => {
  const st = parseState({ printers: [{ ...canon, connected: false, supplies: [] }, hp], scan } as never);
  assert.equal(pickPrinter(st.printers, null)?.id, 0, 'the first queue, though not connected');
  const none = parseState({ printers: [empty, { ...empty, id: 1 }], scan: { ...scan, scanner: false } } as never);
  assert.deepEqual(visible(none.printers), []);
  assert.equal(pickPrinter(none.printers, null), null);
  assert.equal(summaryLine(none.printers, false), 'Unavailable');
  assert.equal(canScan(none), false);
  assert.deepEqual(parseState({ scan } as never).printers, []);
  // the server's flag decides (MODE=dev scans the emulated scanner whatever the printer)
  assert.equal(canScan(parseState({ printers: [brother], scan } as never)), true);
  assert.equal(canScan(parseState({ printers: [brother], scan: { ...scan, scanner: false } } as never)), false);
});

test('missing fields get the MG2500 defaults', () => {
  const st = parseState({ printers: [{ name: 'x', connected: true }, { name: 'y' }] } as never);
  assert.equal(st.printers[1].path, '/ipp/print2');
  assert.equal(st.printers[1].id, 1);
  assert.deepEqual(st.printers[0].margins, CANON_MARGINS);
  assert.deepEqual(st.printers[0].resolutions, [300, 600]);
  assert.equal(st.scan, null);
});
