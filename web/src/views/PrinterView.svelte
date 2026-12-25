<script lang="ts">
  import BoardPanel from '../components/BoardPanel.svelte';
  let boardDpi = $state(0);
  function updateDefault(value:number){
    boardDpi=value;
    try { localStorage.setItem('et-default',String(value)); } catch {}
  }
  import Printer from '@lucide/svelte/icons/printer';
  import Upload from '@lucide/svelte/icons/upload';
  import FolderOpen from '@lucide/svelte/icons/folder-open';
  import Lightbulb from '@lucide/svelte/icons/lightbulb';
  import CircleStop from '@lucide/svelte/icons/circle-stop';
  import CircleAlert from '@lucide/svelte/icons/circle-alert';
  import FileCheck from '@lucide/svelte/icons/file-check';
  import { device, scannerPrinter, selectPrinter, visiblePrinters, type Job, type PrinterState, type Supply } from '../lib/device.svelte';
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

  function activeJob(p: PrinterState): Job | undefined {
    return p.jobs.find((j) => j.id === p.active && (j.state === 'processing' || j.state === 'pending'));
  }

  function status(p: PrinterState): { text: string; tone: string } {
    if (!p.supported) return { text: 'Not supported', tone: 'warn' };
    if (!p.connected) return { text: 'Not connected', tone: 'warn' };
    if (p.reasons.some((r) => r.endsWith('-error'))) return { text: p.message, tone: 'err' };
    if (p.state === 'processing') return { text: 'Print in progress', tone: 'busy' };
    if (p.path === scannerPrinter()?.path && device.scan?.state === 'scanning') return { text: 'Scan in progress', tone: 'busy' };
    return { text: 'Ready', tone: 'ok' };
  }

  const REASONS: Record<string, string> = {
    'marker-supply-low-warning': 'Low ink level',
    'marker-supply-empty-error': 'The printer reports an ink supply error.',
    'media-empty-error': 'No paper. Put paper in the rear tray.',
    'media-jam-error': 'Paper jam',
    'cover-open-error': 'The cover is open',
    'offline-report': 'The printer is not connected',
  };

  function reasonText(r: string): string {
    return REASONS[r] || r.replace(/-(error|warning|report)$/, '').replace(/-/g, ' ');
  }

  const jobErrors: Record<string,string> = {
    'aborted-by-system': 'The server stopped the job. See the diagnostic log.',
    'printer-stopped': 'The printer stopped. Make sure that the printer is ready.',
    'document-format-error': 'The server cannot read the document. Try a PDF.',
    'document-unprintable-error': 'The server cannot print this page. Select Letter or A4.'
  };

  function inkColor(s: Supply): string {
    const cs = s.color.match(/#[0-9a-f]{6}/gi) || ['#888'];
    return cs.length > 1 ? `linear-gradient(90deg, ${cs.join(', ')})` : cs[0];
  }

  const STATE: Record<Job['state'], [string, string]> = {
    pending: ['In queue', 'busy'],
    held: ['Held', 'warn'],
    processing: ['Print in progress', 'busy'],
    completed: ['Sent', 'ok'],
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
    const [f] = await pickFiles('Select a file to print', false);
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
    if (!isSupported(file.type, file.name)) return toast('Select a PDF or an image.', 'error');
    const dest = target; // another printer's upload may start while this one is stored
    try {
      const f = await addFile({ name: file.name, blob: file, source: 'upload' });
      selectPrinter(dest);
      openPrint(f);
    } catch (err) {
      toast(`Cannot open ${file.name}. ${(err as Error).message}`, 'error');
    }
  }

  let testing = $state(false);

  // a page drawn in the browser, printed like any document
  async function testPage(p: PrinterState) {
    testing = true;
    try {
      const paper = sheetFromHmm(p.papers[0]);
      const dpi = boardDpi || p.resolutions[p.resolutions.length - 1];
      const info = [
        `Printer: ${p?.name || ''}`,
        `Model: ${p?.model || ''}`,
        `Print request from ${location.host} on ${new Date().toLocaleString()}`,
        `${paper.name}, ${dpi} dpi, grayscale. The frame is 5 mm from each edge.`,
      ];
      const signal = new AbortController().signal;
      const doc = await renderJob(
        testPageSource(paper, info),
        { paper, fit: 'actual', orientation: 'portrait', pages: [0], copies: 1, gray: true, dpi, margins: marginsFromHmm(p.margins) },
        () => {},
        signal,
      );
      await sendJob(doc, 'Test page', p.path, () => {}, signal);
      toast('The server sent the test page to the printer.', 'ok');
    } catch (e) {
      toast(`Test page error. ${(e as Error).message}`, 'error');
    } finally {
      testing = false;
    }
  }

  async function identify(p: PrinterState | undefined) {
    try {
      await identifyPrinter(p?.path || DEFAULT_PATH);
      toast('Identification request sent. See the serial console.', 'ok');
    } catch (e) {
      toast(`Identification error. ${(e as Error).message}`, 'error');
    }
  }

  async function cancel(p: PrinterState, id: number) {
    try {
      const r = await cancelJob(id, p.path);
      if (!statusOk(r.status)) throw new Error(statusText(r));
      toast('Cancel request sent. The printer can still eject the current sheet.');
    } catch (e) {
      toast(`Cannot cancel the job. ${(e as Error).message}`, 'error');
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
          <span class="pill {device.loaded ? 'err' : ''}"><span class="dot"></span>{device.loaded ? 'Unavailable' : 'Connection in progress'}</span>
        </div>
        <div class="actions row wrap">
          <button class="btn ghost" onclick={() => identify(undefined)} disabled={!device.online}><Lightbulb size={17} /> Identify server</button>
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
          <p class="muted">{p.device || 'This printer'} · This server does not support this printer.</p>
          {#if p === shown[0]}
            <div class="actions row wrap">
              <button class="btn ghost" onclick={() => identify(p)} disabled={!device.online}><Lightbulb size={17} /> Identify server</button>
            </div>
          {/if}
        {:else}
          <p class="muted">
            {p.model}{p.color ? '' : ' · grayscale'}{p.connected && p.message && p.message !== st.text ? ` · ${p.message}` : ''}
          </p>
          <div class="actions row wrap">
            <button class="btn primary" onclick={() => chooseUpload(p)} disabled={!p.connected || !p.present}>
              <Upload size={17} /> Print a file
            </button>
            <button class="btn" onclick={() => chooseFile(p)} disabled={!p.connected || !p.present}>
              <FolderOpen size={17} /> Print from Files
            </button>
            <button class="btn" onclick={() => testPage(p)} disabled={!p.connected || !p.present || testing}>
              <FileCheck size={17} /> Print test page
            </button>
            {#if p === shown[0]}
              <button class="btn ghost" onclick={() => identify(p)} disabled={!device.online}><Lightbulb size={17} /> Identify server</button>
            {/if}
          </div>
        {/if}
      </div>
    </section>

    {#if p === shown[0] && p.model.toLowerCase().includes('et-2400')}
      <BoardPanel onDpi={updateDefault}/>
    {/if}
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
              {active.state === 'pending' ? 'Document pending' : `Page ${active.pages + 1}`} · {formatSize(active.bytes)}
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
          <p class="muted small">Some printers cannot report the ink level after a refill.</p>
        {:else}
          <p class="muted">
            {p.connected ? `The printer does not show ${p.color ? 'ink' : 'toner'} levels.` : 'No printer connected.'}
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
                {#if j.state==='aborted'}<span class="small err">{jobErrors[j.reason] || 'See the diagnostic log for this job.'}</span>{/if}
                <span class="pill {tone}">{label}</span>
              </li>
            {/each}
          </ul>
        {:else}
          <p class="muted">No print jobs since the last server start.</p>
        {/if}
      </section>
    {/if}
  {/each}

  <input bind:this={input} type="file" accept="application/pdf,image/*" hidden onchange={upload} />

  <section class="card card-pad tips">
    <h2>Other ways to print</h2>
    <p class="muted small">
      On an iPhone or iPad, select Share, then Print. On a Mac, select File, then Print. On Android, use the default print service.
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
