'use strict';
const $ = id => document.getElementById(id);
const root = new URL('./', location.href);
const play = new URL('play/' + LAB.revision + '/', root);
const builds = Object.keys(LAB.builds);
const rows = [];
const now = () => performance.timeOrigin + performance.now();
const seconds = ms => Number.isFinite(ms) ? (ms/1000).toFixed(3) + ' s' : '—';
let selected = Object.keys(LAB.samples)[0];
let ready = false, busy = false, active = null, round = 0;
let cached = {};
const runCount = builds.length * 2;
const sweep = runCount === 6 ? 'Run all six' : 'Run all ' + runCount;
const guidance = 'Choose Fresh to fill the lab cache, or use “' + sweep + '”.';
function status(message, error = false) {
  $('status').textContent = message;
  $('status').classList.toggle('error', error);
}
function link(url, text) {
  const a = document.createElement('a');
  a.textContent = text;
  a.href = url;
  a.target = '_blank';
  a.rel = 'noopener';
  return a;
}
function renderControls() {
  for (const button of $('samples').children) {
    button.setAttribute('aria-pressed', String(button.value === selected));
    button.disabled = busy;
  }
  for (const button of $('arms').querySelectorAll('button')) {
    const {build, mode} = button.dataset;
    const warmMissing = mode === 'warm' && !cached[build];
    button.disabled = !ready || busy || warmMissing;
    button.textContent = warmMissing ? 'Run fresh first' : '▶  ' + LAB.builds[build].name;
    button.setAttribute('aria-label', LAB.builds[build].name + (mode === 'warm' ? ' cached' : ' fresh'));
  }
  $('pair').disabled = !ready || busy;
  $('clear').disabled = !window.caches || busy;
  $('manual').disabled = !active?.recorded || active.batch || !!active.row.manual || active.failed;
  $('stop').disabled = !active;
  $('csv').disabled = rows.length === 0;
  $('reset').disabled = !rows.length || busy;
}
async function refreshCache() {
  const sample = selected;
  const state = {};
  try {
    const store = await caches.open(Bench.cache(root));
    for (const build of builds) {
      const files = Object.values(Bench.assets(build,sample));
      state[build] = (await Promise.all(files.map(x => store.match(new URL(x.file,root))))).every(Boolean);
    }
  } catch { /* Keep cached buttons disabled if storage is unavailable. */ }
  if (selected === sample) {
    cached = state;
    renderControls();
  }
}
function select(id) {
  selected = id;
  cached = {};
  const sample = LAB.samples[id];
  $('title').textContent = sample.title;
  $('source').href = 'https://github.com/godotengine/godot-demo-projects/tree/' + LAB.demoRef + '/' + sample.source;
  $('source').target = '_blank';
  $('source').rel = 'noopener';
  $('credits').replaceChildren(link('./credits/godot.txt','Godot license'),link('./credits/engine-notices.txt','Engine notices'),
    link('./credits/r1-license.txt','.1 license'),link('./credits/r1-copyright.txt','.1 notices'));
  sample.credits.forEach((path,i) => $('credits').append(link(path, 'Sample notice ' + (i + 1))));
  for (const arm of builds) {
    const size = Object.values(Bench.assets(arm,id)).reduce((n,file) => n + file.bytes,0);
    $('size-' + arm).textContent = (size / (1024*1024)).toFixed(1) + ' MiB';
  }
  $('time').textContent = '';
  if (ready) status(guidance);
  renderControls();
  refreshCache();
}
function historyTable() {
  $('results').replaceChildren();
  $('empty').hidden = rows.length > 0;
  $('nrows').textContent = rows.length ? ' · ' + rows.length : '';
  for (const row of [...rows].reverse()) {
    const tr = document.createElement('tr');
    for (const text of [row.number, LAB.samples[row.sample].title, LAB.builds[row.build].name,
      row.mode === 'warm' ? 'Cached' : 'Fresh', row.files, seconds(row.draw), seconds(row.manual), row.result]) {
      const td = document.createElement('td');
      td.textContent = text;
      tr.append(td);
    }
    $('results').append(tr);
  }
  renderControls();
}
function stop(reason = '') {
  const a = active;
  if (!a) return;
  active = null;
  clearTimeout(a.timeout);
  clearTimeout(a.batchTimer);
  clearInterval(a.clock);
  a.frame.remove();
  if (reason) {
    if (/adapter not found|no webgpu adapter|webgpu unavailable/i.test(reason)) {
      $('availability').textContent = 'No WebGPU adapter';
      $('availability').classList.add('error');
    }
    a.row.draw = null;
    a.row.manual = null;
    a.row.result = reason;
    $('time').textContent = '';
    status(reason, true);
  } else {
    status('Sample closed. Your result is in the table.');
  }
  if (!a.recorded) rows.push(a.row);
  historyTable();
  a.resolve(!reason ? 'ok' : ['Stopped', 'Tab hidden'].includes(reason) ? 'abort' : 'failed');
}
function accept(a) {
  if (a !== active || a.recorded || !a.draw || a.files.size !== a.expected.size) return;
  if (document.hidden) return stop('Tab hidden');
  a.recorded = true;
  a.row.draw = a.draw;
  a.row.result = 'Scene signal';
  rows.push(a.row);
  $('time').textContent = seconds(a.draw);
  status(a.batch ? a.prefix + 'Scene signal received.' : LAB.samples[selected].controls + ' · Mark when it responds, then Stop.');
  clearTimeout(a.timeout);
  clearInterval(a.clock);
  historyTable();
  if (a.batch) a.batchTimer = setTimeout(() => stop(), 1000);
}
window.addEventListener('message', event => {
  const a = active;
  if (!a || event.source !== a.frame.contentWindow || event.origin !== location.origin || event.data?.token !== a.token) return;
  const {type,value,at} = event.data;
  if (type === 'failure') return stop('Failed: ' + value);
  if (type === 'asset' && a.expected.has(value)) {
    a.files.add(value);
    a.row.files = a.files.size + '/' + a.expected.size;
    if (!a.recorded) status(a.prefix + 'Verified ' + a.row.files + ' core files.');
  }
  if (type === 'started' && !a.recorded) status(a.prefix + 'Engine started. Waiting for the scene…');
  if (type === 'draw' && !a.draw) {
    if (value.width !== 1280 || value.height !== 720) return stop('Canvas resolution mismatch: ' + value.width + ' × ' + value.height);
    if (!Number.isFinite(at) || at <= a.start || at > now() + 10) return stop('Clock mismatch');
    a.draw = at - a.start;
  }
  accept(a);
});
document.addEventListener('visibilitychange', () => {
  if (document.hidden && active && (!active.recorded || active.batch)) stop('Tab hidden');
  else if (document.hidden && active && !active.row.manual) {
    active.failed = true;
    renderControls();
  }
});
function once(build,mode,batch,index) {
  if (document.hidden) { status('Keep this tab visible.', true); return 'abort'; }
  return new Promise(resolve => {
    const token = crypto.randomUUID();
    const prefix = (batch ? (index+1) + '/' + runCount + ' · ' : '') + LAB.builds[build].name + ' · ' + (mode === 'warm' ? 'Cached' : 'Fresh') + ': ';
    const expected = new Set(Object.keys(Bench.assets(build,selected)));
    const row = {number:rows.length+1, sample:selected, build, mode, files:'0/' + expected.size,
      draw:null, manual:null, result:'', when:new Date().toISOString()};
    status(prefix + 'Loading…');
    const start = now();
    const frame = document.createElement('iframe');
    frame.title = LAB.samples[selected].title + ' · ' + LAB.builds[build].name;
    frame.allow = 'fullscreen; autoplay; gamepad';
    frame.src = new URL(build + '/' + selected + '/' + mode + '/#' + token, play);
    const a = active = {frame, token, start, files:new Set(), expected, row, resolve, batch, prefix};
    a.timeout = setTimeout(() => stop('Timeout: scene or asset signal missing'), 180000);
    a.clock = setInterval(() => { $('time').textContent = seconds(now() - start); },100);
    $('screen').append(frame);
    $('time').textContent = '0.000 s';
    renderControls();
  });
}
async function exclusive(action) {
  if (busy) return;
  busy = true;
  renderControls();
  try {
    await navigator.locks.request(Bench.cache(root), {ifAvailable:true}, async lock => {
      if (!lock) return status('Another lab tab is running. Stop it before using this tab.',true);
      await action();
    });
  } catch (error) {
    if (active) stop('Launch failed');
    status(error.message, true);
  } finally {
    await refreshCache();
    busy = false;
    renderControls();
  }
}
function batch() {
  return exclusive(async () => {
    const completedFresh = new Set();
    let failures = 0;
    for (const [i,[arm,mode]] of Bench.sequence(builds,round).entries()) {
      if (mode === 'warm' && !completedFresh.has(arm)) {
        const expected = Object.keys(Bench.assets(arm,selected)).length;
        rows.push({number:rows.length+1, sample:selected, build:arm, mode,
          files:'0/' + expected, draw:null, manual:null, result:'Skipped: fresh run did not pass',
          when:new Date().toISOString()});
        failures++;
        historyTable();
        continue;
      }
      const result = await once(arm, mode, true, i);
      if (result === 'abort') return;
      if (result === 'ok' && mode === 'cold') completedFresh.add(arm);
      if (result === 'failed') failures++;
    }
    round++;
    status(failures ? (runCount-failures) + '/' + runCount + ' runs passed. See history for failures.'
      : runCount + ' runs complete. The build order rotates next time.', !!failures);
  });
}
function csv() {
  const lines = [['run','utc','sample','build','mode','verified_files','scene_draw_ms','manual_playable_ms','result','pck_sha256','engine_ref','revision']];
  for (const r of rows) lines.push([r.number,r.when,r.sample,r.build,r.mode,r.files,
    r.draw?.toFixed(3),r.manual?.toFixed(3),r.result,LAB.samples[r.sample].pck.sha256,LAB.builds[r.build].ref,LAB.revision]);
  const quote = v => '"' + String(v ?? '').replaceAll('"','""') + '"';
  const url = URL.createObjectURL(new Blob([lines.map(line => line.map(quote).join(',')).join('\r\n')],{type:'text/csv'}));
  const a = document.createElement('a');
  a.href = url;
  a.download = 'godot-webgpu-' + LAB.revision + '.csv';
  a.click();
  setTimeout(() => URL.revokeObjectURL(url),30000);
}
async function setup() {
  $('count').textContent = Object.keys(LAB.samples).length;
  for (const [id,sample] of Object.entries(LAB.samples)) {
    const button = document.createElement('button');
    const kind = sample.source.split('/')[0];
    button.value = id;
    button.innerHTML = '<span class="kind" data-kind="' + kind + '">' + kind.toUpperCase() + '</span><b>' + sample.title + '</b><small>' + sample.description + '</small>';
    button.addEventListener('click', () => select(id));
    $('samples').append(button);
  }
  for (const build of builds) {
    const arm = LAB.builds[build];
    const line = document.createElement('div');
    line.className = 'row';
    const label = document.createElement('b');
    const size = document.createElement('small');
    const variant = document.createElement('small');
    label.textContent = arm.name;
    size.id = 'size-' + build;
    variant.textContent = arm.variant;
    label.append(variant,size);
    line.append(label);
    for (const mode of ['cold','warm']) {
      const btn = document.createElement('button');
      btn.dataset.build = build;
      btn.dataset.mode = mode;
      btn.addEventListener('click', () => exclusive(() => once(build,mode,false,0)));
      line.append(btn);
    }
    $('arms').append(line);
  }
  $('pins').textContent = builds.map(id => {
    const b = LAB.builds[id];
    return b.name + ' ' + b.kind + ': ' + b.ref.slice(0,12);
  }).join(' · ') + ' · Demo projects: ' + LAB.demoRef.slice(0,12);
  $('pair').textContent = sweep;
  $('pair').onclick = batch;
  $('manual').onclick = () => {
    if (!active?.recorded || active.failed || active.row.manual || active.batch) return;
    active.row.manual = now() - active.start;
    status('Playable marked at ' + seconds(active.row.manual) + '. Press Stop when finished.');
    historyTable();
  };
  $('stop').onclick = () => stop(active?.recorded && !active.batch ? '' : 'Stopped');
  $('csv').onclick = csv;
  $('reset').onclick = () => { rows.length = 0; historyTable(); };
  $('clear').onclick = () => exclusive(async () => {
    const deleted = await caches.delete(Bench.cache(root));
    status(deleted ? 'Lab cache cleared. Results kept.' : 'Lab cache is already empty.');
  });
  select(selected);
  if (!window.isSecureContext || !navigator.serviceWorker || !window.caches || !navigator.locks) {
    throw Error('Open on HTTPS or localhost in a browser with service workers, Cache Storage and Web Locks enabled.');
  }
  if (!navigator.gpu) throw Error('This browser does not expose WebGPU. Try a compatible browser and GPU.');
  const reg = await navigator.serviceWorker.register(new URL('worker.js',play), {scope:play.href});
  const worker = reg.installing || reg.waiting || reg.active;
  if (!worker) throw Error('The lab worker could not install.');
  if (worker.state !== 'activated') await new Promise((resolve,reject) => {
    const timer = setTimeout(() => reject(Error('Lab worker timed out. Reload and try again.')),15000);
    const check = () => {
      if (worker.state === 'activated') { clearTimeout(timer); resolve(); }
      if (worker.state === 'redundant') { clearTimeout(timer); reject(Error('Lab worker could not activate.')); }
    };
    worker.addEventListener('statechange',check);
    check();
  });
  ready = true;
  $('availability').textContent = 'WebGPU API detected';
  status(guidance);
  renderControls();
}
setup().catch(error => {
  $('availability').textContent = 'Setup required';
  $('availability').classList.add('error');
  status(error.message,true);
  renderControls();
});
