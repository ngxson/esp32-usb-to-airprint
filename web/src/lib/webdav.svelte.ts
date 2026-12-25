import { toast } from './ui.svelte';
import type { StoredFile } from './files.svelte';

class Busy extends Error {}

export async function dav(path = '', body?: BodyInit) {
  const res = await fetch('/api/webdav' + path, {
    method: body === undefined ? 'GET' : 'POST',
    headers: { 'X-WebDAV': '1' },
    cache: 'no-store',
    body,
  });
  const text = await res.text();
  if (res.status === 409 && text === 'WebDAV busy') throw new Busy(text);
  if (!res.ok) throw new Error(text || `HTTP ${res.status}`);
  return text;
}

export const batch = $state({ progress: '' });

let queue = Promise.resolve();

export function upload(files: StoredFile[], automatic = false) {
  queue = queue.then(() => send(files, automatic));
  return queue;
}

async function sendScan(body: Blob, progress: string) {
  const deadline = Date.now() + 30 * 60 * 1000;
  for (;;) {
    try {
      await dav();
      batch.progress = progress;
      await dav('/scan', body);
      return;
    } catch (e) {
      if (!(e instanceof Busy) || Date.now() >= deadline) throw e;
      batch.progress = 'WebDAV busy';
      await new Promise(resolve => setTimeout(resolve, 2000));
    }
  }
}

async function send(files: StoredFile[], automatic: boolean) {
  let done = 0;
  try {
    for (const file of files) {
      batch.progress = `Upload · ${done + 1} of ${files.length}`;
      const name = new TextEncoder().encode(file.name);
      if (!name.length || name.length > 255) throw new Error('Use 1 to 255 bytes for the file name.');
      const body = new Blob([new Uint8Array([name.length]), name, file.blob]);
      if (automatic) await sendScan(body, batch.progress);
      else await dav('/upload', body);
      done++;
    }
    toast(`Files sent to WebDAV · ${done}`, 'ok');
  } catch (e) {
    toast(`Files sent · ${done} of ${files.length}. ${files[done].name}: ${(e as Error).message}`, 'error');
  } finally {
    batch.progress = '';
  }
}
