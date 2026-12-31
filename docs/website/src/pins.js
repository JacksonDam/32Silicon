// A field of pins that rise into pictures. The section in the middle of the screen names the picture in data-pins.
import {makeLine, PIN_PARTS} from './line.js';

const W = 64, H = 40, RISE = 3.4;
let opened = false;

const VERTEX = `#version 300 es
precision highp float;
layout(location=0) in vec3 corner; layout(location=1) in vec3 normal; layout(location=2) in vec2 cell;
uniform mat4 view; uniform vec2 shift; uniform sampler2D field; uniform float work; uniform float time; uniform vec3 pointer; uniform vec4 rings[4];
out vec3 n; out vec2 face; out vec2 at; out float up; out float top; out float tint; out float shade; out float glow;
${PIN_PARTS}
vec4 pin(vec2 c) {
  vec2 p = c + vec2(${W / 2}., ${H / 2}.);
  if (p.x < 0. || p.y < 0. || p.x >= ${W}. || p.y >= ${H}.) return vec4(0.);
  return texelFetch(field, ivec2(p), 0);
}
float height(vec2 c) {
  float h = pin(c).r * 1.25 * ${RISE.toFixed(1)};
  h += .16 * (1. + sin(c.x * .21 + time * .9) * sin(c.y * .26 - time * .7));
  vec2 d = c - pointer.xy;
  h += pointer.z * 1.7 * exp(-dot(d, d) / 16.);
  h += track(c);
  for (int i = 0; i < 4; i++) {
    float r = distance(c, rings[i].xy) - rings[i].z;
    h += rings[i].w * exp(-r * r / 5.);
  }
  return h;
}
void main() {
  float h = height(cell);
  vec4 here = pin(cell);
  tint = max(here.g, belt.x * step(abs(cell.y), 8.) * smoothstep(3., 9., cell.x));
  float near = (height(cell + vec2(1, 0)) + height(cell - vec2(1, 0)) + height(cell + vec2(0, 1)) + height(cell - vec2(0, 1))) / 4.;
  float hidden = 0.;
  for (int k = 1; k < 5; k++) hidden = max(hidden, height(cell + vec2(-.8, .6) * float(k)) - h - float(k) * .55);
  shade = clamp(near - h, 0., 2.) * .16 + smoothstep(0., 1.6, hidden) * .34 + (belt.x > 0. ? shadow(cell) * .55 : 0.);
  glow = belt.x * work * exp(-max(0., length(max(abs(cell) - 7., 0.))) * .34);
  up = corner.z * h; top = h; n = normal; at = cell;
  face = normal.z > .5 ? corner.xy : vec2(abs(normal.x) > .5 ? corner.y : corner.x, .5);
  vec4 p = view * vec4(cell + corner.xy * mix(1.02, .9, corner.z), up - 1. + corner.z, 1.);
  p.xy += shift * p.w;
  gl_Position = p;
}`;

const FRAGMENT = `#version 300 es
precision highp float;
in vec3 n; in vec2 face; in vec2 at; in float up; in float top; in float tint; in float shade; in float glow;
uniform vec3 paper; uniform vec3 body; uniform vec3 depth; uniform float night; uniform vec2 reach; uniform vec4 calm;
out vec4 color;
vec3 brand(float t) {
  vec3 a = vec3(.27, .65, 1.), b = vec3(.40, .33, 1.), c = vec3(.86, .28, .68), d = vec3(1., .47, .33);
  return t < .4 ? mix(a, b, t / .4) : t < .72 ? mix(b, c, (t - .4) / .32) : mix(c, d, (t - .72) / .28);
}
void main() {
  float raised = smoothstep(.45, 2.2, top);
  vec3 light = brand(clamp((at.x + 24.) / 56. * .8 + (12. - at.y) / 34. * .28, 0., 1.));
  vec3 quiet = mix(body, depth, night > .5 ? .0 : raised * .55);
  vec3 lit = mix(quiet, light, raised * tint);
  vec3 c;
  if (n.z > .5) {
    float edge = max(abs(face.x), abs(face.y));
    c = lit * (1. - shade * (night > .5 ? 1.2 : .8));
    c += (night > .5 ? .10 : .16) * raised * smoothstep(.34, .48, edge) * step(edge, .49);
    c += night * raised * tint * .06;
  } else {
    float side = n.x < -.5 ? .80 : n.y < -.5 ? .62 : .5;
    float down = smoothstep(-.4, 2.6, up);
    c = mix(mix(depth, light * .55, tint * raised), lit, down) * mix(side, 1., .12);
    c = mix(mix(body, depth, night > .5 ? .8 : .42), c, smoothstep(.1, 1., top));
    c += light * tint * raised * (1. - down) * .22;
  }
  c += light * glow * (night > .5 ? .55 : .35);
  float far = smoothstep(.62, 1., length(at / reach));
  far = max(far, .93 * smoothstep(calm.x, calm.y, dot(gl_FragCoord.xy, calm.zw)));
  color = vec4(mix(c, paper, far), 1.);
}`;

function draw(paint) {
  const big = document.createElement('canvas'), small = document.createElement('canvas');
  big.width = W * 6; big.height = H * 6; small.width = W; small.height = H;
  const b = big.getContext('2d', {willReadFrequently: true}), s = small.getContext('2d', {willReadFrequently: true});
  s.imageSmoothingQuality = 'high';
  return time => {
    b.setTransform(1, 0, 0, 1, 0, 0);
    b.fillStyle = '#000'; b.fillRect(0, 0, big.width, big.height);
    b.setTransform(6, 0, 0, 6, W * 3, H * 3);
    b.fillStyle = b.strokeStyle = '#fff'; b.lineCap = b.lineJoin = 'round';
    paint(b, time);
    s.drawImage(big, 0, 0, W, H);
    const from = s.getImageData(0, 0, W, H).data, out = new Float32Array(W * H);
    for (let i = 0; i < out.length; i++) out[i] = from[i * 4] / 255;
    return out;
  };
}
const grey = v => `rgb(${v * 255} ${v * 255} ${v * 255})`;

// push ebp; mov ebp, esp; sub esp, 24; movss xmm0, [ebp+8]; fld dword [ebp+12] ...
const CODE = [0xe5895518, 0x83ec180f, 0xf30f1045, 0x08d9450c, 0xdec9f30f, 0x5945f88b, 0x4d1085c9, 0x7e1a8b55, 0x148b048a, 0x0faf4518,
  0x894485e8, 0x4139d17c, 0xf0d945f8, 0xd95dfcf3, 0x0f1045fc, 0xf30f5805, 0x20310000, 0x8b45e883, 0xc4185dc3, 0x9090f30f];

const PICTURES = {
  line: {tint: 0, tilt: [-.74, -.12, -.17, .9], paint() {}},
  code: {tint: 1, moving: 110, paint(c, time) {
    const first = Math.floor(time / 330);
    for (let row = 0; row < 13; row++) {
      const word = CODE[(first + row) % CODE.length];
      for (let bit = 0; bit < 32; bit++) {
        c.fillStyle = grey(word >>> (31 - bit) & 1 ? .85 : .08);
        c.fillRect(-24 + bit * 1.5, -19.5 + row * 3, 1, 2);
      }
    }
  }},
  cube: {tint: 1, moving: 1, paint(c, time) {
    const a = time / 1900, b = .62, corners = [];
    for (const x of [-1, 1]) for (const y of [-1, 1]) for (const z of [-1, 1]) {
      const u = x * Math.cos(a) - z * Math.sin(a), w = x * Math.sin(a) + z * Math.cos(a);
      const v = y * Math.cos(b) - w * Math.sin(b), d = y * Math.sin(b) + w * Math.cos(b);
      corners.push([u * 11.5 * (1 + d * .1), v * 11.5 * (1 + d * .1), d]);
    }
    const faces = [[0, 1, 3, 2], [4, 5, 7, 6], [0, 1, 5, 4], [2, 3, 7, 6], [0, 2, 6, 4], [1, 3, 7, 5]];
    faces.map(f => [f, f.reduce((s, i) => s + corners[i][2], 0)]).sort((p, q) => p[1] - q[1]).slice(3).forEach(([f]) => {
      c.beginPath(); f.forEach((i, k) => c[k ? 'lineTo' : 'moveTo'](corners[i][0], corners[i][1])); c.closePath();
      const [p, q, r] = f.map(i => corners[i]), [ax, ay, ad] = q.map((v, k) => v - p[k]), [bx, by, bd] = r.map((v, k) => v - p[k]);
      const area = ax * by - ay * bx || 1e-6, gx = (ad * by - bd * ay) / area, gy = (ax * bd - bx * ad) / area, g = gx * gx + gy * gy || 1e-6;
      const deep = to => [p[0] + gx * (to - p[2]) / g, p[1] + gy * (to - p[2]) / g];      // where on the face this depth lies
      const slope = c.createLinearGradient(...deep(-1.2), ...deep(1.7));
      slope.addColorStop(0, grey(.12)); slope.addColorStop(1, grey(1)); c.fillStyle = slope; c.fill();
      c.lineWidth = .8; c.strokeStyle = grey(.1); c.stroke();
    });
  }},
  pad: {tint: 1, paint(c) {
    c.fillStyle = grey(.72); c.beginPath();
    c.moveTo(-13, -11); c.bezierCurveTo(-21, -13, -25, 0, -25, 9); c.bezierCurveTo(-25, 17, -17, 16, -12, 7);
    c.lineTo(12, 7); c.bezierCurveTo(17, 16, 25, 17, 25, 9); c.bezierCurveTo(25, 0, 21, -13, 13, -11); c.closePath(); c.fill();
    c.fillStyle = grey(.06); c.fillRect(-15.5, -7, 3, 9); c.fillRect(-18.5, -4, 9, 3);
    c.fillStyle = grey(1); for (const [x, y] of [[14, -6.5], [14, 1.5], [10, -2.5], [18, -2.5]]) { c.beginPath(); c.arc(x, y, 1.75, 0, 7); c.fill(); }
  }},
};

function start(stage, canvas, gl, signal) {
  const still = matchMedia('(prefers-reduced-motion: reduce)'), dark = matchMedia('(prefers-color-scheme: dark)'), root = document.documentElement;
  const compile = (...texts) => {
    const program = gl.createProgram();
    texts.forEach((text, i) => {
      const s = gl.createShader(i ? gl.FRAGMENT_SHADER : gl.VERTEX_SHADER);
      gl.shaderSource(s, text); gl.compileShader(s); gl.attachShader(program, s);
      if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
    });
    gl.linkProgram(program);
    return program;
  };
  const line = makeLine(gl, compile), program = compile(VERTEX, FRAGMENT), pins = gl.createVertexArray();
  gl.useProgram(program); gl.bindVertexArray(pins);
  const at = name => gl.getUniformLocation(program, name);
  const u = Object.fromEntries(['view', 'shift', 'time', 'pointer', 'rings', 'belt', 'blocks', 'work', 'paper', 'body', 'depth', 'night', 'reach', 'calm'].map(k => [k, at(k)]));

  const verts = [];
  const quad = (n, ...p) => { for (const i of [0, 1, 2, 0, 2, 3]) verts.push(...p[i], ...n); };
  const o = .5;
  quad([0, 0, 1], [-o, -o, 1], [o, -o, 1], [o, o, 1], [-o, o, 1]);
  quad([0, -1, 0], [-o, -o, 0], [o, -o, 0], [o, -o, 1], [-o, -o, 1]);
  quad([1, 0, 0], [o, -o, 0], [o, o, 0], [o, o, 1], [o, -o, 1]);
  quad([-1, 0, 0], [-o, o, 0], [-o, -o, 0], [-o, -o, 1], [-o, o, 1]);
  const buffer = (data, use) => { const b = gl.createBuffer(); gl.bindBuffer(gl.ARRAY_BUFFER, b); gl.bufferData(gl.ARRAY_BUFFER, data, use); return b; };
  buffer(new Float32Array(verts), gl.STATIC_DRAW);
  gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 24, 0);
  gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 24, 12);
  const cells = gl.createBuffer();
  let count = 0;

  const field = gl.createTexture(), pixels = new Uint8Array(W * H * 4);
  gl.bindTexture(gl.TEXTURE_2D, field);
  for (const k of [gl.TEXTURE_MIN_FILTER, gl.TEXTURE_MAG_FILTER]) gl.texParameteri(gl.TEXTURE_2D, k, gl.NEAREST);
  gl.enable(gl.DEPTH_TEST);

  let wide = true, distance = 60, zoom = 1, shift = [0, 0], size = [0, 0];
  function fit() {
    const w = canvas.clientWidth, h = canvas.clientHeight, scale = Math.min(devicePixelRatio, 2);
    if (!w || w === size[0] && h === size[1]) return;
    size = [w, h]; canvas.width = w * scale; canvas.height = h * scale;
    gl.viewport(0, 0, canvas.width, canvas.height);
    wide = w > 860;
    const aspect = w / h;
    shift = wide ? [.47, .02] : [0, .42];
    zoom = 1 / Math.tan(.30);
    const share = wide ? .40 : .84;                        // of the width, for the 50 cells of a picture
    distance = 50 * zoom / aspect / (2 * share);
    const reach = wide ? [86, 58] : [42, 52], list = [];
    gl.uniform4fv(u.calm, wide ? [.50, .30, 1 / canvas.width, 0] : [.56, .44, 0, 1 / canvas.height]);   // quiet behind the text
    for (let y = -reach[1]; y < reach[1]; y++) for (let x = -reach[0]; x < reach[0]; x++)
      if (Math.hypot((x + .5) / reach[0], (y + .5) / reach[1]) < 1) list.push(x + .5, y + .5);
    count = list.length / 2;
    gl.bindBuffer(gl.ARRAY_BUFFER, cells); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(list), gl.STATIC_DRAW);
    gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 8, 0); gl.vertexAttribDivisor(2, 1);
    gl.uniform2fv(u.reach, reach); gl.uniform2fv(u.shift, shift);
    gl.useProgram(line.program);
    gl.uniform2fv(line.u.reach, reach);
    gl.uniform4fv(line.u.calm, wide ? [.54, .47, 1 / canvas.width, 0] : [.52, .44, 0, 1 / canvas.height]);
    line.from = wide ? -20 : -60;
    gl.useProgram(program);
  }

  const PLAIN = [.60, -.20, 0, 1], tilt = [...(PICTURES[stage.querySelector('[data-pins]')?.dataset.pins]?.tilt ?? PLAIN)], lean = [0, 0];
  function matrix() {
    const [cx, sx, cy, sy, cz, sz] = tilt.slice(0, 3).flatMap(a => [Math.cos(a), Math.sin(a)]), aspect = size[0] / size[1], away = distance * tilt[3];
    const near = 1, far = 400, a = (far + near) / (near - far), b = 2 * far * near / (near - far);
    const flat = [cy, sx * sy, -cx * sy, 0, cx, sx, sy, -sx * cy, cx * cy];  // columns of the turned field, before it is spun
    const r = [0, 1, 2].map(i => cz * flat[i] + sz * flat[i + 3]).concat([0, 1, 2].map(i => cz * flat[i + 3] - sz * flat[i]), flat.slice(6));
    const f = [zoom / aspect, zoom];
    const col = (x, y, z) => [f[0] * x, f[1] * y, a * z, -z];
    const m = [...col(r[0], r[1], r[2]), ...col(r[3], r[4], r[5]), ...col(r[6], r[7], r[8]), 0, 0, -a * away + b, away];
    inverse = (px, py) => {                                                  // screen to cell, on the plane of the field
      const x = (px - shift[0]) / f[0], y = (py - shift[1]) / f[1];
      const n = [r[6], r[7], r[8]], t = away * n[2] / (n[2] - (x * n[0] + y * n[1]));
      const p = [x * t, y * t, away - t];
      return [p[0] * r[0] + p[1] * r[1] + p[2] * r[2], p[0] * r[3] + p[1] * r[4] + p[2] * r[5]];
    };
    return m;
  }
  let inverse;

  const now = new Float32Array(W * H), speed = new Float32Array(W * H), color = new Float32Array(W * H), wait = new Float32Array(W * H);
  const spread = Float32Array.from({length: W * H}, () => Math.random());
  for (const p of Object.values(PICTURES)) p.read = draw(p.paint);
  let shown = null, goal = new Float32Array(W * H), read = -1e9, moment = 0;
  function show(name, way = 1) {
    if (!PICTURES[name] || shown === name) return;
    shown = name; read = -1e9;
    for (let i = 0; i < wait.length; i++) {
      const x = (i % W) / W, y = Math.floor(i / W) / H;
      wait[i] = ((way > 0 ? x : 1 - x) * .62 + (way > 0 ? y : 1 - y) * .3 + spread[i] * .16) * .75;
    }
  }
  function settle(dt) {
    const p = PICTURES[shown];
    if (moment - read > (p.moving || 1e9)) { goal = p.read(moment); read = moment; }
    for (let i = 0; i < now.length; i++) {
      if (wait[i] > 0) { wait[i] -= dt; } else {
        speed[i] += ((goal[i] - now[i]) * 130 - speed[i] * 15) * dt;
        now[i] += speed[i] * dt;
        color[i] += (p.tint - color[i]) * Math.min(1, dt * 7);
      }
    }
  }
  function upload() {
    for (let i = 0; i < now.length; i++) {
      const to = ((H - 1 - Math.floor(i / W)) * W + i % W) * 4;
      pixels[to] = Math.max(0, Math.min(1, now[i] / 1.25)) * 255; pixels[to + 1] = color[i] * 255;
    }
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, W, H, 0, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
  }

  function theme() {
    const css = getComputedStyle(document.documentElement);
    const rgb = name => css.getPropertyValue(name).trim().match(/[\da-f]{2}/gi).map(v => parseInt(v, 16) / 255);
    gl.uniform3fv(u.paper, rgb('--paper')); gl.uniform3fv(u.body, rgb('--pin')); gl.uniform3fv(u.depth, rgb('--pin-depth'));
    gl.uniform1f(u.night, dark.matches ? 1 : 0);
    gl.useProgram(line.program);
    gl.uniform3fv(line.u.paper, rgb('--paper')); gl.uniform1f(line.u.night, dark.matches ? 1 : 0);
    gl.useProgram(program);
    gl.clearColor(...rgb('--paper'), 1);
  }

  const pointer = [0, 0, 0], rings = [[0, 0, 0, 0], [0, 0, 0, 0], [0, 0, 0, 0], [0, 0, 0, 0]];
  let wanted = 0, spot = [0, 0], nextRing = 0;
  const place = e => { const b = canvas.getBoundingClientRect(); return [(e.clientX - b.left) / b.width * 2 - 1, 1 - (e.clientY - b.top) / b.height * 2]; };
  addEventListener('pointermove', e => {
    if (still.matches || !inverse) return;
    spot = place(e); wanted = 1;
    if (e.pointerType === 'mouse') { lean[0] = -spot[1] * .07; lean[1] = spot[0] * .10; }
  }, {passive: true, signal});
  addEventListener('pointerdown', e => {
    if (still.matches || !inverse || e.target.closest('a, button, input')) return;
    const [x, y] = inverse(...place(e));
    rings[nextRing = (nextRing + 1) % 3] = [x, y, 0, 1.5];
  }, {passive: true, signal});
  for (const kind of ['pointerup', 'pointercancel']) addEventListener(kind, e => { if (e.pointerType !== 'mouse') wanted = 0; }, {passive: true, signal});
  document.addEventListener('pointerleave', () => { wanted = 0; }, {signal});

  function frame(dt) {
    fit();
    const near = Math.min(1, dt * 5);
    const want = PICTURES[shown].tilt ?? PLAIN, view = (tilt.forEach((v, i) => { tilt[i] += (want[i] + (lean[i] ?? 0) - v) * near; }), matrix());
    gl.uniformMatrix4fv(u.view, false, view);
    const [x, y] = inverse(...spot);
    pointer[0] += (x - pointer[0]) * Math.min(1, dt * 12); pointer[1] += (y - pointer[1]) * Math.min(1, dt * 12);
    pointer[2] += (wanted - pointer[2]) * near;
    for (const r of rings) { r[2] += dt * 26; r[3] *= Math.exp(-dt * 1.9); }
    line.on = Math.min(1, Math.max(0, line.on + (shown === 'line' ? dt / 1.5 : -dt / .7)));
    if (line.on) {
      const before = line.turn;
      line.move(still.matches ? 0 : moment, pointer);
      if (line.turn > before && shown === 'line' && !still.matches) rings[3] = [0, 0, 7, 1.1];
      gl.uniform4fv(u.blocks, line.blocks);
    }
    gl.uniform3fv(u.belt, line.on ? line.belt : [0, 0, 0]); gl.uniform1f(u.work, line.pulse);
    settle(dt); upload();
    gl.uniform1f(u.time, still.matches ? 0 : moment / 1000);
    gl.uniform3fv(u.pointer, pointer); gl.uniform4fv(u.rings, rings.flat());
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.drawArraysInstanced(gl.TRIANGLES, 0, verts.length / 6, count);
    line.draw(view, shift);
    gl.useProgram(program); gl.bindVertexArray(pins);
  }

  const steps = [...stage.querySelectorAll('[data-pins]')];
  let last = 0, running = false, visible = true, begun = false, before = -1;
  function pick() {
    if (!begun) return;
    let best = 0, gap = 1e9;
    const eye = innerHeight * (wide ? .5 : .74);                               // on a phone the text is read below the picture
    steps.forEach((s, i) => { const a = s.firstElementChild.getBoundingClientRect(), b = s.lastElementChild.getBoundingClientRect(), d = Math.abs((a.top + b.bottom) / 2 - eye); if (d < gap) gap = d, best = i; });
    if (best !== before) { show(steps[best].dataset.pins, best >= before ? 1 : -1); before = best; if (still.matches) once(); }
  }
  function once() { wait.fill(0); goal = PICTURES[shown].read(0); read = 0; now.set(goal); speed.fill(0); color.fill(PICTURES[shown].tint); line.on = shown === 'line' ? 1 : 0; tilt.splice(0, 4, ...PICTURES[shown].tilt ?? PLAIN); frame(0); }
  function loop(t) {
    if (signal.aborted || !visible || document.hidden || still.matches) { running = false; return; }
    const dt = Math.min(.033, (t - last) / 1000); last = t; moment += dt * 1000;
    frame(dt); requestAnimationFrame(loop);
  }
  function run() { if (!running && !still.matches) { running = true; last = performance.now(); requestAnimationFrame(loop); } }
  function begin() { if (signal.aborted) return; opened = begun = true; root.classList.add('awake'); pick(); }

  theme(); fit();
  if (still.matches) { begin(); once(); }
  else if (opened) { begin(); run(); }
  else { show(steps[0].dataset.pins); run(); setTimeout(begin, 500); }
  addEventListener('scroll', pick, {passive: true, signal});
  addEventListener('resize', () => { size = [0, 0]; if (still.matches) once(); }, {signal});
  dark.addEventListener('change', () => { theme(); if (still.matches) once(); }, {signal});
  still.addEventListener('change', () => still.matches ? once() : run(), {signal});
  document.addEventListener('visibilitychange', run, {signal});
  const seen = new IntersectionObserver(([e]) => { visible = e.isIntersecting; if (visible) run(); });
  seen.observe(canvas); signal.addEventListener('abort', () => seen.disconnect());
  canvas.parentElement.classList.add('ready');
}

export function startPins(stage) {
  const host = stage.querySelector('.pins'), canvas = document.createElement('canvas'), off = new AbortController();
  const root = document.documentElement, gl = canvas.getContext('webgl2', {antialias: true, alpha: false, powerPreference: 'low-power'});
  host.append(canvas);
  if (!gl) root.classList.add('awake');
  else document.fonts.load('800 36px Inter').finally(() => {
    if (off.signal.aborted) return;
    try { start(stage, canvas, gl, off.signal); } catch (e) { console.warn(e); root.classList.add('awake'); }
  });
  return () => {
    off.abort(); canvas.remove(); host.classList.remove('ready'); root.classList.remove('awake');
    gl?.getExtension('WEBGL_lose_context')?.loseContext();
  };
}
