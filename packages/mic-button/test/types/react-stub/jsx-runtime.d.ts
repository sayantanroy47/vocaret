// Stand-in for react/jsx-runtime: like @types/react, its JSX namespace extends React.JSX.
import * as React from './index';

export namespace JSX {
  type Element = React.JSX.Element;
  interface ElementChildrenAttribute extends React.JSX.ElementChildrenAttribute {}
  interface IntrinsicAttributes extends React.JSX.IntrinsicAttributes {}
  interface IntrinsicElements extends React.JSX.IntrinsicElements {}
}

export function jsx(type: unknown, props: unknown, key?: React.Key): React.JSX.Element;
export function jsxs(type: unknown, props: unknown, key?: React.Key): React.JSX.Element;
export const Fragment: unique symbol;
