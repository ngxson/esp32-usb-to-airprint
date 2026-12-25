<script lang="ts">
  import {onMount} from 'svelte';
  import {detail,explain,network,result,type Board} from '../lib/etlog';
  import Wifi from '@lucide/svelte/icons/wifi';
  import Sliders from '@lucide/svelte/icons/sliders-horizontal';
  import Activity from '@lucide/svelte/icons/activity';
  let {onDpi}:{onDpi:(dpi:number)=>void}=$props();
  let board=$state<Board>();
  let form=$state(false), busy=$state(false), all=$state(false), offline=$state(false);
  let ssid=$state(''), key=$state(''), open=$state(false), note=$state(''), error=$state(''), testing=$state(false);
  const utf=new TextEncoder();
  let rows=$derived(board?.log.filter(e=>all||!['sent','cancel','scanned'].includes(e[0]))||[]);
  let reading=false;
  async function load(){
    if(reading || busy || document.hidden)return;
    reading=true;
    try{
      const r=await fetch('/et/status',{cache:'no-store',signal:AbortSignal.timeout(4500)});
      if(!r.ok)throw Error();
      const data:Board=await r.json();
      if(data.version!==2)throw Error();
      if(testing && board && data.token!==board.token){testing=false;note='';}
      board=data;onDpi(data.dpi);offline=false;
    }catch{offline=true;}finally{reading=false;}
  }
  onMount(()=>{void load();const t=setInterval(load,5000);return ()=>clearInterval(t);});
  async function save(value:number){
    if(!board||busy)return;
    note=error='';
    const name=utf.encode(ssid),pw=utf.encode(open?'':key);
    if(!value){
      if(!name.length||name.length>32)return error='Use 1 to 32 bytes for the network name.';
      if(!open && (pw.length<8||pw.length>64||(pw.length===64&&!/^[a-f0-9]{64}$/i.test(key))))return error='Use a password of 8 to 63 bytes or a key of 64 hexadecimal digits.';
    }
    const data=new Uint8Array([...utf.encode(board.token),...(value?utf.encode(String(value)):[name.length,...name,...pw])]);
    busy=true;
    try{
      const r=await fetch(value?'/et/dpi':'/et/wifi',{method:'POST',body:data,signal:AbortSignal.timeout(10000)});
      if(!r.ok)throw Error((await r.text()).slice(0,140));
      if(value){
        board.dpi=value;onDpi(value);
        note='The server saved the resolution. On iOS, select the printer again.';
      }else{
        key='';ssid='';form=false;testing=true;
        note='Wi-Fi test in progress. Wait up to 1 minute. Open the dashboard at the new IP address or host name. If the test is not successful, the server uses the previous network.';
      }
    }catch(err){error=(err as Error).message;}finally{data.fill(0);pw.fill(0);busy=false;}
  }
  function download(){
    if(!board)return;
    const text=board.log.map(e=>'Start +'+e[7]+'s · '+detail(e)+' — '+explain(e)).join('\n');
    const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([text],{type:'text/plain'}));
    a.download='ET2400-events.txt';a.click();setTimeout(()=>URL.revokeObjectURL(a.href),1500);
  }
</script>
{#if board}
<section class="card card-pad settings">
  <h2><Sliders size={18}/> AirPrint resolution</h2>
  <div class="choices">
    {#each [300,600] as d}
      <button class="btn" class:chosen={d===board.dpi} aria-pressed={d===board.dpi} disabled={busy||testing||offline} onclick={()=>save(d)}>{d} dpi</button>
    {/each}
  </div>
  <p class="muted small">At 300 dpi, AirPrint sends less data than at 600 dpi. The driver sends 360 dpi to the printer. You can select a different resolution for each file you print from this browser.</p>
</section>
<section class="card card-pad settings">
  <h2><Wifi size={18}/> Wi-Fi</h2>
  <div class="row wrap"><strong>{network(board.ssid)||'Recovery mode'}</strong>
  <button class="btn" disabled={busy||testing} onclick={()=>{form=!form;key='';open=false;error=note='';}}>{form?'Cancel':'Change Wi-Fi'}</button></div>
  {#if board.result && !testing}<p class="muted small">Last change · {result[board.result]}</p>{/if}
  {#if form}
    <form onsubmit={e=>{e.preventDefault();void save(0);}}>
      <label>2.4 GHz network name<input required maxlength="32" autocomplete="off" bind:value={ssid}/></label>
      {#if !open}<label>Password<input type="password" required autocomplete="new-password" maxlength="64" bind:value={key}/></label>{/if}
      <label class="row"><input type="checkbox" bind:checked={open}/> This network has no password.</label>
      <p class="small muted">Use only a trusted network. HTTP does not encrypt the password. The print server restarts after the test.</p>
      <p class="small">{board.unlock>0?'Time left to save the settings · '+board.unlock+' s':'Hold BOOT for 2 seconds. Release BOOT. Wait for the timer.'}</p>
      <button class="btn primary" disabled={busy||offline||!board.unlock}>Test and save Wi-Fi</button>
    </form>
  {/if}
</section>
{#if note||error||offline}
  <div class="card card-pad wide" role="status" class:err={!!error||offline}>{error||(testing?note:offline?'':note)||'No connection to the print server. The browser tries again every 5 seconds.'}</div>
{/if}
<section class="card card-pad wide">
  <div class="row wrap"><h2 class="grow"><Activity size={18}/> Diagnostic log</h2>
    <button class="btn" onclick={()=>all=!all}>{all?'Errors only':'All events'}</button>
    <button class="btn" onclick={download} disabled={!board.log.length}>Export log</button>
  </div>
  <p class="muted small">The log shows up to 24 events. Each time is in seconds from the last server start. The log updates every 5 seconds.</p>
  <div class="entries">
   {#each rows as e}
    <article>
      <span class="small" class:err={!['sent','cancel','scanned'].includes(e[0])}>+{e[7]} s · {detail(e)}</span>
      <p>{explain(e)}</p>
    </article>
   {:else}<p class="muted">{all?'No events in the log.':'No errors in the log.'}</p>{/each}
  </div>
</section>
{:else if offline}
  <div class="card card-pad wide">Settings unavailable. Use the IP address of the print server to open this page.</div>
{/if}
<style>
 .wide{grid-column:1/-1;min-width:0}
 .settings{min-width:0;overflow-wrap:anywhere}
 h2,.choices{display:flex;align-items:center;gap:9px;margin-bottom:12px}
 .chosen{color:var(--accent);background:var(--accent-soft);border-color:var(--accent)}
 p{margin-top:8px}
 form{margin-top:14px;display:grid;gap:10px}
 input:not([type=checkbox]){display:block;width:100%;margin-top:4px;padding:9px;border:1px solid var(--border);border-radius:8px;color:var(--text);background:var(--surface-2)}
 .entries{max-height:310px;overflow:auto;margin-top:12px}
 article{padding:10px 0;border-top:1px solid var(--border);overflow-wrap:anywhere}
 article p{margin-top:3px}
 .err{color:var(--err)}
</style>
