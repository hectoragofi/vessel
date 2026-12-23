# Builds notes.exe and its page into examples\notes\dist. Run from anywhere:
#   powershell -File examples\notes\build.ps1
# Needs Blood (docs\TOOLCHAIN.md), LLVM, the MSVC build tools and SDK, Node and pnpm.
$ErrorActionPreference = 'Stop'
$notes = $PSScriptRoot
$repo = (Resolve-Path "$notes\..\..").Path
$dist = "$notes\dist"
$env:PATH = "$env:LOCALAPPDATA\Programs\Blood\bin;C:\Program Files\LLVM\bin;$env:PATH"
if (-not $env:BLOOD_CC) { $env:BLOOD_CC = 'C:\Program Files\LLVM\bin\clang.exe' }

function Invoke-Step($exe) {
    & $exe @args
    if ($LASTEXITCODE -ne 0) { throw "$exe $args failed ($LASTEXITCODE)" }
}

Push-Location $repo
try {
    New-Item -ItemType Directory -Force $dist | Out-Null

    # The Blood commands decide the page's types, so they come first.
    Invoke-Step blood build cli -o "$dist\vessel.exe"
    Invoke-Step "$dist\vessel.exe" gen examples/notes/commands --ts examples/notes/web/src/commands.gen.ts
    Remove-Item "$dist\vessel.exe", "$dist\vessel.pdb" -ErrorAction SilentlyContinue

    Invoke-Step pnpm --dir js install --frozen-lockfile
    Invoke-Step pnpm --dir examples/notes/web install --frozen-lockfile
    Invoke-Step pnpm --dir examples/notes/web run build
    if (Test-Path "$dist\web") { Remove-Item -Recurse -Force "$dist\web" }
    Copy-Item -Recurse examples\notes\web\dist "$dist\web"

    Invoke-Step blood build notes_app.main -o "$dist\notes.exe"
    # Blood links a console program and refuses /SUBSYSTEM:WINDOWS. Changing the one field in the
    # header afterwards means a double-click opens no console, and `notes.exe --mcp` still talks
    # over the pipes its MCP client gives it.
    Invoke-Step llvm-objcopy --subsystem=windows "$dist\notes.exe"
}
finally { Pop-Location }
"built $dist\notes.exe"
