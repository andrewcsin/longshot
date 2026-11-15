"""Release-to-website wiring and the real dispatch shell command, without network or deployment.

Run: python -I -B tests/test_website_refresh.py
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import textwrap
import unittest

ROOT = Path(__file__).resolve().parents[1]
WORKFLOWS = ROOT / ".forgejo" / "workflows"


class WebsiteRefresh(unittest.TestCase):
    def setUp(self):
        self.release = (WORKFLOWS / "release.yml").read_text()
        self.website = (WORKFLOWS / "website.yml").read_text()
        self.refresh = self.release.split("\n  website-refresh:\n", 1)[1]

    def test_refresh_waits_for_publication_and_cannot_make_a_release(self):
        self.assertIn("needs: [publish]", self.refresh)
        self.assertNotIn("always()", self.refresh)
        self.assertNotIn("continue-on-error", self.refresh)
        self.assertIn("if: github.repository == 'MagicBeanDev/Longshot'", self.refresh)
        self.assertNotIn("startsWith", self.refresh)  # RC/stable and nightly all refresh.
        self.assertNotIn("checkout@", self.refresh)
        self.assertIn("REFRESH_TOKEN: ${{ forgejo.token }}", self.refresh)
        self.assertIn('scripts/release.py publish "$TAG"', self.release.split("\n  website-refresh:")[0])

    def test_production_is_main_only_and_preview_review_is_preserved(self):
        gate = self.website.split("    if: >-\n", 1)[1].split("    runs-on:", 1)[0]
        self.assertIn("github.repository == 'MagicBeanDev/Longshot' && github.ref == 'refs/heads/main'", gate)
        for event in ("push", "workflow_dispatch", "schedule"):
            self.assertIn("github.event_name == '%s'" % event, gate)
        self.assertIn("github.event.pull_request.head.repo.full_name == github.repository", gate)
        self.assertIn("github.event.label.name == 'preview'", gate)
        self.assertIn("if [ \"$got\" != \"$HEAD_SHA\" ]; then", self.website)
        self.assertIn("|| 'refs/heads/main' }}", self.website)
        self.assertIn('HEAD_SHA=$(git rev-parse HEAD)', self.website)

    def test_queue_fallback_alerts_and_validation_remain(self):
        self.assertIn("github.event.label.name != 'preview' && format('ignored-{0}', github.run_id) || github.event.pull_request.number || 'production'", self.website)
        self.assertIn("cancel-in-progress: false", self.website)
        self.assertIn("cron: '7 * * * *'", self.website)
        self.assertIn("\nenable-email-notifications: true\n", self.release)
        self.assertIn("\nenable-email-notifications: false\n", self.website)
        build = self.website.split("      - name: Build and check\n")[1].split("      - name: Deploy\n")[0]
        self.assertLess(build.index("npm run build"), build.index("npm run check"))
        self.assertNotIn("continue-on-error", build)
        deploy = self.website.split("      - name: Deploy\n")[1].split("      - name:")[0]
        self.assertIn("env.IS_PR != 'true'", deploy)
        self.assertNotIn("always()", deploy)

    def test_incident_reporting_never_runs_for_previews_or_before_deployment_result(self):
        report = self.website.split("      - name: Report production refresh health\n")[1].split("      - name:")[0]
        self.assertIn("always() && env.IS_PR != 'true' && (failure() || steps.deploy.outcome == 'success')", report)
        self.assertIn("REFRESH_TOKEN: ${{ forgejo.token }}", report)
        self.assertIn("'success' || 'failure'", report)

    @unittest.skipUnless(shutil.which("node"), "needs Node for workflow expression fixtures")
    def test_actual_queue_expression_keeps_unrelated_labels_out_of_preview_queue(self):
        expression = self.website.split("group: website-${{ ", 1)[1].split(" }}", 1)[0]
        script = "const github=JSON.parse(process.argv[1]); const format=(s,id)=>s.replace('{0}',id); console.log(" + expression + ");"
        cases = [
            ("push", None, None, "production"),
            ("schedule", None, None, "production"),
            ("pull_request", 638, None, "638"),
            ("pull_request_target", 638, "preview", "638"),
            ("pull_request_target", 638, "bug", "ignored-42"),
        ]
        for event, number, label, expected in cases:
            with self.subTest(event=event, label=label):
                context = {"event_name": event, "run_id": 42, "event": {"pull_request": {"number": number}, "label": {"name": label}}}
                result = subprocess.run(["node", "-e", script, json.dumps(context)], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(result.stdout.strip(), expected)

    @unittest.skipUnless(shutil.which("bash") and os.name != "nt", "needs a POSIX shell")
    def test_dispatch_command_targets_main_and_propagates_http_failure(self):
        # Execute the workflow's command with a fake curl; no credentials or network.
        command = textwrap.dedent(self.refresh.split("        run: |\n", 1)[1])
        with tempfile.TemporaryDirectory(prefix="website-refresh-") as directory:
            root = Path(directory)
            curl = root / "curl"
            curl.write_text('#!/bin/bash\nprintf "%s\\0" "$@" > "$CAPTURE"\nexit "$CURL_STATUS"\n')
            curl.chmod(0o755)
            env = dict(os.environ, PATH=directory + os.pathsep + os.environ["PATH"],
                       API="https://forge.invalid/api/v1/repos/MagicBeanDev/Longshot",
                       REFRESH_TOKEN="test-token", CAPTURE=str(root / "args"))
            for status in (0, 22, 28):  # success, HTTP error, timeout
                with self.subTest(status=status):
                    result = subprocess.run(["bash", "-e", "-o", "pipefail", "-c", command],
                                            env=dict(env, CURL_STATUS=str(status)), capture_output=True)
                    self.assertEqual(result.returncode, status, result.stderr)
                    args = (root / "args").read_bytes().decode().rstrip("\0").split("\0")
                    self.assertEqual(json.loads(args[args.index("--data") + 1]), {"ref": "main"})
                    self.assertEqual(args[-1], env["API"] + "/actions/workflows/website.yml/dispatches")
                    self.assertIn("Authorization: token test-token", args)
                    self.assertIn("--fail", args)
                    self.assertEqual(args[args.index("--retry") + 1], "2")
                    self.assertEqual(args[args.index("--max-time") + 1], "60")
                    self.assertNotIn(b"test-token", result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
