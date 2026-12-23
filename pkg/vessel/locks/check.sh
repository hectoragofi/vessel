#!/usr/bin/env bash
# Proves both locks on command packages. Usage: check.sh <empty scratch folder>
# Needs `blood` on PATH and BLOOD_CC set.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
core="$(dirname "$here")"
work="$1"
mkdir -p "$work" && cd "$work" || exit 2
failed=0

# layout <caps line for cmds> <command files...>
layout() {
    rm -rf "$work/ws"
    mkdir -p "$work/ws/vessel/command" "$work/ws/cmds"
    cp "$core"/*.blood "$work/ws/vessel/"
    rm "$work"/ws/vessel/*_tests.blood
    cp "$core"/command/*.blood "$work/ws/vessel/command/"
    printf 'Package {\n    name: "vessel"\n    src: "."\n}\n' > "$work/ws/vessel/package.blood"
    printf 'Package {\n    name: "cmds"\n    src: "."\n%s    deps: [Dep { name: "vessel", source: .Path { path: "../vessel" } }]\n}\n' "$1" > "$work/ws/cmds/package.blood"
    shift
    for f in "$@"; do cp "$here/$f.blood.txt" "$work/ws/cmds/$f.blood"; done
    printf 'Workspace { members: ["vessel", "cmds"] }\n' > "$work/ws/workspace.blood"
}

# expect <ok|fail> <label> <text the output must contain>
expect() {
    out="$(cd "$work/ws" && blood check 2>&1)"; code=$?
    if { [ "$1" = ok ] && [ $code -eq 0 ]; } || { [ "$1" = fail ] && [ $code -ne 0 ] && grep -q -- "$3" <<<"$out"; }; then
        echo "PASS $2"
    else
        echo "FAIL $2 (exit $code)"; failed=1
    fi
    grep -E "rejected|^ok|^error" <<<"$out" | sort -u | head -4 | cut -c1-300
}

layout $'    caps: []\n' good_commands good_derived
expect ok "a caps [] package can use ReadFiles, WriteFiles and the derive" ""

layout '' bad_needs
expect fail "lock 1: needs only Vessel services, providing SystemFs fails" "service_wiring"

layout $'    caps: []\n' bad_caps
expect fail "lock 2: caps [] refuses a command that asks for the disk" "cap"

layout $'    caps: []\n' bad_libc
expect fail "no FFI: caps [] refuses a command that provides C" "rejected"

layout '' bad_caps
expect ok "without either lock the escape compiles (so the locks are what stop it)" ""

# The app's package wires derived commands to the core and runs them.
layout $'    caps: []\n' good_derived
mkdir -p "$work/ws/demo"
cp "$here/app.blood.txt" "$work/ws/demo/app_tests.blood"
printf 'Package {\n    name: "demo"\n    src: "."\n    deps: [Dep { name: "vessel", source: .Path { path: "../vessel" } }, Dep { name: "cmds", source: .Path { path: "../cmds" } }]\n}\n' > "$work/ws/demo/package.blood"
printf 'Workspace { members: ["vessel", "cmds", "demo"] }\n' > "$work/ws/workspace.blood"
out="$(cd "$work/ws" && blood test demo 2>&1)"; code=$?
if [ $code -eq 0 ]; then echo "PASS a derived command runs through the core"; else echo "FAIL derived command (exit $code)"; failed=1; fi
grep -E "rejected|^ok|fail|listed=" <<<"$out" | sort -u | head -6 | cut -c1-300

exit $failed
