import test from 'node:test';
import assert from 'node:assert/strict';
import { selectReleasePair, summarizeCommits, collectReleaseSummary, validateReleaseSummary } from '../src/lib/release-summary.ts';
import { ROOT, REPOSITORY } from '../src/lib/progress.ts';

const date = '2026-11-15T00:00:00Z';
const sha = n => n.toString(16).padStart(40, '0');
const release = (id, extra = {}) => ({ id, tag_name: `nightly-${id}-source`, published_at: `2026-11-${String(id).padStart(2, '0')}T00:00:00Z`, draft: false, prerelease: true, target_commitish: 'main', ...extra });
const commit = (id, message = 'fix(host): clearer crash report') => ({ sha: sha(id), commit: { message }, html_url: 'https://evil.invalid', author: { login: 'private-account' } });
const response = (data, status = 200, headers = {}) => new Response(JSON.stringify(data), { status, headers });
const curated = { [sha(2)]: { title: 'Clearer reports', summary: 'Copy a redacted report from the crash window.', reviewedAt: date } };
function fixture(options = {}) {
  const calls = [];
  const fetcher = async (url, init) => {
    const u = new URL(url); calls.push(u);
    assert.equal(u.origin, 'https://git.magicbean.dev');
    assert.equal(init.redirect, 'error');
    assert.equal(init.headers.Authorization, 'Bearer test-only');
    if (u.pathname.endsWith(REPOSITORY)) return response({ full_name: REPOSITORY, private: false, ...options.repo });
    if (u.pathname.endsWith('/releases/latest')) return response(options.stable || {}, options.stable ? 200 : 404);
    if (u.pathname.endsWith('/releases')) {
      assert.equal(u.searchParams.get('draft'), 'false');
      const page = Number(u.searchParams.get('page'));
      return response(options.pages ? options.pages(page) : page === 1 ? [release(2), release(1)] : [], 200,
        { link: '<https://evil.invalid/steal>; rel="next"' });
    }
    if (u.pathname.includes('/tags/')) {
      const name = decodeURIComponent(u.pathname.split('/').at(-1));
      const id = Number(name.split('-')[1]);
      return response({ name, id: sha(999), commit: { sha: options.badTag ? 'main' : sha(id) } });
    }
    if (u.pathname.includes('/compare/')) {
      const [base, head] = u.pathname.split('/').at(-1).split('...');
      const forward = Number.parseInt(base, 16) < Number.parseInt(head, 16);
      return response(forward ? (options.comparison || { total_commits: 1, commits: [commit(2)] }) : { total_commits: options.diverged ? 1 : 0, commits: options.diverged ? [commit(99)] : [] });
    }
    throw new Error(`Unexpected request ${u.pathname}`);
  };
  return { calls, run: () => collectReleaseSummary({ fetcher, token: 'test-only', now: Date.parse(date), curated }) };
}

test('no stable: choose published dates, ignore drafts, compare previous published build', () => {
  const pair = selectReleasePair([release(8, { draft: true }), release(3), release(9, { published_at: release(2).published_at })], null);
  assert.equal(pair.latest.id, 3);
  assert.equal(pair.baseline.id, 9);
  assert.equal(pair.stable, null);
});

test('new nightly compares with latest stable even across other prereleases', () => {
  const stable = release(1, { prerelease: false });
  const pair = selectReleasePair([release(3), release(2)], stable);
  assert.equal(pair.latest.id, 3);
  assert.equal(pair.baseline.id, 1);
  assert.equal(pair.stable.channel, 'Stable');
});

test('new stable compares with previous stable rather than intervening nightly', () => {
  const stable = release(4, { prerelease: false });
  const pair = selectReleasePair([release(1, { prerelease: false }), release(3)], stable);
  assert.equal(pair.latest.id, 4);
  assert.equal(pair.baseline.id, 1);
  assert.equal(selectReleasePair([release(3)], stable).baseline, null);
});

test('empty list and first release have no invented comparison', () => {
  assert.deepEqual(selectReleasePair([], null), { latest: null, stable: null, baseline: null });
  assert.equal(selectReleasePair([release(1)], null).baseline, null);
});

test('invalid published metadata or stable channel cannot produce a summary', () => {
  for (const extra of [{ id: 0 }, { published_at: 'invalid' }, { tag_name: '' }, { prerelease: 'false' }, { draft: undefined }]) {
    assert.throws(() => selectReleasePair([release(1, extra)], null));
  }
  assert.throws(() => selectReleasePair([], release(1)), /stable/);
});

test('only included commit subjects and exact-SHA curation are published', () => {
  const changes = summarizeCommits({ total_commits: 3, commits: [commit(2, 'feat(host): reports\n\nPRIVATE BODY'), commit(3, 'perf: preparation'), commit(4, 'Plain subject')] }, curated);
  assert.deepEqual(changes.map(c => c.group), ['Features', 'Performance', 'Other']);
  assert.equal(changes[0].highlight.title, 'Clearer reports');
  assert.equal(changes[1].highlight, null);
  assert.equal(changes[0].url, `${ROOT}/commit/${sha(2)}`);
  for (const forbidden of ['PRIVATE BODY', 'private-account', 'evil.invalid', 'main']) assert(!JSON.stringify(changes).includes(forbidden));
});

test('commit subjects follow the existing public-game wording policy', () => {
  const changes = summarizeCommits({ total_commits: 1, commits: [commit(2, 'fix: Zelda controls')] });
  assert(!changes[0].title.includes('Zelda'));
});

test('incomplete, duplicated and malformed comparisons fail closed', () => {
  for (const comparison of [
    { total_commits: 2, commits: [commit(2)] },
    { total_commits: 2, commits: [commit(2), commit(2)] },
    { total_commits: 1, commits: [{ ...commit(2), sha: 'main' }] },
    { total_commits: 1, commits: [commit(2, '\nNo subject')] },
  ]) assert.throws(() => summarizeCommits(comparison));
  assert.throws(() => summarizeCommits({ total_commits: 0, commits: [] }, { main: curated[sha(2)] }));
});

test('collector resolves immutable tag commits, not target branch or annotated tag object', async () => {
  const { run, calls } = fixture();
  const data = await run();
  assert.equal(data.latest.sha, sha(2));
  assert.equal(data.baseline.sha, sha(1));
  assert.equal(data.stable, null);
  assert.equal(data.compareUrl, `${ROOT}/compare/${sha(1)}...${sha(2)}`);
  assert.equal(data.changes.length, 1);
  assert(calls.some(u => u.searchParams.get('page') === '2'));
  assert(!JSON.stringify(data).includes('test-only'));
});

test('collector follows its own pages even if server returns fewer than requested or hostile links', async () => {
  const { run, calls } = fixture({ pages: page => page === 1 ? [release(1)] : page === 2 ? [release(3), release(2)] : [] });
  const data = await run();
  assert.equal(data.latest.id, 3);
  assert.equal(data.baseline.id, 2);
  assert(calls.some(u => u.searchParams.get('page') === '3'));
});

test('repeating pages and history beyond the safety bound are rejected', async () => {
  await assert.rejects(fixture({ pages: () => [release(1)] }).run(), /Repeated/);
  await assert.rejects(fixture({ pages: page => [release(page)] }).run(), /pagination limit/);
});

test('collector rejects private or incorrect repositories before release collection', async () => {
  for (const repo of [{ private: true }, { full_name: 'Other/Repo' }]) {
    const { run, calls } = fixture({ repo });
    await assert.rejects(run(), /public Longshot/);
    assert.equal(calls.length, 1);
  }
});

test('unresolved tags, incomplete diffs and divergent release ancestry are rejected', async () => {
  await assert.rejects(fixture({ badTag: true }).run(), /tag/);
  await assert.rejects(fixture({ comparison: { total_commits: 2, commits: [commit(2)] } }).run(), /Incomplete/);
  await assert.rejects(fixture({ diverged: true }).run(), /ancestor/);
});

test('empty repository is an explicit valid state without tag or compare requests', async () => {
  const { run, calls } = fixture({ pages: () => [] });
  const data = await run();
  assert.equal(data.status, 'empty');
  assert.equal(data.compareUrl, null);
  assert.deepEqual(data.changes, []);
  assert.equal(calls.length, 3);
});

test('snapshot validation rejects missing fields and forged output links', async () => {
  const data = await fixture().run();
  for (const mutate of [
    d => { delete d.stable; },
    d => { d.compareUrl = 'https://evil.invalid'; },
    d => { d.latest.url = 'javascript:alert(1)'; },
    d => { d.changes[0].url = `${ROOT}/commit/${sha(99)}`; },
    d => { d.baseline = null; d.compareUrl = null; },
    d => { d.status = 'empty'; },
  ]) {
    const bad = structuredClone(data); mutate(bad);
    assert.throws(() => validateReleaseSummary(bad));
  }
});
