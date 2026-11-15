import test from 'node:test';
import assert from 'node:assert/strict';
import { mkdtemp, mkdir, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { spawnSync } from 'node:child_process';
import { unavailableReleaseSummary } from '../src/lib/release-summary.ts';
import { REPOSITORY } from '../src/lib/progress.ts';

test('publication check rejects the deployed error-only feed and malformed feeds, but accepts a valid empty snapshot', async () => {
  const root = await mkdtemp(path.join(tmpdir(), 'longshot-publication-'));
  const script = fileURLToPath(new URL('../scripts/check-site.ts', import.meta.url));
  const date = '2026-11-13T00:00:00Z';
  const valid = { version: 1, repository: REPOSITORY, collectionStartedAt: date, generatedAt: date,
    closedSince: date, warning: '', stableRelease: null, items: [] };
  const emptyChannel = { status: 'empty', latest: null, stable: null, baseline: null, compareUrl: null, changes: [], totalChanges: 0, truncated: false };
  const validRelease = { version: 2, repository: REPOSITORY, generatedAt: date, defaultChannel: 'nightly',
    channels: { nightly: emptyChannel, rc: emptyChannel, stable: emptyChannel } };
  try {
    await mkdir(path.join(root, 'dist'));
    await writeFile(path.join(root, 'dist/index.html'), '<html><body>Longshot</body></html>');
    await writeFile(path.join(root, 'dist/release-summary.json'), JSON.stringify(validRelease));
    for (const data of [{ error: 'Progress data was unavailable when the site was built.' }, { ...valid, items: [{}] }, null, '{bad JSON', valid]) {
      await writeFile(path.join(root, 'dist/progress-feed.json'), typeof data === 'string' ? data : JSON.stringify(data));
      const result = spawnSync(process.execPath, [script], { cwd: root, encoding: 'utf8' });
      assert.ifError(result.error);
      assert.equal(result.status, data === valid ? 0 : 1, result.stderr);
      if (data !== valid) assert.match(result.stderr, /Progress feed is not publishable/);
    }
    for (const data of [{ error: 'Release information unavailable.' }, { ...validRelease, channels: {} }, null, '{bad JSON', validRelease]) {
      await writeFile(path.join(root, 'dist/release-summary.json'), typeof data === 'string' ? data : JSON.stringify(data));
      const result = spawnSync(process.execPath, [script], { cwd: root, encoding: 'utf8' });
      assert.ifError(result.error);
      assert.equal(result.status, data === validRelease ? 0 : 1, result.stderr);
      if (data !== validRelease) assert.match(result.stderr, /Release summary is not publishable/);
    }
    await writeFile(path.join(root, 'dist/release-summary.json'), JSON.stringify(unavailableReleaseSummary()));
    const degraded = spawnSync(process.execPath, [script], { cwd: root, encoding: 'utf8' });
    assert.equal(degraded.status, 0, degraded.stderr);
    await rm(path.join(root, 'dist/release-summary.json'));
    const missing = spawnSync(process.execPath, [script], { cwd: root, encoding: 'utf8' });
    assert.equal(missing.status, 1);
    assert.match(missing.stderr, /Release summary is not publishable/);
  } finally {
    await rm(root, { recursive: true, force: true });
  }
});
