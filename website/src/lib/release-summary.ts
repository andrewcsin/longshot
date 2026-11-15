import { readFile } from 'node:fs/promises';
import { REPOSITORY, ROOT } from './progress.ts';
import { publicGameText } from './public-copy.ts';
import { progressRequest } from './progress-request.ts';

const API = `https://git.magicbean.dev/api/v1/repos/${REPOSITORY}`;
const shaPattern = /^[a-f0-9]{40}$/;
const dateOK = (value) => typeof value === 'string' && Number.isFinite(Date.parse(value));
const textOK = (value, max = 400) => typeof value === 'string' && value.trim().length > 0 && value.length <= max;
export const releaseChannels = [
  { id: 'nightly', label: 'Nightly' },
  { id: 'rc', label: 'Release candidate' },
  { id: 'stable', label: 'Stable' },
];
export const changeGroups = ['Features', 'Fixes', 'Performance', 'Other'];

export function releaseInfo(raw) {
  if (raw?.draft === true) return null;
  if (raw?.draft !== false || !Number.isSafeInteger(raw.id) || raw.id <= 0 || !textOK(raw.tag_name, 200) ||
      !dateOK(raw.published_at) || typeof raw.prerelease !== 'boolean') throw new Error('Invalid published release.');
  return { id: raw.id, tag: raw.tag_name, publishedAt: raw.published_at,
    channel: !raw.prerelease ? 'Stable' : /^nightly-/i.test(raw.tag_name) ? 'Nightly' : /^v?\d+\.\d+\.\d+-rc\.\d+$/i.test(raw.tag_name) ? 'Release candidate' : 'Preview',
    url: `${ROOT}/releases/tag/${encodeURIComponent(raw.tag_name)}` };
}

/** Published dates select releases, never merge dates, version guesses or the launcher's releases. */
export function selectReleasePair(rawReleases, rawStable, channel = null) {
  if (!Array.isArray(rawReleases)) throw new Error('Invalid release list.');
  const publishedStable = rawStable ? releaseInfo(rawStable) : null;
  if (rawStable && (!publishedStable || publishedStable.channel !== 'Stable')) throw new Error('Invalid stable release.');
  const releases = new Map(rawReleases.map(releaseInfo).filter(Boolean).map(r => [r.id, r]));
  if (publishedStable) releases.set(publishedStable.id, publishedStable);
  const ordered = [...releases.values()].sort((a, b) => Date.parse(b.publishedAt) - Date.parse(a.publishedAt) || b.id - a.id);
  const latest = ordered.find(r => !channel || r.channel === channel) || null;
  // A channel may be older than the current stable. Never compare it against a
  // release published later: select the latest stable at this release's date.
  const older = latest ? ordered.filter(r => r.id !== latest.id && Date.parse(r.publishedAt) <= Date.parse(latest.publishedAt)) : [];
  const stable = latest?.channel === 'Stable' ? latest : older.find(r => r.channel === 'Stable') || null;
  const baseline = latest?.channel === 'Stable' ? older.find(r => r.channel === 'Stable') || null : stable || older[0] || null;
  return { latest, stable, baseline };
}

export function validateHighlights(curated) {
  if (!curated || typeof curated !== 'object' || Array.isArray(curated)) throw new Error('Invalid release highlights.');
  for (const [sha, entry] of Object.entries(curated)) {
    if (!shaPattern.test(sha) || !entry || !textOK(entry.title, 100) || !textOK(entry.summary, 300) ||
        !dateOK(entry.reviewedAt)) throw new Error('Invalid curated release highlight.');
  }
}

export function summarizeCommits(comparison, curated = {}) {
  validateHighlights(curated);
  if (!Number.isSafeInteger(comparison?.total_commits) || comparison.total_commits < 0 ||
      !Array.isArray(comparison.commits) || comparison.commits.length !== comparison.total_commits) {
    throw new Error('Incomplete release comparison.');
  }
  const seen = new Set();
  return comparison.commits.map(raw => {
    if (!shaPattern.test(raw.sha) || seen.has(raw.sha) || typeof raw.commit?.message !== 'string') {
      throw new Error('Invalid release commit.');
    }
    seen.add(raw.sha);
    const title = raw.commit.message.split(/\r?\n/, 1)[0].trim();
    if (!textOK(title, 1000)) throw new Error('Invalid release commit title.');
    const conventional = title.match(/^(feat|fix|perf|docs|build|ci|test|refactor|chore|revert)(?:\([^)]*\))?!?:\s*(.+)$/i);
    const group = ({ feat: 'Features', fix: 'Fixes', perf: 'Performance' })[conventional?.[1].toLowerCase()] || 'Other';
    const reviewed = curated[raw.sha];
    // Only the first line is ever public. Bodies, author accounts and API-supplied URLs are discarded.
    return { sha: raw.sha, group, title: publicGameText(title), url: `${ROOT}/commit/${raw.sha}`,
      highlight: reviewed ? { title: publicGameText(reviewed.title), summary: publicGameText(reviewed.summary), reviewedAt: reviewed.reviewedAt } : null };
  });
}

function validateReleasePanel(data) {
  if (!data || !['available', 'empty'].includes(data.status) || !Array.isArray(data.changes)) throw new Error('Release summary is unavailable or invalid.');
  for (const field of ['latest', 'stable', 'baseline']) {
    if (data[field] !== null && (!data[field] || typeof data[field] !== 'object')) throw new Error('Missing release metadata.');
  }
  for (const release of [data.latest, data.stable, data.baseline].filter(Boolean)) {
    if (!Number.isSafeInteger(release.id) || release.id <= 0 || !textOK(release.tag, 200) ||
        !['Stable', 'Nightly', 'Release candidate', 'Preview'].includes(release.channel) || !dateOK(release.publishedAt) ||
        !shaPattern.test(release.sha) || release.url !== `${ROOT}/releases/tag/${encodeURIComponent(release.tag)}`) {
      throw new Error('Invalid release summary metadata.');
    }
  }
  if (data.stable && data.stable.channel !== 'Stable') throw new Error('Invalid stable channel.');
  if ((data.status === 'available') !== Boolean(data.latest)) throw new Error('Invalid release summary state.');
  if (!data.latest && (data.baseline || data.stable)) throw new Error('Unexpected release baseline.');
  if (data.baseline && (data.baseline.id === data.latest.id || Date.parse(data.baseline.publishedAt) > Date.parse(data.latest.publishedAt))) {
    throw new Error('Invalid release baseline.');
  }
  const expected = data.baseline ? `${ROOT}/compare/${data.baseline.sha}...${data.latest.sha}` : null;
  if (data.compareUrl !== expected || (!data.baseline && data.changes.length)) throw new Error('Invalid release comparison link.');
  const seen = new Set();
  for (const change of data.changes) {
    if (!shaPattern.test(change.sha) || seen.has(change.sha) || !changeGroups.includes(change.group) || !textOK(change.title, 1200) ||
        change.url !== `${ROOT}/commit/${change.sha}`) throw new Error('Invalid release summary change.');
    if (change.highlight) validateHighlights({ [change.sha]: change.highlight });
    seen.add(change.sha);
  }
  return data;
}

export function validateReleaseSummary(data) {
  if (!data || data.version !== 2 || data.repository !== REPOSITORY || !dateOK(data.generatedAt) ||
      !data.channels || Object.keys(data.channels).sort().join(',') !== 'nightly,rc,stable') throw new Error('Invalid release channels.');
  for (const channel of releaseChannels) {
    const panel = validateReleasePanel(data.channels[channel.id]);
    if (panel.latest && panel.latest.channel !== channel.label) throw new Error('Release is in the wrong channel.');
  }
  if (data.defaultChannel !== defaultReleaseChannel(data.channels)) throw new Error('Invalid default release channel.');
  return data;
}

export function defaultReleaseChannel(channels) {
  return releaseChannels.filter(c => channels[c.id].latest).sort((a, b) =>
    Date.parse(channels[b.id].latest.publishedAt) - Date.parse(channels[a.id].latest.publishedAt) ||
    channels[b.id].latest.id - channels[a.id].latest.id)[0]?.id || 'nightly';
}

export async function collectReleaseSummary({ fetcher = fetch, token = '', curated = {}, now = Date.now(), wait } = {}) {
  validateHighlights(curated);
  const headers = { Accept: 'application/json', 'User-Agent': 'Longshot-docs-releases' };
  if (token) headers.Authorization = `Bearer ${token}`;
  // Every URL is constructed here; no response-provided link receives the build credential.
  const request = async (suffix, allowNotFound = false) =>
    (await progressRequest(API + suffix, { fetcher, headers, allowNotFound, wait })).data;
  const repo = await request('');
  if (repo?.private !== false || repo.full_name?.toLowerCase() !== REPOSITORY.toLowerCase()) throw new Error('Release source must be the public Longshot repository.');
  async function publishedReleases() {
    const releases = [];
    const ids = new Set();
    // Page numbers are ours, not response-provided URLs. Read through an empty page
    // even when the server caps page size below 100; reject truncation and loops.
    for (let page = 1; page <= 20; page++) {
      const batch = await request(`/releases?draft=false&limit=100&page=${page}`);
      if (!Array.isArray(batch)) throw new Error('Invalid release list.');
      if (!batch.length) return releases;
      for (const raw of batch) {
        if (!Number.isSafeInteger(raw?.id) || ids.has(raw.id)) throw new Error('Repeated or invalid release page.');
        ids.add(raw.id);
        releases.push(raw);
      }
    }
    throw new Error('Release pagination limit reached; refusing a partial summary.');
  }
  const [releases, stable] = await Promise.all([publishedReleases(), request('/releases/latest', true)]);
  const resolved = new Map();
  async function resolve(release) {
    if (!release) return null;
    if (!resolved.has(release.id)) {
      const tag = await request(`/tags/${encodeURIComponent(release.tag)}`);
      if (tag?.name !== release.tag || !shaPattern.test(tag.commit?.sha)) throw new Error('Release tag cannot be resolved.');
      resolved.set(release.id, { ...release, sha: tag.commit.sha });
    }
    return resolved.get(release.id);
  }
  const channels = {};
  const comparisons = new Map();
  for (const channel of releaseChannels) {
    const selected = selectReleasePair(releases, stable, channel.label);
    const latest = await resolve(selected.latest);
    const baseline = await resolve(selected.baseline);
    const stableRelease = await resolve(selected.stable);
    let changes = [];
    const compareUrl = baseline ? `${ROOT}/compare/${baseline.sha}...${latest.sha}` : null;
    if (baseline) {
      if (!comparisons.has(compareUrl)) {
        const suffix = '?files=false&verification=false';
        const comparison = await request(`/compare/${baseline.sha}...${latest.sha}${suffix}`);
        const reverse = await request(`/compare/${latest.sha}...${baseline.sha}${suffix}`);
        if (reverse?.total_commits !== 0 || !Array.isArray(reverse.commits) || reverse.commits.length) {
          throw new Error('Release baseline is not an ancestor of the latest release.');
        }
        comparisons.set(compareUrl, summarizeCommits(comparison, curated));
      }
      changes = comparisons.get(compareUrl);
    }
    channels[channel.id] = { status: latest ? 'available' : 'empty', latest, stable: stableRelease, baseline, compareUrl, changes };
  }
  return validateReleaseSummary({ version: 2, repository: REPOSITORY, generatedAt: new Date(now).toISOString(),
    defaultChannel: defaultReleaseChannel(channels), channels });
}

let built;
export function buildReleaseSummary() {
  built ??= (async () => {
    const curated = JSON.parse(await readFile('release-highlights.json', 'utf8'));
    return collectReleaseSummary({ curated, token: process.env.FORGEJO_TOKEN || '' });
  })().catch(error => {
    console.warn(`Release summary unavailable: ${error.message}`);
    return null;
  });
  return built;
}
