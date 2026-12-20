import * as THREE from 'three';
import { GLTFLoader } from 'three/addons/loaders/GLTFLoader.js';
import { MeshoptDecoder } from 'three/addons/libs/meshopt_decoder.module.js';
import { RoomEnvironment } from 'three/addons/environments/RoomEnvironment.js';

const reduced = matchMedia('(prefers-reduced-motion: reduce)').matches;
const DPR = Math.min(window.devicePixelRatio || 1, 1.75);
const page = document.querySelector('main.page');
const DEG = Math.PI / 180;
// WebGPU when the browser can actually hand out an adapter; WebGL2 is the fallback.
// Probing requestAdapter (not just navigator.gpu) catches blocklisted GPUs.
const backendReady = (async () => {
  try {
    if (navigator.gpu && (await navigator.gpu.requestAdapter())) { return 'wgpu'; }
  } catch (e) { /* fall through */ }
  return 'gles3';
})();
let BACKEND = 'gles3';
backendReady.then((b) => { BACKEND = b; });
const BACKEND_LABEL = { wgpu: 'WebGPU', gles3: 'WebGL2' };

// The site builder emits working publication links even without WebGL.
const grid = document.getElementById('grid');
const DETECTORS = Array.from(grid.querySelectorAll('a[data-model]'), (card) => ({
  ...JSON.parse(card.dataset.detector), id: card.dataset.model, url: new URL(card.href), card,
}));
const HERO_ORDER = [...DETECTORS].sort((a, b) => a.hero - b.hero).map((d) => d.id);
const fmt = (n) => n >= 10000 ? Math.round(n / 1000) + 'k' : n.toLocaleString('en-US');

// ── Shared renderer for hero + grid ──────────────────────────────────────────
const canvas = document.getElementById('gl');
const renderer = new THREE.WebGLRenderer({ canvas, antialias: true, alpha: true, powerPreference: 'high-performance' });
renderer.setPixelRatio(DPR);
renderer.toneMapping = THREE.ACESFilmicToneMapping;
renderer.toneMappingExposure = 1.05;
renderer.setClearColor(0x000000, 0);
const envTex = new THREE.PMREMGenerator(renderer).fromScene(new RoomEnvironment(renderer), 0.04).texture;

// ── Material effects: rim light, scan band, reveal sweep (all along the beam axis) ──
function makeFx(accent) {
  return {
    uRim: { value: 0.15 }, uRimColor: { value: new THREE.Color(accent) },
    uScan: { value: 0 }, uScanZ: { value: 0 }, uScanW: { value: 0.1 }, uScanColor: { value: new THREE.Color('#bff6ff') },
    uReveal: { value: -1e9 }, uRevealW: { value: 0.05 },
  };
}
function patchMaterial(mat, fx) {
  mat.envMap = null;
  mat.onBeforeCompile = (sh) => {
    Object.assign(sh.uniforms, fx);
    sh.vertexShader = sh.vertexShader
      .replace('#include <common>', '#include <common>\nvarying vec3 vNhW;')
      .replace('#include <project_vertex>', `#include <project_vertex>
        vec4 nhW = vec4(transformed, 1.0);
        #ifdef USE_INSTANCING
          nhW = instanceMatrix * nhW;
        #endif
        vNhW = (modelMatrix * nhW).xyz;`);
    sh.fragmentShader = sh.fragmentShader
      .replace('#include <common>', `#include <common>
        varying vec3 vNhW;
        uniform float uRim; uniform vec3 uRimColor;
        uniform float uScan; uniform float uScanZ; uniform float uScanW; uniform vec3 uScanColor;
        uniform float uReveal; uniform float uRevealW;`)
      .replace('#include <clipping_planes_fragment>', `#include <clipping_planes_fragment>
        if (vNhW.z > uReveal) discard;`)
      .replace('#include <emissivemap_fragment>', `#include <emissivemap_fragment>
        float nhF = pow(1.0 - clamp(abs(dot(normalize(normal), normalize(vViewPosition))), 0.0, 1.0), 2.2);
        totalEmissiveRadiance += uRimColor * nhF * uRim;
        float nhS = exp(-pow((vNhW.z - uScanZ) / uScanW, 2.0));
        totalEmissiveRadiance += uScanColor * nhS * uScan;
        float nhE = exp(-pow((vNhW.z - uReveal) / uRevealW, 2.0));
        totalEmissiveRadiance += uRimColor * nhE * 3.0;`);
  };
  mat.customProgramCacheKey = () => 'nh-fx-v1';
}

// ── Loading ──────────────────────────────────────────────────────────────────
const loader = new GLTFLoader();
loader.setMeshoptDecoder(MeshoptDecoder);
const bufCache = new Map();
function fetchPreview(id) {
  if (!bufCache.has(id)) {
    bufCache.set(id, fetch(`gallery/models/${id}.glb`).then((r) => { if (!r.ok) { throw new Error('HTTP ' + r.status); } return r.arrayBuffer(); }));
  }
  return bufCache.get(id);
}
const parseGlb = (buf) => new Promise((res, rej) => loader.parse(buf, '', res, rej));

const MONO = ['#3ee9ff', '#2bb8ff', '#6b8cff', '#a68cff', '#ff4fd8', '#ff7a8a', '#ffb547'];
// Wrap a parsed glTF scene: per-view materials with their own fx uniforms, and its bounds.
function prepareModel(gltfScene, det) {
  const root = new THREE.Group();
  root.add(gltfScene);
  root.updateMatrixWorld(true);
  const box = new THREE.Box3().setFromObject(root);
  const center = box.getCenter(new THREE.Vector3());
  const radius = box.getSize(new THREE.Vector3()).length() / 2;
  const fx = makeFx(det.accent);
  fx.uScanW.value = radius * 0.05;
  fx.uRevealW.value = radius * 0.03;
  const cache = new Map();
  const c = new THREE.Vector3(), tmpBox = new THREE.Box3();
  gltfScene.traverse((o) => {
    if (!o.isMesh) { return; }
    const src = Array.isArray(o.material) ? o.material[0] : o.material;
    let mat = cache.get(src);
    if (!mat) {
      mat = src.clone();
      patchMaterial(mat, fx);
      mat.envMapIntensity = 0.9;
      cache.set(src, mat);
    }
    if (det.mono) {
      // single-material geometry: colour each part by its distance from the beam
      mat = mat.clone(); patchMaterial(mat, fx);
      tmpBox.setFromObject(o).getCenter(c);
      const r = Math.hypot(c.x - center.x, c.y - center.y) / radius;
      mat.color.set(MONO[Math.min(MONO.length - 1, Math.floor(r * MONO.length * 1.3))]);
      mat.metalness = 0.35; mat.roughness = 0.45;
    }
    o.material = mat;
  });
  return { root, center, radius, zmin: box.min.z, zmax: box.max.z, fx, det };
}

function makeScene(withBackground) {
  const scene = new THREE.Scene();
  scene.environment = envTex;
  if (withBackground) { scene.background = new THREE.Color(withBackground); }
  scene.add(new THREE.HemisphereLight(0xbcd4ff, 0x10131c, 0.55));
  const key = new THREE.DirectionalLight(0xffffff, 1.5); key.position.set(3, 5, 4); scene.add(key);
  const rim = new THREE.DirectionalLight(0x6fe9ff, 0.9); rim.position.set(-4, 1, -3); scene.add(rim);
  return scene;
}

// Orbit pose, same convention as the viewer (docs/viewer-embed.md):
// eye = target + d·(cos p·sin y, sin p, cos p·cos y), +Y up. Angles in degrees.
function applyPose(cam, pose) {
  const y = pose.yaw * DEG, p = pose.pitch * DEG;
  cam.position.set(
    pose.target.x + pose.d * Math.cos(p) * Math.sin(y),
    pose.target.y + pose.d * Math.sin(p),
    pose.target.z + pose.d * Math.cos(p) * Math.cos(y));
  cam.up.set(0, 1, 0);
  cam.lookAt(pose.target);
}
const lerp = (a, b, t) => a + (b - a) * t;
const ease = (t) => (t < 0.5 ? 4 * t * t * t : 1 - Math.pow(-2 * t + 2, 3) / 2);
const clamp01 = (x) => Math.max(0, Math.min(1, x));
function lerpPose(a, b, t) {
  let dy = b.yaw - a.yaw; dy = ((dy + 540) % 360) - 180;
  return { target: a.target.clone().lerp(b.target, t), d: Math.exp(lerp(Math.log(a.d), Math.log(b.d), t)), yaw: a.yaw + dy * t, pitch: lerp(a.pitch, b.pitch, t), fov: lerp(a.fov, b.fov, t) };
}

// ── Views (hero + cards) ─────────────────────────────────────────────────────
const views = [];
function addView(el, opts) {
  const v = { el, scene: makeScene(opts.bg), camera: new THREE.PerspectiveCamera(opts.fov || 30, 1, 0.01, 1e5), model: null, hover: 0, hoverT: 0, mx: 0, my: 0, phase: Math.random() * 10, ...opts };
  views.push(v);
  return v;
}
function mountModel(v, model, reveal) {
  if (v.model) { v.scene.remove(v.model.root); }
  v.model = model;
  v.scene.add(model.root);
  v.revealStart = reveal && !reduced ? performance.now() : -1;
  model.fx.uReveal.value = v.revealStart < 0 ? 1e9 : model.zmin;
  v.camera.near = model.radius * 0.02; v.camera.far = model.radius * 40; v.camera.updateProjectionMatrix();
}

// Cards
const byId = new Map(DETECTORS.map((d) => [d.id, d]));
for (const d of DETECTORS) {
  const card = d.card;
  card.className = 'card';
  card.setAttribute('aria-haspopup', 'dialog');
  card.setAttribute('aria-label', `Open ${d.name} ${d.era} in nodehammer`);
  card.style.setProperty('--accent', d.accent);
  card.innerHTML = `
    <div class="view"><span class="loading">decoding preview…</span></div>
    <div class="tags"><span class="tag fac">${d.fac}</span><span class="tag">${d.imp}</span></div>
    <div class="info">
      <h3>${d.name}<small>${d.era}</small></h3>
      <p>${d.blurb}</p>
      <div class="nums"><span><b>${d.nodes.toLocaleString('en-US')}</b> placements</span><span><b>${fmt(d.tris)}</b> triangles</span></div>
      <div class="go"><span>Fly in with nodehammer</span><span>→</span></div>
    </div>`;
  const v = addView(card.querySelector('.view'), { kind: 'card', det: d, bg: 0x0b1120, fov: 30, card });
  d.view = v;
  card.addEventListener('pointermove', (e) => {
    const r = card.getBoundingClientRect();
    v.mx = (e.clientX - r.left) / r.width * 2 - 1; v.my = (e.clientY - r.top) / r.height * 2 - 1;
    card.style.setProperty('--mx', `${((v.mx + 1) * 50).toFixed(1)}%`);
    card.style.setProperty('--my', `${((v.my + 1) * 50 * 1.6).toFixed(1)}%`);
  });
  card.addEventListener('pointerenter', () => { v.hover = 1; warm(d); });
  card.addEventListener('pointerleave', () => { v.hover = 0; v.mx = 0; v.my = 0; });
  card.addEventListener('focus', () => { v.hover = 1; });
  card.addEventListener('blur', () => { v.hover = 0; });
  card.addEventListener('click', e => {
    if (!v.model || e.button || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
    e.preventDefault();
    openStage(d);
  });
  card.addEventListener('keydown', e => {
    if (e.key === ' ' && v.model) { e.preventDefault(); openStage(d); }
  });
}
// "your detector" card: a procedural wireframe barrel, no preview file
{
  const card = document.createElement('a');
  card.className = 'card byo';
  card.href = document.getElementById('appLink').href; card.target = '_blank'; card.rel = 'noopener';
  card.innerHTML = `
    <div class="view"></div>
    <div class="tags"><span class="tag fac">your geometry</span><span class="tag">.nhproj · NHB</span></div>
    <div class="info">
      <h3>Yours<small>drop a file</small></h3>
      <p>Drop a .nhproj archive or an NHB file and its config into nodehammer. It runs entirely in your browser.</p>
      <div class="go"><span>Open the app</span><span>↗</span></div>
    </div>`;
  grid.appendChild(card);
  const v = addView(card.querySelector('.view'), { kind: 'byo', bg: 0x0b1120, fov: 30 });
  const g = new THREE.Group();
  const layers = [[0.22, 1.6, '#5dff9e'], [0.45, 1.9, '#3ee9ff'], [0.7, 2.2, '#a68cff'], [0.95, 2.6, '#ff4fd8'], [1.25, 3.0, '#ffb547']];
  for (const [r, len, col] of layers) {
    const geo = new THREE.EdgesGeometry(new THREE.CylinderGeometry(r, r, len, 24, 4, true, 0, Math.PI * 1.5));
    const line = new THREE.LineSegments(geo, new THREE.LineBasicMaterial({ color: col, transparent: true, opacity: 0.65 }));
    line.rotation.x = Math.PI / 2; line.rotation.y = Math.PI * 0.25;
    g.add(line);
  }
  v.scene.add(g);
  v.byo = g;
  v.camera.position.set(3.6, 2.4, 4.2); v.camera.lookAt(0, 0, 0);
  card.addEventListener('pointerenter', () => { v.hover = 1; });
  card.addEventListener('pointerleave', () => { v.hover = 0; });
}

// Hero
const hero = addView(document.getElementById('heroView'), { kind: 'hero', bg: null, fov: 34 });
const tracks = makeTracks(hero.scene);
const heroModels = new Map();
let heroIdx = -1, heroSince = 0, heroSwap = null;
const HERO_HOLD = 9000;

// Lazy-load card previews when they come near the viewport.
const io = new IntersectionObserver((entries) => {
  for (const e of entries) {
    if (!e.isIntersecting) { continue; }
    io.unobserve(e.target);
    const v = views.find((x) => x.el === e.target);
    loadInto(v, v.det);
  }
}, { rootMargin: '400px' });
DETECTORS.forEach((d) => io.observe(d.view.el));

async function loadInto(v, d) {
  try {
    const buf = await fetchPreview(d.id);
    const gltf = await parseGlb(buf.slice(0));
    const model = prepareModel(gltf.scene, d);
    mountModel(v, model, true);
    v.el.querySelector('.loading')?.remove();
  } catch (err) {
    const l = v.el.querySelector('.loading');
    if (l) { l.textContent = 'preview failed to load · ' + err.message; }
  }
}
async function heroModel(id) {
  if (!heroModels.has(id)) {
    heroModels.set(id, fetchPreview(id).then((b) => parseGlb(b.slice(0))).then((g) => prepareModel(g.scene, byId.get(id))));
  }
  return heroModels.get(id);
}
async function heroNext() {
  // Keep a slow load from advancing the playlist again on the next frame.
  heroSince = Infinity;
  while (HERO_ORDER.length) {
    heroIdx = (heroIdx + 1) % HERO_ORDER.length;
    try {
      const model = await heroModel(HERO_ORDER[heroIdx]);
      heroSwap = { model, t0: performance.now() };
      if (!reduced) heroModel(HERO_ORDER[(heroIdx + 1) % HERO_ORDER.length]).catch(() => {});
      return;
    } catch {
      HERO_ORDER.splice(heroIdx, 1);
      heroIdx--;
    }
  }
}
heroNext();

// ── Particle tracks for the hero: helices from the IP in a solenoid field ───
function makeTracks(scene) {
  const N = 26, SEG = 96;
  const group = new THREE.Group();
  scene.add(group);
  const items = [];
  for (let i = 0; i < N; i++) {
    const geo = new THREE.BufferGeometry();
    geo.setAttribute('position', new THREE.BufferAttribute(new Float32Array((SEG + 1) * 3), 3));
    const mat = new THREE.LineBasicMaterial({ color: 0xffffff, transparent: true, opacity: 0, blending: THREE.AdditiveBlending, depthWrite: false });
    const line = new THREE.Line(geo, mat);
    line.frustumCulled = false;
    group.add(line);
    items.push({ line, geo, mat });
  }
  const vtx = new THREE.Mesh(new THREE.SphereGeometry(1, 16, 16), new THREE.MeshBasicMaterial({ color: 0xffffff, transparent: true, opacity: 0, blending: THREE.AdditiveBlending, depthWrite: false }));
  group.add(vtx);
  let t0 = -1e9, scale = 1, origin = new THREE.Vector3();
  function fire(model) {
    scale = model.radius; origin.copy(model.center);
    for (const it of items) {
      const charge = Math.random() < 0.5 ? -1 : 1;
      const pt = 0.25 + Math.pow(Math.random(), 2) * 3.0;        // curvature radius in units of the detector radius
      const phi0 = Math.random() * Math.PI * 2;
      const cotTheta = (Math.random() * 2 - 1) * 1.6;
      const R = pt * scale * 0.5, rMax = scale * (0.55 + Math.random() * 0.25);
      const a = it.geo.attributes.position.array;
      let n = 0;
      for (let k = 0; k <= SEG; k++) {
        const s = (k / SEG) * Math.PI * 1.2;                         // turning angle
        const x = R * (Math.sin(phi0 + charge * s) - Math.sin(phi0)) * charge;
        const y = -R * (Math.cos(phi0 + charge * s) - Math.cos(phi0)) * charge;
        const z = R * s * cotTheta;
        if (Math.hypot(x, y) > rMax || Math.abs(z) > scale * 0.9) { break; }
        a[k * 3] = origin.x + x; a[k * 3 + 1] = origin.y + y; a[k * 3 + 2] = origin.z + z; n = k + 1;
      }
      it.n = n;
      it.geo.attributes.position.needsUpdate = true;
      it.mat.color.set(charge < 0 ? 0x3ee9ff : 0xff4fd8);
    }
    vtx.position.copy(origin); vtx.scale.setScalar(scale * 0.02);
    t0 = performance.now();
  }
  function update(now) {
    const k = (now - t0) / 1000;
    for (const it of items) {
      it.geo.setDrawRange(0, Math.max(0, Math.floor(it.n * clamp01(k / 0.45))));
      it.mat.opacity = k < 0 ? 0 : 0.95 * (1 - clamp01((k - 1.0) / 1.0));
    }
    vtx.material.opacity = 0.9 * (1 - clamp01(k / 0.5));
  }
  return { fire, update, group };
}

// ── Stage: full-screen preview + live viewer iframe ──────────────────────────
const stage = document.getElementById('stage');
const backdrop = document.getElementById('backdrop');
const stageCanvas = document.getElementById('stageCanvas');
const sRenderer = new THREE.WebGLRenderer({ canvas: stageCanvas, antialias: true, powerPreference: 'high-performance' });
sRenderer.setPixelRatio(DPR);
sRenderer.toneMapping = THREE.ACESFilmicToneMapping;
sRenderer.toneMappingExposure = 1.05;
const sEnv = new THREE.PMREMGenerator(sRenderer).fromScene(new RoomEnvironment(sRenderer), 0.04).texture;
const sScene = makeScene(0x0b1120); sScene.environment = sEnv;
const sCam = new THREE.PerspectiveCamera(30, 1, 0.01, 1e5);
const statusEl = document.getElementById('status'), statusText = document.getElementById('statusText'), statusT = document.getElementById('statusT');
const fallbackEl = document.getElementById('fallback');
const btnCompare = document.getElementById('btnCompare');
const divider = document.getElementById('divider');
let S = null;        // active stage session

function cardPose(v, now) {
  const m = v.model;
  const sway = reduced ? 0 : Math.sin(now * 0.00022 + v.phase) * 16;
  return { target: m.center.clone(), d: m.radius / Math.sin((v.camera.fov / 2) * DEG) * (0.86 - 0.1 * ease(clamp01(v.hoverT))), yaw: 38 + sway + v.mx * 14 * v.hoverT, pitch: 24 - v.my * 9 * v.hoverT, fov: v.camera.fov };
}
function focusPose(m) {
  const fov = 55;
  // Fit the sphere to the narrower field of view before the stage expands.
  const aspect = window.innerWidth / window.innerHeight;
  const halfAngle = Math.atan(Math.tan(fov * DEG / 2) * Math.min(1, aspect));
  return { target: m.center.clone(), d: m.radius / Math.sin(halfAngle), yaw: 40, pitch: 22, fov };
}
function viewerCamera(pose, unit) {
  return {
    cameraTargetX: (pose.target.x / unit).toFixed(4), cameraTargetY: (pose.target.y / unit).toFixed(4), cameraTargetZ: (pose.target.z / unit).toFixed(4),
    cameraDistance: (pose.d / unit).toFixed(4), cameraYaw: pose.yaw.toFixed(3), cameraPitch: pose.pitch.toFixed(3), cameraProjection: 'perspective',
  };
}
function poseFromViewer(cam, unit) {
  return { target: new THREE.Vector3(cam.targetX * unit, cam.targetY * unit, cam.targetZ * unit), d: cam.distance * unit, yaw: cam.yawDeg, pitch: cam.pitchDeg, fov: 55 };
}
function pagesUrl(d, pose, embed = false) {
  // The publication's manifest selects the archive, including hashed ODD builds.
  const url = new URL(d.url);
  url.search = new URLSearchParams({
    angleCut: 1, booleanCut: 1, cutStart: 0, cutEnd: 90, ...viewerCamera(pose, d.unit),
    ...(embed ? { embed: 1, lock: 1, backend: BACKEND, pauseWhenUnfocused: 0 } : {}),
  });
  return url.href;
}
async function warm(d) {
  if (d.warm || navigator.connection?.saveData) return;
  d.warm = true;
  const backend = await backendReady;
  const prefetch = path => fetch(new URL(path, d.url), { priority: 'low' }).catch(() => {});
  for (const bundle of [backend, 'compute']) {
    prefetch(`nodehammer-${bundle}.wasm`);
    prefetch(`nodehammer-${bundle}.js`);
  }
  try {
    const response = await fetch(new URL('nh_manifest.json', d.url));
    const manifest = await response.json();
    if (manifest.archive) prefetch(manifest.archive);
  } catch { /* The viewer retries on launch. */ }
}

function openStage(d) {
  if (S) { return; }
  const v = d.view;
  if (!v.model) { return; }
  const now = performance.now();
  const from = cardPose(v, now);
  S = { d, v, phase: 'opening', t0: now, from, to: null, pose: from, presented: false, live: false, compare: false, split: 0.5, lastViewerPose: null };
  // The card is hidden while open. Move its model to the stage and back so
  // repeated visits never allocate another copy of the geometry.
  const model = v.model;
  v.revealStart = -1;
  model.fx.uReveal.value = 1e9;
  S.model = model;
  S.to = focusPose(model);
  sScene.add(model.root);
  sCam.near = model.radius * 0.02; sCam.far = model.radius * 40;

  document.getElementById('sFac').textContent = d.fac;
  document.getElementById('sFac').style.setProperty('--accent', d.accent);
  document.getElementById('sImp').textContent = d.imp;
  document.getElementById('sName').textContent = d.name;
  document.getElementById('sEra').textContent = `${d.era} · ${d.blurb}`;
  document.getElementById('sNums').innerHTML = `preview: simplified preset, ${fmt(d.tris)} triangles · live: ${d.preset}<br>drag to orbit · scroll to zoom · esc to close`;
  document.getElementById('pagesLink').href = pagesUrl(d, S.to);
  document.getElementById('btnPages').href = pagesUrl(d, S.to);
  statusEl.className = 'status'; statusText.textContent = 'flying in'; statusT.textContent = '';
  fallbackEl.classList.remove('on');
  btnCompare.disabled = true; btnCompare.setAttribute('aria-pressed', 'false');
  stage.classList.remove('compare', 'full', 'flash', 'loading');

  // start at the card's rectangle, then grow to the viewport
  const r = v.el.getBoundingClientRect();
  Object.assign(stage.style, { left: r.left + 'px', top: r.top + 'px', width: r.width + 'px', height: r.height + 'px' });
  stage.hidden = false;
  backdrop.classList.add('on');
  page.inert = true;
  document.body.style.overflow = 'hidden';
  requestAnimationFrame(() => requestAnimationFrame(() => {
    if (!S || S.v !== v || S.phase === 'closing' || S.phase === 'unfading') return;
    Object.assign(stage.style, { left: '0px', top: '0px', width: '100vw', height: CSS.supports('height', '100dvh') ? '100dvh' : '100%' });
    stage.classList.add('full');
    stage.focus({ preventScroll: true });
  }));
}

function startViewer() {
  // The real viewer, started only once the fly-in has settled: booting wasm,
  // tessellating and uploading in the same process as the animation stutters it.
  const d = S.d;
  S.phase = 'loading'; S.lt0 = performance.now(); S.backend = BACKEND;
  stage.classList.add('loading');
  statusText.textContent = 'Preparing live view';
  statusT.textContent = '0 s';
  const frame = document.createElement('iframe');
  frame.title = `${d.name} in nodehammer`;
  frame.allow = 'fullscreen';
  frame.src = pagesUrl(d, S.to, true);
  if (d.url.origin === location.origin) {
    frame.addEventListener('load', () => {
      frame.contentDocument?.addEventListener('keydown', onEscape);
    });
  }
  stage.insertBefore(frame, stage.querySelector('.scan'));
  S.frame = frame;
}

function present() {
  // Called once the fly-in has finished and the viewer has drawn its first frame.
  S.live = true;
  stage.classList.remove('loading');
  S.frame.classList.add('shown');
  stage.classList.add('flash');
  statusEl.className = 'status live';
  statusText.textContent = `live · ${S.d.preset} · nodehammer ${BACKEND_LABEL[S.backend]}`;
  statusT.textContent = `first frame after ${((S.presentedAt - S.lt0) / 1000).toFixed(1)} s`;
  fallbackEl.classList.remove('on');
  btnCompare.disabled = false;
}

addEventListener('message', (ev) => {
  if (!S?.frame || ev.source !== S.frame.contentWindow || ev.origin !== S.d.url.origin) return;
  const m = ev.data;
  if (!['nh:ScenePresented', 'nh:CameraChanged', 'nh:CameraResponse'].includes(m?.type)) return;
  const cam = m.camera;
  if (cam && cam.distance > 0 &&
      [cam.targetX, cam.targetY, cam.targetZ, cam.distance, cam.yawDeg, cam.pitchDeg].every(Number.isFinite)) {
    S.lastViewerPose = poseFromViewer(cam, S.d.unit);
    document.getElementById('btnPages').href = pagesUrl(S.d, S.lastViewerPose);
  }
  if (m.type === 'nh:ScenePresented') {
    S.presented = true; S.presentedAt = performance.now();
  } else if (m.type === 'nh:CameraResponse' && S.onCamera) {
    S.onCamera();
  }
});

function closeStage() {
  if (!S || S.onCamera || S.phase === 'unfading' || S.phase === 'closing') { return; }
  const finish = () => {
    if (!S) { return; }
    // Phase 1: hold the preview on the viewer's last camera and fade the live view out.
    S.phase = 'unfading';
    S.closeFrom = { ...(S.live && S.lastViewerPose ? S.lastViewerPose : S.pose) };
    S.pose = S.closeFrom;
    stage.classList.remove('compare', 'flash', 'loading');
    const visible = S.frame && S.frame.classList.contains('shown');
    if (S.frame) { S.frame.classList.remove('shown'); S.frame.style.pointerEvents = 'none'; }
    setTimeout(shrinkStage, visible && !reduced ? 750 : 0);
  };
  if (S.live && S.frame) {
    // ask the viewer where the user left the camera, so the preview takes over seamlessly
    S.onCamera = () => { S.onCamera = null; finish(); };
    S.frame.contentWindow.postMessage({ type: 'nh:GetCamera', requestId: 1 }, S.d.url.origin);
    const session = S;
    setTimeout(() => { if (S === session) S.onCamera?.(); }, 250);
  } else {
    finish();
  }
}
function shrinkStage() {
  // Phase 2, only once the live view is gone: drop the viewer, then fly back into the card.
  if (!S) { return; }
  if (S.frame) { S.frame.remove(); S.frame = null; }
  S.phase = 'closing'; S.ct0 = performance.now();
  const r = S.v.el.getBoundingClientRect();
  stage.classList.remove('full');
  Object.assign(stage.style, { left: r.left + 'px', top: r.top + 'px', width: r.width + 'px', height: r.height + 'px' });
  backdrop.classList.remove('on');
  setTimeout(teardown, reduced ? 0 : 1050);
}
function teardown() {
  if (!S) { return; }
  if (S.frame) { S.frame.remove(); }
  S.v.scene.add(S.model.root);
  stage.hidden = true;
  document.body.style.overflow = '';
  page.inert = false;
  const card = S.d.view.card;
  S = null;
  card?.focus({ preventScroll: true });
}
document.getElementById('sClose').addEventListener('click', closeStage);
backdrop.addEventListener('click', closeStage);
function onEscape(e) { if (e.key === 'Escape') closeStage(); }
addEventListener('keydown', onEscape);

btnCompare.addEventListener('click', () => {
  if (!S || !S.live) { return; }
  S.compare = !S.compare;
  btnCompare.setAttribute('aria-pressed', String(S.compare));
  stage.classList.toggle('compare', S.compare);
  applySplit();
});
function applySplit() {
  if (!S) { return; }
  const pct = (S.split * 100).toFixed(2);
  divider.style.left = pct + '%';
  document.getElementById('knob').setAttribute('aria-valuenow', Math.round(S.split * 100));
  if (S.frame) { S.frame.style.clipPath = S.compare ? `inset(0 0 0 ${pct}%)` : ''; }
}
{
  const knob = document.getElementById('knob');
  let dragging = false;
  knob.addEventListener('pointerdown', (e) => { dragging = true; knob.setPointerCapture(e.pointerId); });
  knob.addEventListener('pointermove', (e) => {
    if (!dragging || !S) { return; }
    const r = stage.getBoundingClientRect();
    S.split = Math.min(0.95, Math.max(0.05, (e.clientX - r.left) / r.width));
    applySplit();
  });
  knob.addEventListener('lostpointercapture', () => { dragging = false; });
  knob.addEventListener('keydown', (e) => {
    if (!S) { return; }
    if (e.key === 'ArrowLeft') { S.split = Math.max(0.05, S.split - 0.05); applySplit(); }
    if (e.key === 'ArrowRight') { S.split = Math.min(0.95, S.split + 0.05); applySplit(); }
  });
  knob.tabIndex = 0;
}

function stageFrame(now) {
  if (!S || !S.model) { return; }
  const w = stage.clientWidth, h = stage.clientHeight;
  const sz = sRenderer.getSize(new THREE.Vector2());
  if (sz.x !== w || sz.y !== h) { sRenderer.setSize(w, h, false); }
  const m = S.model;
  if (S.phase === 'opening') {
    const k = clamp01((now - S.t0) / (reduced ? 1 : 1500));
    S.pose = lerpPose(S.from, S.to, ease(k));
    m.fx.uRim.value = lerp(0.9, 0.12, ease(k));
    m.fx.uScan.value = 0;
    if (k >= 1) { startViewer(); }
  } else if (S.phase === 'loading') {
    // loading indicator on the preview itself: a scan band sweeping along the beam axis
    const el = (now - S.lt0) / 1000;
    m.fx.uScan.value = reduced ? 0 : Math.min(1, el * 2) * 1.3;
    m.fx.uScanZ.value = lerp(m.zmin, m.zmax, (el * 0.55) % 1);
    m.fx.uRim.value = 0.12 + 0.18 * (0.5 + 0.5 * Math.sin(el * 4));
    const seconds = Math.floor(el);
    if (!S.presented && seconds !== S.elapsedSeconds) {
      S.elapsedSeconds = seconds;
      statusT.textContent = seconds + ' s';
    }
    if (el > 30 && !S.presented) { fallbackEl.classList.add('on'); }
    if (S.presented) { S.phase = 'live'; m.fx.uScan.value = 0; m.fx.uRim.value = 0.12; present(); }
  } else if (S.phase === 'live') {
    // keep the preview under the live view in step with the user's orbiting
    if (S.lastViewerPose) { S.pose = lerpPose(S.pose, S.lastViewerPose, 0.35); }
    if (!S.compare && now - S.presentedAt > 800) return;
  } else if (S.phase === 'closing') {
    const k = clamp01((now - S.ct0) / (reduced ? 1 : 1000));
    const back = cardPose(S.v, now);
    S.pose = lerpPose(S.closeFrom, back, ease(k));
    m.fx.uRim.value = lerp(0.12, 0.15, k);
    m.fx.uScan.value = 0;
  }
  sCam.fov = S.pose.fov; sCam.aspect = w / Math.max(1, h); sCam.updateProjectionMatrix();
  applyPose(sCam, S.pose);
  sRenderer.render(sScene, sCam);
}

// ── Frame loop ───────────────────────────────────────────────────────────────
const size = new THREE.Vector2();
let lastNow = performance.now();
function frame(now) {
  requestAnimationFrame(frame);
  const dt = Math.min(0.05, (now - lastNow) / 1000); lastNow = now;
  // The full-screen stage covers the entire grid. Leave the GPU to the viewer.
  if (S && S.phase !== 'opening' && S.phase !== 'closing') {
    stageFrame(now);
    return;
  }
  const W = canvas.clientWidth, H = canvas.clientHeight;
  renderer.getSize(size);
  if (size.x !== W || size.y !== H) { renderer.setSize(W, H, false); }

  // hero bookkeeping: swap models with a warp, fire an event every few seconds
  if (heroSwap) {
    const k = clamp01((now - heroSwap.t0) / 700);
    if (hero.model && hero.model !== heroSwap.model) {
      hero.model.root.scale.setScalar(Math.max(0.0001, 1 - ease(k)));
      hero.model.root.rotation.y = ease(k) * 1.2;
      if (k >= 1) { hero.model.root.scale.setScalar(1); hero.model.root.rotation.y = 0; mountModel(hero, heroSwap.model, true); }
    } else {
      mountModel(hero, heroSwap.model, true);
    }
    if (hero.model === heroSwap.model) {
      heroSince = now; heroSwap = null;
      const d = hero.model.det;
      document.getElementById('heroName').textContent = `${d.name} · ${d.era}`;
      document.getElementById('heroFac').textContent = `${d.fac} · ${d.imp}`;
      tracks.fire(hero.model);
      hero.nextFire = now + 2600;
    }
  } else if (hero.model && !reduced && HERO_ORDER.length > 1 && now - heroSince > HERO_HOLD) {
    heroNext();
  }
  if (hero.model && !reduced && now > (hero.nextFire || Infinity)) { tracks.fire(hero.model); hero.nextFire = now + 2600 + Math.random() * 900; }
  tracks.update(now);
  document.getElementById('heroBar').style.width = reduced ? '0' : (clamp01((now - heroSince) / HERO_HOLD) * 100).toFixed(1) + '%';

  renderer.setScissorTest(false);
  renderer.setClearColor(0x000000, 0);
  renderer.clear();
  renderer.setScissorTest(true);
  for (const v of views) {
    const r = v.el.getBoundingClientRect();
    if (r.bottom < 0 || r.top > H || r.right < 0 || r.left > W || r.width < 2) { continue; }
    if (S && S.model && v === S.v) { continue; }          // the stage owns it while open
    v.hoverT += (v.hover - v.hoverT) * (1 - Math.exp(-dt * 7));
    const left = r.left, bottom = H - r.bottom;
    renderer.setViewport(left, bottom, r.width, r.height);
    renderer.setScissor(left, bottom, r.width, r.height);
    if (v.bg !== null && v.bg !== undefined) { renderer.setClearColor(v.bg, 1); } else { renderer.setClearColor(0x000000, 0); }
    renderer.clear();
    v.camera.aspect = r.width / r.height;

    if (v.kind === 'byo') {
      const t = now * 0.001;
      v.byo.rotation.z = reduced ? 0 : t * (0.25 + v.hoverT * 0.9);
      v.byo.children.forEach((c, i) => { c.scale.setScalar(1 + v.hoverT * 0.08 * i); c.material.opacity = 0.35 + 0.5 * (0.5 + 0.5 * Math.sin(t * 2.2 - i * 0.7)) * (0.4 + v.hoverT * 0.6); });
      v.camera.updateProjectionMatrix();
      renderer.render(v.scene, v.camera);
      continue;
    }
    const m = v.model;
    if (!m) { continue; }
    if (v.revealStart >= 0) {
      const k = clamp01((now - v.revealStart) / 1700);
      m.fx.uReveal.value = k >= 1 ? 1e9 : lerp(m.zmin - m.radius * 0.05, m.zmax + m.radius * 0.1, ease(k));
      if (k >= 1) { v.revealStart = -1; }
    }
    let pose;
    if (v.kind === 'hero') {
      const t = now * 0.001;
      const breathe = reduced ? 0 : (0.5 - 0.5 * Math.cos(t * 0.7));
      m.fx.uRim.value = 0.25 + 0.35 * breathe;
      m.fx.uScan.value = reduced ? 0 : 1.1;
      m.fx.uScanZ.value = lerp(m.zmin, m.zmax, (t * 0.18) % 1);
      pose = { target: m.center.clone(), d: m.radius / Math.sin((v.camera.fov / 2) * DEG) * 0.9, yaw: 38 + (reduced ? 0 : Math.sin(t * 0.16) * 24), pitch: 20 + (reduced ? 0 : Math.sin(t * 0.11) * 6), fov: v.camera.fov };
    } else {
      m.fx.uRim.value = 0.12 + v.hoverT * 1.1;
      m.fx.uScan.value = v.hoverT * 1.4;
      m.fx.uScanZ.value = lerp(m.zmin, m.zmax, ((now * 0.00045) + v.phase) % 1);
      pose = cardPose(v, now);
    }
    v.camera.fov = pose.fov; v.camera.updateProjectionMatrix();
    applyPose(v.camera, pose);
    renderer.render(v.scene, v.camera);
  }
  stageFrame(now);
}
requestAnimationFrame(frame);
