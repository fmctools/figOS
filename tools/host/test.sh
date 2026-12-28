#!/bin/sh
# The host tests: every scenario's shots against its golden, an extension's contact sheet (when the build has one)
# against its golden, the damage invariants in every run (--check), and each scenario damage-limited against the same
# scenario fully re-rendered every frame (--fresh), frame by frame, both as sent to a panel and as whole buffers (--whole),
# and that a board which moves the transitions itself (--moves) ends each scenario on the same picture.
#   test.sh [BUILD_DIR] [--update | --no-goldens]   (--no-goldens: a size with no goldens yet; the checks only)
#   SCENARIOS, GOLDEN: the folders of .scn files and of goldens (default: tools/host/scenarios, tools/host/golden)
# The OS's motion (screen transitions, dialogs, blinds, the system's screens): with SCN/../os-motion.txt (figOS's:
# tools/host/os-motion.txt), each run is judged against its scenario's line there (host.c, budgets: "OS motion");
# --os-baseline writes that file again from this build's runs (make os-baseline), after an intended change.
# Tolerance: a pixel differs when a channel is off by more than TOL (8); a picture fails when more than MAX (0.1 %) of
# its pixels differ. Diffs (red: over the tolerance, amber: under it) go to BUILD_DIR/out/diff/.
cd "$(dirname "$0")"
B=${1:-build}
UPDATE=; [ "$2" = "--update" ] && UPDATE=1
NOGOLD=; [ "$2" = "--no-goldens" ] && NOGOLD=1
OSREC=; [ "$2" = "--os-baseline" ] && OSREC=1
H=$B/figos-host
SCN=${SCENARIOS:-scenarios}
GOLD=${GOLDEN:-golden}
OUT=$B/out
TOL=${TOL:-8}
MAX=${MAX:-0.001}
rm -rf "$OUT" && mkdir -p "$OUT/diff" "$GOLD"
fail=0; n=0
say() { printf '%s\n' "$*"; }

say "== firmware: ${ROOT:-$(cd ../.. && pwd)}; scenarios: $SCN"
say "== scenarios (with the damage check)"
OSB=$SCN/../os-motion.txt
if [ -n "$OSREC" ]; then : > "$OSB.new"; fi
for scn in "$SCN"/*.scn; do
  name=$(basename "$scn" .scn)
  allow=; [ -f "$SCN/../allow.txt" ] && allow="--allow $SCN/../allow.txt"     # (figOS's: tools/host/allow.txt)
  os=; [ -f "$OSB" ] && [ -z "$NOGOLD" ] && os="--os-budget --os-baseline $OSB"
  [ -n "$OSREC" ] && os="--os-budget --os-record $OSB.new"
  $H run "$scn" --out "$OUT/$name" --check --hashes "$OUT/$name.limited.txt" $allow $os || fail=1
  for png in "$OUT/$name"/*.png; do
    case "$png" in *.rgb.png|*.glass.png|*.leds.png|*/stale-*|*/panel-mismatch-*|*/layout-*|*/colour-*|*/expect-fail-*) continue;; esac
    g=$GOLD/${name}__$(basename "$png")
    n=$((n + 1))
    if [ -n "$NOGOLD" ]; then continue
    elif [ -n "$UPDATE" ]; then cp "$png" "$g"
    elif [ ! -f "$g" ]; then say "FAIL $png: no golden ($g; make update-goldens)"; fail=1
    else $H compare "$png" "$g" "$OUT/diff/${name}__$(basename "$png")" --tol "$TOL" --max "$MAX" || fail=1
    fi
  done
done

say "== contact sheet"
$H sheet --out "$OUT/sheet.png" > /dev/null; r=$?
if [ -n "$NOGOLD" ]; then say "no goldens at this size: not compared"
elif [ $r = 3 ]; then say "none: no app in this build makes one"
elif [ $r != 0 ]; then say "FAIL the sheet didn't render"; fail=1
else
  n=$((n + 1))
  if [ -n "$UPDATE" ]; then cp "$OUT/sheet.png" "$GOLD/sheet.png"
  elif [ ! -f "$GOLD/sheet.png" ]; then say "FAIL no $GOLD/sheet.png (make update-goldens)"; fail=1
  else $H compare "$OUT/sheet.png" "$GOLD/sheet.png" "$OUT/diff/sheet.png" --tol "$TOL" --max "$MAX" || fail=1
  fi
fi

# against_fresh NAME LABEL ARGS: the run's frames (NAME.LABEL.txt) against the same run drawn whole every frame
against_fresh() {
  name=$1; l=$2; args=$3
  $H run "$SCN/$name.scn" --out "$OUT/$name.$l-fresh" $args --fresh --hashes "$OUT/$name.$l-fresh.txt" > /dev/null || fail=1
  frames=$(wc -l < "$OUT/$name.$l.txt" | tr -d ' ')
  # (tr: Windows writes the hashes with CRLF, and MSYS2's awk drops a record's last \r but not the one paste leaves inside)
  first=$(paste -d'|' "$OUT/$name.$l.txt" "$OUT/$name.$l-fresh.txt" | tr -d '\r' | awk -F'|' '$1 != $2 { split($1, a, " "); print a[1]; exit }')
  if [ -z "$first" ]; then say "ok   $name: $frames frames, the panel equals the full render every frame"
  else
    bad=$(paste -d'|' "$OUT/$name.$l.txt" "$OUT/$name.$l-fresh.txt" | tr -d '\r' | awk -F'|' '$1 != $2' | wc -l | tr -d ' ')
    d=$OUT/damage-$name-$l; f=$(printf 'frame%04d' "$first")
    $H run "$SCN/$name.scn" --out "$d/limited" $args --dump-frame "$first" > /dev/null
    $H run "$SCN/$name.scn" --out "$d/fresh" $args --fresh --dump-frame "$first" > /dev/null
    $H compare "$d/limited/$f.png" "$d/fresh/$f.png" "$OUT/diff/damage-$name-$l-$f.png" --tol 0 --max 0 > /dev/null
    say "FAIL $name: $bad of $frames frames differ from the full render, first frame $first ($d/, diff $OUT/diff/damage-$name-$l-$f.png)"
    fail=1
  fi
}
say "== damage-limited frames against full renders"
for scn in "$SCN"/*.scn; do against_fresh "$(basename "$scn" .scn)" limited ""; done
say "== the same on a board that shows whole buffers (--whole: the watch)"
for scn in "$SCN"/*.scn; do
  name=$(basename "$scn" .scn)
  $H run "$scn" --out "$OUT/$name.whole" --whole --hashes "$OUT/$name.whole.txt" > "$OUT/$name.whole.log" 2>&1 || fail=1
  if grep "outside the area sent" "$OUT/$name.whole.log"; then say "FAIL $name: the lines above"; fail=1; fi
  against_fresh "$name" whole --whole
done
say "== transitions the board shows itself (--moves: the watch): each scenario ends on the same picture"
for scn in "$SCN"/*.scn; do
  name=$(basename "$scn" .scn)
  $H run "$scn" --out "$OUT/$name.moves" --moves --hashes "$OUT/$name.moves.txt" > "$OUT/$name.moves.log" 2>&1 || fail=1
  if grep "outside the area sent\|a transition the board showed" "$OUT/$name.moves.log"; then say "FAIL $name: the lines above"; fail=1; fi
  a=$(grep "^last picture" "$OUT/$name.whole.log"); b=$(grep "^last picture" "$OUT/$name.moves.log")
  if [ "$a" = "$b" ]; then say "ok   $name"; else say "FAIL $name: ends on another picture ($OUT/$name.moves, $OUT/$name.whole)"; fail=1; fi
done

# mistakes/*.scn: each plants one mistake the harness must catch; the run must fail with the exit code and the words
# its "# expect-exit N" and "# expect-text WORDS" lines give (only figOS's own fixture main has the mistake words)
if [ -d mistakes ] && [ -z "$UPDATE" ] && [ "${ROOT:-}" = "" -o "${ROOT:-}" = "$(cd ../.. && pwd)" ]; then
  say "== mistakes the harness must catch"
  for scn in mistakes/*.scn; do
    name=$(basename "$scn" .scn)
    # Windows: a task's stack has no guard page there (winpthreads takes a size, not a stack of the harness's own:
    # src/rtos.c), so an overflow can't be caught and named; macOS and Linux run this one
    if grep -q '^# needs stack-check' "$scn" && case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) true;; *) false;; esac; then
      say "skip $name: task stacks are not checked on Windows (tools/host/src/rtos.c); macOS and Linux run it"; continue
    fi
    want=$(sed -n 's/^# expect-exit //p' "$scn"); text=$(sed -n 's/^# expect-text //p' "$scn")
    $H run "$scn" --out "$OUT/mistake-$name" --check > "$OUT/mistake-$name.log" 2>&1; got=$?
    if [ "$got" = "$want" ] && grep -qF "$text" "$OUT/mistake-$name.log"; then say "ok   $name: caught (exit $got: $text)"
    else say "FAIL $name: wanted exit $want and \"$text\", got exit $got ($OUT/mistake-$name.log)"; fail=1
    fi
  done
fi

if [ -n "$OSREC" ]; then
  { echo "# The OS's motion in each of figOS's scenarios by the cost model, when this file was last written (make os-baseline):"
    echo "# the scenario, the share of its OS frames on the glass longer than two refreshes (%), its worst frame (ms)."
    echo "# make test fails a run whose share grows by more than 10 points or whose worst frame grows by more than 30 %"
    echo "# (tools/host/src/host.c, budgets, \"OS motion\"; AGENTS.md rule 9)."
    cat "$OSB.new"; } > "$OSB"; rm -f "$OSB.new"
  say "== the OS motion baseline written: $OSB"; exit 0
fi
if [ -n "$UPDATE" ]; then say "== goldens updated: $n pictures in $GOLD/"; exit 0; fi
if [ $fail = 0 ]; then say "== PASS"; else say "== FAIL"; fi
exit $fail
