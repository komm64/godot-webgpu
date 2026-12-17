'use strict';
(async function play() {
  const base = new URL('../../../', location.href);
  const [build, sample, mode] = location.pathname.slice(base.pathname.length).split('/');
  const token = location.hash.slice(1);
  const send = (type, value) => parent.postMessage(
    {type, token, value, at: performance.timeOrigin + performance.now()}, location.origin);
  const failed = error => send('failure', String(error?.message ?? error).slice(0, 280));
  const assets = Bench.assets(build, sample);
  if (!assets || parent === window || !token) return;
  window.addEventListener('error', event => failed(event.message || 'Runner error'));
  window.addEventListener('unhandledrejection', event => failed(event.reason));
  // Observe only this disposable player, not the top-level page.
  if (globalThis.GPUAdapter) {
    const request = GPUAdapter.prototype.requestDevice;
    GPUAdapter.prototype.requestDevice = function (...args) {
      const pending = request.apply(this, args);
      pending.then(device => {
        device.addEventListener('uncapturederror', e => failed(e.error));
        device.lost.then(info => {
          if (info.reason !== 'destroyed') failed('GPU device lost: ' + info.message);
        });
      }, failed);
      return pending;
    };
  }
  const forwardWarning = console.warn.bind(console);
  console.warn = (...args) => {
    forwardWarning(...args);
    if (/WebGPU mini: unsupported/i.test(args.join(' '))) failed(args.join(' '));
  };
  // Neither startGame() nor a canvas creation proves that a scene was drawn.
  window.__benchPostDraw = () => {
    send('draw', {width:canvas.width, height:canvas.height});
    delete window.__benchPostDraw;
  };
  const canvas = document.getElementById('canvas');
  function loadScript(name) {
    return new Promise((resolve, reject) => {
      const tag = document.createElement('script');
      tag.onload = resolve;
      tag.onerror = () => reject(Error('Could not load ' + name));
      tag.src = name;
      document.head.append(tag);
    });
  }
  try {
    const sw = navigator.serviceWorker;
    if (sw?.controller?.scriptURL !== new URL('worker.js',base).href) {
      throw Error('The benchmark worker does not control this run. Reload and try again.');
    }
    sw.addEventListener('message', event => {
      if (event.source !== sw.controller || event.data?.type !== 'lab-asset') return;
      const {name, error, mode:actual} = event.data;
      if (error || actual !== mode) return failed(error || 'Cache mode mismatch');
      if (Object.hasOwn(assets,name)) send('asset',name);
    });
    if (build === 'b54r2') {
      window.webgpuMiniSpatialShaders = true;
      await loadScript('translator.js');
    }
    await loadScript('index.js');
    // The early and candidate JS shells can probe WebGL2 even for a WebGPU-only run.
    const missing = Engine.getMissingFeatures({threads:false, webgpu:true})
      .filter(text => build === 'r17' || !text.startsWith('WebGL2 - '));
    if (missing.length) throw Error(missing.join(', '));
    // Pin the engine window as well as the HTML canvas. Older WebGPU display
    // servers can otherwise resize the surface to the project's own dimensions.
    const fileSizes = Object.fromEntries(Object.entries(assets).map(([key, asset]) => [key, asset.bytes]));
    const engine = new Engine({
      executable:'index', mainPack:'index.pck', canvas, canvasResizePolicy:0, focusCanvas:false,
      renderingDriver:'webgpu', persistentPaths:[], gdextensionLibs:[],
      args:['--rendering-method', 'mobile', '--rendering-driver', 'webgpu', '--resolution', canvas.width+'x'+canvas.height],
      fileSizes,
      onPrintError(...args) {
        const text = args.join(' ');
        console.error(text);
        if (/^\s*(?:SCRIPT ERROR|ERROR|FATAL|EXCEPTION|PANIC|ABORT)|WebGPU mini: unsupported/i.test(text)) failed(text);
      },
      onExit: code => failed('Engine exited (' + code + ')'),
    });
    await engine.startGame();
    send('started');
  } catch (error) {
    failed(error);
  }
})();
