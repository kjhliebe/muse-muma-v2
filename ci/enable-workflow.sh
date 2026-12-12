#!/bin/sh
# Moves ci/build.yml to .github/workflows/build.yml and pushes it.
#
# Why it lives here: the GitHub App that pushes this repository ("Pickle") has
# contents/issues/pull_requests/actions write but no `workflows` permission, so
# GitHub refuses a push that creates a workflow file. Grant the app "Workflows"
# at https://github.com/settings/installations (or paste ci/build.yml into
# .github/workflows/build.yml in the web editor) and this repository's CI runs
# the same build that was verified locally with ESP-IDF v6.0.3.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
mkdir -p .github/workflows
git mv ci/build.yml .github/workflows/build.yml 2>/dev/null || mv ci/build.yml .github/workflows/build.yml
rmdir ci 2>/dev/null || true
git add -A
git commit -m "ci: run the Muma v2 build from .github/workflows"
git push
echo "Pushed: watch https://github.com/kjhliebe/muse-muma-v2/actions"
