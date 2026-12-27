#!/usr/bin/env bash
set -euo pipefail

readonly public_repo='rdacns-dev/Smooth-public'
readonly public_url="https://github.com/${public_repo}.git"
: "${PRIVATE_REPO_TOKEN:?Missing private repository token}"
: "${PUBLIC_REPO_TOKEN:?Missing PUBLIC_REPO_SYNC_TOKEN secret}"

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl --fail --silent --show-error --location --retry 3 \
  'https://github.com/gitleaks/gitleaks/releases/download/v8.30.1/gitleaks_8.30.1_linux_x64.tar.gz' \
  --output "$tmp/gitleaks.tar.gz"
echo '551f6fc83ea457d62a0d98237cbad105af8d557003051f41f3e7ca7b3f2470eb  '"$tmp/gitleaks.tar.gz" | sha256sum --check --status
tar -xzf "$tmp/gitleaks.tar.gz" -C "$tmp" gitleaks

# Do not publish a commit history containing private author or committer email addresses.
if git log --all --format='%ae%n%ce' | grep -Eiv '^[^@[:space:]]+@users\.noreply\.github\.com$' >/dev/null; then
  echo 'Publication stopped: a commit email is not a GitHub no-reply address.' >&2
  exit 1
fi
"$tmp/gitleaks" git --log-opts='--all' --redact=100 --no-banner --no-color .
"$tmp/gitleaks" dir --redact=100 --no-banner --no-color .

if [[ "${EVENT_NAME:-}" == release ]]; then
  tag=${RELEASE_TAG:?Missing release tag}
  [[ "$tag" =~ ^[A-Za-z0-9._-]+$ ]] || { echo 'Publication stopped: unsupported release tag.' >&2; exit 1; }
  git check-ref-format "refs/tags/$tag"
  git rev-parse --verify --quiet "refs/tags/$tag^{commit}" >/dev/null || { echo 'Publication stopped: release tag is missing.' >&2; exit 1; }
  git merge-base --is-ancestor "refs/tags/$tag^{commit}" HEAD || { echo 'Publication stopped: release tag is outside main history.' >&2; exit 1; }
  mkdir "$tmp/release"
  GH_TOKEN="$PRIVATE_REPO_TOKEN" gh release view "$tag" --repo "$GITHUB_REPOSITORY" --json name,body,isPrerelease,assets > "$tmp/release-metadata.json"
  python3 - "$tmp/release-metadata.json" "$tmp/release" <<'PY'
import json, pathlib, sys
data = json.loads(pathlib.Path(sys.argv[1]).read_text(encoding='utf-8'))
root = pathlib.Path(sys.argv[2])
(root / 'title.txt').write_text(data['name'] or '', encoding='utf-8')
(root / 'notes.txt').write_text(data['body'] or '', encoding='utf-8')
(root / 'prerelease.txt').write_text('true' if data['isPrerelease'] else 'false', encoding='utf-8')
(root / 'asset-count.txt').write_text(str(len(data['assets'] or [])), encoding='utf-8')
PY
  mkdir "$tmp/release/assets"
  if [[ $(cat "$tmp/release/asset-count.txt") != 0 ]]; then
    GH_TOKEN="$PRIVATE_REPO_TOKEN" gh release download "$tag" --repo "$GITHUB_REPOSITORY" --dir "$tmp/release/assets"
  fi
  "$tmp/gitleaks" dir --redact=100 --no-banner --no-color --max-archive-depth 2 "$tmp/release"
fi

export GH_TOKEN="$PUBLIC_REPO_TOKEN"
gh auth setup-git
git push "$public_url" HEAD:refs/heads/main

if [[ "${EVENT_NAME:-}" == release ]]; then
  git push "$public_url" "refs/tags/$tag:refs/tags/$tag"
  if state=$(gh release view "$tag" --repo "$public_repo" --json isDraft --jq '.isDraft' 2>/dev/null); then
    if [[ "$state" == true ]]; then
      echo 'Publication stopped: a public draft for this tag already exists.' >&2
      exit 1
    fi
    echo 'Public release already exists; it was not overwritten.'
    exit 0
  fi
  prerelease=()
  if [[ $(cat "$tmp/release/prerelease.txt") == true ]]; then prerelease+=(--prerelease); fi
  gh release create "$tag" --repo "$public_repo" --verify-tag --draft \
    --title "$(cat "$tmp/release/title.txt")" --notes-file "$tmp/release/notes.txt" "${prerelease[@]}"
  if [[ $(cat "$tmp/release/asset-count.txt") != 0 ]]; then
    gh release upload "$tag" "$tmp/release/assets/"* --repo "$public_repo"
  fi
  if [[ $(cat "$tmp/release/prerelease.txt") == true ]]; then
    gh release edit "$tag" --repo "$public_repo" --draft=false
  else
    gh release edit "$tag" --repo "$public_repo" --draft=false --latest
  fi
fi
