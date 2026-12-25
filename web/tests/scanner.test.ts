import { test } from 'node:test';
import assert from 'node:assert/strict';
import { noScannerMessage } from '../src/lib/scanner.ts';

test('no printer attached: check the printer', () => {
  assert.equal(noScannerMessage(false, 'Canon MG2500 series'), 'No scanner connection. Make sure that the printer is on and the USB cable is connected.');
  assert.equal(noScannerMessage(undefined), 'No scanner connection. Make sure that the printer is on and the USB cable is connected.');
});

test('a printer attached whose scanner is not supported: say so', () => {
  const m = noScannerMessage(true, 'Canon P200 series');
  assert.equal(m, "No scanner support for Canon P200 series. You can still print.");
  assert.ok(!m.includes('on and connected'));
});
