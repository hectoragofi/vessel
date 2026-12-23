#!/bin/sh
# Every test of cli/ and pkg/vessel/command/. One build at a time.
#   sh cli/tests/run.sh <empty work folder>
# Needs blood and clang on PATH (docs/TOOLCHAIN.md) and node for the TypeScript check.
set -u
repo=$(cd "$(dirname "$0")/../.." && pwd)
work=${1:?usage: run.sh <work folder>}
tests=$repo/cli/tests
fails=0
ok() { echo "ok    $1"; }
bad() { echo "FAIL  $1"; shift; [ $# -gt 0 ] && printf '%s\n' "$@" | sed 's/^/      /' | head -20; fails=$((fails + 1)); }

rm -rf "$work/pkg" "$work/cli" "$work/notes" "$work/app" "$work/ts"
mkdir -p "$work/pkg" "$work/cli" "$work/notes" "$work/app"
cp -r "$repo/pkg/vessel" "$work/pkg/"
rm -rf "$work/pkg/vessel/locks"
cp "$repo/cli/"*.blood "$work/cli/"
[ -f "$repo/package.lock" ] && cp "$repo/package.lock" "$work/"
printf 'Workspace { members: ["pkg/vessel", "notes", "app", "cli"] }\n' > "$work/workspace.blood"
manifest='Package { name: "notes", caps: [], deps: [Dep { name: "vessel" }] }'
printf '%s\n' "$manifest" > "$work/notes/package.blood"
printf 'Package { name: "app", caps: [.Fs], test_caps: [.Fs], deps: [Dep { name: "vessel", caps: [.Fs] }, Dep { name: "notes" }] }\n' > "$work/app/package.blood"
printf 'namespace app\n' > "$work/app/app.blood"
printf 'namespace notes\n' > "$work/notes/notes.blood"
cd "$work" || exit 2

out=$(blood build cli -o "$work/vessel.exe" 2>&1) && ok "build vessel" || { bad "build vessel" "$out"; exit 1; }
for p in cli pkg/vessel; do
    out=$(blood test "$p" 2>&1) && ok "blood test $p: $(echo "$out" | tail -1)" || bad "blood test $p" "$(echo "$out" | grep -E '^(refused|fail)|listed=' | tail -12)"
done

# Every refusal at compile time.
for f in "$tests"/refusals/*.fixture; do
    name=$(basename "$f" .fixture)
    want=$(head -1 "$f" | sed 's|^// expect: ||')
    cp "$f" notes/notes.blood
    out=$(blood check notes 2>&1) && { bad "refusal $name: it compiled"; continue; }
    case $out in
        *"$want"*) ok "refusal $name" ;;
        *) bad "refusal $name: wanted '$want'" "$out" ;;
    esac
done

# vessel gen
gen() { ./vessel.exe gen notes "$@" 2>&1; }
fresh() { rm -f notes/*.blood notes/commands.ts; cp "$tests/gen/notes.blood.fixture" notes/notes.blood; printf '%s\n' "$manifest" > notes/package.blood; }
refuses() { # label, expected text, extra args
    label=$1; want=$2; shift 2
    out=$(gen "$@") && { bad "$label: it passed" "$out"; return; }
    case $out in *"$want"*) ok "$label" ;; *) bad "$label: wanted '$want'" "$out" ;; esac
}

fresh
out=$(gen) && ok "gen: $out" || bad "gen" "$out"
cp notes/vessel_gen.blood first.blood; cp notes/commands.ts first.ts
out=$(gen) && cmp -s first.blood notes/vessel_gen.blood && cmp -s first.ts notes/commands.ts && ok "gen twice gives the same bytes" || bad "gen is not stable" "$out"
rm -rf .blood
out=$(gen) && cmp -s first.blood notes/vessel_gen.blood && cmp -s first.ts notes/commands.ts && ok "gen from a new store gives the same bytes" || bad "gen is not stable from a new store" "$out"
[ -f notes/vessel_gen_dump_tests.blood ] && bad "the dump test was left behind" || ok "no temporary file left"
out=$(gen --check) && ok "check: $out" || bad "check on a fresh file" "$out"

printf '\n@derive(vessel.Command)\npub fn late() -> bool { true }\n' >> notes/notes.blood
refuses "check names a command that is missing" '`notes.late` is missing' --check
cmp -s first.blood notes/vessel_gen.blood && ok "check writes nothing" || bad "check changed the file"
fresh; gen >/dev/null
sed -i '/notes.ping.spec/d; /"notes.ping" =>/d' notes/vessel_gen.blood
refuses "check names a command taken out of the file" '`notes.ping` is missing' --check
fresh; gen >/dev/null
echo "// by hand" >> notes/commands.ts
refuses "check sees an edited type map" 'commands.ts is out of date' --check
fresh; gen >/dev/null
sed -i '/^pub fn ping()/,+0d' notes/notes.blood; sed -i '$!{N;/@derive(vessel.Command)\n$/d;P;D}' notes/notes.blood
out=$(gen) && ! grep -q 'notes.ping' notes/vessel_gen.blood && ok "a removed command leaves the generated file" || bad "removing a command" "$out"

fresh; printf 'namespace notes\n' > notes/notes.blood
out=$(gen) && grep -q 'Record<never, never>' notes/commands.ts && ok "no commands" || bad "no commands" "$out"

fresh; printf 'Package { name: "notes", deps: [Dep { name: "vessel" }] }\n' > notes/package.blood
refuses "a package without caps" 'must say `caps: []`'
[ -f notes/vessel_gen.blood ] && bad "a refused gen wrote a file" || ok "a refused gen writes nothing"
printf 'Package { name: "notes", caps: [.Fs], deps: [Dep { name: "vessel" }] }\n' > notes/package.blood
refuses "a package with a capability" 'must say `caps: []`'
printf 'Package { name: "notes", caps: [], ffi: Ffi {}, deps: [Dep { name: "vessel" }] }\n' > notes/package.blood
refuses "a package with FFI" 'may not use FFI'

fresh; printf 'namespace notes\n\nextern service Raw { fn abs(x: i32) -> i32 = "abs"; }\n' > notes/notes.blood
refuses "an unused extern" 'declares `extern`'
fresh; mkdir -p notes/more; printf 'namespace notes\n\n@export("x") pub fn x() -> i32 { 1 }\n' > notes/more/x.blood
refuses "an export in a sub-folder" 'declares `@export`'
rm -rf notes/more

long=$(printf 'a%.0s' $(seq 1 123))
fresh; printf 'namespace notes\n\n@derive(vessel.Command)\npub fn %s() -> bool { true }\n' "$long" > notes/notes.blood
refuses "a name over 128 bytes" 'longer than 128 bytes'
fresh; printf 'namespace notes\n\n@derive(vessel.Command)\nfn hidden() -> bool { true }\n' > notes/notes.blood
out=$(gen); echo "info  a command without pub: exit $?: $(echo "$out" | tail -3 | tr '\n' ' ' | cut -c1-200)"
fresh; printf 'namespace notes\n\n@derive(vessel.Command)\npub fn f() -> bool needs { std.sys.Fs } { true }\n' > notes/notes.blood
refuses "gen passes a refusal on" 'is not a Vessel service'
[ -f notes/vessel_gen.blood ] && bad "a failed gen left a file" || ok "a failed gen leaves no file"

# The TypeScript map against js/.
fresh; out=$(gen) || bad "gen for tsc" "$out"
mkdir -p ts/js
cp "$repo/js/src/"*.ts ts/js/; cp notes/commands.ts "$tests/ts/usage.ts" ts/
printf '{"type":"module"}\n' > ts/package.json
printf '{"compilerOptions":{"target":"es2022","module":"nodenext","lib":["es2022","dom"],"types":[],"strict":true,"exactOptionalPropertyTypes":true,"noUncheckedIndexedAccess":true,"verbatimModuleSyntax":true,"noEmit":true},"include":["*.ts","js"]}\n' > ts/tsconfig.json
out=$(node "$repo/js/node_modules/typescript/bin/tsc" -p ts 2>&1) && ok "tsc on the generated map" || bad "tsc" "$out"

# The generated file inside an app, through the core's server.
cp "$tests/gen/app.blood.fixture" app/app.blood
out=$(blood test app --show-output 2>&1) && ok "end to end" || bad "end to end" "$(echo "$out" | grep -E '^(refused|\[)|listed=' | head -8)"
echo "$out" | grep -o 'E2E .*' | sed 's/^/      /'

# Once the app names the layer, gen must still be able to load the workspace.
out=$(gen) && ok "gen with the app already using the layer" || bad "gen with an app" "$out"
rm -f notes/vessel_gen.blood
out=$(gen) && ok "gen recreates a deleted file the app depends on" || bad "gen with an app and no file" "$out"
out=$(gen --check) && ok "check with an app" || bad "check with an app" "$out"
for p in cli notes; do out=$(blood lint "$p" 2>&1) && ok "blood lint $p" || bad "blood lint $p" "$(echo "$out" | grep -E 'warning|rejected|^error' | head -5)"; done

echo "failures: $fails"
[ "$fails" -eq 0 ]
