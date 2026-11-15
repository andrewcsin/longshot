// A single open incident per production outage; do not comment on every hourly retry.
import { pathToFileURL } from 'node:url';

export const marker = '<!-- longshot-website-refresh-failure -->';

export async function reportRefresh({ api, token, result, runUrl, sha }, request = fetch) {
  if (!['success', 'failure'].includes(result)) throw new Error('Unknown refresh result');
  const call = async (method, path, data, base = api) => {
    const response = await request(base + path, {
      method, redirect: 'error', signal: AbortSignal.timeout(15_000),
      headers: { Authorization: `token ${token}`, 'Content-Type': 'application/json' },
      body: data === undefined ? undefined : JSON.stringify(data),
    });
    // Do not echo response bodies, which may contain private proxy diagnostics.
    if (!response.ok) throw new Error(`Refresh report: ${method} ${path}: HTTP ${response.status}`);
    return response.status === 204 ? null : response.json();
  };
  const identity = await call('GET', '', undefined, api.replace(/\/repos\/[^/]+\/[^/]+$/, '/user'));
  // Forgejo job tokens authenticate as its reserved Actions user, not a positive-ID account.
  const actionsUser = identity?.id === -2 && identity.login === 'forgejo-actions';
  if (!Number.isSafeInteger(identity?.id) || (identity.id < 1 && !actionsUser)) throw new Error('Refresh report: cannot verify authenticated identity');
  let incident;
  for (let page = 1; page <= 20; page++) {
    const issues = await call('GET', `/issues?state=open&type=issues&limit=50&page=${page}`);
    if (!Array.isArray(issues)) throw new Error('Refresh report: invalid issue list');
    incident = issues.find(issue => !issue.pull_request && issue.user?.id === identity.id && issue.body?.startsWith(marker));
    if (incident || issues.length === 0) break;
    if (page === 20) throw new Error('Refresh report: issue pagination limit reached');
  }
  if (result === 'failure' && !incident) {
    await call('POST', '/issues', {
      title: 'Website refresh failed — published release tabs may be stale',
      body: `${marker}\nThe production website refresh failed. Inspect [the failing run](${runUrl})` +
        ` for the failing step. Source: \`${sha}\`.\n\n` +
        'The release tabs may still show an older snapshot. The hourly refresh retries at minute 7 UTC; ' +
        'fix the source or service and rerun Website on main. This issue closes after a successful deployment. ' +
        'Repeated failures leave this issue open without duplicate comments.',
    });
    return 'opened';
  }
  if (result === 'success' && incident) {
    if (!Number.isSafeInteger(incident.number) || incident.number < 1) throw new Error('Invalid incident number');
    await call('PATCH', `/issues/${incident.number}`, {
      state: 'closed',
      body: `${incident.body}\n\nRecovered: [successful deployment](${runUrl}), source \`${sha}\`.`,
    });
    return 'closed';
  }
  return 'unchanged';
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const env = process.env;
  reportRefresh({ api: env.API, token: env.REFRESH_TOKEN, result: env.REFRESH_RESULT,
    runUrl: env.RUN_URL, sha: env.HEAD_SHA }).then(state => console.log(`Website refresh incident: ${state}`))
    .catch(error => { console.error(error.message); process.exitCode = 1; });
}
