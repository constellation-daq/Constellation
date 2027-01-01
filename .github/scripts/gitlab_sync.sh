#!/usr/bin/env bash
set -euo pipefail

readonly GITLAB_REMOTE_NAME="gitlab"
readonly CONNECT_TIMEOUT_SECONDS=20
readonly MAX_FETCH_ATTEMPTS=3
TEMP_LOG=""

cleanup() {
  if [[ -n "$TEMP_LOG" && -f "$TEMP_LOG" ]]; then
    rm -- "$TEMP_LOG"
  fi
}
trap cleanup EXIT

fail() {
  printf '::error::%s\n' "$1" >&2
  exit 1
}

require_value() {
  local name="$1"
  local value="$2"
  if [[ -z "$value" ]]; then
    fail "$name must be set"
  fi
}

print_sanitized_log() {
  local file="$1"
  local line
  while IFS= read -r line || [[ -n "$line" ]]; do
    if [[ -n "${GITLAB_PROJECT_TOKEN:-}" ]]; then
      line="${line//"$GITLAB_PROJECT_TOKEN"/[REDACTED]}"
    fi
    line="$(printf '%s\n' "$line" | sed -E 's#(https?://)[^/@[:space:]]+@#\1[REDACTED]@#g')"
    printf 'git: %s\n' "$line"
  done < "$file"
}

run_git_logged() {
  local status
  if [[ -n "$TEMP_LOG" && -f "$TEMP_LOG" ]]; then
    rm -- "$TEMP_LOG"
  fi
  TEMP_LOG="$(mktemp)"
  if GIT_TERMINAL_PROMPT=0 LC_ALL=C "$@" >"$TEMP_LOG" 2>&1; then
    status=0
  else
    status=$?
  fi
  print_sanitized_log "$TEMP_LOG"
  return "$status"
}

is_retryable_fetch_failure() {
  local file="$1"
  local pattern='Failed to connect|Could(n.t| not) connect to server|Could not resolve host|Temporary failure in name resolution|Temporary failure resolving|Name or service not known|Connection timed out|Operation timed out|Connection reset by peer|The requested URL returned error: (429|502|503|504)|HTTP/(1\.1|2|3) (429|502|503|504)'
  if grep -Eiq "$pattern" "$file"; then
    return 0
  fi
  return 1
}

configure_remote() {
  require_value "GITLAB_PROJECT_TOKEN" "${GITLAB_PROJECT_TOKEN:-}"
  require_value "GITLAB_REPOSITORY" "${GITLAB_REPOSITORY:-}"

  local remote_url="https://gitlab:${GITLAB_PROJECT_TOKEN}@${GITLAB_REPOSITORY}.git"
  printf 'Configuring GitLab remote; credential URL is not logged.\n'

  if git remote get-url "$GITLAB_REMOTE_NAME" >/dev/null 2>&1; then
    if ! run_git_logged git remote set-url "$GITLAB_REMOTE_NAME" "$remote_url"; then
      fail "Could not update the existing GitLab remote"
    fi
  else
    if ! run_git_logged git remote add "$GITLAB_REMOTE_NAME" "$remote_url"; then
      fail "Could not add the GitLab remote"
    fi
  fi

  # Normalize any pre-existing duplicate URLs and make the push destination
  # explicit, without changing origin or printing the credential-bearing URL.
  if ! run_git_logged git config --local --replace-all "remote.$GITLAB_REMOTE_NAME.url" "$remote_url"; then
    fail "Could not normalize the GitLab fetch URL"
  fi
  if ! run_git_logged git config --local --replace-all "remote.$GITLAB_REMOTE_NAME.pushurl" "$remote_url"; then
    fail "Could not configure the GitLab push URL"
  fi

  local configured_fetch_urls
  local configured_push_urls
  configured_fetch_urls="$(git remote get-url --all "$GITLAB_REMOTE_NAME")"
  configured_push_urls="$(git remote get-url --push --all "$GITLAB_REMOTE_NAME")"
  if [[ "$configured_fetch_urls" != "$remote_url" || "$configured_push_urls" != "$remote_url" ]]; then
    fail "GitLab remote configuration did not resolve to the expected endpoint"
  fi

  printf 'GitLab remote configured.\n'
}

fetch_target() {
  require_value "GITLAB_PROJECT_TOKEN" "${GITLAB_PROJECT_TOKEN:-}"
  require_value "REMOTE_TARGET_BRANCH" "${REMOTE_TARGET_BRANCH:-}"

  local attempt
  local status
  local delay
  for ((attempt = 1; attempt <= MAX_FETCH_ATTEMPTS; attempt++)); do
    printf 'GitLab fetch attempt %s/%s (connection timeout %ss).\n' \
      "$attempt" "$MAX_FETCH_ATTEMPTS" "$CONNECT_TIMEOUT_SECONDS"
    if run_git_logged git -c "http.connectTimeout=$CONNECT_TIMEOUT_SECONDS" \
      fetch "$GITLAB_REMOTE_NAME" "$REMOTE_TARGET_BRANCH"; then
      printf 'GitLab target fetch succeeded on attempt %s/%s.\n' "$attempt" "$MAX_FETCH_ATTEMPTS"
      return 0
    else
      status=$?
    fi

    if ! is_retryable_fetch_failure "$TEMP_LOG"; then
      printf 'GitLab fetch failed with exit code %s; error is not classified as transient, so it will not be retried.\n' "$status" >&2
      return "$status"
    fi

    if (( attempt == MAX_FETCH_ATTEMPTS )); then
      printf 'GitLab fetch exhausted %s attempts; final exit code %s.\n' "$MAX_FETCH_ATTEMPTS" "$status" >&2
      return "$status"
    fi

    if (( attempt == 1 )); then
      delay=5
    else
      delay=15
    fi
    printf 'GitLab fetch failure is transient; retrying after %ss.\n' "$delay"
    sleep "$delay"
  done
}

push_branch() {
  require_value "GITLAB_PROJECT_TOKEN" "${GITLAB_PROJECT_TOKEN:-}"
  require_value "REMOTE_TARGET_BRANCH" "${REMOTE_TARGET_BRANCH:-}"
  require_value "REMOTE_BRANCH_PREFIX" "${REMOTE_BRANCH_PREFIX:-}"
  require_value "PR_AUTHOR" "${PR_AUTHOR:-}"
  require_value "PR_BRANCH" "${PR_BRANCH:-}"
  require_value "PR_NUMBER" "${PR_NUMBER:-}"
  require_value "PR_LINK" "${PR_LINK:-}"

  local remote_branch="${REMOTE_BRANCH_PREFIX}-${PR_AUTHOR}-${PR_BRANCH}"
  local escaped_description="${PR_DESCRIPTION:-}"
  escaped_description="${escaped_description//$'\n'/\\n}"

  printf 'GitLab push attempt 1/1 for the PR branch.\n'
  if run_git_logged git -c "http.connectTimeout=$CONNECT_TIMEOUT_SECONDS" push "$GITLAB_REMOTE_NAME" \
    --force "$PR_BRANCH:$remote_branch" \
    -o merge_request.create \
    -o "merge_request.target=$REMOTE_TARGET_BRANCH" \
    -o "merge_request.title=${PR_TITLE:-}" \
    -o merge_request.label=github \
    -o "merge_request.description=[GitHub PR #$PR_NUMBER]($PR_LINK)\n\n$escaped_description"; then
    printf 'GitLab push completed.\n'
    return 0
  else
    local status=$?
    printf 'GitLab push failed with exit code %s. It was not retried because a lost response can follow an accepted ref update or merge-request push option; inspect the GitLab branch and merge request before retrying.\n' "$status" >&2
    return "$status"
  fi
}

case "${1:-}" in
  configure)
    configure_remote
    ;;
  fetch)
    fetch_target
    ;;
  push)
    push_branch
    ;;
  *)
    fail "Usage: gitlab_sync.sh {configure|fetch|push}"
    ;;
esac
