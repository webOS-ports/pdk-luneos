#!/bin/sh
# Runs the Palm OS host (src/classic) on the build machine against
# tests/classic_fake_engine.c, with tests/classic_poke.c as the owner, and
# checks what the stand-in engine was sent and what it left behind.
#
#   tests/test_classic_host.sh <dir with test_classic_host and engine/lib> [wrapper...]
#
# A wrapper (valgrind and its options) is put before the host. SDL's dummy
# video driver and software renderer are used: no display is needed.
set -u
app=$1; shift
work=$(mktemp -d "${TMPDIR:-/tmp}/classic-host-test.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/card/Install" "$work/run"
printf 'a palm application' > "$work/card/Install/Mines.prc"
printf 'its data' > "$work/card/Install/Mines.pdb"

SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software PDK_APP_DIR="$app" APP_ID=org.webosports.app.classic \
PALM_CLASSIC_DATA="$work/data" PALM_CLASSIC_CARD="$work/card" XDG_RUNTIME_DIR="$work/run" \
PDK_SCREEN_WIDTH=480 PDK_SCREEN_HEIGHT=800 LD_BIND_NOW=1 \
    "$@" "$app/test_classic_host" > "$work/out" 2>&1
rc=$?
log="$work/data/events.log"
bad=0
check() {       # check <what> <command...>
    what=$1; shift
    if ! "$@" > /dev/null 2>&1; then
        echo "FAIL: $what"; bad=1
    fi
}
has() { grep -qxF -- "$1" "$log"; }
count() { [ "$(grep -cxF -- "$2" "$log")" = "$1" ]; }

check "the host ended with $rc" [ "$rc" = 0 ]
check "the engine was not stopped by SIGUSR1" has "stopped"
check "the engine did not end cleanly" grep -q "Palm OS\( ended by itself\| stopped on signal\)" -v "$work/out"
check "an engine fault was reported" sh -c "! grep -q 'fake engine:\|ended by itself\|stopped on signal' '$work/out'"
check "a sanitizer or valgrind reported" sh -c "! grep -q 'ERROR: \|runtime error\|WARNING: ThreadSanitizer\|ERROR SUMMARY: [1-9]' '$work/out'"
# the card: a phone's storage is said to be 1 GB at most
check "the card's size" sh -c "awk '\$1 == \"card\" && \$2 > 0 && \$2 <= 1073741824 { ok = 1 } END { exit !ok }' '$log'"
check "Mines.prc was not imported" has "imported Mines.prc 18"
check "Mines.pdb was not imported" has "imported Mines.pdb 8"
check "the Install folder is not empty" sh -c "[ -z \"\$(ls '$work/card/Install')\" ]"
# the pen: classic_poke.c aims at these points of Palm OS's 320x320 screen
check "pen down" has "ctrl 2 0 160 80"
check "pen moved" has "ctrl 4 0 180 100"
check "pen up" has "ctrl 3 0 200 120"
check "a move without the pen was sent" sh -c "[ \"\$(grep -c '^ctrl 4 ' '$log')\" = 1 ]"
check "a button was taken for the pen" sh -c "[ \"\$(grep -c '^ctrl 2 ' '$log')\" = 1 ]"
# text: Latin as Windows-1252 (e acute 233, euro 128), what Palm OS cannot show left out
for c in 104 233 128 33; do check "character $c" has "ctrl 1 $c 0 0"; done
check "a character Palm OS has none for was sent" sh -c "! grep -q '^ctrl 1 -\|^ctrl 1 19990 ' '$log'"
check "Enter" has "ctrl 1 10 0 0"
check "Backspace" has "ctrl 1 8 0 0"
check "Tab" has "ctrl 1 9 0 0"
check "x came from the key event too" sh -c "! grep -qxF 'ctrl 1 120 0 0' '$log'"
# buttons: Menu and Find as characters with the command modifier, hard keys as keys
check "Menu" has "ctrl 1 261 0 8"
check "Find" has "ctrl 1 266 0 8"
check "a hard key pressed" sh -c "grep -q '^key 1 [0-9]* 1\$' '$log'"
check "a hard key held" sh -c "grep -q '^key 1 [0-9]* 2\$' '$log'"
check "a hard key let go" sh -c "grep -q '^key 1 [0-9]* 0\$' '$log'"
check "presses and releases differ" sh -c "[ \"\$(grep -c '^key 1 [0-9]* 1\$' '$log')\" = \"\$(grep -c '^key 1 [0-9]* 0\$' '$log')\" ]"
# saving: Home when the card is left with something typed, not again with
# nothing new, and once more when the app is closed after more was typed
check "the card was left and closed otherwise" sh -c "[ \"\$(grep '^ctrl ' '$log' | tail -n 5 | tr '\n' ';')\" = 'ctrl 1 111 0 0;ctrl 1 107 0 0;ctrl 1 264 0 8;ctrl 1 122 0 0;ctrl 1 264 0 8;' ]"
check "what was typed is not in the database" sh -c "grep -q 'okz\$' '$work/data/datamgr/PALM_DM/MemoDB'"
# SAM: one registration, made as the application and with none of this
# process's loader settings, and gone with the host
reg=$(grep -l '^args -i ' "$work"/run/luna-send.* 2> /dev/null)
check "registered with SAM other than once" [ "$(echo "$reg" | grep -c .)" = 1 ]
check "the registration" grep -qxF "args -i -a org.webosports.app.classic luna://com.webos.service.applicationmanager/registerApp {}" "$reg"
check "the registration had the host's LD_ settings" grep -qxF "ld none" "$reg"
check "the registration outlived the host" sh -c "! kill -0 '${reg##*.}'"
check "the engine was not sent SIGTERM" sh -c "! grep -q 'poke:' '$work/out'"
if [ "$bad" != 0 ]; then
    echo "--- output"; cat "$work/out"; echo "--- events"; cat "$log" 2>/dev/null
    exit 1
fi
echo "test_classic_host: ok"
