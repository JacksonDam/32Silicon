// The line on the first screen: blocked 32-bit apps ride into the chip and come out running.
export const SLOT = 17, COUNT = 7, PERIOD = 2700;
const TILE = 11, CHIP = 17, MOVING = .58;

const VERTEX = `#version 300 es
precision highp float;
layout(location=0) in vec3 corner; layout(location=1) in vec3 normal;
uniform mat4 view; uniform vec2 shift; uniform vec3 place; uniform float grow;
out vec3 local; out vec3 at; out vec3 n;
void main() {
  local = corner; n = normal; at = place + corner * grow;
  vec4 p = view * vec4(at, 1.);
  p.xy += shift * p.w;
  gl_Position = p;
}`;

const FRAGMENT = `#version 300 es
precision highp float;
in vec3 local; in vec3 at; in vec3 n;
uniform sampler2D art; uniform int kind; uniform float cell; uniform float hue; uniform float edge; uniform float pulse; uniform float over; uniform float fade;
uniform vec3 paper; uniform float night; uniform vec2 reach; uniform vec4 calm;
out vec4 color;
vec3 brand(float t) {
  vec3 a = vec3(.27, .65, 1.), b = vec3(.40, .33, 1.), c = vec3(.86, .28, .68), d = vec3(1., .47, .33);
  t = clamp(t, 0., 1.);
  return t < .4 ? mix(a, b, t / .4) : t < .72 ? mix(b, c, (t - .4) / .32) : mix(c, d, (t - .72) / .28);
}
vec3 picture(float size) {
  vec2 uv = clamp(local.xy / size + .5, .004, .996);
  return texture(art, vec2((mod(cell, 4.) + uv.x) / 4., (floor(cell / 4.) + 1. - uv.y) / 2.)).rgb;
}
void main() {
  vec3 m = normalize(n), c;
  float face = smoothstep(.55, .95, m.z), light = max(dot(m, normalize(vec3(-.5, .62, .75))), 0.);
  float shine = pow(max(dot(m, normalize(vec3(-.3, .02, .95))), 0.), 40.);
  if (kind == 0) {
    vec3 mark = picture(${TILE}.) * face;
    float slope = (local.x - local.y) / ${TILE}.;
    vec3 old = mix(vec3(.63, .66, .77), vec3(.34, .37, .53), night) * (1. + slope * .10);
    old = mix(old, mix(vec3(.80, .82, .89), vec3(.50, .53, .69), night), mark.r * (1. - mark.b));
    old = mix(old, mix(vec3(.86, .20, .30), vec3(1., .36, .44), night), mark.g);
    vec3 fresh = brand(hue + slope * .26);
    fresh = mix(fresh, vec3(1.), mark.r) + .10 * (1. - mark.r);
    float done = smoothstep(edge + .5, edge - .5, local.x);
    c = mix(old, fresh, done) * (.52 + .70 * light) + shine * mix(.05, .16, done);
    float cover = max(abs(at.x - .9), abs(at.y + .7)) - ${CHIP / 2};
    c *= 1. - .62 * over * smoothstep(1.6, -1.6, cover);
    c += brand(.5 + local.x / 22.) * exp(-pow(local.x - edge, 2.) * .7) * pulse * 1.4;
  } else if (kind == 1) {
    vec3 mark = picture(${CHIP}.) * face;
    c = brand(.44 + (local.x - local.y) / ${CHIP}. * .52);
    c = c * (.52 + .68 * light) + shine * .16 + pulse * .16;
    c = mix(c, vec3(1.) * (.90 + .1 * light), mark.g * .30);
    c = mix(c, vec3(1.), mark.r);
  } else c = mix(vec3(.84, .86, .96), vec3(.80, .83, .98), night) * (.45 + .62 * light) + brand(.5 + at.x / 40.) * pulse * .25;
  float far = smoothstep(.62, 1., length(at.xy / reach));
  far = max(far, .97 * smoothstep(calm.x, calm.y, dot(gl_FragCoord.xy, calm.zw)));
  color = vec4(mix(c, paper, far), fade);
}`;

// what the pins do for the line: a belt of moving arrows between two rails, and the shadows of what rides on it
export const PIN_PARTS = `
uniform vec3 belt; uniform vec4 blocks[${COUNT + 1}];
float track(vec2 c) {
  float y = abs(c.y), arrow = abs(mod(c.x + y * .9 - belt.y + 2., ${SLOT / 2}) - ${SLOT / 4}) - .4;
  return belt.x * smoothstep(belt.z - 5., belt.z + 3., c.x) * (y < 6. ? 1.7 * smoothstep(1.9, .7, arrow) : y > 7. && y < 8. ? 1.9 : 0.);
}
float shadow(vec2 c) {
  float s = 0.;
  for (int i = 0; i < ${COUNT + 1}; i++) {
    vec4 b = blocks[i];
    vec2 d = abs(c - b.xy - vec2(.75, -.6) * b.w) - b.z;
    s = max(s, 1. - smoothstep(-1.5, 1.5 + b.w * .3, length(max(d, 0.)) + min(max(d.x, d.y), 0.)));
  }
  return s;
}`;

function slab(size, depth, radius, bevel) {
  const ring = [], out = [], half = size / 2 - radius, STEPS = 9, BENDS = 5;
  for (let q = 0; q < 4; q++) for (let i = 0; i <= STEPS; i++) {
    const a = (q + i / STEPS) * Math.PI / 2, x = Math.cos(a), y = Math.sin(a);
    ring.push([(q === 0 || q === 3 ? half : -half) + x * radius, (q < 2 ? half : -half) + y * radius, x, y]);
  }
  const layers = [[0, 0, 0]];
  for (let i = 0; i <= BENDS; i++) { const a = i / BENDS * Math.PI / 2; layers.push([bevel * (1 - Math.cos(a)), depth - bevel + bevel * Math.sin(a), a]); }
  const point = ([x, y, nx, ny], [inset, z, a]) => [x - nx * inset, y - ny * inset, z, nx * Math.cos(a), ny * Math.cos(a), Math.sin(a)];
  ring.forEach((p, i) => {
    const q = ring[(i + 1) % ring.length], last = layers.at(-1);
    for (let k = 0; k + 1 < layers.length; k++) {
      const a = point(p, layers[k]), b = point(q, layers[k]), c = point(q, layers[k + 1]), d = point(p, layers[k + 1]);
      out.push(...a, ...b, ...c, ...a, ...c, ...d);
    }
    out.push(0, 0, depth, 0, 0, 1, ...point(p, last), ...point(q, last));
  });
  return out;
}

function legs() {
  const out = [], box = (x0, y0, z0, x1, y1, z1) => {
    const face = (n, ...p) => { for (const i of [0, 1, 2, 0, 2, 3]) out.push(...p[i], ...n); };
    face([0, 0, 1], [x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1]);
    face([0, -1, 0], [x0, y0, z0], [x1, y0, z0], [x1, y0, z1], [x0, y0, z1]);
    face([0, 1, 0], [x1, y1, z0], [x0, y1, z0], [x0, y1, z1], [x1, y1, z1]);
    face([1, 0, 0], [x1, y0, z0], [x1, y1, z0], [x1, y1, z1], [x1, y0, z1]);
    face([-1, 0, 0], [x0, y1, z0], [x0, y0, z0], [x0, y0, z1], [x0, y1, z1]);
  };
  for (let k = -3; k <= 3; k++) {
    const at = k * 2.05, w = .56, e = CHIP / 2;
    for (const s of [-1, 1]) {
      const y = [s * (e - .6), s * (e + 2.3)].sort((a, b) => a - b), d = [s * (e + 1.6), s * (e + 2.3)].sort((a, b) => a - b);
      box(at - w, y[0], .9, at + w, y[1], 1.7);
      box(at - w, d[0], -5.4, at + w, d[1], .9);
      box(y[0], at - w, .9, y[1], at + w, 1.7);
    }
  }
  return out;
}

// red: the symbol, green: the sign that macOS lays over apps it can't open, blue: the gap around it (on the chip, green is a fine rim)
function art() {
  const S = 256, sheet = document.createElement('canvas');
  sheet.width = S * 4; sheet.height = S * 2;
  const c = sheet.getContext('2d');
  c.fillStyle = '#000'; c.fillRect(0, 0, sheet.width, sheet.height);
  const RED = '#f00', HOLE = '#000';
  const round = (x, y, w, h, r) => { c.beginPath(); c.roundRect(x, y, w, h, r); c.fill(); };
  const dot = (x, y, r) => { c.beginPath(); c.arc(x, y, r, 0, 7); c.fill(); };
  const shape = (...p) => { c.beginPath(); p.forEach(([x, y], i) => c[i ? 'lineTo' : 'moveTo'](x, y)); c.closePath(); c.fill(); c.stroke(); };
  const symbols = [
    () => {                                                                   // game pad
      c.beginPath(); c.moveTo(-34, -34); c.bezierCurveTo(-62, -38, -76, 4, -76, 28); c.bezierCurveTo(-76, 56, -50, 52, -34, 24);
      c.lineTo(34, 24); c.bezierCurveTo(50, 52, 76, 56, 76, 28); c.bezierCurveTo(76, 4, 62, -38, 34, -34); c.closePath(); c.fill();
      c.fillStyle = HOLE; round(-46, -20, 10, 32, 3); round(-57, -9, 32, 10, 3); dot(34, -16, 6.5); dot(48, -3, 6.5); dot(34, 10, 6.5); dot(20, -3, 6.5);
    },
    () => {                                                                   // note: the heads end where the stems end
      c.translate(3.5, 0); c.lineWidth = 13;
      c.beginPath(); c.moveTo(-24, 42); c.lineTo(-24, -42); c.lineTo(44, -56); c.lineTo(44, 28); c.stroke();
      dot(-37.5, 42, 20); dot(30.5, 28, 20); shape([-24, -42], [44, -56], [44, -45], [-24, -31]);
    },
    () => { c.lineWidth = 10; shape([-34, -46], [54, 0], [-34, 46]); },
    () => {                                                                   // rocket
      c.rotate(.72); c.lineWidth = 5;
      c.beginPath(); c.moveTo(0, -78); c.bezierCurveTo(34, -44, 28, 10, 20, 34); c.lineTo(-20, 34); c.bezierCurveTo(-28, 10, -34, -44, 0, -78); c.fill();
      shape([-26, 4], [-48, 42], [-24, 34]); shape([26, 4], [48, 42], [24, 34]); shape([-11, 44], [11, 44], [0, 70]);
      c.fillStyle = HOLE; dot(0, -20, 12);
    },
    () => { round(-54, -54, 108, 108, 24); c.fillStyle = HOLE; for (const [x, y] of [[-28, -28], [28, -28], [0, 0], [-28, 28], [28, 28]]) dot(x, y, 11); },
    () => { c.rotate(.78); c.lineWidth = 6; round(-17, -76, 34, 20, 6); c.fillRect(-17, -50, 34, 88); shape([-14, 46], [14, 46], [0, 74]); },
    () => { round(-68, -40, 92, 80, 16); c.lineWidth = 8; shape([36, -6], [66, -28], [66, 28], [36, 6]); },
  ];
  symbols.forEach((paint, i) => {
    c.save(); c.translate((i % 4 + .5) * S, (Math.floor(i / 4) + .5) * S); c.scale(1.04, 1.04);
    c.fillStyle = c.strokeStyle = RED; c.lineJoin = c.lineCap = 'round'; paint(); c.restore();
    c.save(); c.translate((i % 4 + .5) * S, (Math.floor(i / 4) + .5) * S); c.lineCap = 'butt';
    c.globalCompositeOperation = 'lighter';
    for (const [style, width] of [['#00f', 36], ['#0f0', 20]]) {
      c.strokeStyle = style; c.lineWidth = width; c.beginPath(); c.arc(0, 0, 84, 0, 7); c.stroke();
      c.beginPath(); c.moveTo(-58, -58); c.lineTo(58, 58); c.stroke();
    }
    c.restore();
  });
  c.save(); c.translate(S * 3.5, S * 1.5); c.fillStyle = RED; c.font = '800 148px Inter'; c.textAlign = 'center';
  const m = c.measureText('32');
  c.fillText('32', 0, (m.actualBoundingBoxAscent - m.actualBoundingBoxDescent) / 2);
  c.strokeStyle = '#0f0'; c.lineWidth = 3; c.beginPath(); c.roundRect(-112, -112, 224, 224, 34); c.stroke(); c.restore();
  return sheet;
}

const smooth = t => { t = Math.min(1, Math.max(0, t)); return t * t * (3 - 2 * t); };

export function makeLine(gl, compile) {
  const program = compile(VERTEX, FRAGMENT), at = name => gl.getUniformLocation(program, name);
  const u = Object.fromEntries(['view', 'shift', 'place', 'grow', 'art', 'kind', 'cell', 'hue', 'edge', 'pulse', 'over', 'fade', 'paper', 'night', 'reach', 'calm'].map(k => [k, at(k)]));
  const mesh = data => {
    const array = gl.createVertexArray();
    gl.bindVertexArray(array); gl.bindBuffer(gl.ARRAY_BUFFER, gl.createBuffer()); gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(data), gl.STATIC_DRAW);
    for (const k of [0, 1]) { gl.enableVertexAttribArray(k); gl.vertexAttribPointer(k, 3, gl.FLOAT, false, 24, k * 12); }
    return {array, count: data.length / 6};
  };
  const tile = mesh(slab(TILE, 2.7, 3, .7)), chip = mesh(slab(CHIP, 3.3, 3.2, .8)), pads = mesh(legs());
  const texture = gl.createTexture();
  gl.activeTexture(gl.TEXTURE1); gl.bindTexture(gl.TEXTURE_2D, texture);
  gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, gl.RGBA, gl.UNSIGNED_BYTE, art()); gl.generateMipmap(gl.TEXTURE_2D);
  gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
  const finer = gl.getExtension('EXT_texture_filter_anisotropic');
  if (finer) gl.texParameterf(gl.TEXTURE_2D, finer.TEXTURE_MAX_ANISOTROPY_EXT, 8);
  gl.activeTexture(gl.TEXTURE0);
  gl.useProgram(program); gl.uniform1i(u.art, 1);

  const state = {on: 0, from: -40, belt: [0, 0, 0], blocks: new Float32Array((COUNT + 1) * 4), pulse: 0, turn: 0, tiles: [], chip: [0, 0, 0, 0], u, program};
  const HUES = [.02, .62, .86, .30, 1, .16, .74];

  // where everything is at this moment; pointer pushes the pins and what stands on them up
  state.move = (moment, pointer) => {
    const turn = Math.floor(moment / PERIOD), f = moment / PERIOD - turn, way = SLOT * (turn + smooth(f / MOVING));
    const lift = (x, y) => pointer[2] * 1.6 * Math.exp(-((x - pointer[0]) ** 2 + (y - pointer[1]) ** 2) / 60);
    const work = Math.min(1, Math.max(0, (f - MOVING) / (.94 - MOVING)));
    state.turn = f > MOVING ? turn + 1 : turn;
    state.pulse = moment ? Math.sin(work * Math.PI) : 0;
    state.belt = [smooth(state.on * 1.6), way % (SLOT / 2), state.from];
    state.tiles = Array.from({length: COUNT}, (_, k) => {
      const x = ((k * SLOT + way) % (COUNT * SLOT) + COUNT * SLOT) % (COUNT * SLOT) - 4 * SLOT;
      const settled = smooth((x - state.from + 6) / 9);                       // fades in above the start of the belt and comes down on it
      const here = settled * smooth(state.on * 1.9 - .55 - Math.max(0, x + 40) / 160);
      const hop = Math.abs(x - SLOT) < .01 ? 3.6 * Math.abs(Math.sin(work * Math.PI * 2)) * (1 - work) : 0;   // like an app that opens in the Dock
      const z = 2.3 + hop + lift(x, 0) + (1 - settled) * 8;
      const edge = Math.abs(x) < .01 ? -7 + 14 * (moment ? work : .5) : x > 0 ? 9 : -9;
      state.blocks.set([x, 0, TILE / 2 * here - 7 * (1 - here), z], k * 4);
      return {x, z, here, edge, cell: k, hue: HUES[k]};
    });
    const here = smooth(state.on * 1.8), z = 6.1 + .22 * Math.sin(moment / 1100) + lift(0, 0) * .7 - .55 * state.pulse + (1 - here) * 9;
    state.chip = [0, 0, z, here];
    state.blocks.set([0, 0, CHIP / 2 * here - 9 * (1 - here), z], COUNT * 4);
  };
  // what is still fading in goes into the depth buffer first, so that only its front shows
  const paint = (here, parts) => {
    if (here <= 0) return;
    gl.uniform1f(u.fade, here); gl.uniform1f(u.grow, .82 + .18 * here);
    const all = () => { for (const [mesh, kind] of parts) { gl.bindVertexArray(mesh.array); gl.uniform1i(u.kind, kind); gl.drawArrays(gl.TRIANGLES, 0, mesh.count); } };
    if (here >= 1) return all();
    gl.colorMask(false, false, false, false); all(); gl.colorMask(true, true, true, true);
    gl.enable(gl.BLEND); gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA); gl.depthFunc(gl.LEQUAL); all();
    gl.disable(gl.BLEND); gl.depthFunc(gl.LESS);
  };
  state.draw = (view, shift) => {
    if (state.on <= 0) return;
    gl.useProgram(program);
    gl.uniformMatrix4fv(u.view, false, view); gl.uniform2fv(u.shift, shift);
    gl.uniform1f(u.over, smooth(state.on * 1.5));
    for (const t of state.tiles) {
      gl.uniform3f(u.place, t.x, 0, t.z); gl.uniform1f(u.cell, t.cell); gl.uniform1f(u.hue, t.hue); gl.uniform1f(u.edge, t.edge);
      gl.uniform1f(u.pulse, Math.abs(t.x) < .01 ? state.pulse : 0);
      paint(t.here, [[tile, 0]]);
    }
    gl.uniform3fv(u.place, state.chip.slice(0, 3)); gl.uniform1f(u.pulse, state.pulse); gl.uniform1f(u.cell, 7);
    paint(state.chip[3], [[pads, 2], [chip, 1]]);
  };
  return state;
}
