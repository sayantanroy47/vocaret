import type { MicVisual } from '../types';
import { Bars } from './bars';
import { Dots } from './dots';
import { History } from './history';
import { Line } from './line';
import { Meter } from './meter';
import { Strands } from './strands';
import type { Visual } from './common';

export { HALF, Ramp, type Visual, type VizCtx } from './common';

/** One instance of each visual (they keep their own state). */
export function createVisuals(): Record<MicVisual, Visual> {
  return {
    strands: new Strands(),
    bars: new Bars(),
    line: new Line(),
    dots: new Dots(),
    history: new History(),
    meter: new Meter(),
  };
}
