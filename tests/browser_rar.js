const {spawn}=require('child_process'),assert=require('assert'),fs=require('fs'),path=require('path');
const [base,tmp,dbg,pm,mock]=process.argv.slice(2);
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
let chrome,ws;
function downloads(){try{return JSON.parse(fs.readFileSync(path.join(tmp,'downloads.json')));}catch{return [];}}
async function main(){
chrome=spawn('google-chrome',['--headless=new','--no-sandbox','--disable-gpu','--remote-debugging-port='+dbg,'--user-data-dir='+tmp+'/chrome-rar','--window-size=390,844','about:blank'],{stdio:'ignore'});
let targets;for(let i=0;i<100;i++){try{targets=await(await fetch('http://127.0.0.1:'+dbg+'/json')).json();break;}catch{await sleep(100);}}
ws=new WebSocket(targets.find(t=>t.type==='page').webSocketDebuggerUrl);
await new Promise((res,rej)=>{ws.onopen=res;ws.onerror=rej;});
let id=0;const pending=new Map(),errors=[];
ws.onmessage=ev=>{const m=JSON.parse(ev.data);if(m.id&&pending.has(m.id)){pending.get(m.id)(m);pending.delete(m.id);}if(m.method==='Runtime.exceptionThrown')errors.push(m.params.exceptionDetails.text+' '+(m.params.exceptionDetails.exception?.description||''));};
const send=(method,params={})=>new Promise(res=>{const n=++id;pending.set(n,res);ws.send(JSON.stringify({id:n,method,params}));});
const ev=async expression=>{const r=await send('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(!r.result||r.result.exceptionDetails)throw new Error(JSON.stringify(r));return r.result.result.value;};
const waitFor=async expr=>{for(let i=0;i<150;i++){if(await ev(expr))return;await sleep(100);}throw new Error('Timed out: '+expr);};
const click=sel=>ev('(()=>{const e=document.querySelector('+JSON.stringify(sel)+');if(!e)throw new Error('+JSON.stringify('missing '+sel)+');e.click();})()');
const modalVisible="!document.getElementById('rarWarnModal').hidden";
const modalHidden="document.getElementById('rarWarnModal').hidden";
await send('Runtime.enable');await send('Page.enable');
await send('Emulation.setDeviceMetricsOverride',{width:390,height:844,deviceScaleFactor:1,mobile:true});
await send('Page.navigate',{url:base+'/'});
await waitFor("document.getElementById('hdrBadge') && document.getElementById('rarWarnModal') !== null");
assert.equal(await ev(modalHidden), true, 'warning hidden initially');

// Custom repo install of a .rar release
await click('#nav-explore');
await ev("fetchRelease('zefie/ps5-app-dumper')");
await waitFor("document.querySelector('#assetsList #dlBtn-0') && document.getElementById('assetsList').textContent.includes('ps5-app-dumper.rar')");
let before = downloads().length;
await click('#dlBtn-0');
await waitFor(modalVisible);
const text = await ev("document.getElementById('rarWarnModal').textContent.replace(/\\s+/g,' ')");
assert.ok(text.includes('This download is a .rar archive'), text);
assert.ok(text.includes('The download is a .rar archive.'), text);
assert.ok(text.includes('The app will extract it, and if an .elf is found, it will place it in the correct payload folder.'), text);
assert.ok(text.includes('If no .elf is found, it will notify you and delete all files.'), text);
assert.ok(text.includes('ps5-app-dumper.rar'), text);
await sleep(500);
assert.equal(downloads().length, before, 'no download before confirmation');
assert.equal(await ev("document.documentElement.scrollWidth<=window.innerWidth"), true, 'horizontal overflow');
// Cancel
await click('#rarWarnCancel');
await waitFor(modalHidden);
await sleep(500);
assert.equal(downloads().length, before, 'cancel must not download');
assert.equal(fs.existsSync(path.join(pm,'local','ps5-app-dumper','ps5-app-dumper.elf')), false);
console.log('[PASS] Chrome: .rar warning appears before a custom repo download; Cancel downloads nothing');

// Confirm
await click('#dlBtn-0');
await waitFor(modalVisible);
await click('#rarWarnConfirm');
await waitFor(modalHidden);
const installed = path.join(pm,'local','ps5-app-dumper','ps5-app-dumper.elf');
for (let i=0;i<100 && !fs.existsSync(installed);i++) await sleep(100);
assert.equal(fs.existsSync(installed), true, 'confirmed download installs extracted elf');
assert.deepEqual(downloads().slice(before), ['ps5-app-dumper.rar']);
console.log('[PASS] Chrome: confirming the .rar warning downloads, extracts, and installs the ELF');

// Plain .elf asset: no warning
await ev("fetchRelease('owner/both')");
await waitFor("document.querySelector('#assetsList #dlBtn-0') && document.getElementById('assetsList').textContent.includes('both-1.0.0.elf')");
await click('#dlBtn-0');
await sleep(800);
assert.equal(await ev(modalHidden), true, 'no warning for .elf assets');
console.log('[PASS] Chrome: .elf downloads do not show the .rar warning');

// Update All with queued .rar updates: warning first, cancel, then confirm
await click('#nav-repos');
await waitFor("document.querySelector('.update-all-btn')");
before = downloads().length;
await click('.update-all-btn');
await waitFor(modalVisible);
const utext = await ev("document.getElementById('rarWarnAssets').textContent");
assert.ok(utext.includes('.rar'), utext);
await sleep(400);
assert.equal(downloads().length, before, 'Update All must not download before confirmation');
await click('#rarWarnCancel');
await waitFor(modalHidden);
await sleep(600);
assert.equal(downloads().length, before, 'cancelling Update All downloads nothing');
await click('.update-all-btn');
await waitFor(modalVisible);
await click('#rarWarnConfirm');
await waitFor("document.getElementById('updateAllSummary').textContent.includes('Updated') || document.getElementById('updateAllSummary').textContent.includes('updated')");
assert.ok(downloads().length > before, 'confirmed Update All downloads');
console.log('[PASS] Chrome: Update All warns before downloading queued .rar updates and respects Cancel vs Confirm');

// Single payload update (re-download) of installed .rar payload
await click('#nav-explore');
await ev("fetchRelease('zefie/ps5-app-dumper')");
await waitFor("document.querySelector('#assetsList #dlBtn-0')");
before = downloads().length;
await click('#dlBtn-0');
await waitFor(modalVisible);
await click('#rarWarnCancel');
await waitFor(modalHidden);
await sleep(400);
assert.equal(downloads().length, before);
console.log('[PASS] Chrome: re-download/update of a .rar payload also asks for confirmation first');

assert.deepEqual(errors, [], 'JavaScript exceptions');
console.log('[PASS] Chrome: no JavaScript exceptions during .rar warning tests');
}
main().then(()=>{ws.close();chrome.kill();process.exit(0);}).catch(e=>{console.error(e);if(chrome)chrome.kill();process.exit(1);});
