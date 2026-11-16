import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import test from 'node:test';

const read = (path: string) => readFileSync(new URL(path, import.meta.url), 'utf8');

test('published requirements stay in sync with the README source', () => {
  const readme = read('../../README.md');
  const page = read('../src/content/docs/requirements.mdx');
  const source = readme.split('### What you need\n')[1]?.split('\n### ')[0];
  const published = page.split('**Your game copy:**')[1]?.split('\n## Next steps')[0];
  assert(source && published, 'requirements section boundaries must exist');
  // Only the two intentional link destinations and the maintainer comment differ.
  const normalized = source.slice(source.indexOf('**Your game copy:**'))
    .replaceAll('https://longshot.magicbean.dev/tested-configurations/', '/tested-configurations/')
    .replace(/\]\(#(project-status|intel-laptops)\)/g,
      '](' + 'https://git.magicbean.dev/MagicBeanDev/Longshot/src/branch/main/README.md#$1)');
  assert.equal(('**Your game copy:**' + published).trim(), normalized.trim());
});
