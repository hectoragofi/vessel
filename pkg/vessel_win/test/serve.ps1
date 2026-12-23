# A tiny static server for the dev_url test. Stops after -Seconds.
param([string]$Root, [int]$Port = 5173, [int]$Seconds = 90, [string]$Log)
$types = @{ '.html' = 'text/html'; '.js' = 'text/javascript' }
$l = [Net.HttpListener]::new()
$l.Prefixes.Add("http://localhost:$Port/")
$l.Start()
$end = (Get-Date).AddSeconds($Seconds)
while ((Get-Date) -lt $end) {
    $t = $l.GetContextAsync()
    while (-not $t.Wait(200)) { if ((Get-Date) -ge $end) { $l.Stop(); return } }
    $c = $t.Result
    $name = $c.Request.Url.AbsolutePath.TrimStart('/')
    if ($name -eq '__quit') { $c.Response.Close(); break }
    if ($Log) { Add-Content $Log $name }
    if (-not $name) { $name = 'index.html' }
    $file = Join-Path $Root $name
    if ($name -notmatch '[\\/:]|\.\.' -and (Test-Path $file -PathType Leaf)) {
        $bytes = [IO.File]::ReadAllBytes($file)
        $c.Response.ContentType = $types[[IO.Path]::GetExtension($file)]
        $c.Response.OutputStream.Write($bytes, 0, $bytes.Length)
    } else { $c.Response.StatusCode = 404 }
    $c.Response.Close()
}
$l.Stop()
