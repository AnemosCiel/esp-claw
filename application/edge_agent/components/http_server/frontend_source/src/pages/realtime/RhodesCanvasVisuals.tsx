import { onCleanup, onMount, type Component } from 'solid-js';

// Shared 3D cube geometry for the Wi-Fi Maintenance Console hero visual.
const CUBE_VERTS: readonly [number, number, number][] = [
  [-1, -1, -1],
  [1, -1, -1],
  [1, 1, -1],
  [-1, 1, -1],
  [-1, -1, 1],
  [1, -1, 1],
  [1, 1, 1],
  [-1, 1, 1],
];
const CUBE_EDGES: readonly [number, number][] = [
  [0, 1],
  [1, 2],
  [2, 3],
  [3, 0],
  [4, 5],
  [5, 6],
  [6, 7],
  [7, 4],
  [0, 4],
  [1, 5],
  [2, 6],
  [3, 7],
];

function rotate3(p: readonly [number, number, number], ax: number, ay: number, az: number): [number, number, number] {
  const [x, y, z] = p;
  const cy = Math.cos(ay);
  const sy = Math.sin(ay);
  const x1 = x * cy + z * sy;
  const z1 = -x * sy + z * cy;
  const cx = Math.cos(ax);
  const sx = Math.sin(ax);
  const y2 = y * cx - z1 * sx;
  const z2 = y * sx + z1 * cx;
  const cz = Math.cos(az);
  const sz = Math.sin(az);
  return [x1 * cz - y2 * sz, x1 * sz + y2 * cz, z2];
}

function project3(p: readonly [number, number, number], scale: number, center: number): [number, number, number] {
  const d = 4.6;
  const f = d / (d - p[2]);
  return [center + p[0] * scale * f, center + p[1] * scale * f, p[2]];
}

function get2dContext(canvas: HTMLCanvasElement | undefined): CanvasRenderingContext2D | null {
  if (!canvas) return null;
  try {
    return canvas.getContext('2d');
  } catch {
    return null;
  }
}

export const TesseractCanvas: Component<{ online?: boolean }> = (props) => {
  let canvas: HTMLCanvasElement | undefined;

  onMount(() => {
    const ctx = get2dContext(canvas);
    if (!ctx) return;

    const size = 560;
    const center = size / 2;
    const reduced = window.matchMedia?.('(prefers-reduced-motion: reduce)').matches ?? false;
    const sparks = [
      { e: 4, t: 0.1, v: 0.24, gold: false },
      { e: 7, t: 0.58, v: 0.19, gold: true },
      { e: 10, t: 0.32, v: 0.28, gold: false },
      { e: 1, t: 0.8, v: 0.21, gold: false },
    ];
    const dust = Array.from({ length: 14 }, (_, i) => ({
      a: i * 0.48,
      r: 164 + (i % 4) * 26,
      s: (i % 2 ? 1 : -1) * (0.08 + (i % 3) * 0.04),
      gold: i % 5 === 0,
    }));

    let raf = 0;
    let prev = performance.now();
    let ang = 0.55;

    const render = (now: number) => {
      const dt = Math.min((now - prev) / 1000, 0.05);
      prev = now;
      const speed = props.online === false ? 0.22 : 0.46;
      if (!reduced) ang += dt * speed;

      ctx.clearRect(0, 0, size, size);

      // Subtle outer reticle rings & crosshairs
      ctx.save();
      ctx.strokeStyle = 'rgba(72, 108, 138, 0.38)';
      ctx.lineWidth = 1.5;
      ctx.beginPath();
      ctx.arc(center, center, 246, 0, Math.PI * 2);
      ctx.stroke();
      ctx.beginPath();
      ctx.moveTo(22, center);
      ctx.lineTo(size - 22, center);
      ctx.moveTo(center, 22);
      ctx.lineTo(center, size - 22);
      ctx.stroke();

      ctx.setLineDash([7, 10]);
      ctx.strokeStyle = 'rgba(78, 178, 232, 0.34)';
      ctx.beginPath();
      ctx.arc(center, center, 194, ang * 0.25, ang * 0.25 + Math.PI * 2);
      ctx.stroke();
      ctx.setLineDash([]);
      ctx.restore();

      // Orbiting data particles
      for (const d of dust) {
        const a = d.a + ang * d.s;
        const x = center + Math.cos(a) * d.r;
        const y = center + Math.sin(a) * d.r;
        ctx.fillStyle = d.gold ? 'rgba(245, 197, 24, 0.85)' : 'rgba(101, 230, 253, 0.65)';
        ctx.beginPath();
        ctx.arc(x, y, d.gold ? 3.2 : 2.2, 0, Math.PI * 2);
        ctx.fill();
      }

      // Inner counter-rotating nested cube
      const innerP = CUBE_VERTS.map((v) =>
        project3(rotate3(v, -ang * 0.72 + 0.5, -ang * 0.95, 0.35), 48, center),
      );
      ctx.save();
      ctx.strokeStyle = 'rgba(92, 206, 255, 0.48)';
      ctx.lineWidth = 1.8;
      for (const [a, b] of CUBE_EDGES) {
        const pA = innerP[a];
        const pB = innerP[b];
        if (!pA || !pB) continue;
        ctx.beginPath();
        ctx.moveTo(pA[0], pA[1]);
        ctx.lineTo(pB[0], pB[1]);
        ctx.stroke();
      }
      ctx.restore();

      // Outer glowing electric-blue cube
      const outerP = CUBE_VERTS.map((v) =>
        project3(rotate3(v, ang * 0.62 + 0.45, ang * 0.88 + 0.3, 0.22), 116, center),
      );

      // Subtle tesseract connectors
      ctx.save();
      ctx.strokeStyle = 'rgba(56, 207, 255, 0.13)';
      ctx.lineWidth = 1;
      for (let i = 0; i < 8; i++) {
        const pIn = innerP[i];
        const pOut = outerP[i];
        if (!pIn || !pOut) continue;
        ctx.beginPath();
        ctx.moveTo(pIn[0], pIn[1]);
        ctx.lineTo(pOut[0], pOut[1]);
        ctx.stroke();
      }
      ctx.restore();

      // Depth-shaded neon cyan edges
      for (const [a, b] of CUBE_EDGES) {
        const pA = outerP[a];
        const pB = outerP[b];
        if (!pA || !pB) continue;
        const front = (pA[2] + pB[2]) * 0.5 > -0.15;
        ctx.save();
        ctx.shadowColor = '#22c5ff';
        ctx.shadowBlur = front ? 18 : 6;
        ctx.strokeStyle = front ? 'rgba(116, 234, 255, 0.95)' : 'rgba(46, 152, 214, 0.52)';
        ctx.lineWidth = front ? 3.2 : 1.8;
        ctx.beginPath();
        ctx.moveTo(pA[0], pA[1]);
        ctx.lineTo(pB[0], pB[1]);
        ctx.stroke();
        ctx.restore();
      }

      // Glowing vertices
      for (const p of outerP) {
        ctx.save();
        ctx.shadowColor = '#7ceeff';
        ctx.shadowBlur = 12;
        ctx.fillStyle = p[2] > 0 ? '#ffffff' : '#7adfff';
        ctx.beginPath();
        ctx.arc(p[0], p[1], p[2] > 0 ? 4.2 : 2.8, 0, Math.PI * 2);
        ctx.fill();
        ctx.restore();
      }

      // Energy pulses gliding along outer edges
      for (const sp of sparks) {
        if (!reduced) sp.t = (sp.t + dt * sp.v * (0.65 + speed * 0.7)) % 1;
        const edge = CUBE_EDGES[sp.e];
        if (!edge) continue;
        const pA = outerP[edge[0]];
        const pB = outerP[edge[1]];
        if (!pA || !pB) continue;
        const x = pA[0] + (pB[0] - pA[0]) * sp.t;
        const y = pA[1] + (pB[1] - pA[1]) * sp.t;
        const tTail = Math.max(0, sp.t - 0.14);
        const xt = pA[0] + (pB[0] - pA[0]) * tTail;
        const yt = pA[1] + (pB[1] - pA[1]) * tTail;
        ctx.save();
        ctx.shadowColor = sp.gold ? '#f5c518' : '#7cf0ff';
        ctx.shadowBlur = 16;
        ctx.strokeStyle = sp.gold ? '#ffd54f' : '#ffffff';
        ctx.lineWidth = 4.2;
        ctx.lineCap = 'round';
        ctx.beginPath();
        ctx.moveTo(xt, yt);
        ctx.lineTo(x, y);
        ctx.stroke();
        ctx.fillStyle = '#ffffff';
        ctx.beginPath();
        ctx.arc(x, y, 4.6, 0, Math.PI * 2);
        ctx.fill();
        ctx.restore();
      }

      if (!reduced) raf = window.requestAnimationFrame(render);
    };

    render(prev);
    onCleanup(() => {
      if (raf) window.cancelAnimationFrame(raf);
    });
  });

  return (
    <div class="rh-tesseract-stage" aria-hidden="true">
      <span class="rh-watermark">RHODES</span>
      <canvas ref={canvas} class="rh-tesseract-canvas" width={560} height={560} />
    </div>
  );
};

const DEFAULT_RADAR = { col: '#00e676', rgba: '0,230,118', speed: 1.05 };
const RADAR_PALETTE: Record<string, { col: string; rgba: string; speed: number }> = {
  sleeping: DEFAULT_RADAR,
  ready: { col: '#65e6fd', rgba: '101,230,253', speed: 2.05 },
  connecting: { col: '#f5c518', rgba: '245,197,24', speed: 1.55 },
  error: { col: '#ff5252', rgba: '255,82,82', speed: 0.75 },
  unconfigured: { col: '#e1b84b', rgba: '225,184,75', speed: 0.85 },
  disabled: { col: '#7c8698', rgba: '124,134,152', speed: 0.45 },
};

export const VoiceRadarCanvas: Component<{ state: string }> = (props) => {
  let canvas: HTMLCanvasElement | undefined;

  onMount(() => {
    const ctx = get2dContext(canvas);
    if (!ctx) return;

    const size = 440;
    const cx = size / 2;
    const cy = size / 2;
    const R = 172;
    const reduced = window.matchMedia?.('(prefers-reduced-motion: reduce)').matches ?? false;
    const blips = [
      { a: 0.72, r: 106 },
      { a: 2.48, r: 74 },
      { a: 4.35, r: 132 },
    ];

    let raf = 0;
    let prev = performance.now();
    let rAng = -Math.PI / 3;

    const render = (now: number) => {
      const dt = Math.min((now - prev) / 1000, 0.05);
      prev = now;
      const cfg = RADAR_PALETTE[props.state] ?? DEFAULT_RADAR;
      if (!reduced) rAng = (rAng + dt * cfg.speed) % (Math.PI * 2);

      ctx.clearRect(0, 0, size, size);

      // Dish radial glow
      const bg = ctx.createRadialGradient(cx, cy, 6, cx, cy, R);
      bg.addColorStop(0, `rgba(${cfg.rgba}, 0.14)`);
      bg.addColorStop(0.7, `rgba(${cfg.rgba}, 0.03)`);
      bg.addColorStop(1, 'rgba(13,15,20,0)');
      ctx.fillStyle = bg;
      ctx.beginPath();
      ctx.arc(cx, cy, R, 0, Math.PI * 2);
      ctx.fill();

      // Graduated range rings
      [R, R * 0.74, R * 0.48, R * 0.24].forEach((rad, i) => {
        ctx.strokeStyle = i === 0 ? `rgba(${cfg.rgba}, 0.44)` : 'rgba(92, 132, 158, 0.34)';
        ctx.lineWidth = i === 0 ? 2 : 1.2;
        ctx.setLineDash(i === 1 ? [5, 6] : []);
        ctx.beginPath();
        ctx.arc(cx, cy, rad, 0, Math.PI * 2);
        ctx.stroke();
      });
      ctx.setLineDash([]);

      // Crosshairs + compass ticks
      ctx.strokeStyle = 'rgba(90, 120, 146, 0.3)';
      ctx.lineWidth = 1.1;
      ctx.beginPath();
      ctx.moveTo(cx - R - 10, cy);
      ctx.lineTo(cx + R + 10, cy);
      ctx.moveTo(cx, cy - R - 10);
      ctx.lineTo(cx, cy + R + 10);
      ctx.stroke();

      for (let i = 0; i < 36; i++) {
        const a = (i / 36) * Math.PI * 2;
        const major = i % 9 === 0;
        const r0 = R + 2;
        const r1 = R + (major ? 12 : 5);
        ctx.strokeStyle = major ? cfg.col : 'rgba(101, 230, 253, 0.32)';
        ctx.lineWidth = major ? 2.2 : 1.1;
        ctx.beginPath();
        ctx.moveTo(cx + Math.cos(a) * r0, cy + Math.sin(a) * r0);
        ctx.lineTo(cx + Math.cos(a) * r1, cy + Math.sin(a) * r1);
        ctx.stroke();
      }

      // Conic sweeping radar beam
      const slices = 24;
      const arcSpan = 1.02;
      for (let i = 0; i < slices; i++) {
        const f = i / slices;
        const a0 = rAng - arcSpan * (1 - f);
        const a1 = rAng - arcSpan * (1 - (i + 1) / slices);
        ctx.fillStyle = `rgba(${cfg.rgba}, ${(f * f * 0.34).toFixed(3)})`;
        ctx.beginPath();
        ctx.moveTo(cx, cy);
        ctx.arc(cx, cy, R - 2, a0, a1);
        ctx.closePath();
        ctx.fill();
      }

      // Bright leading sweep needle
      ctx.save();
      ctx.shadowColor = cfg.col;
      ctx.shadowBlur = 12;
      ctx.strokeStyle = cfg.col;
      ctx.lineWidth = 2.8;
      ctx.beginPath();
      ctx.moveTo(cx, cy);
      ctx.lineTo(cx + Math.cos(rAng) * (R - 2), cy + Math.sin(rAng) * (R - 2));
      ctx.stroke();
      ctx.restore();

      // Acoustic echo blips flaring on sweep pass
      for (const b of blips) {
        let diff = (rAng - b.a) % (Math.PI * 2);
        if (diff < 0) diff += Math.PI * 2;
        const alpha = Math.max(0.14, 1 - diff / 3.8);
        const bx = cx + Math.cos(b.a) * b.r;
        const by = cy + Math.sin(b.a) * b.r;
        ctx.save();
        ctx.fillStyle = `rgba(${cfg.rgba}, ${(alpha * 0.25).toFixed(3)})`;
        ctx.beginPath();
        ctx.arc(bx, by, 12 * alpha, 0, Math.PI * 2);
        ctx.fill();
        ctx.shadowColor = cfg.col;
        ctx.shadowBlur = 10 * alpha;
        ctx.fillStyle = `rgba(${cfg.rgba}, ${alpha.toFixed(3)})`;
        ctx.beginPath();
        ctx.arc(bx, by, 4.2, 0, Math.PI * 2);
        ctx.fill();
        ctx.restore();
      }

      // Expanding acoustic pulse ring
      if (!reduced) {
        const pulse = ((now / 1000) * (props.state === 'ready' ? 0.9 : 0.45)) % 1;
        ctx.strokeStyle = `rgba(${cfg.rgba}, ${((1 - pulse) * 0.45).toFixed(3)})`;
        ctx.lineWidth = 1.8;
        ctx.beginPath();
        ctx.arc(cx, cy, 12 + pulse * (R - 18), 0, Math.PI * 2);
        ctx.stroke();
      }

      // Center reticle
      ctx.fillStyle = '#0d0f14';
      ctx.strokeStyle = cfg.col;
      ctx.lineWidth = 2.4;
      ctx.beginPath();
      ctx.arc(cx, cy, 7, 0, Math.PI * 2);
      ctx.fill();
      ctx.stroke();
      ctx.fillStyle = cfg.col;
      ctx.beginPath();
      ctx.arc(cx, cy, 2.5, 0, Math.PI * 2);
      ctx.fill();

      if (!reduced) raf = window.requestAnimationFrame(render);
    };

    render(prev);
    onCleanup(() => {
      if (raf) window.cancelAnimationFrame(raf);
    });
  });

  return (
    <div class="rh-radar-stage" data-state={props.state} aria-hidden="true">
      <canvas ref={canvas} class="rh-radar-canvas" width={440} height={440} />
    </div>
  );
};
