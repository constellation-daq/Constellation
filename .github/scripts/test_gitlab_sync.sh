#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly SCRIPT_DIR
readonly SYNC_SCRIPT="$SCRIPT_DIR/gitlab_sync.sh"
TEST_ROOT="$(mktemp -d)"
readonly TEST_ROOT
readonly MOCK_BIN="$TEST_ROOT/bin"
readonly GIT_CALLS="$TEST_ROOT/git-calls"
readonly GIT_ARGS="$TEST_ROOT/git-args"
readonly SLEEP_CALLS="$TEST_ROOT/sleeps"
readonly REMOTE_STATE="$TEST_ROOT/remote-state"

cleanup() {
  rm -rf -- "$TEST_ROOT"
}
trap cleanup EXIT

mkdir -p "$MOCK_BIN"
cat > "$MOCK_BIN/git" <<'MOCK_GIT'
#!/usr/bin/env bash
set -euo pipefail

original_args="$*"
if [[ "${1:-}" == "-c" ]]; then
  shift 2
fi

command_name="${1:-}"
if [[ "$command_name" == "remote" && "${2:-}" == "get-url" ]]; then
  if [[ "${MOCK_REMOTE_EXISTS:-0}" != "1" && ! -f "$MOCK_REMOTE_STATE_FILE" ]]; then
    exit 2
  fi
  printf 'https://gitlab:%s@gitlab.desy.de/constellation/constellation.git\n' "${GITLAB_PROJECT_TOKEN:-mock-token}"
  exit 0
fi

if [[ "$command_name" == "remote" && "${2:-}" == "set-url" ]]; then
  printf '%s\n' 'set-url' >> "$MOCK_GIT_ARGS_FILE"
  exit 0
fi

if [[ "$command_name" == "remote" && "${2:-}" == "add" ]]; then
  printf '%s\n' 'remote-add' >> "$MOCK_GIT_ARGS_FILE"
  exit 0
fi

if [[ "$command_name" == "config" ]]; then
  printf '%s\n' "$*" >> "$MOCK_GIT_ARGS_FILE"
  touch "$MOCK_REMOTE_STATE_FILE"
  exit 0
fi

if [[ "$command_name" == "fetch" || "$command_name" == "push" ]]; then
  local_count=0
  if [[ -f "$MOCK_GIT_CALLS_FILE" ]]; then
    read -r local_count < "$MOCK_GIT_CALLS_FILE"
  fi
  local_count=$((local_count + 1))
  printf '%s\n' "$local_count" > "$MOCK_GIT_CALLS_FILE"
  printf '%s\n' "$original_args" >> "$MOCK_GIT_ARGS_FILE"

  case "$MOCK_GIT_MODE:$command_name:$local_count" in
    fetch-success:fetch:*)
      printf '%s\n' 'From https://gitlab.desy.de/constellation/constellation'
      exit 0
      ;;
    fetch-retry:fetch:1)
      printf "fatal: unable to access 'https://gitlab:%s@gitlab.desy.de/constellation/constellation.git/': Failed to connect to gitlab.desy.de port 443: Could not connect to server\n" "$GITLAB_PROJECT_TOKEN" >&2
      exit 128
      ;;
    fetch-retry:fetch:*)
      printf '%s\n' 'From https://gitlab.desy.de/constellation/constellation'
      exit 0
      ;;
    fetch-exhaust:fetch:*)
      printf "fatal: unable to access 'https://gitlab:%s@gitlab.desy.de/constellation/constellation.git/': Operation timed out\n" "$GITLAB_PROJECT_TOKEN" >&2
      exit 128
      ;;
    fetch-auth:fetch:*)
      printf '%s\n' 'remote: HTTP Basic: Access denied' >&2
      printf '%s\n' 'fatal: Authentication failed' >&2
      exit 128
      ;;
    fetch-invalid-ref:fetch:*)
      printf '%s\n' "fatal: couldn't find remote ref missing-branch" >&2
      exit 128
      ;;
    fetch-503-retry:fetch:1)
      printf '%s\n' 'fatal: unable to access: The requested URL returned error: 503' >&2
      exit 128
      ;;
    fetch-503-retry:fetch:*)
      printf '%s\n' 'From https://gitlab.desy.de/constellation/constellation'
      exit 0
      ;;
    push-success:push:*)
      printf '%s\n' 'Everything up-to-date'
      exit 0
      ;;
    push-transient:push:*)
      printf "fatal: unable to access 'https://gitlab:%s@gitlab.desy.de/constellation/constellation.git/': Failed to connect to gitlab.desy.de port 443\n" "$GITLAB_PROJECT_TOKEN" >&2
      exit 128
      ;;
    *)
      printf 'unexpected mock git call: %s\n' "$*" >&2
      exit 99
      ;;
  esac
fi

printf 'unexpected mock git call: %s\n' "$*" >&2
exit 99
MOCK_GIT
cat > "$MOCK_BIN/sleep" <<'MOCK_SLEEP'
#!/usr/bin/env bash
set -euo pipefail
printf '%s\n' "$1" >> "$MOCK_SLEEP_FILE"
MOCK_SLEEP
chmod +x "$MOCK_BIN/git" "$MOCK_BIN/sleep"

export PATH="$MOCK_BIN:$PATH"
export GITLAB_PROJECT_TOKEN="mock-token"
export GITLAB_REPOSITORY="gitlab.desy.de/constellation/constellation"
export REMOTE_TARGET_BRANCH="main"
export REMOTE_BRANCH_PREFIX="github"
export PR_AUTHOR="example-user"
export PR_BRANCH="feature/example"
export PR_TITLE="Example contribution"
export PR_NUMBER="123"
export PR_LINK="https://github.com/example/repo/pull/123"
export PR_DESCRIPTION=$'First line\nSecond line'

reset_mocks() {
  printf '0\n' > "$GIT_CALLS"
  : > "$GIT_ARGS"
  : > "$SLEEP_CALLS"
  export MOCK_GIT_CALLS_FILE="$GIT_CALLS"
  export MOCK_GIT_ARGS_FILE="$GIT_ARGS"
  export MOCK_SLEEP_FILE="$SLEEP_CALLS"
  export MOCK_REMOTE_STATE_FILE="$REMOTE_STATE"
  rm -f -- "$REMOTE_STATE"
}

run_helper() {
  local mode="$1"
  local operation="$2"
  export MOCK_GIT_MODE="$mode"
  if LAST_OUTPUT="$(bash "$SYNC_SCRIPT" "$operation" 2>&1)"; then
    LAST_STATUS=0
  else
    LAST_STATUS=$?
  fi
}

assert_equal() {
  local expected="$1"
  local actual="$2"
  local name="$3"
  if [[ "$expected" != "$actual" ]]; then
    printf 'FAIL: %s: expected <%s>, got <%s>\n' "$name" "$expected" "$actual" >&2
    exit 1
  fi
}

assert_contains() {
  local text="$1"
  local expected="$2"
  local name="$3"
  if [[ "$text" != *"$expected"* ]]; then
    printf 'FAIL: %s: missing <%s>\n' "$name" "$expected" >&2
    exit 1
  fi
}

assert_not_contains() {
  local text="$1"
  local unexpected="$2"
  local name="$3"
  if [[ "$text" == *"$unexpected"* ]]; then
    printf 'FAIL: %s: unexpectedly contains <%s>\n' "$name" "$unexpected" >&2
    exit 1
  fi
}

read_call_count() {
  local count=0
  if [[ -f "$GIT_CALLS" ]]; then
    read -r count < "$GIT_CALLS"
  fi
  printf '%s' "$count"
}

reset_mocks
run_helper fetch-success fetch
assert_equal 0 "$LAST_STATUS" "fetch first-attempt success status"
assert_equal 1 "$(read_call_count)" "fetch first-attempt count"
assert_contains "$LAST_OUTPUT" "GitLab target fetch succeeded on attempt 1/3" "fetch first-attempt log"
assert_contains "$(cat "$GIT_ARGS")" "http.connectTimeout=20" "explicit connection timeout"

reset_mocks
run_helper fetch-retry fetch
assert_equal 0 "$LAST_STATUS" "transient fetch recovery status"
assert_equal 2 "$(read_call_count)" "transient fetch attempt count"
assert_equal 5 "$(head -n 1 "$SLEEP_CALLS")" "first retry backoff"
assert_contains "$LAST_OUTPUT" "GitLab fetch attempt 2/3" "second attempt log"
assert_not_contains "$LAST_OUTPUT" "mock-token" "token redaction after transient fetch"

reset_mocks
run_helper fetch-exhaust fetch
assert_equal 128 "$LAST_STATUS" "fetch exhaustion status"
assert_equal 3 "$(read_call_count)" "fetch exhaustion attempt count"
assert_equal $'5\n15' "$(cat "$SLEEP_CALLS")" "bounded exponential backoffs"
assert_contains "$LAST_OUTPUT" "exhausted 3 attempts" "fetch exhaustion log"

reset_mocks
run_helper fetch-auth fetch
assert_equal 128 "$LAST_STATUS" "authentication failure status"
assert_equal 1 "$(read_call_count)" "authentication failure is not retried"
assert_contains "$LAST_OUTPUT" "not classified as transient" "authentication classification"

reset_mocks
run_helper fetch-invalid-ref fetch
assert_equal 128 "$LAST_STATUS" "invalid ref failure status"
assert_equal 1 "$(read_call_count)" "invalid ref failure is not retried"
assert_contains "$LAST_OUTPUT" "not classified as transient" "invalid ref classification"

reset_mocks
run_helper fetch-503-retry fetch
assert_equal 0 "$LAST_STATUS" "HTTP 503 retry status"
assert_equal 2 "$(read_call_count)" "HTTP 503 retry count"

reset_mocks
run_helper push-success push
assert_equal 0 "$LAST_STATUS" "push success status"
assert_equal 1 "$(read_call_count)" "push success count"
assert_contains "$(cat "$GIT_ARGS")" "http.connectTimeout=20" "push connection timeout"
assert_contains "$(cat "$GIT_ARGS")" "feature/example:github-example-user-feature/example" "PR branch destination"
assert_contains "$(cat "$GIT_ARGS")" "merge_request.create" "merge request push option"
assert_contains "$(cat "$GIT_ARGS")" 'First line\nSecond line' "description newline escaping"

reset_mocks
run_helper push-transient push
assert_equal 128 "$LAST_STATUS" "transient push failure status"
assert_equal 1 "$(read_call_count)" "push is not retried after ambiguous result"
assert_contains "$LAST_OUTPUT" "was not retried" "push retry policy log"
assert_not_contains "$LAST_OUTPUT" "mock-token" "token redaction after push failure"

reset_mocks
export MOCK_REMOTE_EXISTS=1
run_helper fetch-success configure
assert_equal 0 "$LAST_STATUS" "existing remote configuration status"
assert_contains "$(cat "$GIT_ARGS")" "set-url" "existing remote updated with set-url"
assert_not_contains "$(cat "$GIT_ARGS")" "remote-add" "existing remote not re-added"
assert_not_contains "$LAST_OUTPUT" "mock-token" "remote configuration token redaction"
unset MOCK_REMOTE_EXISTS

reset_mocks
export MOCK_REMOTE_EXISTS=0
run_helper fetch-success configure
assert_equal 0 "$LAST_STATUS" "missing remote configuration status"
assert_contains "$(cat "$GIT_ARGS")" "remote-add" "missing remote added"
assert_not_contains "$LAST_OUTPUT" "mock-token" "new remote configuration token redaction"

printf 'PASS: mocked GitLab sync tests completed (10 scenarios).\n'
