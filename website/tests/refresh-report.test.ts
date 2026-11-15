import { test } from 'node:test';
import assert from 'node:assert/strict';
import { marker, reportRefresh } from '../scripts/report-refresh.mjs';

const config = { api: 'https://forge.invalid/api/v1/repos/team/site', token: 'test-token',
  runUrl: 'https://forge.invalid/team/site/actions/runs/42', sha: 'a'.repeat(40), result: 'failure' };
const actionsUser = { id: -2, login: 'forgejo-actions' };
const incident = { user: actionsUser, number: 17, body: `${marker}\nOriginal failure` };
function fake(pages: unknown[], identity: unknown = actionsUser) {
  const calls: { url: string; options: RequestInit }[] = [];
  return { calls, request: async (url: string, options: RequestInit) => {
    calls.push({ url, options });
    if (url.endsWith('/user')) return Response.json(identity);
    return new Response(JSON.stringify(options.method === 'GET' ? pages.shift() : {}));
  } };
}

test('first failure creates one linked incident after searching every issue page', async () => {
  const api = fake([[{ number: 1, body: 'Unrelated' }], []]);
  assert.equal(await reportRefresh(config, api.request), 'opened');
  assert.equal(api.calls.length, 4);
  assert.match(api.calls[2].url, /page=2$/);
  const body = JSON.parse(api.calls[3].options.body as string).body;
  assert.ok(body.startsWith(marker));
  assert.ok(body.includes(config.runUrl));
  assert.ok(body.includes(config.sha));
  assert.ok(!body.includes(config.token));
  assert.equal(api.calls[3].options.redirect, 'error');
});

test('repeated failures leave the incident alone without hourly comments', async () => {
  const api = fake([[incident]]);
  assert.equal(await reportRefresh(config, api.request), 'unchanged');
  assert.equal(api.calls.length, 2);
});

test('successful deployment closes incident and preserves failure evidence', async () => {
  const api = fake([[incident]]);
  assert.equal(await reportRefresh({ ...config, result: 'success' }, api.request), 'closed');
  assert.equal(api.calls[2].url, `${config.api}/issues/17`);
  assert.equal(api.calls[2].options.method, 'PATCH');
  const body = JSON.parse(api.calls[2].options.body as string);
  assert.equal(body.state, 'closed');
  assert.ok(body.body.startsWith(incident.body));
  assert.match(body.body, /Recovered/);
});

test('healthy runs with no incident make no writes', async () => {
  const api = fake([[]]);
  assert.equal(await reportRefresh({ ...config, result: 'success' }, api.request), 'unchanged');
  assert.equal(api.calls.length, 2);
});

test('API failures do not expose response bodies or create duplicate incidents', async () => {
  let calls = 0;
  await assert.rejects(reportRefresh(config, async () => {
    calls++;
    return new Response('private diagnostic', { status: 503 });
  }), /^Error: Refresh report: GET .*HTTP 503$/);
  assert.equal(calls, 1);
});

test('invalid and endless lists fail closed instead of opening a duplicate', async () => {
  await assert.rejects(reportRefresh(config, fake([{}]).request), /invalid issue list/);
  const api = fake(Array.from({ length: 20 }, () => [{ number: 1, body: 'Unrelated' }]));
  await assert.rejects(reportRefresh(config, api.request), /pagination limit/);
  assert.equal(api.calls.length, 21);
});

test('PRs cannot masquerade as refresh incidents', async () => {
  const api = fake([[{ ...incident, pull_request: {} }], []]);
  assert.equal(await reportRefresh(config, api.request), 'opened');
});


test('a stranger copying the marker neither suppresses a failure nor receives recovery edits', async () => {
  const forged = { ...incident, user: { id: 99 } };
  for (const result of ['success', 'failure']) {
    const api = fake([[forged], []]);
    assert.equal(await reportRefresh({ ...config, result }, api.request), result === 'failure' ? 'opened' : 'unchanged');
    assert(!api.calls.some(c => c.options.method === 'PATCH'));
  }
});

test('an unverifiable action identity makes no writes', async () => {
  const calls = [];
  await assert.rejects(reportRefresh(config, async (url, options) => { calls.push(options.method); return Response.json({}); }), /identity/);
  assert.deepEqual(calls, ['GET']);
});


test('ordinary authenticated accounts still own only their own incidents', async () => {
  const user = { id: 42, login: 'refresh-bot' };
  const api = fake([[{ ...incident, user }]], user);
  assert.equal(await reportRefresh({ ...config, result: 'success' }, api.request), 'closed');
});

test('invalid and mismatched system identities cannot read or write incidents', async () => {
  for (const identity of [null, {}, { id: 0 }, { id: -1 }, { id: -3 },
    { id: -2 }, { id: -2, login: 'someone-else' }, { id: '-2', login: 'forgejo-actions' }, { id: 1.5 }]) {
    const api = fake([[]], identity);
    await assert.rejects(reportRefresh(config, api.request), /identity/);
    assert.deepEqual(api.calls.map(c => c.options.method), ['GET']);
  }
});
