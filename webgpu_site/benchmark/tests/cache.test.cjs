'use strict';
const {test} = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const {createHash} = require('node:crypto');
const path = require('node:path');
const vm = require('node:vm');
const root = new URL('https://test.invalid/example/godot-webgpu/');
const scope = root.href + 'play/abc/';
function fixture() {
  const body = 'immutable-bytes';
  const sha256 = createHash('sha256').update(body).digest('hex');
  const asset = {file:'data/' + sha256 + '.pck', bytes:body.length, sha256};
  const LAB = {
    builds:{r1:{assets:{'index.js':asset,'index.side.wasm':asset}},b54r2:{assets:{'index.js':asset,'translator.js':asset}},r17:{assets:{'index.js':asset}}},
    samples:{dodge:{pck:asset}},
  };
  const reqs = [], slots = new Map();
  const store = {
    match(url) { return slots.get(url.href)?.clone(); },
    put(url,response) { slots.set(url.href,response); },
  };
  const context = {LAB, URL, Response, crypto, caches:{async open(name){
    assert.equal(name,'godot-webgpu:startup-lab:v1:/example/godot-webgpu/');
    return store;
  }}, fetch(url, options) {
    reqs.push({url,options});
    assert.equal(options.cache,'no-store');
    assert.equal(options.redirect,'error');
    return new Response(body);
  }};
  vm.createContext(context);
  vm.runInContext(fs.readFileSync(path.resolve(__dirname,'../ui/common.js'),'utf8'),context);
  return {context, bench:context.Bench, reqs, slots, asset, body};
}
test('only intercepts known package paths inside this exact play scope', () => {
  const {bench,asset} = fixture();
  assert.equal(bench.parse(scope, scope+'r17/dodge/cold/index.pck').asset,asset);
  assert.equal(bench.parse(scope, scope+'b54r2/dodge/warm/translator.js').mode,'warm');
  for (const bad of ['r17/dodge/cold/translator.js','r17/other/cold/index.pck','r17/dodge/cold/index.audio.worklet.js',
      'r17/dodge/hot/index.wasm','__proto__/dodge/cold/index.pck','r17/dodge/cold/toString','r17/dodge/cold/index.js?q=1',
      'r17/dodge/cold/index.html']) assert.equal(bench.parse(scope, scope+bad),null);
  assert.equal(bench.parse(scope, root.href+'elsewhere/r17/dodge/cold/index.pck'),null);
});
test('cold bypasses an existing hit; warm never downloads; roots cannot overlap', async () => {
  const {bench,asset,reqs,body} = fixture();
  assert.notEqual(bench.cache(root),bench.cache(new URL('other-app/',root)));
  for (const mode of ['cold','warm','cold','warm']) assert.equal(await (await bench.load(asset,mode,root)).text(),body);
  assert.equal(reqs.length,2);
});
test('warm miss is not silently converted into a new network trial', async () => {
  const {bench,asset,reqs} = fixture();
  await assert.rejects(bench.load(asset,'warm',root),/missing/);
  assert.equal(reqs.length,0);
});
test('corrupt hit and network HTML instead of Wasm are rejected', async () => {
  const {bench,asset,slots,context,reqs} = fixture();
  slots.set(new URL(asset.file,root).href,new Response('x'.repeat(asset.bytes)));
  await assert.rejects(bench.load(asset,'warm',root),/Hash mismatch/);
  assert.equal(reqs.length,0);
  context.fetch = () => new Response('<html>404</html>');
  await assert.rejects(bench.load(asset,'cold',root),/Size mismatch/);
});
test('storage write failure is surfaced; no false warm status', async () => {
  const {bench,asset,context} = fixture();
  context.caches.open = () => ({put: async () => {throw Error('Quota exceeded');}});
  await assert.rejects(bench.load(asset,'cold',root),/Quota/);
});
test('shader and wasm MIME types do not depend on Pages defaults',async () => {
  const {bench,asset} = fixture();
  for (const [ext, mime] of [['wasm','application/wasm'],['js','text/javascript']]) {
    const response = await bench.load({...asset,file:asset.file+'.'+ext},'cold',root);
    assert.equal(response.headers.get('Content-Type'),mime);
    assert.equal(response.headers.get('Cache-Control'),'no-store');
  }
});

test('the early official dlink side module is covered by the same explicit cache modes', () => {
  const {bench,asset} = fixture();
  for (const mode of ['cold','warm']) {
    const task = bench.parse(scope, scope+'r1/dodge/'+mode+'/index.side.wasm');
    assert.equal(task.asset,asset);
    assert.equal(task.mode,mode);
  }
  assert.equal(bench.parse(scope, scope+'r17/dodge/warm/index.side.wasm'),null);
});

test('three consecutive sweeps balance all engine positions and have a real warm-up', () => {
  const {bench} = fixture();
  const ids = ['r1','r17','b54r2'];
  for (let i=0; i<3; i++) {
    const sequence = bench.sequence(ids,i);
    assert.equal(sequence.length,6);
    const cold = Array.from(sequence.slice(0,3), ([id,mode]) => {
      assert.equal(mode,'cold');
      return id;
    });
    const warm = Array.from(sequence.slice(3), ([id,mode]) => {
      assert.equal(mode,'warm');
      return id;
    });
    assert.deepEqual(cold,[...ids.slice(i),...ids.slice(0,i)]);
    assert.deepEqual(warm,[...cold].reverse());
  }
  assert.deepEqual(ids,['r1','r17','b54r2']);
});
