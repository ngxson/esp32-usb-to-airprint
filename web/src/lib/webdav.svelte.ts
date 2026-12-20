import { toast } from './ui.svelte';
import type { StoredFile } from './files.svelte';

export async function dav(path = '', body?: BodyInit) {
  const res = await fetch('/api/webdav' + path, {
    method: body === undefined ? 'GET' : 'POST',
    headers: { 'X-WebDAV': '1' },
    cache: 'no-store',
    body,
  });
  const text = await res.text();
  if (!res.ok) throw new Error(text || `HTTP ${res.status}`);
  return text;
}

export const batch = $state({ progress: '' });

export async function upload(files: StoredFile[]) {
  if (batch.progress) {
    toast('WebDAV busy. Try again from Files.', 'error');
    return;
  }
  let done = 0;
  try {
    for (const file of files) {
      batch.progress = `Uploading ${done + 1}/${files.length}`;
      const name = new TextEncoder().encode(file.name);
      if (!name.length || name.length > 255) throw new Error('Use a filename of 1–255 bytes.');
      await dav('/upload', new Blob([new Uint8Array([name.length]), name, file.blob]));
      done++;
    }
    toast(`Uploaded ${done} to WebDAV`, 'ok');
  } catch (e) {
    toast(`${done}/${files.length} uploaded. ${files[done].name}: ${(e as Error).message}`, 'error');
  } finally {
    batch.progress = '';
  }
}
