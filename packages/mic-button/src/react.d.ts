/**
 * JSX typings for `<parlance-mic>` in React 18 and 19 (types only; the module
 * has no runtime code). Import it once, anywhere in a TSX project:
 *
 *   import type {} from '@parlance/mic-button/react';
 *
 * Attributes are typed from the option table (`bar-count`, `accent`, ...).
 * `options`, `labels` and `level` are properties: React 19 sets them as such;
 * with React 18 set them through a ref.
 */
import type { MicLabels, MicLevel, MicPresetName, MicState, MicStyle, MicVariant, ParlanceMicElement } from './index';

type Digit = '0' | '1' | '2' | '3' | '4' | '5' | '6' | '7' | '8' | '9';
/** `barCount` -> `bar-count`, `accent2` -> `accent-2` (the same rule as `attributeName`). */
type Kebab<S extends string, Prev extends string = ''> = S extends `${infer C}${infer Rest}`
  ? `${C extends Digit ? (Prev extends '' ? C : `-${C}`) : C extends Lowercase<C> ? C : `-${Lowercase<C>}`}${Kebab<Rest, C>}`
  : '';

/** Every option as an HTML attribute (values are stringified by React). */
export type ParlanceMicAttributes = {
  [K in keyof MicStyle as Kebab<K & string>]?: MicStyle[K] | string;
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

/** Minimal shape both React 18 and 19 accept for a custom element entry. */
type ReactElementProps<E> = import('react').DetailedHTMLProps<import('react').HTMLAttributes<E>, E>;

/** The JSX entry for `<parlance-mic>`. */
export type ParlanceMicJSX = Omit<ReactElementProps<ParlanceMicElement>, keyof ParlanceMicProps> & ParlanceMicProps;

declare module 'react' {
  // React 18.3+ and 19: `React.JSX`.
  namespace JSX {
    interface IntrinsicElements {
      'parlance-mic': ParlanceMicJSX;
    }
  }
}

declare global {
  // React 18 before `React.JSX` (classic global JSX namespace).
  namespace JSX {
    interface IntrinsicElements {
      'parlance-mic': ParlanceMicJSX;
    }
  }
}
