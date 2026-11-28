// A minimal stand-in for @types/react (not installed in this repo), with the
// same module shape: `export = React`, `React.JSX` (18.3+ / 19) and the
// global `JSX` namespace that `React.JSX` extends in 18.x. It exists only so
// `npm run typecheck` can prove that `@parlance/mic-button/react` augments the
// right namespaces; it is not shipped.
export = React;
export as namespace React;

declare namespace React {
  type Key = string | number;
  type ReactNode = string | number | boolean | null | undefined | ReactElement | ReactNode[];
  interface ReactElement {
    type: unknown;
    props: unknown;
  }
  interface RefObject<T> {
    current: T | null;
  }
  type Ref<T> = RefObject<T> | ((instance: T | null) => void) | null;
  interface Attributes {
    key?: Key | null;
  }
  interface ClassAttributes<T> extends Attributes {
    ref?: Ref<T>;
  }
  interface SyntheticEvent<T = Element> {
    currentTarget: T;
  }
  interface DOMAttributes<T> {
    children?: ReactNode;
    onClick?: (event: SyntheticEvent<T>) => void;
    onToggle?: (event: SyntheticEvent<T>) => void;
  }
  interface HTMLAttributes<T> extends DOMAttributes<T> {
    className?: string;
    id?: string;
    hidden?: boolean;
    title?: string;
    dir?: string;
    style?: Record<string, string | number>;
  }
  type DetailedHTMLProps<E, T> = ClassAttributes<T> & E;
  function useRef<T>(initial: T | null): RefObject<T>;

  namespace JSX {
    interface Element extends ReactElement {}
    interface ElementChildrenAttribute {
      children: {};
    }
    interface IntrinsicAttributes extends React.Attributes {}
    interface IntrinsicElements extends global.JSX.IntrinsicElements {
      div: React.DetailedHTMLProps<React.HTMLAttributes<HTMLDivElement>, HTMLDivElement>;
    }
  }
}

declare global {
  namespace JSX {
    interface IntrinsicElements {}
  }
}
