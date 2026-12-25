<script lang="ts">
  import { onMount } from 'svelte';
  import { device } from '../lib/device.svelte';
  import { dav } from '../lib/webdav.svelte';
  import { toast } from '../lib/ui.svelte';

  let url = $state('');
  let user = $state('');
  let password = $state('');
  let folder = $state('');
  let auto = $state(false);
  let saved = $state('');
  let pending = $state(true);
  let locked = $state(true);
  let error = $state('');
  const identity = $derived(`${url}\n${user}`);
  const last = $derived(device.dav?.last);

  function load() {
    pending = true;
    error = '';
    dav().then(text => {
      const [u, login, path, flag, managed] = text.split('\n');
      locked = managed === '1';
      url = u;
      user = login;
      folder = path;
      auto = flag === '1';
      saved = u ? `${u}\n${login}` : '';
    }).catch(e => error = e.message).finally(() => pending = false);
  }
  onMount(load);

  async function save(clear = false) {
    if (locked || pending) return;
    pending = true;
    error = '';
    try {
      await dav('', clear ? 'clear' : [url, user, password, folder, Number(auto)].join('\n'));
      password = '';
      if (clear) {
        url = user = folder = saved = '';
        auto = false;
      } else saved = identity;
      toast(clear ? 'WebDAV disconnected' : 'WebDAV settings saved', 'ok');
    } catch (e) {
      error = (e as Error).message;
    } finally {
      pending = false;
    }
  }
</script>

<h1>Settings</h1>
<form class="card" onsubmit={e => { e.preventDefault(); void save(); }}>
  <h2>WebDAV uploads</h2>
  {#if locked && !pending && !error}
    <p class="small">Environment variables control these settings. {saved ? 'Edit the .env file. Then build the firmware again.' : 'Correct the WebDAV settings in the .env file. Then build the firmware again.'}</p>
  {:else if !locked}
    <p class="small muted">Use only a trusted network. HTTP does not encrypt your password. Copy the WebDAV URL from Nextcloud Files. Use an app password.</p>
  {/if}
  <fieldset disabled={pending || locked}>
    <label>WebDAV URL<input type="url" required bind:value={url} placeholder="https://cloud.example.com/remote.php/dav/files/alex/" /></label>
    <label>Username<input required bind:value={user} autocomplete="off" /></label>
    <label>App password<input type="password" autocomplete="new-password" bind:value={password}
      required={saved !== identity} placeholder={locked && saved ? 'Configured in environment' : saved === identity ? 'Leave empty to keep the password' : ''} /></label>
    <label>Upload folder<input bind:value={folder} placeholder="Scans" /></label>
    <p class="small muted">Enter the name of an existing folder. For the WebDAV root, leave this field empty.</p>
    <label class="row"><input type="checkbox" bind:checked={auto} /> Automatic WebDAV upload</label>
    <p class="small muted">For scans at 600 dpi, keep this page open until the upload stops.</p>
    <div class="row">
      <button class="btn primary" type="submit">Save</button>
      {#if saved}<button class="btn danger" type="button" onclick={() => save(true)}>Remove credentials</button>{/if}
    </div>
  </fieldset>
  {#if error}<p class="err">{error}</p>{/if}
  {#if error && locked && !pending}<button class="btn" type="button" onclick={load}>Try again</button>{/if}
  {#if device.dav?.busy}Upload in progress
  {:else if last}<p>Last upload · {last < 0 ? 'no connection' : last === 412 ? 'file already exists' : `HTTP ${last}`}</p>{/if}
</form>

<style>
  form, fieldset, label:not(.row) { display: grid; gap: 12px; min-width: 0; }
  form { max-width: 560px; padding: 20px; margin-top: 16px; }
  fieldset { border: 0; padding: 0; margin: 0; }
  fieldset:disabled { opacity: 0.6; }
  label:not(.row) { gap: 5px; }
  input:not([type=checkbox]) { min-width: 0; padding: 10px; font: inherit; color: inherit;
    background: transparent; border: 1px solid currentColor; border-radius: 8px; }
</style>
