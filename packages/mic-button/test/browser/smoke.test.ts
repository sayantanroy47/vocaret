import { describe, expect, it } from 'vitest';
import { defineParlanceMic, type ParlanceMicElement } from '../../src';

const frame = () => new Promise<void>((r) => requestAnimationFrame(() => r()));

describe('<parlance-mic> in a real browser', () => {
  it('paints the button and fires toggle on click', async () => {
    defineParlanceMic();
    const el = document.createElement('parlance-mic') as ParlanceMicElement;
    document.body.append(el);
    await frame();
    await frame();

    const canvas = el.shadowRoot!.querySelector('canvas')!;
    expect(canvas.width).toBeGreaterThan(0);
    const px = canvas.getContext('2d')!.getImageData(0, 0, canvas.width, canvas.height).data;
    let painted = 0;
    for (let i = 3; i < px.length; i += 4) if (px[i] > 0) painted++;
    expect(painted).toBeGreaterThan(100);

    let toggles = 0;
    el.addEventListener('toggle', () => toggles++);
    el.shadowRoot!.querySelector('button')!.click();
    expect(toggles).toBe(1);
    el.remove();
  });
});
