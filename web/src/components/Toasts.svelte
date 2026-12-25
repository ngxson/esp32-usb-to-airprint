<script lang="ts">
  import X from '@lucide/svelte/icons/x';
  import { dismiss, ui } from '../lib/ui.svelte';
</script>

<div class="toasts" aria-live="polite">
  {#each ui.toasts as t (t.id)}
    <div class="toast {t.kind}" class:actions={t.actions.length>0}>
      <span class="grow">{t.text}</span>
      {#each t.actions as a}
        <button
          class="btn ghost act"
          onclick={() => {
            dismiss(t.id);
            a.run();
          }}>{a.label}</button
        >
      {/each}
      <button class="icon-btn" aria-label="Dismiss" onclick={() => dismiss(t.id)}><X size={16} /></button>
    </div>
  {/each}
</div>

<style>
  /* bottom left: dialogs keep their buttons on the right */
  .toasts {
    position: fixed;
    left: 18px;
    bottom: 18px;
    bottom: max(18px, env(safe-area-inset-bottom));
    z-index: 100;
    display: grid;
    grid-template-columns: minmax(0,1fr);
    pointer-events: none;
    gap: 8px;
    width: min(420px, calc(100vw - 24px));
  }
  .toast .grow {min-width:0; overflow-wrap:anywhere;}
  .toast.actions {
    display:grid;
    grid-template-columns:repeat(3,minmax(0,1fr)) auto;
  }
  .actions .grow {grid-column:1 / 4;}
  .actions .icon-btn {grid-row:1;grid-column:4;}
  .toast {
    pointer-events:auto;
    display: flex;
    align-items: center;
    gap: 6px;
    padding: 8px 6px 8px 14px;
    border-radius: 12px;
    background: var(--text);
    color: var(--bg);
    box-shadow: var(--shadow-lg);
    animation: up 0.18s ease-out;
    font-weight: 500;
  }
  .toast.error {
    background: var(--err);
    color: #fff;
  }
  .toast .icon-btn {
    color: inherit;
    opacity: 0.7;
    width: 30px;
    height: 30px;
  }
  .act {
    color: inherit;
    min-height: 30px;
    padding: 0 10px;
    text-decoration: underline;
    text-underline-offset: 3px;
  }
  .act:hover:not(:disabled) {
    background: rgba(127, 127, 127, 0.2);
  }
  @keyframes up {
    from {
      transform: translateY(8px);
      opacity: 0;
    }
  }
  /* Reserve space above the mobile page so notifications do not cover the toolbar. */
  @media (max-width: 760px) {
    .toasts {
      position:relative;
      left:auto;
      bottom:auto;
      order:-1;
      flex:none;
      max-height:32dvh;
      overflow:auto;
      width:auto;
      pointer-events:auto;
    }
    .toasts:has(.toast) {
      padding: max(8px, env(safe-area-inset-top)) 12px 6px;
    }
    :global(#app:has(.backdrop)) .toasts {
      position:fixed;
      left:0;
      right:0;
      top:0;
    }
  }
</style>
