# Multiplayer guide maintenance

This is the author/reviewer record for the player pages in this directory. It is deliberately not registered in `website/src/content-pages.ts` and is not a website page.

The first draft follows mooki's documentation handoff on 15 November 2026: experimental, off by default, targeting (not promising) 3.1.0, assembled through PR #68 before follow-up features. The earlier staged-merge discussion in issue #463 is historical; the handoff and newer tester guide describe the current plan.

## Sources reviewed

- [Plan, availability and test limits: issue #463](https://git.magicbean.dev/MagicBeanDev/Longshot/issues/463), including its 15 November direction.
- [How it works](https://git.magicbean.dev/MagicBeanDev/Longshot/issues/463#issuecomment-21261) and [networking](https://git.magicbean.dev/MagicBeanDev/Longshot/issues/463#issuecomment-21264). These comments describe older snapshots: do not use the earlier relay-only implementation to erase the newer optional direct path.
- [Technical behaviour at playtest commit 25746346](https://git.magicbean.dev/mooki/Longshot/src/commit/2574634645ea0d7380171dd53c7ca6e410a9f7d8/docs/coop.md), from `coop-playtest-r9`: room creation and hosting, consent, temporary saves, bodies, chat, travel, kits and connection limits.
- [Historical playtest PR #355](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/355), head `2574634645ea0d7380171dd53c7ca6e410a9f7d8` when reviewed, with author-reported results and pictures. No runtime testing was performed for this documentation draft.
- [Base multiplayer PR #68](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/68), head `44c510695cbcfbe1b2307ce34bf50cd7bb8e7dd5` when reviewed.
- [Draft tester guide, revision 03ca1a12](https://gist.github.com/mooki000/b2563cd3445cc78542c1f4f9bc05cd8e/03ca1a12333a832fdb5254364b7127c94da33814), titled “Co-op test guide: build r18.” It explicitly describes a next-build draft, not a released binary or complete runtime proof.

The player prose is an original summary of these sources, not an imported technical document or a copy of the gist. Exact action/setting names remain literal so players can find them. The public pages use neutral game terminology. No new game assets or runtime images are included.

## Behaviour that must stay explicit

| Topic | Player-facing rule | Reference section |
|---|---|---|
| Availability | Experimental, off by default; matching agreed test builds, no invented download or public relay | Tester guide introduction; technical Build compatibility |
| Capacity | Eight is the room limit, not proof of an eight-player session; start with two | Issue #463 test limits; tester guide room section |
| Temporary copy | Save first, restart, verify copy; return imports nothing; an ordinary start after a crash uses normal saves | Temporary local saves; tester guide sections 5–6 |
| Consent | Temporary acceptance is see-and-talk only; normal-save sharing can persist changes; leaving does not undo them | What joining a room means for your save |
| Backup | Normal-save progress waits for a completed backup; a backup is not temporary-session isolation | What joining a room means for your save |
| Travel | Signed room permission and acceptance; only normal saves, limited supported areas | Go to friend |
| Kit | Separate confirmation on a temporary copy; age-compatible sword/shield; no playable PvP claim | Temporary sword-practice kit |
| Network | Reachable relay required; direct optional/off by default, address disclosure and relay fallback | Running a relay; Hosting a room on your own PC; Direct connections |

## Review and publication prerequisites

[Mooki's review of the first draft](https://git.magicbean.dev/MagicBeanDev/Longshot/pulls/962#issuecomment-30826) confirmed the consent, temporary-save, backup, friend information, travel, kit and networking descriptions against the current co-op reference. The follow-up corrects the settings-file location, routes player-facing playtest links to #68, and pins the two technical-reference links to the reviewed commit. #355 remains above only as historical evidence.

**Keep this documentation WIP until multiplayer PR #68 is merged.** Merging this website PR triggers `.forgejo/workflows/website.yml` and publishes the section and header link; there is no separate deployment approval after merge. Retain the header link for that publication point, not for an earlier merge.

Before marking the documentation ready:

- Confirm #68 is on main. Switch the pinned backup/relay references to main's `docs/coop.md` only after verifying that the referenced sections exist and still match the guide.
- Check availability against the actual playtest/release entry point. A merge into main does not establish that a Release or Nightly is available. Keep experimental language until the relevant release and UI are verified.
- Recheck hosting and relay wording against the agreed build. Link the canonical README's **Where the files go** for the settings file rather than duplicating platform and launcher paths. The relay instructions require a matching checkout with multiplayer support, without assuming every released checkout contains it.

Menu layout/wording and the build-difference message remain in flux. Avoid row positions, tab indices, exact mismatch-message quotations and screenshots presented as the final interface. Add version-captioned UI pictures after the relevant layout is stable; keep secrets masked and preserve their source/capture provenance.

Invite codes, UPnP port opening, shared clock, shared enemies and the official relay decision are deferred. Existing PCP/NAT-PMP experiments do not establish UPnP support. Do not infer these features from follow-up discussion or describe diagnostic duel controls as a playable versus mode.

Keep future edits in these Markdown sources. The website registers the five pages explicitly, rewrites their relative links, and uses the normal site search and theme styles. Build/check the website and inspect desktop/mobile, keyboard access and light/dark themes after navigation or layout changes.
