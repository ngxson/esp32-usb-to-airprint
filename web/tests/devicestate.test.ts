import { test } from 'node:test';
import assert from 'node:assert/strict';
import {
  CANON_MARGINS,
  canScan,
  hostFor,
  movedUrl,
  queueNames,
  ippAddress,
  nameProblem,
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
    'canon-mg2500: Printer not connected · brother-hl2140: Printing · page 2',
  );
  // a scan only keeps the printer with the scanner busy
  assert.equal(statusLine(busy.printers[0], true), 'Printer not connected');
  assert.equal(statusLine({ ...busy.printers[0], connected: true }, true), 'Busy scanning');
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

test('the device name', () => {
  const st = parseState({ printers: [canon], scan, device: { name: 'Office', name_max: 32 } } as never);
  assert.equal(st.name, 'Office');
  assert.equal(st.nameMax, 32);
  // an older server: no name, so the page offers no field
  assert.equal(parseState({ printers: [canon], scan } as never).name, '');
  assert.equal(nameProblem('  Office ', 32), '');
  assert.notEqual(nameProblem('   ', 32), '');
  assert.notEqual(nameProblem('a\tb', 32), '');
  assert.equal(nameProblem('x'.repeat(32), 32), '');
  assert.notEqual(nameProblem('x'.repeat(33), 32), '');
  // bytes, not characters: 11 x 3 bytes
  assert.notEqual(nameProblem('€'.repeat(11), 32), '');
  assert.equal(nameProblem('€'.repeat(10), 32), '');
});

test('the address for Windows', () => {
  const st = parseState({ printers: [canon, brother], scan } as never);
  assert.equal(ippAddress(st.printers[0], '192.168.1.20', ''), 'http://192.168.1.20:631/ipp/print');
  assert.equal(ippAddress(st.printers[1], 'box.local', '80'), `http://box.local:631${st.printers[1].path}`);
  // the host server: IPP on the page's own port
  assert.equal(ippAddress(st.printers[0], 'localhost', '8631'), 'http://localhost:8631/ipp/print');
});

test('the host name follows the name', () => {
  const st = parseState({ printers: [canon], scan, device: { name: 'ESPAirPrint', name_max: 32, host: 'espairprint' } } as never);
  assert.equal(st.host, 'espairprint');
  assert.equal(parseState({ printers: [canon], scan } as never).host, '');
  // the same cases as tools/run_tests.sh checks on the server
  assert.equal(hostFor('ESPAirPrint'), 'espairprint');
  assert.equal(hostFor('  My Printers '), 'my-printers');
  assert.equal(hostFor('Büro (2. OG)'), 'b-ro-2-og');
  assert.equal(hostFor('Canon MG2500 (ESP32)'), 'canon-mg2500-esp32');
  assert.equal(hostFor('€€€'), '');
});

test('a page at the old host name moves with a rename', () => {
  const at = (hostname: string, port = '') => ({ protocol: 'http:', hostname, port, hash: '#/printer' });
  assert.equal(movedUrl(at('old.local'), 'old', 'new'), 'http://new.local/#/printer');
  assert.equal(movedUrl(at('OLD.local', '8631'), 'old', 'new'), 'http://new.local:8631/#/printer');
  // opened at the plain name (LLMNR / NetBIOS): it stays plain
  assert.equal(movedUrl(at('old'), 'Old', 'new'), 'http://new/#/printer');
  // opened another way, or nothing moved
  assert.equal(movedUrl(at('192.168.1.20'), 'old', 'new'), null);
  assert.equal(movedUrl(at('other.local'), 'old', 'new'), null);
  assert.equal(movedUrl(at('old.local'), 'old', 'old'), null);
  assert.equal(movedUrl(at('old.local'), '', 'new'), null);
});

test('queue names follow the model, not the number of printers', () => {
  const q = (path: string, model: string) => ({ path, model });
  assert.deepEqual(queueNames([], 'Office'), ['Office']);
  assert.deepEqual(queueNames([q('/ipp/print', 'Canon MG2500 series')], 'Office'), ['Office']);
  // one printer that is not the built-in model
  assert.deepEqual(queueNames([q('/ipp/brother-hl2140', 'Brother HL-2140')], 'Office'), ['Brother HL-2140 @ Office']);
  assert.deepEqual(
    queueNames([q('/ipp/print', 'Canon MG2500 series'), q('/ipp/brother-hl2140-2', 'Brother HL-2140')], 'Office'),
    ['Office', 'Brother HL-2140 @ Office 2'],
  );
});
