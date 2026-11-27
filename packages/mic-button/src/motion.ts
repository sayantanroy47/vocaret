export const TAU = Math.PI * 2;

export const clamp = (v: number, lo = 0, hi = 1) => (v < lo ? lo : v > hi ? hi : v);

/** Frame-rate independent exponential approach with time constant `tau` (s). */
export const approach = (cur: number, target: number, dt: number, tau: number) =>
  cur + (target - cur) * (1 - Math.exp(-dt / tau));

/** Smooth step 0..1. */
export const smooth = (t: number) => {
  const x = clamp(t);
  return x * x * (3 - 2 * x);
};

/** Wrap an angle to (-PI, PI]. */
export const wrapAngle = (a: number) => {
  a = (a + Math.PI) % TAU;
  if (a < 0) a += TAU;
  return a - Math.PI;
};

/** Damped spring, semi-implicit Euler with fixed substeps (stable at any dt). */
export class Spring {
  v = 0;
  constructor(public x = 0) {}
  step(target: number, dt: number, stiffness = 180, damping = 22): number {
    let left = dt;
    while (left > 1e-6) {
      const h = left > 1 / 120 ? 1 / 120 : left;
      this.v += (stiffness * (target - this.x) - damping * this.v) * h;
      this.x += this.v * h;
      left -= h;
    }
    return this.x;
  }
  settled(target: number, eps = 1e-3): boolean {
    return Math.abs(this.x - target) < eps && Math.abs(this.v) < eps * 10;
  }
  snap(x: number) {
    this.x = x;
    this.v = 0;
  }
}

/** Sample 8 band values at continuous position p in [0, 7] (Catmull-Rom, clamped ends). */
export function sampleBands(b: ArrayLike<number>, p: number): number {
  const n = b.length;
  if (p <= 0) return b[0];
  if (p >= n - 1) return b[n - 1];
  const i = Math.floor(p);
  const t = p - i;
  const p0 = b[i > 0 ? i - 1 : 0];
  const p1 = b[i];
  const p2 = b[i + 1];
  const p3 = b[i + 2 < n ? i + 2 : n - 1];
  const t2 = t * t;
  const v = 0.5 * (2 * p1 + (-p0 + p2) * t + (2 * p0 - 5 * p1 + 4 * p2 - p3) * t2 + (-p0 + 3 * p1 - 3 * p2 + p3) * t2 * t);
  return v < 0 ? 0 : v > 1 ? 1 : v;
}
