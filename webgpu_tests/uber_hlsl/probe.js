// Injected before the page loads (CDP Page.addScriptToEvaluateOnNewDocument).
// Logs one small "WEBGPU_PROBE {json}" console line per shader module and
// render pipeline, and keeps module WGSL in window.__probeWgsl for later reads.
(() => {
  if (typeof GPUDevice === 'undefined') return;
  const ids = new WeakMap();
  const wgsl = (window.__probeWgsl = {});
  let nextModule = 0;
  let nextPipeline = 0;
  const log = obj => console.log('WEBGPU_PROBE ' + JSON.stringify(obj));
  function fnv(text) {
    let h = 0x811c9dc5;
    for (let i = 0; i < text.length; i++) h = Math.imul(h ^ text.charCodeAt(i), 0x01000193) >>> 0;
    return h.toString(16).padStart(8, '0');
  }
  const proto = GPUDevice.prototype;
  const createModule = proto.createShaderModule;
  proto.createShaderModule = function (desc) {
    const module = createModule.call(this, desc);
    const id = nextModule++;
    const code = String((desc && desc.code) || '');
    const hash = fnv(code);
    if (!(hash in wgsl)) wgsl[hash] = code;
    ids.set(module, id);
    log({ method: 'createShaderModule', id, label: (desc && desc.label) || '', hash, length: code.length });
    return module;
  };
  const constants = c => (c ? Object.fromEntries(Object.entries(c).sort((a, b) => Number(a[0]) - Number(b[0]))) : {});
  function summary(desc, method) {
    const v = desc.vertex || {};
    const f = desc.fragment || null;
    return {
      method,
      seq: nextPipeline++,
      label: desc.label || '',
      layout: desc.layout && desc.layout.label !== undefined ? desc.layout.label || 'unlabeled' : String(desc.layout),
      vertex: {
        module: ids.get(v.module),
        entryPoint: v.entryPoint,
        constants: constants(v.constants),
        buffers: (v.buffers || []).map(b => b && {
          arrayStride: b.arrayStride,
          stepMode: b.stepMode || 'vertex',
          attributes: (b.attributes || []).map(a => [a.shaderLocation, a.format, a.offset]),
        }),
      },
      fragment: f && {
        module: ids.get(f.module),
        entryPoint: f.entryPoint,
        constants: constants(f.constants),
        targets: (f.targets || []).map(t => t && { format: t.format, blend: !!t.blend, writeMask: t.writeMask }),
      },
      primitive: desc.primitive || {},
      depthStencil: desc.depthStencil ? { format: desc.depthStencil.format, depthWriteEnabled: desc.depthStencil.depthWriteEnabled, depthCompare: desc.depthStencil.depthCompare } : null,
      multisample: desc.multisample || {},
    };
  }
  for (const method of ['createRenderPipeline', 'createRenderPipelineAsync']) {
    const original = proto[method];
    proto[method] = function (desc) {
      log(summary(desc, method));
      return original.call(this, desc);
    };
  }
})();
