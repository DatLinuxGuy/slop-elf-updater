#!/usr/bin/env node
/* Execute the web UI script against a small DOM to test repository controls. */
const fs = require('fs');
const vm = require('vm');
const path = require('path');
const assert = require('assert');

const html = fs.readFileSync(path.join(__dirname, '..', 'web', 'index.html'), 'utf8');
const script = html.match(/<script[^>]*>([\s\S]*?)<\/script>/)[1];

class Element {
  constructor(id = '') {
    this.id = id;
    this.disabled = false;
    this.textContent = '';
    this.innerHTML = '';
    this.value = '';
    this.checked = true;
    this.dataset = {};
    this.style = {};
    this.className = '';
    this.classList = { add() {}, remove() {}, contains() { return false; } };
  }
  addEventListener() {}
  closest() { return this; }
}

const elements = new Map();
function el(id) {
  if (!elements.has(id)) elements.set(id, new Element(id));
  return elements.get(id);
}
el('clearReposConfirm').style.display = 'none';

let repos = [{ full_name: 'Swordpdf/ps5-fgng', label: 'FG NG', installed: true,
               installed_file: 'local/fgng/fg-ng.elf', disk_files: ['local/fgng/fg-ng.elf'] }];
const calls = [];
let failSave = false;
let listener;
const context = {
  console, setTimeout: () => 0, clearTimeout() {}, encodeURIComponent,
  document: {
    getElementById: el,
    querySelectorAll() { return []; },
    addEventListener(type, fn) { if (type === 'click') listener = fn; }
  },
  window: { addEventListener() {} },
  confirm() { return true; },
  fetch: async (url, opts = {}) => {
    const method = opts.method || 'GET';
    const body = opts.body ? JSON.parse(opts.body) : {};
    calls.push({ url, method, body });
    let data = { ok: true };
    let status = 200;
    const exists = name => repos.some(r => r.full_name.toLowerCase() === name.toLowerCase());
    if (url === '/api/status') {
      data = { ok: true, version: '1.0.9', url: 'http://ps5:9095', payload_dir: '/data/pldmgr/payloads',
               payload_manager_dir: '/data/pldmgr/payloads', settings: { payload_dir: '/data/pldmgr/payloads' } };
    } else if (url === '/api/repos' && method === 'GET') {
      data = { ok: true, repos: repos.slice() };
    } else if (url === '/api/repos' && method === 'POST') {
      if (failSave) { status = 500; data = { ok: false, error: 'save failed' }; }
      else { repos.push({ full_name: body.url }); }
    } else if (url === '/api/repos?all=1' && method === 'DELETE') {
      repos = [];
    } else if (url.startsWith('/api/repos?repo=') && method === 'DELETE') {
      const name = decodeURIComponent(url.split('repo=')[1]);
      repos = repos.filter(r => r.full_name.toLowerCase() !== name.toLowerCase());
    } else if (url.startsWith('/api/github/release')) {
      const name = decodeURIComponent(url.split('url=')[1]);
      data = { ok: true, full_name: name, tag_name: 'v1.0.1', total_assets: 1, saved: exists(name),
               elves: [{ name: 'ps5-fg-ng-1.0.1.elf', download_url: 'https://example.invalid/a.elf',
                         size: 10, installed: true, install_status: 'older', disk_file: 'local/fgng/ps5-fg-ng-1.0.0.elf' }] };
    } else if (url === '/api/release-disk') {
      data = { ok: true, elves: [] };
    }
    return { ok: status < 400, status, text: async () => JSON.stringify(data) };
  }
};
vm.createContext(context);
vm.runInContext(script, context);
const run = code => vm.runInContext(code, context);
const flush = () => new Promise(resolve => setImmediate(resolve));

function click(action, value = '') {
  const b = new Element();
  b.dataset = { action, value };
  listener({ target: b });
}

(async () => {
  await flush();
  const save = el('saveRepoBtn');
  await run("fetchRelease('swordpdf/ps5-fgng')");
  assert.equal(save.disabled, true);
  assert.equal(save.textContent, 'Already in My Repos');
  assert(el('assetsList').innerHTML.includes('Older version on PS5: local/fgng/ps5-fg-ng-1.0.0.elf'));
  console.log('[PASS] UI shows saved repository as disabled and displays older installed version');

  await run("fetchRelease('owner/new-repo')");
  assert.equal(save.disabled, false);
  failSave = true;
  await run('saveCurrentRepo()');
  assert.equal(save.disabled, false);
  failSave = false;
  await Promise.all([run('saveCurrentRepo()'), run('saveCurrentRepo()')]);
  await flush();
  assert.equal(save.disabled, true);
  assert.equal(save.textContent, 'Already in My Repos');
  assert.equal(calls.filter(c => c.url === '/api/repos' && c.method === 'POST').length, 2);
  console.log('[PASS] UI immediately disables Save after success and prevents duplicate saves');

  await run('loadRepos()');
  assert(el('reposList').innerHTML.includes('Installed on PS5'));
  await run("removeRepo('owner/new-repo')");
  assert(!repos.some(r => r.full_name === 'owner/new-repo'));
  assert.equal(save.disabled, false);
  await run("fetchRelease('owner/new-repo')");
  assert.equal(save.disabled, false);
  console.log('[PASS] UI displays disk-installed My Repos cards and removes individual repositories');

  click('ask-clear-repos');
  assert.equal(el('clearReposConfirm').style.display, 'block');
  assert.equal(repos.length, 1);
  click('cancel-clear-repos');
  assert.equal(el('clearReposConfirm').style.display, 'none');
  assert.equal(calls.filter(c => c.url === '/api/repos?all=1').length, 0);
  click('ask-clear-repos');
  await run('clearRepos()');
  assert.equal(repos.length, 0);
  assert.equal(el('clearReposBtn').disabled, true);
  console.log('[PASS] UI clears repository list only after confirmation');

  for (const dir of ['/data/pldmgr/payloads', '/data/etaHEN/payloads', '/data/payloads']) {
    assert(html.includes('data-action="set-dir" data-value="' + dir + '"'), dir);
    click('set-dir', dir);
    assert.equal(el('setPayloadDir').value, dir);
  }
  console.log('[PASS] UI folder presets select each payload directory');
})().catch(e => { console.error(e); process.exitCode = 1; });
