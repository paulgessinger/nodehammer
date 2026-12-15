// Exercise the emdawnwebgpu overrides without a GPU, including a Wasm-sized
// heap beyond Firefox's WebIDL limit and pointers with the high bit set.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

let library;
const calls = [];
const group = {};
const pass = {
  setBindGroup(...args) {
    // Model the browser rejecting the full heap before offset/count apply.
    assert.ok(!ArrayBuffer.isView(args[2]), 'must use the sequence overload');
    calls.push(args);
  },
};
const context = vm.createContext({
  addToLibrary(value) { library = value; },
  WebGPU: { getJsObject(ptr) { return ptr === 1 ? pass : ptr === 2 ? group : undefined; } },
  HEAPU32: new Uint32Array(new ArrayBuffer(2 ** 31 + 65536)),
});
vm.runInContext(fs.readFileSync(path.join(__dirname, '../src/web/webgpu_bindings.js'), 'utf8'), context);
for (const name of ['wgpuComputePassEncoderSetBindGroup',
                    'wgpuRenderPassEncoderSetBindGroup',
                    'wgpuRenderBundleEncoderSetBindGroup']) {
  const fn = typeof library[name] === 'string' ? library[library[name]] : library[name];
  for (const ptr of [16, 2 ** 31 + 16]) {
    context.HEAPU32.set([256, 768, 999], ptr / 4);
    // Wasm i32 arguments reach JS as signed numbers, even for pointers.
    fn(1, 3, 2, 2, ptr | 0);
    const args = calls.pop();
    assert.equal(args.length, 3);
    assert.equal(args[0], 3);
    assert.equal(args[1], group);
    assert.deepEqual(Array.from(args[2]), [256, 768]);
  }
  fn(1, 0, 0, 0, 0);
  assert.deepEqual(calls.pop(), [0, undefined]);
}
// Heap views are replaced on Wasm memory growth: never retain the old view.
context.HEAPU32 = new Uint32Array([0, 512]);
library.wgpuComputePassEncoderSetBindGroup(1, 0, 2, 1, 4);
assert.deepEqual(Array.from(calls.pop()[2]), [512]);
console.log('WebGPU dynamic-offset bindings passed');

// Also inspect the actual Closure output in CI: a unit check alone cannot
// detect emdawnwebgpu overwriting our library during linking.
if (process.argv[2]) {
  const bundle = fs.readFileSync(process.argv[2], 'utf8');
  // Closure emits simple identifiers for the group and index. Check both
  // known call shapes explicitly so nested calls cannot hide extra arguments.
  const calls = bundle.split(/\.setBindGroup\s*\(/).slice(1);
  const noOffsets = /^\s*[\w$]+\s*,\s*[\w$]+\s*\)/;
  const offsets = /^\s*[\w$]+\s*,\s*[\w$]+\s*,\s*Array\.from\(/;
  assert.ok(calls.some(call => offsets.test(call)), 'missing dynamic-offset override');
  for (const call of calls) {
    assert.ok(noOffsets.test(call) || offsets.test(call),
              'unexpected setBindGroup arguments: ' + call.slice(0, 100));
  }
  console.log('Built WebGPU bindings passed');
}
