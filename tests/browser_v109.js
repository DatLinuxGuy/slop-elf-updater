const {spawn}=require('child_process'),assert=require('assert');
const [base,tmp,dbg]=process.argv.slice(2);
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
let chrome,ws;
async function main(){
chrome=spawn('google-chrome',['--headless=new','--no-sandbox','--disable-gpu','--remote-debugging-port='+dbg,'--user-data-dir='+tmp+'/chrome109','--window-size=390,844','about:blank'],{stdio:'ignore'});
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
await waitFor("document.getElementById('hdrBadge') && document.getElementById('hdrBadge').textContent==='v2.0.1'");

await click('#nav-community');
await waitFor("document.querySelectorAll('#communityList .community-item').length===3");
const names = await ev("Array.from(document.querySelectorAll('#communityList .community-item .asset-name')).map(e=>e.textContent)");
assert.deepEqual(names, ['alpha', 'FG NG', 'Zebra']);
await waitFor("document.querySelector('.ver-pill[data-ver-repo=\"swordpdf/ps5-fgng\"]').textContent==='v1.0.9-fg'");
assert.equal(await ev("document.querySelector('#communityList .community-item[data-repo=\"Swordpdf/ps5-fgng\"] .fw-pill').textContent"), '10.00-13.60');
const perPageOpts = await ev("Array.from(document.querySelectorAll('#communityPerPage option')).map(o=>o.value)");
assert.deepEqual(perPageOpts, ['15','20','50','100','all']);

await click('#communityList .community-item[data-repo="Swordpdf/ps5-fgng"] [data-action="toggle-fav"]');
await waitFor("document.querySelector('#communityList .community-item[data-repo=\"Swordpdf/ps5-fgng\"] .star-btn').classList.contains('active')");
await click('#communityCats .cat-pill[data-value="Favourites"]');
await waitFor("document.querySelectorAll('#communityList .community-item').length===1");
await click('#communityCats .cat-pill[data-value="All"]');
await waitFor("document.querySelectorAll('#communityList .community-item').length===3");

await ev("(()=>{const i=document.getElementById('communitySearch');i.value='Zebra';i.dispatchEvent(new Event('input'));})()");
await waitFor("document.querySelectorAll('#communityList .community-item').length===1 && document.querySelector('#communityList .asset-name').textContent==='Zebra'");
await ev("(()=>{const i=document.getElementById('communitySearch');i.value='';i.dispatchEvent(new Event('input'));})()");
await waitFor("document.querySelectorAll('#communityList .community-item').length===3");

await click('#nav-explore');
await ev("fetchRelease('owner/lockedrepo')");
await waitFor("document.getElementById('releasePickerRow').style.display==='flex' && document.querySelectorAll('#releasePicker option').length===3");
assert.equal(await ev("document.getElementById('relTitle').textContent.includes('v2.0.0')"), true);
await ev("(()=>{const s=document.getElementById('releasePicker');s.value='v1.0.0';s.dispatchEvent(new Event('change'));})()");
await waitFor("document.getElementById('relTitle').textContent.includes('v1.0.0') && document.getElementById('assetsList').textContent.includes('demo-1.0.0.elf')");

await click('#nav-repos');
await waitFor("document.querySelector('#favReposSection') && document.querySelector('#favReposSection .section-label').textContent.includes('Favourites')");
assert.equal(await ev("document.querySelectorAll('#reposList .whats-new').length>=1"), true);
assert.equal(await ev("document.querySelector('#reposList .whats-new-body').textContent.includes('Major rewrite')"), true);
const lockSelector = '#reposList [data-repo="owner/lockedrepo"] [data-action="toggle-lock"]';
const lockState = () => ev('checkLockState()');
await ev("window.checkLockState = () => { const b = document.querySelector(" + JSON.stringify(lockSelector) + "); const p = b.closest('[data-repo]').querySelector('.lock-pill'); return {button:b.textContent,title:b.title,aria:b.getAttribute('aria-label'),pill:p ? p.textContent : null}; }");
const lockedUI = await lockState();
assert.equal(lockedUI.pill, 'Version Locked');
assert.equal(lockedUI.button, 'Unlock Version');
assert.ok(lockedUI.title.startsWith('Unlock Version'));
assert.ok(lockedUI.aria.startsWith('Unlock Version for '));
await click(lockSelector);
await waitFor("checkLockState().button === 'Lock Version' && checkLockState().pill === null");
const unlockedUI = await lockState();
assert.ok(unlockedUI.title.startsWith('Lock Version'));
assert.ok(unlockedUI.aria.startsWith('Lock Version for '));
await click(lockSelector);
await waitFor("checkLockState().button === 'Unlock Version' && checkLockState().pill === 'Version Locked'");
assert.equal(await ev("document.getElementById('exportReposBtn')!==null && document.getElementById('importReposToggleBtn')!==null"), true);


// v2.00 theme switcher, persistence across reload, and clean header checks
const hdrText = await ev("document.querySelector('header').textContent");
assert.equal(/9095|Port\s+\d+|http:\/\/|SECURE\s+CHANNEL|ENCRYPTED/i.test(hdrText), false, 'Header must not show port, URL, or fake encryption badge: ' + hdrText);
assert.equal(await ev("document.documentElement.getAttribute('data-theme')"), 'crimson');
await click('#nav-settings');
await waitFor("document.querySelectorAll('#themePicker .theme-card').length===6");
await click('#themePicker [data-action="set-theme"][data-value="ceramic"]');
assert.equal(await ev("document.documentElement.getAttribute('data-theme')"), 'ceramic');
assert.equal(await ev("localStorage.getItem('seu_theme')"), 'ceramic');
await click('#themePicker [data-action="set-theme"][data-value="industrial"]');
assert.equal(await ev("document.documentElement.getAttribute('data-theme')"), 'industrial');
await send('Page.reload');
await waitFor("document.getElementById('hdrBadge') && document.getElementById('hdrBadge').textContent==='v2.0.1'");
assert.equal(await ev("document.documentElement.getAttribute('data-theme')"), 'industrial');
await click('#nav-settings');
await waitFor("document.querySelector('#themePicker [data-value=\"industrial\"]').classList.contains('active')");
// Custom theme builder create, persist across reload, and delete
await click('#toggleThemeBuilderBtn');
await waitFor("document.getElementById('themeBuilderBox').style.display==='flex'");
await ev("(()=>{const n=document.getElementById('tbName');n.value='Cyber Mint';n.dispatchEvent(new Event('input'));})()");
await click('#saveCustomThemeBtn');
await waitFor("document.querySelector('#customThemesGrid [data-value=\"cyber-mint\"]')!==null");
assert.equal(await ev("localStorage.getItem('seu_theme')"), 'cyber-mint');
await send('Page.reload');
await waitFor("document.getElementById('hdrBadge') && document.getElementById('hdrBadge').textContent==='v2.0.1'");
await click('#nav-settings');
await waitFor("!!(document.querySelector('#customThemesGrid [data-value=\"cyber-mint\"]') && document.querySelector('#customThemesGrid [data-value=\"cyber-mint\"]').classList.contains('active'))");
await click('#customThemesGrid [data-action="delete-theme"][data-value="cyber-mint"]');
await waitFor("document.querySelector('#customThemesGrid [data-value=\"cyber-mint\"]')===null");

await click('#themePicker [data-action="set-theme"][data-value="crimson"]');
assert.equal(await ev("document.documentElement.getAttribute('data-theme')"), 'crimson');

assert.equal(await ev("document.documentElement.scrollWidth<=window.innerWidth"), true, 'horizontal overflow');
assert.deepEqual(errors, []);
console.log('[PASS] Chrome v2.0.1: Community A-Z/search/categories/pagination/versions/favourites, My Repos pinned favourites/lock/whats-new/export, and Explore release picker work on mobile');
}
main().then(()=>{ws.close();chrome.kill();process.exit(0);},e=>{console.error(e);try{ws.close();}catch{}chrome&&chrome.kill();process.exit(1);});
