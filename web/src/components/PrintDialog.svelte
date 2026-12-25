<script lang="ts">
  import { onDestroy } from 'svelte';
  import Printer from '@lucide/svelte/icons/printer';
  import ChevronLeft from '@lucide/svelte/icons/chevron-left';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import Minus from '@lucide/svelte/icons/minus';
  import Plus from '@lucide/svelte/icons/plus';
  import LoaderCircle from '@lucide/svelte/icons/loader-circle';
  import Modal from './Modal.svelte';
  import {
    currentPrinter,
    device,
    inkSummary,
    printablePrinters,
    scannerPrinter,
    selectPrinter,
    type Paper,
  } from '../lib/device.svelte';
  import { fileSource, type StoredFile } from '../lib/files.svelte';
  import { marginsFromHmm, parseRanges, place, sheetFromHmm, type Fit, type Orientation } from '../lib/layout';
  import { renderJob, sendJob, type PrintOptions } from '../lib/print';
  import { whiteCanvas, type Source } from '../lib/source';
  import { toast } from '../lib/ui.svelte';

  let { file, onclose }: { file: StoredFile; onclose: () => void } = $props();

  const saved = (() => {
    try {
      return JSON.parse(localStorage.getItem('printSettings.v2') || '{}');
    } catch {
      return {};
    }
  })();

  let src = $state.raw<Source | null>(null);
  let loadError = $state('');
  let copies = $state(1);
  let range = $state('');
  // the paper by name, lower case ('a4', 'letter': as saved before there were
  // other printers); one the printer does not have falls back to its first
  let paperName = $state<string>(saved.paper || 'a4');
  let orientation = $state<Orientation>('auto');
  // a scan prints at its real size (a copy); anything else fits the page
  // svelte-ignore state_referenced_locally
  let fit = $state<Fit>(file.source === 'scan' && file.dpi ? 'actual' : 'fit'); // a scan: a 1:1 copy
  let wantGray = $state<boolean>(saved.gray ?? false);
  let wantDpi = $state<number>((()=>{try{return Number(localStorage.getItem("et-default"))||saved.dpi||600;}catch{return saved.dpi||600;}})());
  let pageIdx = $state(0);
  let previewEl: HTMLDivElement;

  type Phase = 'setup' | 'render' | 'send' | 'finish';
  let phase = $state<Phase>('setup');
  let frac = $state(0);
  let detail = $state('');
  let abort: AbortController | null = null;
  let closed = false;

  // svelte-ignore state_referenced_locally
  fileSource(file).then(
    (s) => (src = s),
    (e) => (loadError = (e as Error).message),
  );

  const count = $derived(src?.pages.length ?? file.pages ?? 1);
  const selected = $derived(parseRanges(range, count));
  // the printer: the one chosen last (or on the Printer page), else a ready one
  const p = $derived(currentPrinter());
  const choices = $derived(printablePrinters());
  // every snapshot is a new object: go through strings so that the preview
  // is only redrawn when the paper or the margins really change
  const papersKey = $derived(JSON.stringify(p?.papers ?? []));
  const papers = $derived((JSON.parse(papersKey) as Paper[]).map(sheetFromHmm));
  const sheet = $derived(
    papers.find((s) => s.name.toLowerCase() === paperName) ?? papers[0] ?? sheetFromHmm({ name: 'A4', w: 21000, h: 29700 }),
  );
  const marginsKey = $derived(JSON.stringify(p?.margins ?? null));
  const margins = $derived(marginsFromHmm(JSON.parse(marginsKey)));
  const resKey = $derived((p?.resolutions ?? []).join(','));
  const resolutions = $derived(resKey ? resKey.split(',').map(Number).sort((a, b) => b - a) : [600, 300]);
  const dpi = $derived(
    resolutions.includes(wantDpi) ? wantDpi : (p?.resolutions[p.resolutions.length - 1] ?? resolutions[0]),
  );
  const color = $derived(p?.color ?? true);
  const gray = $derived(wantGray || !color); // a black-only printer gets gray pages
  const blocker = $derived.by(() => {
    if (!device.online) return 'No connection to the print server.';
    if (!p?.connected) return 'Connect the printer to the USB port.';
    if (!p.supported) return `${p.device || 'This printer'} is not supported.`;
    if (p.state === 'processing') return 'Wait until the printer is ready.';
    if (p.path === scannerPrinter()?.path && device.scan?.state === 'scanning') return 'Wait until the scan stops.';
    return '';
  });

  $effect(() => {
    try {
      localStorage.setItem('printSettings.v2', JSON.stringify({ paper: paperName, gray: wantGray, dpi: wantDpi }));
    } catch {
      /* private mode */
    }
  });

  $effect(() => {
    if (pageIdx >= count) pageIdx = Math.max(0, count - 1);
  });

  // preview of the sheet
  let previewToken = 0;
  $effect(() => {
    const s = src;
    const opts = { paper: sheet, margins, fit, orientation, pageIdx, gray };
    if (!s || !previewEl) return;
    const token = ++previewToken;
    const P = opts.paper;
    const box = previewEl.getBoundingClientRect();
    const scale = Math.min((box.width || 300) / P.w, (box.height || 420) / P.h) * Math.min(2, devicePixelRatio || 1);
    const ps = s.pages[opts.pageIdx];
    const pl = place(ps.w, ps.h, opts.paper, opts.fit, opts.orientation, opts.margins);
    const c = whiteCanvas(P.w * scale, P.h * scale);
    s.draw(c, opts.pageIdx, pl.rot, pl.scale * scale, pl.x * scale, pl.y * scale).then(() => {
      if (token !== previewToken) return;
      if (opts.gray) {
        const ctx = c.getContext('2d')!;
        ctx.globalCompositeOperation = 'saturation';
        ctx.fillStyle = '#000';
        ctx.fillRect(0, 0, c.width, c.height);
      }
      c.className = 'sheet';
      previewEl.querySelector('canvas')?.remove();
      previewEl.prepend(c);
    });
  });

  async function print() {
    if (!src || !selected?.length || !p) return;
    const o: PrintOptions = { paper: sheet, margins, fit, orientation, pages: selected, copies, gray, dpi };
    const path = p.path;
    abort = new AbortController();
    const signal = abort.signal;
    const sheets = selected.length * copies;
    const name = file.name;
    try {
      phase = 'render';
      const doc = await renderJob(
        src,
        o,
        (done, total) => {
          frac = done / total;
          detail = `Page ${Math.min(total, Math.floor(done) + 1)} of ${total}`;
        },
        signal,
      );
      phase = 'send';
      frac = 0;
      detail = 'Data transfer';
      await sendJob(
        doc,
        name,
        path,
        (f) => {
          frac = f;
          if (f >= 1) {
            phase = 'finish';
            detail = 'Last page';
          }
        },
        signal,
      );
      toast(`${name} · The server sent ${sheets} page${sheets === 1 ? '' : 's'} to the printer.`, 'ok');
      if (!closed) onclose();
    } catch (e) {
      if ((e as Error).name === 'AbortError') {
        toast('Print request canceled.');
      } else {
        toast(`Print error. ${(e as Error).message}`, 'error', [], 9000);
      }
      phase = 'setup';
    } finally {
      abort = null;
    }
  }

  function close() {
    // a job being sent goes on in the background
    closed = true;
    if (phase === 'render') abort?.abort();
    onclose();
  }

  onDestroy(() => {
    closed = true;
  });

  const marginStyle = $derived.by(() => {
    const P = sheet;
    const M = margins;
    return `left:${(M.left / P.w) * 100}%;right:${(M.right / P.w) * 100}%;top:${(M.top / P.h) * 100}%;bottom:${(M.bottom / P.h) * 100}%`;
  });
</script>

<Modal title="Print {file.name}" onclose={close} wide>
  <div class="layout">
    <div class="left">
      <div class="preview" bind:this={previewEl} style:aspect-ratio={`${sheet.w} / ${sheet.h}`}>
        <div class="margins" style={marginStyle}></div>
        {#if !src && !loadError}<div class="loading"><LoaderCircle class="spin" /></div>{/if}
        {#if loadError}<div class="loading err">{loadError}</div>{/if}
      </div>
      {#if count > 1}
        <div class="pager row">
          <button class="icon-btn" onclick={() => pageIdx--} disabled={pageIdx === 0} aria-label="Previous page"><ChevronLeft /></button>
          <span class="small muted">Page {pageIdx + 1} of {count}</span>
          <button class="icon-btn" onclick={() => pageIdx++} disabled={pageIdx >= count - 1} aria-label="Next page"><ChevronRight /></button>
        </div>
      {/if}
      <p class="small muted center">The dashed line shows the print area.</p>
    </div>

    <div class="opts">
      {#if phase !== 'setup'}
        <div class="progress card card-pad">
          <div class="row"><LoaderCircle size={18} class="spin" /><b>{detail}</b></div>
          <div class="bar"><div style:width={`${Math.max(2, frac * 100)}%`}></div></div>
          <p class="small muted">
            {#if phase === 'render'}
              Keep this page open while the browser prepares the document.
            {:else}
              Select Hide to close this dialog. See Printer for the job status.
            {/if}
          </p>
          <button class="btn danger" onclick={() => abort?.abort()}>Cancel</button>
        </div>
      {/if}
      <fieldset disabled={phase !== 'setup'}>
        {#if choices.length > 1}
          <div class="field">
            <span class="label">Printer</span>
            <div class="seg">
              {#each choices as c (c.id)}
                <button class:on={p?.id === c.id} onclick={() => selectPrinter(c.path)}>{c.name || c.model}</button>
              {/each}
            </div>
          </div>
        {/if}
        <div class="field">
          <span class="label">Copies</span>
          <div class="stepper">
            <button class="icon-btn" onclick={() => (copies = Math.max(1, copies - 1))} aria-label="Decrease copies"><Minus size={16} /></button>
            <input class="input" type="number" min="1" max="99" bind:value={copies} aria-label="Copies" />
            <button class="icon-btn" onclick={() => (copies = Math.min(99, copies + 1))} aria-label="Increase copies"><Plus size={16} /></button>
          </div>
        </div>
        {#if count > 1}
          <div class="field">
            <span class="label">Pages</span>
            <input class="input" placeholder="All pages or a range (1-3, 5)" bind:value={range} />
            {#if !selected}<span class="err small">Pages 1 to {count}, e.g. "1-3, 5"</span>{/if}
          </div>
        {/if}
        <div class="field">
          <span class="label">Paper</span>
          <div class="seg">
            {#each papers as s (s.name)}
              <button class:on={sheet.name === s.name} onclick={() => (paperName = s.name.toLowerCase())}>{s.name}</button>
            {/each}
          </div>
        </div>
        <div class="field">
          <span class="label">Size</span>
          <div class="seg">
            <button class:on={fit === 'fit'} onclick={() => (fit = 'fit')}>Fit to page</button>
            <button class:on={fit === 'fill'} onclick={() => (fit = 'fill')}>Fill page</button>
            <button class:on={fit === 'actual'} onclick={() => (fit = 'actual')}>Actual size</button>
          </div>
        </div>
        <div class="field">
          <span class="label">Orientation</span>
          <div class="seg">
            <button class:on={orientation === 'auto'} onclick={() => (orientation = 'auto')}>Auto</button>
            <button class:on={orientation === 'portrait'} onclick={() => (orientation = 'portrait')}>Portrait</button>
            <button class:on={orientation === 'landscape'} onclick={() => (orientation = 'landscape')}>Landscape</button>
          </div>
        </div>
        {#if color}
          <div class="field">
            <span class="label">Color</span>
            <div class="seg">
              <button class:on={!gray} onclick={() => (wantGray = false)}>Color</button>
              <button class:on={gray} onclick={() => (wantGray = true)}>Grayscale</button>
            </div>
          </div>
        {/if}
        {#if resolutions.length > 1}
          <div class="field">
            <span class="label">Resolution</span>
            <div class="seg">
              {#each resolutions as r (r)}
                <button class:on={dpi === r} onclick={() => (wantDpi = r)}>{r} dpi</button>
              {/each}
            </div>
            <span class="small muted">At {Math.min(...resolutions)} dpi, the browser sends less data.</span>
          </div>
        {/if}
      </fieldset>
    </div>
  </div>

  {#snippet footer()}
    <div class="grow small">
      {#if blocker}
        <span class="err">{blocker}</span>
      {:else}
        <span class="muted">{p?.name}{p?.color === false ? ' · grayscale' : ''}{inkSummary(p) ? ` · ${inkSummary(p)}` : ''}</span>
      {/if}
    </div>
    <button class="btn" onclick={close}>{phase === 'setup' ? 'Cancel' : 'Hide'}</button>
    <button class="btn primary" onclick={print} disabled={!src || !selected?.length || !!blocker || phase !== 'setup'}>
      <Printer size={17} /> Print {selected && selected.length * copies > 1 ? `${selected.length * copies} pages` : ''}
    </button>
  {/snippet}
</Modal>

<style>
  .layout {
    display: grid;
    grid-template-columns: 1.1fr 1fr;
    gap: 24px;
    padding: 20px;
  }
  .left {
    display: grid;
    gap: 10px;
    align-content: start;
    justify-items: center;
    background: var(--surface-3);
    border-radius: var(--radius);
    padding: 22px;
  }
  .preview {
    position: relative;
    width: 100%;
    max-width: 380px;
    max-height: 62vh;
    background: var(--paper);
    box-shadow: var(--shadow);
  }
  .preview :global(canvas.sheet) {
    display: block;
    width: 100%;
    height: 100%;
  }
  .margins {
    position: absolute;
    border: 1px dashed rgba(63, 86, 224, 0.55);
    pointer-events: none;
  }
  .loading {
    position: absolute;
    inset: 0;
    display: grid;
    place-items: center;
    color: #888;
    padding: 20px;
    text-align: center;
  }
  .pager {
    justify-content: center;
  }
  .center {
    text-align: center;
  }
  .opts {
    display: grid;
    gap: 16px;
    align-content: start;
  }
  fieldset {
    border: 0;
    margin: 0;
    padding: 0;
    display: grid;
    gap: 16px;
    min-width: 0;
  }
  fieldset:disabled {
    opacity: 0.55;
  }
  .stepper {
    display: flex;
    align-items: center;
    gap: 4px;
  }
  .stepper .input {
    width: 70px;
    text-align: center;
  }
  .progress {
    display: grid;
    gap: 10px;
    border-color: var(--accent);
  }
  .progress .btn {
    justify-self: start;
  }
  @media (max-width: 760px) {
    .layout {
      grid-template-columns: 1fr;
      padding: 14px;
      gap: 16px;
    }
    .left {
      padding: 14px;
    }
    .preview {
      max-width: 240px;
    }
  }
</style>
