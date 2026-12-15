// Override emdawnwebgpu's full-heap setBindGroup arguments. Firefox rejects
// large ArrayBufferViews before applying the supplied offset/count (Mozilla
// bug 2022805). Dynamic offsets are tiny; use the sequence overload so neither
// the Wasm heap's size nor its backing buffer reaches the browser binding.
// Loaded after emdawnwebgpu by cmake/nodehammer_webgpu_port.py.
addToLibrary({
  wgpuComputePassEncoderSetBindGroup__deps: ['$WebGPU'],
  wgpuComputePassEncoderSetBindGroup: (passPtr, groupIndex, groupPtr, count, offsetsPtr) => {
    var pass = WebGPU.getJsObject(passPtr);
    var group = WebGPU.getJsObject(groupPtr);
    if (count === 0) {
      pass.setBindGroup(groupIndex, group);
    } else {
      var start = offsetsPtr >>> 2;
      pass.setBindGroup(groupIndex, group, Array.from(HEAPU32.subarray(start, start + count)));
    }
  },
  wgpuRenderPassEncoderSetBindGroup: 'wgpuComputePassEncoderSetBindGroup',
  wgpuRenderBundleEncoderSetBindGroup: 'wgpuComputePassEncoderSetBindGroup',
});
