#!/usr/bin/env bash
# One tick of the MNQ shadow test: collect delayed bars, then refresh the analysis.
#
# Delayed, observation-only. It records when each bar was first seen and what the four frozen
# arms would have signalled using only bars received by that instant. It cannot price an
# execution and does not try: every fill is the backtest's assumption, labelled as such.
#
# Read-only: ibkr-history for bars, no orders, no subscriptions, no account changes.
#
# Two windows, so an incomplete session can be finalized and later repaired:
#   collect  : open -5 min .. close +40 min   (unchanged: the polling schedule)
#   analysis : close +40 min .. close + (grace + 15) min, no polling
# A session still short of bars at close+40 is finalized as INCOMPLETE when the grace period
# (default 60 min) expires in the analysis window, and repaired by a later tick if the bars turn
# up. Outside both windows a tick exits immediately, so a 5-minute timer costs nothing overnight.
set -euo pipefail

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIR="$REPO/research/mnq-shadow-20261210"
CONFIG="$REPO/configs/prop-topstep-50k.conf"
SCHEDULE="$DIR/schedule/mnq-forward-sessions-20261210.csv"
GRACE_MIN=60
export LD_LIBRARY_PATH="$HOME/.local/share/algotrader/build-deps/usr/lib/aarch64-linux-gnu"

MODE="$(python3 - "$SCHEDULE" "$GRACE_MIN" <<'PY'
import csv, datetime as dt, sys
UTC = dt.timezone.utc
now = dt.datetime.now(UTC)
grace = int(sys.argv[2])
mode = "skip"
for r in csv.DictReader(open(sys.argv[1])):
    o = dt.datetime.strptime(r["open_utc"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
    c = dt.datetime.strptime(r["close_utc"], "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=UTC)
    if o - dt.timedelta(minutes=5) <= now <= c + dt.timedelta(minutes=40):
        mode = "collect"
    elif c + dt.timedelta(minutes=40) < now <= c + dt.timedelta(minutes=grace + 15):
        mode = "analysis"
print(mode)
PY
)"
if [ "$MODE" = "skip" ]; then
  echo "$(date -u +%FT%TZ) outside session window; nothing to do" >>"$DIR/live/collect.log"
  exit 0
fi

if [ "$MODE" = "collect" ]; then
  # Active contract, decided by the roll rule (or the default before the first roll).
  read -r LABEL CON_ID <<<"$(python3 - "$DIR/contract.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
a = d.get("active", {})
print(a.get("label", "MNQ-2026-12"), a.get("con_id", "815824267"))
PY
)"

  python3 "$REPO/scripts/mnq_shadow_collect.py" \
    --instruments "$DIR/contracts/mnq-$(echo "$LABEL" | sed 's/MNQ-//' | tr 'A-Z' 'a-z').inst.csv" \
    --out "$DIR/live" \
    --contract "$LABEL" \
    --con-id "$CON_ID" \
    --client-id 91 \
    >>"$DIR/live/collect.log" 2>&1 || echo "collect failed (see collect.log)" >&2

  # Roll first: a pending roll takes effect at the session open, so the collection that follows
  # already uses the new contract. Decisions are made only from complete sessions.
  python3 "$REPO/scripts/mnq_shadow_roll.py" --dir "$DIR" --schedule "$SCHEDULE" --apply \
    >>"$DIR/live/roll.log" 2>&1 || true

  NEXT_LABEL=$(python3 -c "import json;d=json.load(open('$DIR/contract.json'));n=d.get('next');print(n['label'] if n else '')")
  NEXT_ID=$(python3 -c "import json;d=json.load(open('$DIR/contract.json'));n=d.get('next');print(n['con_id'] if n else '')")
  if [ -n "$NEXT_LABEL" ]; then
    python3 "$REPO/scripts/mnq_shadow_collect.py" \
      --instruments "$DIR/contracts/mnq-$(echo "$NEXT_LABEL" | sed 's/MNQ-//' | tr 'A-Z' 'a-z').inst.csv" \
      --out "$DIR/live/next" --contract "$NEXT_LABEL" --con-id "$NEXT_ID" --client-id 92 \
      >>"$DIR/live/collect.log" 2>&1 || echo "next-contract collect failed" >&2
  fi
else
  # Analysis tail: no polling, only the roll check (it may decide from completed sessions) and
  # the analysis, which finalizes the session at the grace deadline and repairs it if the bars
  # have arrived since.
  python3 "$REPO/scripts/mnq_shadow_roll.py" --dir "$DIR" --schedule "$SCHEDULE" --apply \
    >>"$DIR/live/roll.log" 2>&1 || true
fi

# Both observation files: a session that is mixed across contracts can be rebuilt from the
# one contract that holds all of its bars, and never by splicing two contracts together.
OBS="$DIR/live/observed.csv"
[ -f "$DIR/live/next/observed.csv" ] && OBS="$OBS,$DIR/live/next/observed.csv"

for arm in monday orb combined control; do
  "$REPO/build/ibkr/prop_shadow" \
    --config "$CONFIG" \
    --schedule "$SCHEDULE" \
    --observations "$OBS" \
    --arm "$arm" \
    --as-of now \
    --grace-minutes "$GRACE_MIN" \
    --out "$DIR/run" >>"$DIR/live/analysis.log" 2>&1 || echo "analysis failed for $arm" >&2
done
