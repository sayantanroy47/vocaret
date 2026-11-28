import { describe, expect, it } from 'vitest';
import { placePopover } from '../src/place';

const view = { width: 800, height: 600 };
const size = { width: 200, height: 80 };
const word = (left: number, top: number, w = 60, h = 18) => ({ left, top, right: left + w, bottom: top + h });

describe('placePopover', () => {
  it('goes below the word, aligned with its start', () => {
    expect(placePopover(word(100, 100), size, view)).toEqual({ left: 100, top: 124, side: 'below', maxHeight: undefined });
  });

  it('flips above when there is no room below', () => {
    const at = placePopover(word(100, 540), size, view);
    expect(at.side).toBe('above');
    expect(at.top).toBe(540 - 6 - 80);
  });

  it('clamps to the viewport horizontally', () => {
    expect(placePopover(word(760, 100), size, view).left).toBe(800 - 8 - 200);
    expect(placePopover(word(-50, 100), size, view).left).toBe(8);
  });

  it('aligns with the word end in RTL', () => {
    expect(placePopover(word(400, 100), size, view, { rtl: true }).left).toBe(460 - 200);
  });

  it('caps the height on the roomier side when it fits neither', () => {
    const at = placePopover(word(100, 250), { width: 200, height: 500 }, view);
    expect(at.side).toBe('below');
    expect(at.maxHeight).toBe(600 - 8 - (268 + 6));
    expect(at.top + at.maxHeight!).toBeLessThanOrEqual(592);
  });

  it('never leaves the viewport, even for a word partly off-screen', () => {
    expect(placePopover(word(100, -30), size, view).top).toBeGreaterThanOrEqual(8);
    expect(placePopover(word(100, 640), size, view).top + size.height).toBeLessThanOrEqual(592);
  });
});
