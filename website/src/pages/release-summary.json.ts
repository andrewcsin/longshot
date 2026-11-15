import { buildReleaseSummary } from '../lib/release-summary.ts';

export async function GET() {
  const summary = await buildReleaseSummary();
  return new Response(JSON.stringify(summary ?? { error: 'Release summary was unavailable when the site was built.' }), {
    headers: { 'Content-Type': 'application/json; charset=utf-8' },
  });
}
