#!/usr/bin/env bash
# Fails if any commit in the given range has an author email that is not a
# GitHub users.noreply address, or a committer email that is neither that nor
# GitHub's web-flow identity, or if any tracked file contains an email
# address that is not a GitHub noreply address.
#
# Usage: scripts/email-guard.sh <rev-range>     e.g. origin/main..HEAD
#
# Offending addresses are never printed (CI logs are public); only the commit
# or file location is reported.
set -euo pipefail

range="${1:?usage: email-guard.sh <rev-range>}"
noreply='@users\.noreply\.github\.com$'
# GitHub's own web-flow identity commits merges and squashes made in the web
# UI or API. It is not a personal address, so it is accepted as committer
# (never as author). Without this, every merge to main failed the guard and
# skipped all build and test jobs on main.
webflow='^noreply@github\.com$'
email_re='[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}'
status=0

echo "Checking commit identities in ${range}"
count=0
while IFS=$'\t' read -r sha author committer; do
  count=$((count + 1))
  if ! grep -Eq "${noreply}" <<<"${author}"; then
    echo "::error::commit ${sha}: author email is not @users.noreply.github.com"
    status=1
  fi
  if ! grep -Eq "${noreply}" <<<"${committer}" && ! grep -Eq "${webflow}" <<<"${committer}"; then
    echo "::error::commit ${sha}: committer email is not @users.noreply.github.com"
    status=1
  fi
done < <(git log --format='%H%x09%ae%x09%ce' "${range}")
echo "Checked ${count} commit(s)"

echo "Checking tracked files for email addresses"
while IFS= read -r hit; do
  # hit is "path:line:match"; the match is the text after the second colon.
  match="${hit#*:*:}"
  if ! grep -Eq "${noreply}" <<<"${match}"; then
    echo "::error::${hit%:"${match}"}: email address found in tracked file"
    status=1
  fi
done < <(git grep -InoE "${email_re}" -- . || true)

echo "Checking tracked files for private key material"
# Matches PEM/OpenSSH private key headers (RSA, EC, OPENSSH, ENCRYPTED, ...).
# Only the path is printed, never the content.
key_re='-----BEGIN ([A-Z0-9]+ )*PRIVATE KEY-----'
while IFS= read -r path; do
  echo "::error::${path}: private key material in tracked file"
  status=1
done < <(git grep -IlE -e "${key_re}" -- . ':!scripts/email-guard.sh' || true)

if [[ ${status} -eq 0 ]]; then
  echo "email-guard: OK"
fi
exit "${status}"
