# Blood on this PC

Blood is not on PATH. In PowerShell, start with:

```powershell
$env:PATH = "$env:LOCALAPPDATA\Programs\Blood\bin;C:\Program Files\LLVM\bin;$env:PATH"
$env:BLOOD_CC = 'C:\Program Files\LLVM\bin\clang.exe'
```

- The compiler is 0.0.19, commit `e586e2d8` on Blood's `dev` branch. Syntax changes often, so trust
  `blood guide`, `blood show` and `blood map --sig` over memory.
- Releases 0.0.19 and 0.0.20 have no Windows archive. This Windows build is an artifact of Blood's own GitHub Actions
  run 51186235186 (repo `anomalyco/blood`, branch `dev`), checked against its checksum. The artifact expires on 21 January 2027, and
  downloading one needs a GitHub account. Vessel hasn't been tried with 0.0.20.
- `wasm-ld.exe` is in the LLVM folder.
- Move to an official release once one includes a Windows archive.
