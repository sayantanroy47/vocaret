import type { MicVariant } from '../types';
import { RibbonRenderer } from './ribbon';

export { RibbonRenderer };

/**
 * Renderer factory. The ribbon is the only family; the argument is accepted
 * so existing `createRenderer(variant)` calls keep working.
 */
export function createRenderer(_variant?: MicVariant | string | null): RibbonRenderer {
  return new RibbonRenderer();
}
