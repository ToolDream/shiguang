# Link the shared engine into shiguang.exe: no extra process or update payload.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
New-Item -ItemType Directory -Force "$root/build" | Out-Null
Push-Location "$root/sharing"
try {
    $env:CGO_ENABLED = '1'
    $env:GOTOOLCHAIN = 'local'
    go build -trimpath -buildmode=c-archive -o "$root/build/sharing.a" ./native
    if ($LASTEXITCODE -ne 0) { throw '跨设备共享核心构建失败' }
} finally { Pop-Location }
