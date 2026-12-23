# Setting up Vessel

These steps are written for an AI agent that can run commands on the owner's Windows PC. A person can follow them too.
They end with a running app and the agent connected to it.

## Rules for the agent

- **Ask before you install anything.** First do step 1, then tell the owner in one short list what is missing, what you
  would install and that it needs a few GB, and wait for a yes. Install only what is missing.
- Use the versions below. Others may work, but these are the ones Vessel was tested with.
- If a checksum doesn't match, stop and say so. Don't look for another download.
- Don't turn off antivirus, change security settings or edit the registry.
- **The owner approves changes, not you.** Never click in an approval window, and never edit the app's data files directly
  to get around it.
- If a step fails, show the owner the real error. Don't skip the step.

Use PowerShell. Windows 10 or 11 on x64 is needed.

## 1. See what is there

```powershell
foreach ($t in 'git','gh','node','pnpm') { "$t : $((Get-Command $t -ErrorAction SilentlyContinue).Source)" }
"LLVM : $(Test-Path "$env:ProgramFiles\LLVM\bin\clang.exe")"
"Blood : $(Test-Path "$env:LOCALAPPDATA\Programs\Blood\bin\blood.exe")"
& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property displayName
Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\Lib" -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Name
```

The last two lines print nothing, or an error, if the C++ build tools or the Windows SDK are missing.

## 2. Install what is missing

Only after the owner's yes, and only the missing ones. Windows asks the owner for permission for some of them.

```powershell
winget install --id Git.Git -e
winget install --id GitHub.cli -e
winget install --id OpenJS.NodeJS.LTS -e
winget install --id LLVM.LLVM -e --version 22.1.6
winget install --id Microsoft.VisualStudio.2022.BuildTools -e --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
npm install -g pnpm@9.15.9
```

Open a new PowerShell afterwards, so it finds the new programs. Windows 11 usually has the WebView2 runtime. If
`vessel doctor` says it is missing: `winget install --id Microsoft.EdgeWebView2Runtime -e`.

## 3. Get Blood

Blood's releases have no Windows download yet. This is the Windows build made by Blood's own GitHub Actions. GitHub only
gives it to people who are signed in, so check `gh auth status` first. If that fails, ask the owner to run
`gh auth login`. The download is available until 21 January 2027.

```powershell
$zipDir = Join-Path $env:TEMP 'vessel-blood'
gh run download 51186235186 -R anomalyco/blood -n win-compiler-dist -D $zipDir
$zip = Join-Path $zipDir 'blood-0.0.19-windows-x86_64.zip'
$want = 'b6022a970cda352964d2e5ed3fab38d76bedc9f6f4f362b1916b576d133a1e2c'
if ((Get-FileHash $zip -Algorithm SHA256).Hash -ne $want) { throw 'The checksum is wrong. Stop here.' }
$bloodDir = Join-Path $env:LOCALAPPDATA 'Programs\Blood'
if (Test-Path $bloodDir) { throw "$bloodDir already exists. Ask the owner before replacing it." }
Expand-Archive $zip $bloodDir
& "$bloodDir\bin\blood.exe" --version
```

The last line prints `blood 0.0.19`. Vessel finds Blood in that folder, so PATH doesn't need to change.

## 4. Get Vessel

Pick a folder with the owner. This uses `vessel` in their home folder.

```powershell
git clone https://github.com/hectoragofi/vessel "$HOME\vessel"
Set-Location "$HOME\vessel"
$blood = "$env:LOCALAPPDATA\Programs\Blood\bin\blood.exe"
& $blood pkg fetch
& $blood build vessel_cli.main -o bin\vessel.exe
.\bin\vessel.exe doctor
```

Every line of `doctor` should say `ok`. If one says `missing`, fix that first.

## 5. Make the first app

Ask the owner for a name: small letters, digits and single hyphens, such as `my-list`. Make it outside the Vessel folder.

```powershell
$vessel = "$HOME\vessel\bin\vessel.exe"
Set-Location $HOME
& $vessel new my-list
Set-Location my-list
& $vessel build
Start-Process .\dist\my-list.exe
```

The first build takes about half a minute and downloads the page's packages. Then a small to-do app opens.

While working on the app, use `& $vessel dev` instead of `build`. It keeps running until the window closes or Ctrl+C, so
start it in the background. The app's own `README.md` says which file does what.

## 6. Connect the agent

The app is an MCP server while it is open. For Claude Code:

```powershell
claude mcp add my-list -- "$HOME\my-list\dist\my-list.exe" --mcp
```

Other agents need the same command in their MCP settings: the full path of the program, with the argument `--mcp`. Most
agents only see a new server after a restart, so tell the owner to start a new session.

Then try it: read the list, and add one item. The app opens an approval window that shows the exact change. Tell the owner
to look at it and choose. Check the result with the `vessel_status` tool.

## 7. Tell the owner

Keep it short:

- where the app and its code are, and how to open it
- that you can read its data freely, but each change waits for their yes
- how to take one back: right-click the app's title bar and choose "Undo last agent change"
- that Vessel only guards what goes through the app. An agent that can run commands on the PC, like you, could still change
  the files directly. See "Known limits" in the [README](../README.md)
