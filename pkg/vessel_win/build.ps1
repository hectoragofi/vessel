# Builds build\vessel_win.lib, the unit tests (and runs them) and build\demo\demo.exe.
# demo.exe opens windows and refuses to run outside Windows Sandbox.
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$llvm = 'C:\Program Files\LLVM\bin'
$out = Join-Path $root 'build'
New-Item -ItemType Directory -Force "$out\obj", "$out\demo\web" | Out-Null

$cflags = '-std=c17', '-O2', '-Wall', '-Wextra', '-Werror', '-fms-runtime-lib=static',
    '-D_CRT_SECURE_NO_WARNINGS', '-DUNICODE', '-D_UNICODE', '-isystem', "$root\host\webview2"
$libs = 'user32', 'gdi32', 'ole32', 'shell32', 'advapi32', 'shlwapi', 'version' | ForEach-Object { "-l$_" }

function Invoke-Tool($exe) {
    & "$llvm\$exe" @args
    if ($LASTEXITCODE -ne 0) { throw "$exe failed ($LASTEXITCODE)" }
}

$objs = foreach ($name in 'json', 'policy', 'text', 'queue', 'model', 'draw', 'vessel_win', 'approve', 'history') {
    Invoke-Tool clang.exe @cflags -c "$root\host\$name.c" -o "$out\obj\$name.obj" | Out-Host
    "$out\obj\$name.obj"
}
Invoke-Tool llvm-lib.exe /nologo "/out:$out\vessel_win.lib" @objs "$root\host\webview2\WebView2LoaderStatic.lib"

# The unit tests link only the pure files, so they cannot open a window.
Invoke-Tool clang.exe @cflags "$root\test\unit.c" "$out\obj\json.obj" "$out\obj\policy.obj" "$out\obj\text.obj" "$out\obj\queue.obj" "$out\obj\model.obj" -o "$out\unit.exe"
& "$out\unit.exe"
if ($LASTEXITCODE -ne 0) { throw 'unit tests failed' }

# demo.exe and hidden.exe try the development address, so they use their own -DVESSEL_DEV objects.
New-Item -ItemType Directory -Force "$out\dev" | Out-Null
$dobjs = foreach ($name in 'vessel_win', 'approve', 'history') {
    Invoke-Tool clang.exe @cflags -DVESSEL_DEV -c "$root\host\$name.c" -o "$out\dev\$name.obj" | Out-Host
    "$out\dev\$name.obj"
}
$pure = "$out\obj\json.obj", "$out\obj\policy.obj", "$out\obj\text.obj", "$out\obj\queue.obj", "$out\obj\model.obj", "$out\obj\draw.obj"
Invoke-Tool clang.exe @cflags "$root\test\demo.c" @dobjs @pure "$root\host\webview2\WebView2LoaderStatic.lib" @libs -o "$out\demo\demo.exe"
Copy-Item "$root\test\web\*" "$out\demo\web" -Force
Copy-Item "$root\test\serve.ps1" "$out\demo" -Force
# The hidden-window test build: its own objects, never part of vessel_win.lib.
New-Item -ItemType Directory -Force "$out\hidden" | Out-Null
$hobjs = foreach ($name in 'vessel_win', 'approve', 'history') {
    Invoke-Tool clang.exe @cflags -DVESSEL_TEST_HIDDEN -DVESSEL_DEV -c "$root\host\$name.c" -o "$out\hidden\$name.obj" | Out-Host
    "$out\hidden\$name.obj"
}
Invoke-Tool clang.exe @cflags -DVESSEL_TEST_HIDDEN "$root\test\hidden.c" @hobjs "$out\obj\json.obj" "$out\obj\policy.obj" "$out\obj\text.obj" "$out\obj\queue.obj" "$out\obj\model.obj" "$out\obj\draw.obj" "$root\host\webview2\WebView2LoaderStatic.lib" @libs -lgdi32 -ldwmapi -o "$out\hidden\hidden.exe"

# The released library must refuse everything meant for development. Compiled as released but with
# hidden windows, so a mistake here can't put a window on the screen.
New-Item -ItemType Directory -Force "$out\release" | Out-Null
$robjs = foreach ($name in 'vessel_win', 'approve', 'history') {
    Invoke-Tool clang.exe @cflags -DVESSEL_TEST_HIDDEN -c "$root\host\$name.c" -o "$out\release\$name.obj" | Out-Host
    "$out\release\$name.obj"
}
Invoke-Tool clang.exe @cflags "$root\test\release.c" @robjs @pure "$root\host\webview2\WebView2LoaderStatic.lib" @libs -lgdi32 -ldwmapi -o "$out\release\release.exe"
$env:VESSEL_DEV_URL = 'http://127.0.0.1:1/'
& "$out\release\release.exe"
$code = $LASTEXITCODE
Remove-Item Env:VESSEL_DEV_URL
if ($code -ne 0) { throw 'the released host accepted something meant for development' }
foreach ($file in "$out\obj\vessel_win.obj", "$out\vessel_win.lib") {
    if ([Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($file)).Contains('VESSEL_DEV_URL') -or
        [Text.Encoding]::Unicode.GetString([IO.File]::ReadAllBytes($file), 1, (Get-Item $file).Length - 1).Contains('VESSEL_DEV_URL')) {
        throw "$file reads VESSEL_DEV_URL"
    }
}
$hooks = & "$llvm\llvm-nm.exe" "$out\obj\vessel_win.obj" "$out\obj\approve.obj" "$out\obj\history.obj" | Select-String 'vwt_'
if ($hooks) { throw "test hooks in the normal build: $hooks" }
'build ok'
