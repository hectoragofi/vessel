# Blood on this PC

Blood is not on PATH. In PowerShell, start with:

```powershell
$env:PATH = "$env:LOCALAPPDATA\Programs\Blood\bin;C:\Program Files\LLVM\bin;$env:PATH"
$env:BLOOD_CC = 'C:\Program Files\LLVM\bin\clang.exe'
```

- The compiler is 0.0.19, commit `e586e2d8` on Blood's `dev` branch. Syntax changes often, so trust
  `blood guide`, `blood show` and `blood map --sig` over memory.
- `wasm-ld.exe` is in the LLVM folder.
- Move to an official release once one includes a Windows archive.
