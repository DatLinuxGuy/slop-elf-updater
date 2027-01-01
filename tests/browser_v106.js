const fs=require('fs'),{spawn}=require('child_process'),assert=require('assert');
const [base,tmp,dbg,pm]=process.argv.slice(2);
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
let chrome,ws;
async function main(){
chrome=spawn('google-chrome',['--headless=new','--no-sandbox','--disable-gpu','--remote-debugging-port='+dbg,'--user-data-dir='+tmp+'/chrome106','--window-size=390,844','about:blank'],{stdio:'ignore'});
let targets;for(let i=0;i<100;i++){try{targets=await(await fetch('http://127.0.0.1:'+dbg+'/json')).json();break;}catch{await sleep(100);}}
ws=new WebSocket(targets.find(t=>t.type==='page').webSocketDebuggerUrl);
await new Promise((res,rej)=>{ws.onopen=res;ws.onerror=rej;});
let id=0;const pending=new Map(),errors=[];
ws.onmessage=ev=>{const m=JSON.parse(ev.data);if(m.id&&pending.has(m.id)){pending.get(m.id)(m);pending.delete(m.id);}if(m.method==='Runtime.exceptionThrown')errors.push(m.params.exceptionDetails.text+' '+(m.params.exceptionDetails.exception?.description||''));};
const send=(method,params={})=>new Promise(res=>{const n=++id;pending.set(n,res);ws.send(JSON.stringify({id:n,method,params}));});
const ev=async expression=>{const r=await send('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(!r.result||r.result.exceptionDetails)throw new Error(JSON.stringify(r));return r.result.result.value;};
const waitFor=async expr=>{for(let i=0;i<100;i++){if(await ev(expr))return;await sleep(100);}throw new Error('Timed out: '+expr);};
const click=sel=>ev('(()=>{const e=document.querySelector('+JSON.stringify(sel)+');if(!e)throw new Error('+JSON.stringify('missing '+sel)+');e.click();})()');
const api=async p=>(await fetch(base+p)).json();
const post=async(p,d)=>{const r=await fetch(base+p,{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(d||{})});const j=await r.json();assert.equal(r.status,200,JSON.stringify(j));return j;};
const repoClick=async(repo,selector)=>ev('(()=>{const c=Array.from(document.querySelectorAll("#reposList .list-item")).find(c=>Array.from(c.querySelectorAll(".meta")).some(m=>m.textContent==='+JSON.stringify(repo)+'));if(!c)throw new Error("missing repo "+'+JSON.stringify(repo)+');const b=c.querySelector('+JSON.stringify(selector)+');if(!b)throw new Error("missing button "+'+JSON.stringify(selector)+');b.click();})()');
const repoText=async(repo,selector)=>ev('(()=>{const c=Array.from(document.querySelectorAll("#reposList .list-item")).find(c=>Array.from(c.querySelectorAll(".meta")).some(m=>m.textContent==='+JSON.stringify(repo)+'));if(!c)return null;const b=c.querySelector('+JSON.stringify(selector)+');return b?b.textContent:null;})()');
const repoButtons=async repo=>ev('(()=>{const c=Array.from(document.querySelectorAll("#reposList .list-item")).find(c=>Array.from(c.querySelectorAll(".meta")).some(m=>m.textContent==='+JSON.stringify(repo)+'));return c?Array.from(c.querySelectorAll(".inline-confirm button")).map(b=>b.dataset.confirm+":"+b.textContent):null;})()');
const names=async()=>(await api('/api/repos')).repos.map(r=>r.full_name.toLowerCase()).sort();
const shot=async name=>{const r=await send('Page.captureScreenshot',{format:'png'});fs.writeFileSync('/tmp/slop106-'+name+'.png',Buffer.from(r.result.data,'base64'));};

await send('Runtime.enable');await send('Page.enable');
await send('Emulation.setDeviceMetricsOverride',{width:390,height:844,deviceScaleFactor:1,mobile:true});
await send('Page.navigate',{url:base+'/'});
await waitFor("document.getElementById('hdrSub') && document.getElementById('hdrSub').textContent.includes('PS5 Connected')");
assert.equal(await ev("document.getElementById('hdrBadge').textContent"),'v2.0.1');
assert.equal(await ev("document.querySelector('header h1').textContent"),'Slop ELF Updater');

// Repo without an installed ELF.
await post('/api/repos',{url:'owner/noelf'});
// Repo with an installed ELF.
const rel=await api('/api/github/release?url=owner/withelf');
const a=rel.elves[0];
await post('/api/install',{repo:'owner/withelf',asset_url:a.download_url,asset_name:a.name,tag:rel.tag_name,replace_old:true,save_repo:true});
await click('#nav-repos');
await waitFor("document.querySelectorAll('#reposList [data-action=remove-repo]').length===3");
let before=await names();

await repoClick('owner/noelf','[data-action=remove-repo]');
await sleep(300);
assert.deepEqual(await names(),before,'single tap removed a repo without an ELF');
assert.deepEqual(await repoButtons('owner/noelf'),['cancel:Cancel','confirm-remove-repo:Confirm Remove']);
assert((await repoText('owner/noelf','.inline-confirm p')).includes('Remove owner/noelf from My Repos?'));
await shot('confirm-no-elf');
await repoClick('owner/noelf','[data-confirm=cancel]');
await sleep(200);
assert.deepEqual(await names(),before);
assert.equal(await repoButtons('owner/noelf').then(b=>b.length),0);
await repoClick('owner/noelf','[data-action=remove-repo]');
await repoClick('owner/noelf','[data-confirm=confirm-remove-repo]');
await waitFor("document.querySelectorAll('#reposList [data-action=remove-repo]').length===2");
assert.deepEqual(await names(),['owner/withelf','swordpdf/ps5-fgng']);
console.log('[PASS] Chrome v2.0.1: removing a repo without an ELF requires Confirm Remove, and Cancel keeps it');

const elfFiles=()=>fs.readdirSync(pm,{recursive:true}).filter(f=>String(f).endsWith('.elf'));
const elfBefore=elfFiles();
assert(elfBefore.length>=1);
await repoClick('owner/withelf','[data-action=remove-repo]');
await sleep(300);
assert.deepEqual(await names(),['owner/withelf','swordpdf/ps5-fgng'],'single tap removed a repo with an ELF');
assert.deepEqual(await repoButtons('owner/withelf'),['cancel:Cancel','remove-repo-only:Remove Repo Only','remove-repo-elf:Remove Repo & ELF']);
await shot('confirm-with-elf');
await repoClick('owner/withelf','[data-confirm=cancel]');
await sleep(200);
assert.deepEqual(await names(),['owner/withelf','swordpdf/ps5-fgng']);
assert.deepEqual(elfFiles(),elfBefore);
await repoClick('owner/withelf','[data-action=remove-repo]');
await repoClick('owner/withelf','[data-confirm=remove-repo-only]');
await waitFor("document.querySelectorAll('#reposList [data-action=remove-repo]').length===1");
assert.deepEqual(await names(),['swordpdf/ps5-fgng']);
assert.deepEqual(elfFiles(),elfBefore);
console.log('[PASS] Chrome v2.0.1: removing a repo with an ELF requires confirmation and never deletes on one tap');

// Community tab.
await click('#nav-community');
await waitFor("document.querySelectorAll('#communityList .community-item').length===2");
let cards=await ev("Array.from(document.querySelectorAll('#communityList .community-item')).map(c=>({repo:c.dataset.repo,text:c.textContent,buttons:Array.from(c.querySelectorAll('button:not(.star-btn)')).map(b=>b.textContent+(b.disabled?' (disabled)':''))}))");
assert.equal(cards[0].repo,'Swordpdf/ps5-fgng');
assert(cards[0].text.includes('FG NG')&&cards[0].text.includes('by Swordpdf')&&cards[0].text.includes('Graphics'),cards[0].text);
assert.deepEqual(cards[0].buttons,['View Release','Already in My Repos (disabled)'],'default FG NG preset is already saved');
assert.deepEqual(cards[1].buttons,['View Release','Add to My Repos']);
assert.equal(await ev("getComputedStyle(document.getElementById('communityNotice')).display"),'none');
await shot('community');
await click('#communityList .community-item[data-repo="owner/kraken"] [data-action=community-add]');
await waitFor("document.querySelector('#communityList .community-item[data-repo=\"owner/kraken\"] [data-action=community-add]').textContent==='Already in My Repos'");
assert.equal(await ev("document.querySelector('#communityList .community-item[data-repo=\"owner/kraken\"] [data-action=community-add]').disabled"),true);
assert.deepEqual(await names(),['owner/kraken','swordpdf/ps5-fgng']);
await click('#nav-repos');
await waitFor("document.getElementById('reposList').textContent.includes('owner/kraken')");
await click('#nav-community');
await click('#communityRefreshBtn');
await sleep(300);
await waitFor("document.querySelector('#communityList .community-item[data-repo=\"owner/kraken\"] [data-action=community-add]').disabled===true");
await click('#communityList .community-item[data-repo="Swordpdf/ps5-fgng"] [data-action=community-view]');
await waitFor("document.getElementById('tab-explore').classList.contains('active') && document.getElementById('relTitle').textContent.length>0");
assert.equal(await ev("document.getElementById('repoInput').value"),'https://github.com/Swordpdf/ps5-fgng');
assert.equal(await ev("document.documentElement.scrollWidth<=window.innerWidth"),true,'horizontal overflow');
assert.deepEqual(errors,[]);
console.log('[PASS] Chrome v2.0.1: Community tab lists repos, adds to My Repos, shows Already in My Repos, and View Release opens Explore');
}
main().then(()=>{ws.close();chrome.kill();process.exit(0);},e=>{console.error(e);try{ws.close();}catch{}chrome&&chrome.kill();process.exit(1);});
