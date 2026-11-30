// Builds custom-elements.json (https://github.com/webcomponents/custom-elements-manifest)
// from the package's own option table, so the manifest cannot drift from SPECS.
// `api` is the module namespace of src/index.ts or dist/index.js.

const typeOf = (spec) => {
  switch (spec.kind) {
    case 'number':
      return 'number';
    case 'enum':
      return spec.values.map((v) => `'${v}'`).join(' | ');
    case 'bool':
      return 'boolean';
    default:
      return 'string';
  }
};

const rangeOf = (spec) => (spec.kind === 'number' ? ` ${spec.int ? 'Integer' : 'Number'} ${spec.min}..${spec.max}.` : '');
const defaultOf = (spec) => (spec.kind === 'color' ? undefined : JSON.stringify(spec.def));

/** @param {any} api */
export function buildManifest(api) {
  const { SPECS, OPTION_KEYS, attributeName, cssPropertyName, MIC_STATES, MIC_PRESET_NAMES, MIC_DEFAULT_LABELS } = api;
  const union = (xs) => xs.map((v) => `'${v}'`).join(' | ');
  const optionAttributes = OPTION_KEYS.map((key) => {
    const spec = SPECS[key];
    const a = { name: attributeName(key), type: { text: typeOf(spec) }, description: `${spec.doc}${rangeOf(spec)} Also the \`${key}\` option and \`${cssPropertyName(key)}\`.` };
    const d = defaultOf(spec);
    if (d !== undefined) a.default = d;
    return a;
  });
  const cssProperties = [
    ...OPTION_KEYS.map((key) => {
      const spec = SPECS[key];
      const p = { name: cssPropertyName(key), description: `${spec.doc}${rangeOf(spec)}`, syntax: spec.kind === 'color' ? '<color>' : '*' };
      const d = defaultOf(spec);
      if (d !== undefined) p.default = d.replace(/^"|"$/g, '');
      return p;
    }),
    { name: '--vocaret-mic-focus', description: 'Focus ring colour. Default: the accent.', syntax: '<color>' },
  ];
  const field = (name, type, description, extra = {}) => ({ kind: 'field', name, type: { text: type }, description, ...extra });
  const method = (name, params, description, ret = 'void') => ({
    kind: 'method',
    name,
    parameters: params.map(([n, t]) => ({ name: n, type: { text: t } })),
    return: { type: { text: ret } },
    description,
  });
  const labelKeys = Object.keys(MIC_DEFAULT_LABELS);
  return {
    schemaVersion: '2.1.0',
    readme: 'README.md',
    modules: [
      {
        kind: 'javascript-module',
        path: 'dist/index.js',
        declarations: [
          {
            kind: 'class',
            name: 'VocaretMicElement',
            tagName: 'vocaret-mic',
            customElement: true,
            description:
              'Audio-reactive dictation toggle. Feed it `state` and `setLevel()` from the speech engine; it fires `toggle` when the user asks to start or stop.',
            superclass: { name: 'HTMLElement', package: 'global:' },
            attributes: [
              { name: 'state', type: { text: union(MIC_STATES) }, default: '"idle"', fieldName: 'state', description: 'Dictation state as reported by the engine. Its finished and cancelled count as idle.' },
              { name: 'disabled', type: { text: 'boolean' }, fieldName: 'disabled', description: 'Same as state="disabled".' },
              { name: 'label', type: { text: 'string' }, default: '"Dictate"', fieldName: 'label', description: 'Accessible name. Wins over labels.label.' },
              { name: 'preset', type: { text: union(MIC_PRESET_NAMES) }, default: '"default"', fieldName: 'preset', description: 'Bundle of options under every other layer.' },
              { name: 'variant', type: { text: "'ribbon'" }, default: '"ribbon"', fieldName: 'variant', description: 'Always ribbon; aura and halo are retired.' },
              ...optionAttributes,
            ],
            members: [
              field('state', union(MIC_STATES), 'Dictation state (reflects the attribute). Setting finished or cancelled sets idle.', { default: '"idle"', attribute: 'state' }),
              field('disabled', 'boolean', 'Reflects the attribute.', { attribute: 'disabled' }),
              field('label', 'string', 'Accessible name: the label attribute, else labels.label, else "Dictate".', { attribute: 'label' }),
              field('labels', 'MicLabels', `Localised strings; set a partial object (${labelKeys.join(', ')}).`),
              field('preset', union(MIC_PRESET_NAMES), 'Preset name (reflects the attribute).', { attribute: 'preset' }),
              field('options', 'MicStyle', 'JS options layer (highest precedence). Assigning replaces it.'),
              field('level', 'MicLevel | null', 'Last level passed in; setting it is the same as setLevel().'),
              field('size', 'number', 'Resolved button height in px.'),
              field('theme', "'light' | 'dark' | 'auto'", 'Resolved theme.'),
              field('resolvedStyle', 'ResolvedStyle', 'The full resolved style.', { readonly: true }),
              field('variant', "'ribbon'", "Always 'ribbon'."),
              method('setLevel', [['level', 'MicLevel']], 'Per-frame level update; values are copied.'),
              method('setOptions', [['options', 'MicStyle']], 'Merge into the JS options layer; undefined removes a key.'),
              method('refreshTheme', [], 'Re-read --vocaret-mic-* custom properties.'),
            ],
            events: [
              {
                name: 'toggle',
                type: { text: 'MicToggleEvent' },
                description:
                  'Click, Space or Enter. Does not bubble. detail.on is true when the click asks to start (state idle or error), false to stop; detail.state is the state at click time.',
              },
            ],
            cssProperties,
            cssParts: [{ name: 'button', description: 'The inner native button (hit area and focus ring).' }],
          },
        ],
        exports: [{ kind: 'js', name: 'VocaretMicElement', declaration: { name: 'VocaretMicElement', module: 'dist/index.js' } }],
      },
      {
        kind: 'javascript-module',
        path: 'dist/define.js',
        declarations: [],
        exports: [{ kind: 'custom-element-definition', name: 'vocaret-mic', declaration: { name: 'VocaretMicElement', module: 'dist/index.js' } }],
      },
    ],
  };
}
