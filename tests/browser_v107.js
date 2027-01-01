const fs=require('fs'),{spawn}=require('child_process'),assert=require('assert');
const [base,tmp,dbg]=process.argv.slice(2);
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
let chrome,ws;
async function main(){
chrome=spawn('google-chrome',['--headless=new','--no-sandbox','--disable-gpu','--remote-debugging-port='+dbg,'--user-data-dir='+tmp+'/chrome107','--window-size=390,844','about:blank'],{stdio:'ignore'});
let targets;for(let i=0;i<100;i++){try{targets=await(await fetch('http://127.0.0.1:'+dbg+'/json')).json();break;}catch{await sleep(100);}}
ws=new WebSocket(targets.find(t=>t.type==='page').webSocketDebuggerUrl);
await new Promise((res,rej)=>{ws.onopen=res;ws.onerror=rej;});
let id=0;const pending=new Map(),errors=[];
ws.onmessage=ev=>{const m=JSON.parse(ev.data);if(m.id&&pending.has(m.id)){pending.get(m.id)(m);pending.delete(m.id);}if(m.method==='Runtime.exceptionThrown')errors.push(m.params.exceptionDetails.text+' '+(m.params.exceptionDetails.exception?.description||''));};
const send=(method,params={})=>new Promise(res=>{const n=++id;pending.set(n,res);ws.send(JSON.stringify({id:n,method,params}));});
const ev=async expression=>{const r=await send('Runtime.evaluate',{expression,awaitPromise:true,returnByValue:true});if(!r.result||r.result.exceptionDetails)throw new Error(JSON.stringify(r));return r.result.result.value;};
const waitFor=async expr=>{for(let i=0;i<120;i++){if(await ev(expr))return;await sleep(100);}throw new Error('Timed out: '+expr);};
const click=sel=>ev('(()=>{const e=document.querySelector('+JSON.stringify(sel)+');if(!e)throw new Error('+JSON.stringify('missing '+sel)+');e.click();})()');
await send('Runtime.enable');await send('Page.enable');
await send('Emulation.setDeviceMetricsOverride',{width:390,height:844,deviceScaleFactor:1,mobile:true});
await send('Page.navigate',{url:base+'/'});
await waitFor("document.getElementById('hdrSub') && document.getElementById('hdrSub').textContent.includes('PS5 Connected')");
assert.equal(await ev("document.getElementById('hdrBadge').textContent"),'v2.0.1');
assert.equal(await ev("document.getElementById('projectLink').href"),'https://github.com/DatLinuxGuy/slop-elf-updater');
assert.equal(await ev("document.getElementById('projectLink').target"),'_blank');
assert.equal(await ev("document.querySelector('footer.site a').href"),'https://github.com/DatLinuxGuy/slop-elf-updater');
await waitFor("document.getElementById('selfUpdatePill').style.display!=='none'");
assert((await ev("document.getElementById('selfUpdatePill').textContent")).includes('v2.0.2'));

await click('#nav-community');
await waitFor("document.querySelectorAll('#communityList .community-item').length>=1");
assert.equal(await ev("document.querySelector('#communityList .community-item a[href=\"https://github.com/Swordpdf/ps5-fgng\"]').target"),'_blank');
await click('#communityList .community-item[data-repo="Swordpdf/ps5-fgng"] [data-action=community-view]');
await waitFor("document.getElementById('tab-explore').classList.contains('active') && document.getElementById('readmeBody').textContent.includes('Hello')");
assert.equal(await ev("document.getElementById('readmeCard').style.display"),'block');
assert.equal(await ev("document.getElementById('releaseGithubLink').href"),'https://github.com/Swordpdf/ps5-fgng');
assert.equal(await ev("document.querySelectorAll('#readmeBody script').length"),0);
assert(!(await ev("document.getElementById('readmeBody').textContent")).includes('<script>'));
assert(!(await ev("document.getElementById('readmeBody').textContent")).includes('<p align'));
assert.equal(await ev("document.querySelectorAll('#readmeBody img[onerror]').length"),0);
assert.equal(await ev("document.querySelector('#readmeBody img').getAttribute('src')"),'https://raw.githubusercontent.com/Swordpdf/ps5-fgng/HEAD/docs/readme/banner.png');
assert.equal(await ev("document.querySelector('#readmeBody a').getAttribute('href')"),'https://github.com/Swordpdf/ps5-fgng/blob/HEAD/docs/REFERENCE.md');
assert.equal(await ev("document.querySelectorAll('#readmeBody h1').length"),1);
assert.equal(await ev("document.querySelectorAll('#readmeBody li').length"),2);
assert.equal(await ev("document.querySelector('#readmeBody strong').textContent"),'world');

await click('#nav-repos');
await waitFor("document.querySelectorAll('#reposList .list-item a[href^=\"https://github.com/\"]').length>=1");
assert.equal(await ev("document.getElementById('readmeCard').style.display"),'none');

await click('#nav-settings');
await waitFor("document.getElementById('selfUpdateStatus').textContent.includes('available')");
assert.equal(await ev("document.getElementById('selfUpdateRestartBtn').style.display!=='none' && document.getElementById('selfUpdateDownloadBtn').style.display!=='none'"),true);
assert.equal(await ev("document.querySelector('#selfUpdateCard a').href"),'https://github.com/DatLinuxGuy/slop-elf-updater');
await click('#selfUpdateDownloadBtn');
await waitFor("document.getElementById('selfUpdateStatus').textContent.includes('Downloaded')");
assert.equal(await ev("document.documentElement.scrollWidth<=window.innerWidth"),true,'horizontal overflow');
assert.deepEqual(errors,[]);
console.log('[PASS] Chrome v2.0.1: GitHub links, README viewer, self-update pill, and Download Only work on mobile');
}
main().then(()=>{ws.close();chrome.kill();process.exit(0);},e=>{console.error(e);try{ws.close();}catch{}chrome&&chrome.kill();process.exit(1);});
