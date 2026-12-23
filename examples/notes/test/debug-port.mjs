// The hidden test builds take their debugging port from an environment variable. WebView2 ignores
// such variables in an elevated process, and everything on a GitHub-hosted runner is elevated, so
// there the port is also set as a machine policy. Nowhere else does this touch the registry.
import { spawnSync } from 'node:child_process'
import assert from 'node:assert/strict'

export function allowDebugPort(program, port) {
  if (process.env.GITHUB_ACTIONS !== 'true' || process.env.RUNNER_ENVIRONMENT !== 'github-hosted') return
  const r = spawnSync('reg', ['add', 'HKLM\\SOFTWARE\\Policies\\Microsoft\\Edge\\WebView2\\AdditionalBrowserArguments',
    '/v', program, '/t', 'REG_SZ', '/d', `--remote-debugging-port=${port}`, '/f'], { encoding: 'utf8' })
  assert.equal(r.status, 0, r.stderr)
}
