<script lang="ts">
  import Printer from '@lucide/svelte/icons/printer';
  import Settings from '@lucide/svelte/icons/settings';
  import ScanLine from '@lucide/svelte/icons/scan-line';
  import FolderOpen from '@lucide/svelte/icons/folder-open';
  import Layers from '@lucide/svelte/icons/layers';
  import ChevronRight from '@lucide/svelte/icons/chevron-right';
  import { device, scanAvailable, visiblePrinters } from '../lib/device.svelte';
  import { summaryLine } from '../lib/devicestate';
  import { files } from '../lib/files.svelte';
  import { work } from '../lib/process.svelte';
  import { scanProgress } from '../lib/scan.svelte';

  let { current, home }: { current: string; home: boolean } = $props();

  const shown = $derived(visiblePrinters());
  const printerLine = $derived.by(() => {
    if (!device.loaded) return 'Connection in progress';
    return summaryLine(device.printers, device.scan?.state === 'scanning');
  });

  const scanLine = $derived.by(() => {
    const s = device.scan;
    if (!device.loaded) return 'Connection in progress';
    if (!s || !scanAvailable()) return 'No scanner';
    if (s.state === 'scanning') return s.bytes && !s.lines ? 'Scan in progress' : s.lines ? `Scan · ${Math.round(scanProgress(s) * 100)}%` : 'Scanner preparation';
    return 'Ready';
  });

  const items = $derived([
    {
      id: 'printer',
      label: shown.length > 1 ? 'Printers' : 'Printer',
      icon: Printer,
      line: printerLine,
      desc: 'Printer status and print jobs',
    },
    { id: 'scanner', label: 'Scanner', icon: ScanLine, line: scanLine, desc: 'Scan documents and photos' },
    {
      id: 'files',
      label: 'Files',
      icon: FolderOpen,
      line: files.loaded ? `${files.list.length} file${files.list.length === 1 ? '' : 's'}` : '…',
      desc: 'Print or download files',
    },
    {
      id: 'process',
      label: 'Page editor',
      icon: Layers,
      line: work.items.length ? `${work.items.length} page${work.items.length === 1 ? '' : 's'}` : 'Empty',
      desc: 'Edit pages and make PDFs',
    },
    ...(device.dav ? [{
      id: 'settings', label: 'Settings', icon: Settings, desc: 'WebDAV uploads',
      line: device.dav.busy ? 'Upload in progress' : device.dav.last && (device.dav.last < 200 || device.dav.last >= 300)
        ? 'WebDAV upload error' : device.dav.auto ? 'Automatic upload on' : 'WebDAV',
    }] : []),
  ]);

  const tone = $derived.by(() => {
    if (!device.online) return 'err';
    const ps = shown.filter((p) => p.supported && p.connected);
    if (!ps.length) return 'warn';
    if (ps.some((p) => p.state === 'processing') || device.scan?.state === 'scanning') return 'busy';
    return 'ok';
  });
</script>

<nav class="sidebar" class:home>
  <div class="brand">
    <div class="logo"><Printer size={22} /></div>
    <div class="grow">
      {#if shown.length > 1}
        <div class="name ellipsis">Printers</div>
        <div class="model ellipsis">{shown.map((p) => p.model || p.device).join(' · ')}</div>
      {:else}
        <div class="name ellipsis">{shown[0]?.name || 'Printer'}</div>
        <div class="model ellipsis">{shown[0]?.model || ''}</div>
      {/if}
    </div>
  </div>

  {#if home}
    <p class="hello">Menu</p>
  {/if}

  <ul>
    {#each items as it (it.id)}
      {@const Icon = it.icon}
      <li>
        <a href={'#/' + it.id} class:on={current === it.id} aria-current={current === it.id ? 'page' : undefined}>
          <span class="ic"><Icon size={home ? 24 : 19} /></span>
          <span class="txt">
            <span class="label">{it.label}</span>
            <span class="line ellipsis">{home ? it.desc : it.line}</span>
            {#if home}<span class="status ellipsis">{it.line}</span>{/if}
          </span>
          {#if home}<ChevronRight size={18} class="chev" />{/if}
        </a>
      </li>
    {/each}
  </ul>

  <div class="foot">
    <span class="pill {tone}">
      <span class="dot"></span>
      {device.online ? (tone === 'busy' ? 'Busy' : tone === 'warn' ? 'No printer' : 'Online') : 'Connection lost'}
    </span>
  </div>
</nav>

<style>
  .sidebar {
    display: flex;
    flex-direction: column;
    gap: 6px;
    height: 100%;
    padding: 18px 14px;
    padding-top: max(18px, env(safe-area-inset-top));
    background: var(--surface);
    border-right: 1px solid var(--border);
    overflow: auto;
  }
  .brand {
    display: flex;
    align-items: center;
    gap: 11px;
    padding: 4px 6px 16px;
  }
  .logo {
    display: grid;
    place-items: center;
    width: 40px;
    height: 40px;
    border-radius: 12px;
    background: linear-gradient(145deg, var(--accent), color-mix(in srgb, var(--accent) 60%, #a855f7));
    color: #fff;
    flex: none;
  }
  .name {
    font-weight: 650;
  }
  .model {
    font-size: 0.8rem;
    color: var(--muted);
  }
  ul {
    list-style: none;
    margin: 0;
    padding: 0;
    display: grid;
    gap: 3px;
  }
  a {
    display: flex;
    align-items: center;
    gap: 12px;
    padding: 9px 10px;
    border-radius: 11px;
    color: var(--text);
    text-decoration: none;
  }
  a:hover {
    background: var(--surface-2);
  }
  a.on {
    background: var(--accent-soft);
  }
  a.on .ic {
    color: var(--accent);
  }
  .ic {
    display: grid;
    place-items: center;
    color: var(--muted);
    flex: none;
  }
  .txt {
    display: grid;
    min-width: 0;
    flex: 1;
  }
  .label {
    font-weight: 600;
  }
  .line {
    font-size: 0.8rem;
    color: var(--muted);
  }
  .foot {
    margin-top: auto;
    padding: 12px 6px 0;
  }

  /* phones: the menu is the first screen */
  .home {
    border-right: 0;
    background: var(--bg);
    padding: 22px 16px;
    padding-top: max(22px, env(safe-area-inset-top));
  }
  .home .brand {
    padding-bottom: 8px;
  }
  .home .name {
    font-size: 1.15rem;
  }
  .hello {
    font-size: 1.5rem;
    font-weight: 700;
    letter-spacing: -0.02em;
    margin: 14px 4px 14px;
  }
  .home ul {
    gap: 10px;
  }
  .home a {
    background: var(--surface);
    border: 1px solid var(--border);
    box-shadow: var(--shadow);
    border-radius: var(--radius);
    padding: 16px;
    gap: 14px;
  }
  .home .ic {
    width: 46px;
    height: 46px;
    border-radius: 13px;
    background: var(--accent-soft);
    color: var(--accent);
  }
  .home .label {
    font-size: 1.05rem;
  }
  .home .status {
    font-size: 0.8rem;
    font-weight: 600;
    color: var(--accent);
    margin-top: 2px;
  }
  .home :global(.chev) {
    color: var(--muted);
    flex: none;
  }
  @media (min-width: 761px) {
    .hello {
      display: none;
    }
  }
</style>
