import { chromium } from 'playwright-core';
import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { EventEmitter, once } from 'node:events';
import { readFileSync } from 'node:fs';
import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';

const base = process.env.BASE;
const received = [];
const events = new EventEmitter();
const server = createServer(async (req, res) => {
  const chunks = [];
  for await (const chunk of req) chunks.push(chunk);
  received.push({ url: req.url, headers: req.headers, method: req.method, data: Buffer.concat(chunks) });
  if (req.url.endsWith('/hold.jpg')) {
    events.emit('held');
    await once(events, 'release', { signal: AbortSignal.timeout(30000) });
  }
  res.writeHead(received.length === 4 ? 412 : 201).end();
  events.emit('uploaded');
});
server.listen(0, '127.0.0.1');
await once(server, 'listening');
const url = `http://127.0.0.1:${server.address().port}/dav/alex/`;
const browser = await chromium.launch({ channel: 'chrome', headless: true });
async function checkLocked(valid) {
  const port = 18656;
  const host = spawn('../host/airprint_host', [String(port)], {
    cwd: new URL('../', import.meta.url),
    timeout: 30000,
    env: { ...process.env, WEBDAV_URL: url, WEBDAV_USERNAME: 'alex', WEBDAV_PASSWORD: valid ? 'fixture' : '',
      WEBDAV_FOLDER: 'Inbox', WEBDAV_AUTO_UPLOAD: '1' },
  });
  try {
    const lines = createInterface({ input: host.stderr });
    for await (const line of lines) {
      assert.ok(!line.includes('cannot listen'), line);
      if (line.includes(`server listening on port ${port}`)) break;
    }
    assert.equal(host.exitCode, null);
    const root = `http://127.0.0.1:${port}`;
    const api = `${root}/api/webdav`;
    const headers = { 'X-WebDAV': '1' };
    assert.equal(await (await fetch(api, { headers })).text(), valid ? `${url}\nalex\nInbox\n1\n1` : '\n\n\n0\n1');
    for (const body of ['clear', `${url}\nalex\nother\nNew\n0`])
      assert.equal((await fetch(api, { method: 'POST', headers, body })).status, 403);
    const page = await browser.newPage();
    await page.goto(`${root}/#/settings`);
    await page.getByText(/Managed by environment/).waitFor({ timeout: 5000 });
    assert.equal(await page.getByLabel('App password').inputValue(), '');
    assert.equal(await page.locator('fieldset :enabled').count(), 0);
    assert.equal(await page.getByRole('checkbox').isChecked(), valid);
    await page.close();
    if (valid) {
      const body = Buffer.from('\x05a.jpgtest');
      assert.equal((await fetch(`${api}/upload`, { method: 'POST', headers, body })).status, 200);
      assert.equal(received.at(-1).url, '/dav/alex/Inbox/a.jpg');
    }
  } finally {
    if (host.exitCode === null && !host.signalCode) {
      const exit = once(host, 'exit');
      host.kill();
      await exit;
    }
  }
}
try {
  const page = await browser.newPage();
  page.setDefaultTimeout(10000);
  await page.goto(base);
  await page.click('a[href="#/settings"]');
  await page.getByLabel('WebDAV URL').fill(url);
  await page.getByLabel('Username').fill('alex');
  await page.getByLabel('App password').fill('fixture');
  await page.getByLabel('Upload folder').fill('My scans/2026');
  await page.getByRole('checkbox').check();
  await page.getByRole('button', { name: 'Save' }).click();
  await page.getByText('WebDAV settings saved').waitFor();
  const api = `${base}/api/webdav`;
  const headers = { 'X-WebDAV': '1' };
  assert.equal((await fetch(api)).status, 400);
  assert.equal(await (await fetch(api, { headers })).text(), `${url}\nalex\nMy scans/2026\n1\n0`);
  assert.equal((await fetch(api, { method: 'POST', headers, body: `${url}other\nalex\n\nfolder\n1` })).status, 400);
  await page.click('a[href="#/files"]');
  const jpeg = readFileSync(new URL('../../host/out/e2e/color.jpg', import.meta.url));
  const names = ['a #1.jpg', 'b%.jpg'];
  await page.locator('input[type=file][multiple]').setInputFiles(
    names.map(name => ({ name, buffer: jpeg, mimeType: 'image/jpeg' })));
  await page.getByText(names[1], { exact: true }).waitFor();
  await page.getByRole('button', { name: 'Select', exact: true }).click();
  for (const name of names) await page.getByRole('button', { name: `Select ${name}`, exact: true }).click();
  await page.getByRole('button', { name: 'Upload to WebDAV', exact: true }).click();
  await page.getByText('Uploaded 2 to WebDAV').waitFor();
  assert.deepEqual(received.map(r => r.url), names.map(n => `/dav/alex/My%20scans/2026/${encodeURIComponent(n)}`));
  for (const r of received) assert.deepEqual(r.data, jpeg);
  await page.close();
  const pid = Number(process.env.SERVER_PID);
  assert.ok(pid > 1);
  const uploaded = once(events, 'uploaded', { signal: AbortSignal.timeout(10000) });
  process.kill(pid, 'SIGUSR1');
  await uploaded;
  const scan = await fetch(`${base}/scan/last.jpg`);
  assert.deepEqual(received[2].data, Buffer.from(await scan.arrayBuffer()));
  assert.equal(received[2].url, `/dav/alex/My%20scans/2026/scan-${scan.headers.get('x-scan-id')}.jpg`);
  const body = Buffer.concat([Buffer.of(5), Buffer.from('a.jpg'), jpeg]);
  const duplicate = await fetch(`${api}/upload`, { method: 'POST', headers, body });
  assert.equal(duplicate.status, 502);
  assert.match(await duplicate.text(), /already exists/);
  const scanner = await browser.newPage();
  await scanner.goto(`${base}/#/scanner`);
  await scanner.getByRole('button', { name: 'ID card' }).click();
  await scanner.getByRole('button', { name: '600 dpi' }).click();
  const held = once(events, 'held', { signal: AbortSignal.timeout(5000) });
  const manual = fetch(`${api}/upload`, { method: 'POST', headers,
    body: Buffer.concat([Buffer.of(8), Buffer.from('hold.jpg'), jpeg]) });
  await held;
  const settings = await browser.newPage();
  await settings.goto(`${base}/#/settings`);
  const retry = settings.getByRole('button', { name: 'Retry' });
  await retry.waitFor({ timeout: 5000 });
  assert.equal(await settings.locator('fieldset :enabled').count(), 0);
  const busy = scanner.waitForResponse(r => r.url() === api && r.status() === 409, { timeout: 25000 });
  const stream = scanner.waitForResponse(r => r.url().includes('/scan/stream.jpg'));
  await scanner.route(`${api}/scan`, async route => {
    await scanner.getByRole('button', { name: 'Uploading 1/1' }).waitFor({ timeout: 5000 });
    await route.continue();
  }, { times: 1 });
  await scanner.getByRole('button', { name: 'Scan', exact: true }).click();
  await busy;
  await scanner.getByRole('button', { name: 'Waiting for WebDAV' }).waitFor({ timeout: 5000 });
  events.emit('release');
  assert.equal((await manual).status, 200);
  await scanner.getByText('Uploaded 1 to WebDAV').waitFor({ timeout: 25000 });
  assert.equal(received.length, 6);
  assert.deepEqual(received[5].data, await (await stream).body());
  await retry.click();
  await settings.getByRole('button', { name: 'Remove credentials' }).waitFor({ timeout: 5000 });
  assert.equal(await settings.getByLabel('Username').inputValue(), 'alex');
  await settings.close();
  const oldId = scan.headers.get('x-scan-id');
  assert.deepEqual(await (await fetch(`${base}/scan/status?id=${oldId}`)).json(), { id: oldId, state: 'done' });
  assert.equal((await fetch(`${base}/scan/status?id=unknown`)).status, 404);
  const recent = scanner.locator('.recent .thumb');
  const start = scanner.getByRole('button', { name: 'Scan', exact: true });
  for (const state of ['timeout', 'canceled', 'failed', 'unavailable']) {
    const saved = await recent.count();
    const id = `fixture-${state}`;
    await scanner.route('**/scan/stream.jpg*', route => route.fulfill({
      contentType: 'image/jpeg', headers: { 'X-Scan-Id': id }, body: jpeg,
    }), { times: 1 });
    const status = `${base}/scan/status?id=${id}`;
    await scanner.route(status, route => {
      if (state === 'timeout') return;
      return route.fulfill(state === 'unavailable' ? { status: 404 } : { json: { id, state } });
    }, { times: 1 });
    const checked = scanner.waitForRequest(status, { timeout: 5000 });
    await start.click();
    await checked;
    await start.waitFor({ timeout: 5000 });
    assert.equal(await recent.count(), saved + Number(state === 'unavailable' || state === 'timeout'));
    if (state === 'timeout') {
      await scanner.getByText(/WebDAV upload skipped/).waitFor({ timeout: 2000 });
      assert.equal((await fetch(api, { method: 'POST', headers, body: `${url}\nalex\n\nMy scans/2026\n0` })).status, 200);
      assert.equal((await fetch(`${api}/scan`, { method: 'POST', headers, body })).status, 403);
    }
  }
  assert.equal(received.length, 6);
  for (const r of received) {
    assert.equal(r.method, 'PUT');
    assert.equal(r.headers.authorization, `Basic ${Buffer.from('alex:fixture').toString('base64')}`);
    assert.equal(r.headers['if-none-match'], '*');
  }
  await checkLocked(true);
  await checkLocked(false);
  console.log('WebDAV: settings, multi-select, button and streamed scans, duplicates and environment locks passed');
} finally {
  await browser.close();
  server.close();
}
