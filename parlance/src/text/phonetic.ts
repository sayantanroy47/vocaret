/**
 * Compact phonetic key in the spirit of Metaphone, tuned for ASR confusions
 * rather than surname matching: voiced/voiceless pairs collapse (d/t, b/p,
 * g/k, v/f, z/s) and non-initial vowels disappear, so "readies" ≈ "Redis",
 * "post grass" ≈ "postgres", "Qabecl" ≈ "kubectl".
 */
export function phoneticKey(input: string): string {
  let s = input.toLowerCase().replace(/[^a-z0-9]/g, '');
  if (!s) return '';

  s = s
    .replace(/^(kn|gn|pn|ps)/, (m) => m[1])
    .replace(/^wr/, 'r')
    .replace(/^wh/, 'w')
    .replace(/^x/, 's')
    .replace(/x/g, 'ks')
    .replace(/sch/g, 'SK')
    .replace(/tch/g, 'X')
    .replace(/ch|sh/g, 'X')
    .replace(/ti(?=[ao])/g, 'X')
    .replace(/th/g, '0')
    .replace(/ph/g, 'F')
    .replace(/ck/g, 'K')
    .replace(/dg/g, 'J')
    .replace(/(?!^)gh/g, '')
    .replace(/c(?=[eiy])/g, 'S')
    .replace(/[cqk]/g, 'K')
    .replace(/[zs]/g, 'S')
    .replace(/[vf]/g, 'F')
    .replace(/[dt]/g, 'T')
    .replace(/[bp]/g, 'P')
    .replace(/g/g, 'K')
    .replace(/j/g, 'J')
    .replace(/l/g, 'L')
    .replace(/m/g, 'M')
    .replace(/n/g, 'N')
    .replace(/r/g, 'R');

  // h and w/y only matter before a vowel
  s = s.replace(/h(?![aeiou])/g, '').replace(/[wy](?![aeiou])/g, '');

  const first = /^[aeiouy]/.test(s) ? 'A' : '';
  s = s.replace(/[aeiouyhw]/g, '');
  s = (first + s).toUpperCase();

  // collapse doubles
  return s.replace(/(.)\1+/g, '$1');
}
