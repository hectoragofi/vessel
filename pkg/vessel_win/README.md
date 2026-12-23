# vessel_win: the Windows host

A window with WebView2, JSON strings both ways and a native approval window. The interface and its
errors are documented in `host/vessel_win.h`.

## Build

    powershell -File build.ps1

Makes `build\vessel_win.lib` (a static library; the WebView2 loader is inside it), runs the tests
that need no window, and builds two window test programs. Link the library with `user32 gdi32 ole32
shell32 advapi32 shlwapi version`, with the static C runtime.

## Tests

| Program | What it does |
|---|---|
| `build\unit.exe` | Parser, origins, escaping, queue limits. No window |
| `build\hidden\hidden.exe <web_dir> <data_dir> <out_dir> [dev_url]` | The real host with windows that are never shown, built with `VESSEL_TEST_HIDDEN`. A watchdog kills it if anything becomes visible |
| `build\demo\demo.exe <web_dir> <data_dir> <log> [--devtools] [--dev-url URL]` | Real windows. Runs only inside Windows Sandbox |

`web_dir` is a copy of `test\web`. The traversal checks expect a file `secret.txt` containing
`TOPSECRET` one folder above it. `test\serve.ps1` serves the folder for the `dev_url` run.

## Behaviour worth knowing

- Windows and WebView2 are only pumped inside `vessel_win_next`.
- Page messages over 4 MiB, not strings, or beyond the queue limit (256 messages, 16 MiB) are dropped.
- Documents from other origins are answered locally with `204`, so navigating sends nothing out.
  Other requests (`fetch`, images, scripts) are not restricted: an app should set a CSP.
- Downloads, permissions, screen capture and external schemes are refused.

## Third party

`host/webview2/` holds `WebView2.h` and `WebView2LoaderStatic.lib` from the NuGet package
Microsoft.Web.WebView2 1.0.4402.50, under `host/webview2/LICENSE.txt`.
