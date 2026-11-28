// Type test (checked by `npm run typecheck`, never run) against the real @types/react.
// The same file is checked twice: test/types/tsconfig.json (automatic runtime,
// "jsx": "react-jsx") and test/types/tsconfig.classic.json ("jsx": "react").
// Only `@parlance/mic-button/react` is imported for the JSX typings, no
// hand-written IntrinsicElements.
import type {} from '../../src/react';
import * as React from 'react';
import type { MicToggleEvent, ParlanceMicElement } from '../../src/index';

export function Ok() {
  const ref = React.useRef<ParlanceMicElement>(null);
  React.useEffect(() => {
    ref.current?.addEventListener('toggle', (e: MicToggleEvent) => e.detail.on);
  }, []);
  return (
    <div>
      <parlance-mic ref={ref} preset="glass" visual="bars" bar-count={8} accent="var(--brand)" size={40} state="speech" label="Dictate" />
      <parlance-mic
        key="second"
        className="mic"
        style={{ marginTop: 4 }}
        accent-2="#0af"
        listening-accent="red"
        mirror={false}
        bar-count="12"
        expand="center"
        disabled
        options={{ visual: 'line' }}
        labels={{ label: 'Diktieren' }}
        level={null}
      >
        <span>Diktieren</span>
      </parlance-mic>
    </div>
  );
}

export function Bad() {
  const divRef = React.useRef<HTMLDivElement>(null);
  return (
    <div>
      {/* @ts-expect-error unknown state */}
      <parlance-mic state="recording" />
      {/* @ts-expect-error unknown preset */}
      <parlance-mic preset="loud" />
      {/* @ts-expect-error unknown visual (a literal union, not a string) */}
      <parlance-mic visual="loud" />
      {/* @ts-expect-error wrong value type */}
      <parlance-mic bar-count={{ n: 3 }} />
      {/* @ts-expect-error non-numeric text for a number option */}
      <parlance-mic bar-count="many" />
      {/* @ts-expect-error unknown attribute */}
      <parlance-mic colour="red" />
      {/* @ts-expect-error ref is typed as the element class */}
      <parlance-mic ref={divRef} />
      {/* @ts-expect-error toggle is not a JSX prop: listen with addEventListener through a ref */}
      <parlance-mic onToggle={(e: MicToggleEvent) => e.detail.on} />
    </div>
  );
}
