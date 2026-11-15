import test from 'node:test';
import assert from 'node:assert/strict';
import { selectReleasePair, summarizeCommits, collectReleaseSummary, validateReleaseSummary, releaseHighlights, MAX_CHANGES, unavailableReleaseSummary } from '../src/lib/release-summary.ts';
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
      const id = name.includes('-rc.') ? Number(name.split('-rc.')[1]) : Number(name.split('-')[1]);
      return response({ name, id: sha(999), commit: { sha: options.badTag ? 'main' : sha(id) } });
    }
    if (u.pathname.includes('/git/commits/')) return response(options.unknownHighlight ? {} : { sha: u.pathname.split('/').at(-1) }, options.unknownHighlight ? 404 : 200);
    if (u.pathname.endsWith('/commits')) {
      assert.equal(u.searchParams.get('stat'), 'false');
      assert.equal(u.searchParams.get('files'), 'false');
      assert.equal(u.searchParams.get('verification'), 'false');
      const base = u.searchParams.get('not'), head = u.searchParams.get('sha');
      const limit = Number(u.searchParams.get('limit'));
      assert(limit <= MAX_CHANGES);
      const forward = Number.parseInt(base, 16) < Number.parseInt(head, 16);
      if (options.failHead === head) return response({}, 403);
      const comparison = forward ? (options.comparison || { total_commits: 1, commits: [commit(2)] })
        : { total_commits: options.diverged ? 1 : 0, commits: options.diverged ? [commit(99)] : [] };
      return response(comparison.commits.slice(0, limit), 200, { 'x-total-count': String(comparison.total_commits) });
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
  const data = (await run()).channels.nightly;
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
  const data = (await run()).channels.nightly;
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

test('unresolved tags, incomplete ranges and divergent ancestry degrade only their channel', async () => {
  for (const options of [{ badTag: true }, { comparison: { total_commits: 2, commits: [commit(2)] } }, { diverged: true }]) {
    const data = await fixture(options).run();
    assert.equal(data.channels.nightly.status, 'unavailable');
    assert.deepEqual(data.channels.nightly.changes, []);
    assert.equal(data.channels.rc.status, 'empty');
    validateReleaseSummary(data);
  }
});

test('empty repository is an explicit valid state without tag or compare requests', async () => {
  const { run, calls } = fixture({ pages: () => [] });
  const data = (await run()).channels.nightly;
  assert.equal(data.status, 'empty');
  assert.equal(data.compareUrl, null);
  assert.deepEqual(data.changes, []);
  assert.equal(calls.length, 4);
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
    const bad = structuredClone(data); mutate(bad.channels.nightly);
    assert.throws(() => validateReleaseSummary(bad));
  }
});


test('RC tags get a release-candidate channel; other previews are not mislabeled', () => {
  const rc = release(3, { tag_name: 'v3.0.0-rc.3' });
  const pair = selectReleasePair([release(4), rc, release(2, { tag_name: 'v3.0.0-rc.2' })], null, 'Release candidate');
  assert.equal(pair.latest.tag, 'v3.0.0-rc.3');
  assert.equal(pair.latest.channel, 'Release candidate');
  assert.equal(pair.baseline.id, 2);
  assert.equal(selectReleasePair([release(3, { tag_name: 'v3.0.0-beta.1' })], null, 'Release candidate').latest, null);
});

test('an older RC never compares against a stable published after it', () => {
  const rc = release(3, { tag_name: 'v3.0.0-rc.3' });
  const stable = release(4, { prerelease: false });
  const pair = selectReleasePair([rc, release(2, { prerelease: false })], stable, 'Release candidate');
  assert.equal(pair.latest.id, 3);
  assert.equal(pair.baseline.id, 2);
  assert.equal(pair.stable.id, 2);
  const first = selectReleasePair([rc], stable, 'Release candidate');
  assert.equal(first.baseline, null);
});

test('collector builds all three channels with independent ranges and the newest channel selected', async () => {
  const stable = release(2, { prerelease: false });
  const releases = [release(6), release(5, { tag_name: 'v3.0.0-rc.5' }), stable, release(1, { prerelease: false })];
  const { run, calls } = fixture({ stable, pages: page => page === 1 ? releases : [] });
  const data = await run();
  assert.equal(data.version, 2);
  assert.equal(data.defaultChannel, 'nightly');
  assert.deepEqual(Object.values(data.channels).map(c => c.latest.id), [6, 5, 2]);
  assert.deepEqual(Object.values(data.channels).map(c => c.baseline.id), [2, 2, 1]);
  assert.equal(calls.filter(u => u.pathname.endsWith('/tags/nightly-2-source')).length, 1);
  for (const [id, panel] of Object.entries(data.channels)) {
    assert.equal(panel.compareUrl, `${ROOT}/compare/${panel.baseline.sha}...${panel.latest.sha}`, id);
  }
});

test('new RC or stable becomes default, while unavailable channels stay explicit', async () => {
  for (const newest of [release(4, { tag_name: 'v3.0.0-rc.4' }), release(4, { prerelease: false })]) {
    const data = await fixture({ stable: newest.prerelease ? null : newest, pages: page => page === 1 ? [newest, release(2)] : [] }).run();
    assert.equal(data.defaultChannel, newest.prerelease ? 'rc' : 'stable');
    assert.equal(data.channels[newest.prerelease ? 'stable' : 'rc'].status, 'empty');
  }
});

test('publication rejects missing channels, channel mixing and invalid default selection', async () => {
  const data = await fixture().run();
  for (const mutate of [
    d => { delete d.channels.rc; },
    d => { d.channels.preview = d.channels.nightly; },
    d => { d.channels.rc = d.channels.nightly; },
    d => { d.defaultChannel = 'stable'; },
    d => { d.channels.rc.changes = d.channels.nightly.changes; },
  ]) {
    const bad = structuredClone(data); mutate(bad);
    assert.throws(() => validateReleaseSummary(bad));
  }
});


test('large release ranges request only the first 50 commits and retain the full count', async () => {
  const { run, calls } = fixture({ comparison: { total_commits: 100000, commits: Array.from({ length: 50 }, (_, i) => commit(i + 2)) } });
  const data = (await run()).channels.nightly;
  assert.equal(data.totalChanges, 100000);
  assert.equal(data.changes.length, 50);
  assert.equal(data.truncated, true);
  assert.equal(calls.filter(u => u.pathname.endsWith('/commits')).length, 2);
  assert(!calls.some(u => u.pathname.includes('/compare/')));
});

test('a failed nightly request preserves working RC and stable panels', async () => {
  const stable = release(2, { prerelease: false });
  const data = await fixture({ stable, failHead: sha(6), pages: page => page === 1 ? [release(6), release(5, { tag_name: 'v3.0.0-rc.5' }), stable, release(1, { prerelease: false })] : [] }).run();
  assert.equal(data.channels.nightly.status, 'unavailable');
  assert.equal(data.channels.rc.status, 'available');
  assert.equal(data.channels.stable.status, 'available');
  assert.equal(data.defaultChannel, 'rc');
});

test('RC baseline ignores nightlies and their pruning', () => {
  const rc = release(5, { tag_name: 'v3.0.0-rc.5' });
  const previous = release(2, { tag_name: 'v3.0.0-rc.2' });
  for (const list of [[rc, previous], [rc, release(4), previous]]) assert.equal(selectReleasePair(list, null, 'Release candidate').baseline.id, 2);
});

test('unknown highlight commits are excluded and feature/fix/perf subjects precede chores', async () => {
  const panel = (await fixture({ unknownHighlight: true }).run()).channels.nightly;
  assert.equal(panel.changes[0].highlight, null);
  const changes = summarizeCommits({ total_commits: 4, commits: [commit(2, 'chore: policy'), commit(3, 'fix: controls'), commit(4, 'perf: speed'), commit(5, 'feat: settings')] });
  assert.deepEqual(releaseHighlights(changes).map(c => c.group), ['Fixes', 'Performance', 'Features']);
});

test('immutable branded subjects use neutral display text without breaking publication', () => {
  const changes = summarizeCommits({ total_commits: 3, commits: [commit(2, 'fix: Epona'), commit(3, 'feat: Triforce'), commit(4, 'fix: Navi')] });
  assert(!/Epona|Triforce|Navi/.test(JSON.stringify(changes)));
  assert(changes.every(c => c.url.startsWith(ROOT + '/commit/')));
});

test('complete collection outage has an explicit valid unavailable snapshot', () => {
  const data = unavailableReleaseSummary(Date.parse(date));
  validateReleaseSummary(data);
  assert(Object.values(data.channels).every(c => c.status === 'unavailable'));
});
