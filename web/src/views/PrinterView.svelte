<script lang="ts">
  import Printer from '@lucide/svelte/icons/printer';
  import Upload from '@lucide/svelte/icons/upload';
  import FolderOpen from '@lucide/svelte/icons/folder-open';
  import Lightbulb from '@lucide/svelte/icons/lightbulb';
  import CircleStop from '@lucide/svelte/icons/circle-stop';
  import CircleAlert from '@lucide/svelte/icons/circle-alert';
  import FileCheck from '@lucide/svelte/icons/file-check';
  import { device, scannerPrinter, selectPrinter, setDeviceName, visiblePrinters, type Job, type PrinterState, type Supply } from '../lib/device.svelte';
  import { hostFor, ippAddress, movedUrl, nameProblem, printable, queueNames } from '../lib/devicestate';
  import { DEFAULT_PATH, cancelJob, identifyPrinter, statusOk, statusText } from '../lib/ipp';
  import { addFile, formatSize, isSupported } from '../lib/files.svelte';
  import { openPrint, pickFiles, toast } from '../lib/ui.svelte';
  import { renderJob, sendJob } from '../lib/print';
  import { testPageSource } from '../lib/testpage';
  import { marginsFromHmm, sheetFromHmm } from '../lib/layout';

  // one section per printer; an empty second slot is not shown
  const shown = $derived(visiblePrinters());
  const many = $derived(shown.length > 1);
  let input: HTMLInputElement;

  // adding a printer on Windows: no page can install one, so the address to
  // type in, and a link that opens Windows' printer settings
  const windows = /Windows/.test(navigator.userAgent);
  const queues = $derived(shown.filter(printable));
  const address = (p: PrinterState) => ippAddress(p, location.hostname, location.port);

  // http:// has no clipboard API: select the address, and try the old command
  function copyAddress(e: Event) {
    const el = e.currentTarget as HTMLInputElement;
    el.select();
    try {
      if (document.execCommand('copy')) toast('Address copied', 'ok');
    } catch {
      /* selected: Ctrl+C does it */
    }
  }

  // the device's name: the field follows the device until it is edited
  let nameDraft = $state<string | null>(null);
  let saving = $state(false);
  const nameValue = $derived(nameDraft ?? device.name);
  const nameChanged = $derived(nameValue.trim() !== device.name);
  const nameError = $derived(nameChanged ? nameProblem(nameValue, device.nameMax) : '');
  // the address the device has, or will have with the name typed in
  const hostShown = $derived(device.host ? (nameChanged && hostFor(nameValue)) || device.host : '');

  // what the queues are (or will be) called: by model, not by how many there are
  const queueNamesShown = $derived(queueNames(shown, nameValue.trim()).map((n) => `"${n}"`).join(', '));

  // a page opened at the old host name moves to the new one. One move at a
  // time: a second rename before it happens retargets it, from the name the
  // page was opened at.
  let moveTimer: ReturnType<typeof setTimeout> | undefined;
  let moveFrom = '';
  function moveTo(before: string, after: string) {
    if (moveTimer !== undefined) clearTimeout(moveTimer);
    else moveFrom = before;
    moveTimer = undefined;
    const url = movedUrl(location, moveFrom, after);
    if (!url) return;
    // (the new name takes a moment to be announced)
    moveTimer = setTimeout(() => {
      moveTimer = undefined;
      location.assign(url);
    }, 4000);
  }

  async function saveName(e: Event) {
    e.preventDefault();
    if (!nameChanged || nameError || saving) return;
    saving = true;
    try {
      const before = device.host;
      const name = await setDeviceName(nameValue);
      nameDraft = null;
      if (device.host && device.host !== before) {
        toast(`Renamed to "${name}": this page is now at http://${device.host}.local/`, 'ok');
        moveTo(before, device.host);    // opened at the old name: it stops answering
      } else {
        toast(`Renamed to "${name}"`, 'ok');
      }
    } catch (err) {
      toast(`Cannot rename: ${(err as Error).message}`, 'error');
    } finally {
      saving = false;
    }
  }

  function activeJob(p: PrinterState): Job | undefined {
    return p.jobs.find((j) => j.id === p.active && (j.state === 'processing' || j.state === 'pending'));
  }

  function status(p: PrinterState): { text: string; tone: string } {
    if (!p.supported) return { text: 'Not supported', tone: 'warn' };
    if (!p.connected) return { text: 'Not connected', tone: 'warn' };
    if (p.reasons.some((r) => r.endsWith('-error'))) return { text: p.message, tone: 'err' };
    if (p.state === 'processing') return { text: 'Printing', tone: 'busy' };
    if (p.path === scannerPrinter()?.path && device.scan?.state === 'scanning') return { text: 'Scanning', tone: 'busy' };
    return { text: 'Ready', tone: 'ok' };
  }

  const REASONS: Record<string, string> = {
    'marker-supply-low-warning': 'Ink is running low',
    'marker-supply-empty-error': 'An ink cartridge is empty or missing',
    'media-empty-error': 'Out of paper: load paper in the rear tray',
    'media-jam-error': 'Paper jam',
    'cover-open-error': 'The cover is open',
    'offline-report': 'The printer is not connected',
  };

  function reasonText(r: string): string {
    return REASONS[r] || r.replace(/-(error|warning|report)$/, '').replace(/-/g, ' ');
  }

  function inkColor(s: Supply): string {
    const cs = s.color.match(/#[0-9a-f]{6}/gi) || ['#888'];
    return cs.length > 1 ? `linear-gradient(90deg, ${cs.join(', ')})` : cs[0];
  }

  const STATE: Record<Job['state'], [string, string]> = {
    pending: ['Waiting', 'busy'],
    held: ['Held', 'warn'],
    processing: ['Printing', 'busy'],
    completed: ['Done', 'ok'],
    canceled: ['Canceled', ''],
    aborted: ['Failed', 'err'],
  };

  // the device's clock is set over the network; without it, no time
  function ago(t: number): string {
    if (t < 1.6e9) return '';
    const s = Math.max(0, Date.now() / 1000 - t);
    if (s < 60) return 'just now';
    if (s < 3600) return `${Math.round(s / 60)} min ago`;
    if (s < 86400) return `${Math.round(s / 3600)} h ago`;
    return `${Math.round(s / 86400)} d ago`;
  }

  async function chooseFile(p: PrinterState) {
    const [f] = await pickFiles('Choose a file to print', false);
    if (f) {
      selectPrinter(p.path);
      openPrint(f);
    }
  }

  // the upload input is shared: remember which printer asked
  let target = '';
  function chooseUpload(p: PrinterState) {
    target = p.path;
    input.click();
  }

  async function upload(e: Event) {
    const list = (e.target as HTMLInputElement).files;
    const file = list?.[0];
    (e.target as HTMLInputElement).value = '';
    if (!file) return;
    if (!isSupported(file.type, file.name)) return toast('Choose a PDF or an image', 'error');
    const dest = target; // another printer's upload may start while this one is stored
    try {
      const f = await addFile({ name: file.name, blob: file, source: 'upload' });
      selectPrinter(dest);
      openPrint(f);
    } catch (err) {
      toast(`Cannot open ${file.name}: ${(err as Error).message}`, 'error');
    }
  }

  let testing = $state(false);

  // a page drawn in the browser, printed like any document
  async function testPage(p: PrinterState) {
    testing = true;
    try {
      const paper = sheetFromHmm(p.papers[0]);
      const dpi = p.resolutions[p.resolutions.length - 1];
      const info = [
        `Printer: ${p?.name || ''}`,
        `Model: ${p?.model || ''}`,
        `Printed from ${location.host} on ${new Date().toLocaleString()}`,
        `${paper.name}, ${dpi} dpi, gray. The frame is 5 mm inside the sheet.`,
      ];
      const signal = new AbortController().signal;
      const doc = await renderJob(
        testPageSource(paper, info),
        { paper, fit: 'actual', orientation: 'portrait', pages: [0], copies: 1, gray: true, dpi, margins: marginsFromHmm(p.margins) },
        () => {},
        signal,
      );
      await sendJob(doc, 'Test page', p.path, () => {}, signal);
      toast('Test page printed', 'ok');
    } catch (e) {
      toast(`Test page failed: ${(e as Error).message}`, 'error');
    } finally {
      testing = false;
    }
  }

  async function identify(p: PrinterState | undefined) {
    try {
      await identifyPrinter(p?.path || DEFAULT_PATH);
      toast('The light on the printer box flashes blue', 'ok');
    } catch (e) {
      toast(`Failed: ${(e as Error).message}`, 'error');
    }
  }

  async function cancel(p: PrinterState, id: number) {
    try {
      const r = await cancelJob(id, p.path);
      if (!statusOk(r.status)) throw new Error(statusText(r));
      toast('Canceling: the sheet is finished and ejected');
    } catch (e) {
      toast(`Cannot cancel: ${(e as Error).message}`, 'error');
    }
  }
</script>

<div class="grid">
  {#if !shown.length}
    <section class="card hero">
      <div class="art"><Printer size={40} strokeWidth={1.5} /></div>
      <div class="grow">
        <div class="row wrap">
          <h1 class="ellipsis">Printer</h1>
          <span class="pill {device.loaded ? 'err' : ''}"><span class="dot"></span>{device.loaded ? 'Unavailable' : 'Connecting…'}</span>
        </div>
        <div class="actions row wrap">
          <button class="btn ghost" onclick={() => identify(undefined)} disabled={!device.online}><Lightbulb size={17} /> Identify</button>
        </div>
      </div>
    </section>
  {/if}

  {#each shown as p (p.id)}
    {@const st = status(p)}
    {@const active = activeJob(p)}
    <section class="card hero" class:second={many && p !== shown[0]}>
      <div class="art"><Printer size={40} strokeWidth={1.5} /></div>
      <div class="grow">
        <div class="row wrap">
          <h1 class="ellipsis">{p.supported ? p.name || 'Printer' : p.device || 'Printer'}</h1>
          <span class="pill {st.tone}"><span class="dot"></span>{st.text}</span>
        </div>
        {#if !p.supported}
          <p class="muted">{p.device || 'This printer'}: not supported. Nothing can be printed on it.</p>
          {#if p === shown[0]}
            <div class="actions row wrap">
              <button class="btn ghost" onclick={() => identify(p)} disabled={!device.online}><Lightbulb size={17} /> Identify</button>
            </div>
          {/if}
        {:else}
          <p class="muted">
            {p.model}{p.color ? '' : ' · black and white'}{p.connected && p.message && p.message !== st.text ? ` · ${p.message}` : ''}
          </p>
          <div class="actions row wrap">
            <button class="btn primary" onclick={() => chooseUpload(p)} disabled={!p.connected || !p.present}>
              <Upload size={17} /> Upload &amp; print
            </button>
            <button class="btn" onclick={() => chooseFile(p)} disabled={!p.connected || !p.present}>
              <FolderOpen size={17} /> Print from Files
            </button>
            <button class="btn" onclick={() => testPage(p)} disabled={!p.connected || !p.present || testing}>
              <FileCheck size={17} /> Print test page
            </button>
            {#if p === shown[0]}
              <button class="btn ghost" onclick={() => identify(p)} disabled={!device.online}><Lightbulb size={17} /> Identify</button>
            {/if}
          </div>
        {/if}
      </div>
    </section>

    {#if p.supported && p.reasons.length}
      <section class="card card-pad alerts">
        {#each p.reasons as r}
          <div class="row">
            <CircleAlert size={18} class={r.endsWith('-error') ? 'err' : 'warn'} />
            <span>{reasonText(r)}</span>
          </div>
        {/each}
      </section>
    {/if}

    {#if active}
      <section class="card card-pad job">
        <div class="row">
          <div class="grow">
            <h2 class="ellipsis">{active.name}</h2>
            <p class="muted small">
              {active.state === 'pending' ? 'Waiting for the document' : `Page ${active.pages + 1}`} · {formatSize(active.bytes)}
              received{active.user ? ` · from ${active.user}` : ''}
            </p>
          </div>
          <button class="btn danger" onclick={() => cancel(p, active.id)}><CircleStop size={17} /> Cancel</button>
        </div>
        <div class="bar indeterminate"><div></div></div>
      </section>
    {/if}

    {#if p.supported}
      <section class="card card-pad">
        <h2>{p.color ? 'Ink' : 'Toner'}</h2>
        {#if p.supplies.length}
          <div class="inks">
            {#each p.supplies as s}
              <div class="ink">
                <div class="row"><span class="grow">{s.name}</span><b>{s.level >= 0 ? s.level + '%' : 'unknown'}</b></div>
                <div class="bar">
                  <div style:width={(s.level >= 0 ? s.level : 0) + '%'} style:background={inkColor(s)}></div>
                </div>
              </div>
            {/each}
          </div>
          <p class="muted small">Refilled cartridges report "unknown".</p>
        {:else}
          <p class="muted">
            {p.connected ? `The printer has not reported its ${p.color ? 'ink' : 'toner'} yet.` : 'No printer connected.'}
          </p>
        {/if}
      </section>

      <section class="card card-pad">
        <h2>Recent jobs</h2>
        {#if p.jobs.length}
          <ul class="jobs">
            {#each p.jobs as j (j.id)}
              {@const [label, tone] = STATE[j.state] || [j.state, '']}
              <li class="row">
                <div class="grow">
                  <div class="ellipsis">{j.name}</div>
                  <div class="muted small">
                    {[`${j.pages} page${j.pages === 1 ? '' : 's'}`, ago(j.time), j.user].filter(Boolean).join(' · ')}
                  </div>
                </div>
                <span class="pill {tone}">{label}</span>
              </li>
            {/each}
          </ul>
        {:else}
          <p class="muted">No jobs since the printer box started.</p>
        {/if}
      </section>
    {/if}
  {/each}

  <input bind:this={input} type="file" accept="application/pdf,image/*" hidden onchange={upload} />

  {#if device.name}
    <section class="card card-pad tips">
      <h2>Name</h2>
      <form class="row wrap" onsubmit={saveName}>
        <input
          class="input grow"
          type="text"
          aria-label="Name"
          autocomplete="off"
          maxlength={device.nameMax}
          value={nameValue}
          oninput={(e) => (nameDraft = e.currentTarget.value)}
        />
        <button class="btn primary" type="submit" disabled={!nameChanged || !!nameError || saving || !device.online}>
          {saving ? 'Saving…' : 'Save'}
        </button>
      </form>
      <p class="muted small name-note">
        {#if nameError}
          {nameError}
        {:else}
          The name phones and computers show for the printers: {queueNamesShown}.
          {#if hostShown}This page{nameChanged ? ' will be' : ' is'} at <b>http://{hostShown}.local/</b>.{/if}
          After a change, a device that saved a printer has to add it again.
        {/if}
      </p>
    </section>
  {/if}

  {#if queues.length}
    <section class="card card-pad tips">
      <h2>Add to Windows</h2>
      <p class="muted small">
        Windows needs no driver from the printer's maker: it prints with its own "Microsoft IPP Class Driver". In
        Settings → Bluetooth &amp; devices → Printers &amp; scanners choose Add device and pick the printer by its name
        below. If it is not listed: Add manually → "Select a shared printer by name", and paste its address.
      </p>
      <ul class="queues">
        {#each queues as p (p.id)}
          <li>
            <div class="ellipsis">{p.name || p.model}</div>
            <input class="input" type="text" readonly aria-label="Address of {p.name || p.model}" value={address(p)} onclick={copyAddress} />
          </li>
        {/each}
      </ul>
      {#if windows}
        <a class="btn" href="ms-settings:printers">Open Windows printer settings</a>
      {/if}
    </section>
  {/if}

  <section class="card card-pad tips">
    <h2>Other ways to print</h2>
    <p class="muted small">
      iPhone, iPad and Mac: AirPrint (Share → Print). Android: the default print service. The button on the printer
      box scans a page into Files; press it twice for a test page, hold it to cancel.
    </p>
  </section>
</div>

<style>
  .grid {
    display: grid;
    grid-template-columns: 1fr 1fr;
    gap: 18px;
  }
  .hero,
  .alerts,
  .job {
    grid-column: 1 / -1;
  }
  .hero.second {
    margin-top: 14px;
  }
  .hero {
    display: flex;
    gap: 22px;
    padding: 24px;
    align-items: center;
  }
  .art {
    display: grid;
    place-items: center;
    width: 92px;
    height: 92px;
    border-radius: 24px;
    background: var(--accent-soft);
    color: var(--accent);
    flex: none;
  }
  .actions {
    margin-top: 16px;
  }
  h2 {
    margin-bottom: 12px;
  }
  .alerts {
    display: grid;
    gap: 6px;
  }
  .alerts :global(.warn) {
    color: var(--warn);
  }
  .alerts :global(.err) {
    color: var(--err);
  }
  .job h2 {
    margin: 0;
  }
  .job .bar {
    margin-top: 12px;
  }
  .indeterminate > div {
    width: 35%;
    animation: slide 1.4s ease-in-out infinite;
  }
  @keyframes slide {
    from {
      transform: translateX(-100%);
    }
    to {
      transform: translateX(300%);
    }
  }
  .inks {
    display: grid;
    gap: 14px;
    margin-bottom: 12px;
  }
  .ink .bar {
    height: 10px;
    margin-top: 6px;
    border-radius: 5px;
  }
  .ink .bar > div {
    border-radius: 5px;
  }
  .jobs {
    list-style: none;
    margin: 0;
    padding: 0;
    display: grid;
  }
  .jobs li {
    padding: 9px 0;
    border-top: 1px solid var(--border);
  }
  .jobs li:first-child {
    border-top: 0;
    padding-top: 0;
  }
  .tips {
    grid-column: 1 / -1;
  }
  .tips h2 {
    margin-bottom: 6px;
  }
  .name-note {
    margin-top: 8px;
  }
  .queues {
    list-style: none;
    margin: 12px 0;
    padding: 0;
    display: grid;
    gap: 10px;
  }
  .queues .input {
    width: 100%;
    margin-top: 4px;
    font-family: ui-monospace, monospace;
    font-size: 13px;
  }
  @media (max-width: 900px) {
    .grid {
      grid-template-columns: 1fr;
    }
    .hero {
      flex-direction: column;
      align-items: flex-start;
      gap: 14px;
      padding: 18px;
    }
    .art {
      width: 60px;
      height: 60px;
      border-radius: 16px;
    }
  }
</style>
