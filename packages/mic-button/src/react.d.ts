/**
 * JSX typings for `<parlance-mic>` against `@types/react` (19, and 18.3 which has
 * the same `React.JSX` namespace). Types only: the module has no runtime code.
 * Import it once, anywhere in a TSX project:
 *
 *   import type {} from '@parlance/mic-button/react';
 *
 * Attributes are typed from the option table (`bar-count`, `accent`, ...).
 * `options`, `labels` and `level` are properties: React 19 sets them as such;
 * with React 18 set them through a ref.
 *
 * `toggle` is not a JSX prop: React does not attach it to a custom element
 * (`onToggle` never fires there, on 18 or 19), so listen with `addEventListener`
 * through a ref.
 */
import type * as React from 'react';
import type { MicLabels, MicLevel, MicPresetName, MicState, MicStyle, MicVariant, ParlanceMicElement } from './index';

type Digit = '0' | '1' | '2' | '3' | '4' | '5' | '6' | '7' | '8' | '9';
/** `barCount` -> `bar-count`, `accent2` -> `accent-2` (the same rule as `attributeName`). */
type Kebab<S extends string, Prev extends string = ''> = S extends `${infer C}${infer Rest}`
  ? `${C extends Digit ? (Prev extends '' ? C : `-${C}`) : C extends Lowercase<C> ? C : `-${Lowercase<C>}`}${Kebab<Rest, C>}`
  : '';

/**
 * The attribute value type for an option: a literal union stays a literal union
 * (`visual="loud"` is an error), a colour string stays a string, a number may be
 * written as a number or as numeric text (`bar-count="8"`). Booleans stay boolean.
 */
type AttributeValue<T> = [T] extends [string]
  ? string extends T
    ? string
    : T
  : [T] extends [number]
    ? number | `${number}`
    : T;

/** Every option as an HTML attribute (React stringifies the value). */
export type ParlanceMicAttributes = {
  [K in keyof MicStyle as Kebab<K & string>]?: AttributeValue<NonNullable<MicStyle[K]>>;
};

/** `<parlance-mic>`'s own attributes and properties, on top of the standard HTML ones. */
export interface ParlanceMicProps extends ParlanceMicAttributes {
  state?: MicState;
  preset?: MicPresetName;
  /** Accessible name (default "Dictate"). */
  label?: string;
  disabled?: boolean;
  variant?: MicVariant;
  /** Property (React 19). */
  options?: MicStyle;
  /** Property (React 19). */
  labels?: Partial<MicLabels>;
  /** Property (React 19). */
  level?: MicLevel | null;
}

/**
 * The JSX entry for `<parlance-mic>`: the standard element props with `ref`
 * typed as the element class, minus `onToggle` (inherited from `HTMLAttributes`
 * as a DOM `ToggleEvent` handler, which `<parlance-mic>` never fires).
 */
export type ParlanceMicJSX = Omit<React.ClassAttributes<ParlanceMicElement> & React.HTMLAttributes<ParlanceMicElement>, 'onToggle' | keyof ParlanceMicProps> &
  ParlanceMicProps;

declare module 'react' {
  // `React.JSX` (18.3+ and 19): the namespace the JSX runtime reads in both
  // the automatic and the classic mode.
  namespace JSX {
    interface IntrinsicElements {
      'parlance-mic': ParlanceMicJSX;
    }
  }
}
