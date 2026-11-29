/** Where a popover goes next to the word it is about. DOM-free, so it is unit-tested in Node. */

export interface Rect {
  left: number;
  top: number;
  right: number;
  bottom: number;
}

export interface Placement {
  left: number;
  top: number;
  /** Which side of the word it is on. */
  side: 'below' | 'above';
  /** Set when the popover is taller than the room on either side: cap its height to this. */
  maxHeight?: number;
}

/**
 * Below the word when it fits, else above it when that fits, else on the
 * roomier side with its height capped. Horizontally it lines up with the
 * word's start edge (the right edge in RTL) and is clamped into the viewport.
 */
export function placePopover(
  word: Rect,
  size: { width: number; height: number },
  view: { width: number; height: number },
  { gap = 6, margin = 8, rtl = false }: { gap?: number; margin?: number; rtl?: boolean } = {},
): Placement {
  const below = view.height - margin - (word.bottom + gap);
  const above = word.top - gap - margin;
  let side: Placement['side'];
  let top: number;
  let maxHeight: number | undefined;
  if (size.height <= below) {
    side = 'below';
    top = word.bottom + gap;
  } else if (size.height <= above) {
    side = 'above';
    top = word.top - gap - size.height;
  } else {
    side = below >= above ? 'below' : 'above';
    maxHeight = Math.max(0, side === 'below' ? below : above);
    top = side === 'below' ? word.bottom + gap : word.top - gap - maxHeight;
  }
  // Never off-screen, also when the word itself is partly outside the viewport.
  const h = maxHeight ?? size.height;
  top = Math.max(margin, Math.min(top, view.height - margin - h));
  let left = rtl ? word.right - size.width : word.left;
  left = Math.max(margin, Math.min(left, view.width - margin - size.width));
  return { left: Math.round(left), top: Math.round(top), side, maxHeight };
}
