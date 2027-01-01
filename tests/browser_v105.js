const fs=require('fs'),{spawn}=require('child_process'),assert=require('assert');
const [base,tmp,dbg,pm]=process.argv.slice(2);
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
let chrome,ws;
async function main(){
chrome=spawn('google-chrome',['--headless=new','--no-sandbox','--disable-gpu','--remote-debugging-port='+dbg,'--user-data-dir='+tmp+'/chrome','--window-size=390,844','about:blank'],{stdio:'ignore'});
let targets;for(let i=0;i<100;i++){try{targets=await(await fetch('http://127.0.0.1:'+dbg+'/json')).json();break;}catch{await sleep(100);}}
ws=new WebSocket(targets.find(t=>t.type==='page').webSocketDebuggerUrl);
await new Promise((res,rej)=>{ws.onopen=res;ws.onerror=rej;});
let id=0;const pending=new Map(),errors=[];
ws.onmessage=ev=>{const m=JSON.parse(ev.data);if(m.id&&pending.has(m.id)){pending.get(m.id)(m);pending.delete(m.id);}if(m.method==='Runtime.exceptionThrown')errors.push(m.params.exceptionDetails.text+' '+(m.params.exceptionDetails.exception?.description||''));};
const send=(method,params={})=>new Promise(res=>{const n=++id;pending.set(n,res);ws.send(JSON.stringify({id:n,method,params}));});
const ev=async expression=>{const r=await send('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(!r.result||r.result.exceptionDetails)throw new Error(JSON.stringify(r));return r.result.result.value;};
const waitFor=async expr=>{for(let i=0;i<100;i++){if(await ev(expr))return;await sleep(100);}throw new Error('Timed out: '+expr);};
const click=sel=>ev('(()=>{const e=document.querySelector('+JSON.stringify(sel)+');if(!e)throw new Error('+JSON.stringify('missing '+sel)+');e.click();})()');
const shot=async name=>{const r=await send('Page.captureScreenshot',{format:'png'});fs.writeFileSync('/tmp/updater103-'+name+'.png',Buffer.from(r.result.data,'base64'));};
const api=async p=>(await fetch(base+p)).json();
await send('Runtime.enable');await send('Page.enable');
await send('Emulation.setDeviceMetricsOverride',{width:390,height:844,deviceScaleFactor:1,mobile:true});
await send('Page.navigate',{url:base+'/'});
await waitFor("document.getElementById('hdrSub') && document.getElementById('hdrSub').textContent.includes('PS5 Connected')");
assert.equal(await ev("document.getElementById('hdrBadge').textContent"),'v2.0.1');
await ev("checkUpdates(true)");
await waitFor("document.getElementById('updateBanner').classList.contains('show')");
assert.equal(await ev("document.querySelector('#updateBanner [data-action=update-all]').textContent"),'Update All');

await ev("(async()=>{window.__updateDone=false;document.querySelector('#updateBanner [data-action=update-all]').click();})()");
await waitFor("document.getElementById('updateAllSummary').textContent.includes('Updating payloads...')");
assert.equal(await ev("Array.from(document.querySelectorAll('.update-all-btn')).every(b=>b.disabled)"),true);
await waitFor("document.getElementById('updateAllSummary').textContent.includes('Update All Results') && !payloadActionBusy");
let text=await ev("document.getElementById('updateAllSummary').textContent");
assert(text.includes('ps5-fg-ng-1.0.0-lsfg4.elf'),text);
assert(text.includes('ps5-fg-ng-1.0.1-lsfg4.elf'),text);
assert(text.includes('Skipped (multiple variants — choose manually)'),text);
assert(text.includes('Already up to date'),text);
assert(fs.existsSync(pm+'/local/lsfg/ps5-fg-ng-1.0.1-lsfg4.elf'));
assert(!fs.existsSync(pm+'/local/lsfg/ps5-fg-ng-1.0.0-lsfg4.elf'));
await waitFor("!document.getElementById('updateBanner').classList.contains('show')");
await waitFor("document.getElementById('installedList').textContent.includes('ps5-fg-ng-1.0.1-lsfg4.elf')");
assert(await ev("document.getElementById('reposList').textContent.includes('ps5-fg-ng-1.0.1-lsfg4.elf')"));
await ev("document.getElementById('updateAllSummary').scrollIntoView()");
await send('Page.captureScreenshot',{format:'png'}).then(r=>fs.writeFileSync('/tmp/updater105-summary.png',Buffer.from(r.result.data,'base64')));
console.log('[PASS] Chrome v1.0.5: banner Update All shows busy state, variant-specific summary, and refreshes views');

await click('#updateAllSummary [data-action=inspect][data-value="owner/multi"]');
await waitFor("document.getElementById('tab-explore').classList.contains('active') && document.getElementById('relTitle').textContent.includes('owner/multi')");
console.log('[PASS] Chrome v1.0.5: skipped repository can be opened from the summary');

await click('#nav-repos');
await click('#updateAllBtn');
await waitFor("document.getElementById('updateAllSummary').textContent.includes('0 updated') && !payloadActionBusy");
assert.equal(await ev("Array.from(document.querySelectorAll('.update-all-btn')).every(b=>!b.disabled && b.textContent==='Update All')"),true);
assert.equal(await ev('document.documentElement.scrollWidth <= window.innerWidth + 1'),true);
assert.equal(errors.length,0,JSON.stringify(errors));
console.log('[PASS] Chrome v1.0.5: My Repos Update All works without mobile overflow or JavaScript errors');
}
main().catch(e=>{console.error(e);process.exitCode=1;}).finally(async()=>{try{if(ws)ws.close();}catch{}if(chrome)chrome.kill('SIGTERM');await sleep(300);});
