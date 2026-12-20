<#
.SYNOPSIS
    Install rockbottom (rb) on Windows.

.DESCRIPTION
    Downloads rb-windows-x86_64.exe from a GitHub release, verifies it against
    the release's SHA256SUMS, installs it as rb.exe, and adds the install
    directory to the USER Path (no administrator rights needed).

    One-liner:
      irm https://github.com/1ay1/rockbottom/releases/latest/download/install.ps1 | iex

    With options (download first):
      .\install.ps1 -Version 0.7.1 -Prefix "$env:LOCALAPPDATA\Programs\rockbottom"

.PARAMETER Prefix
    Install directory. rb.exe goes directly in it.
    Default: %LOCALAPPDATA%\Programs\rockbottom

.PARAMETER Version
    "latest" (default), or a version such as 0.7.1 / v0.7.1.

.PARAMETER NoPath
    Don't touch the user Path.
#>
[CmdletBinding()]
param(
    [string]$Prefix = (Join-Path $env:LOCALAPPDATA 'Programs\rockbottom'),
    [string]$Version = 'latest',
    [switch]$NoPath
)

$ErrorActionPreference = 'Stop'
# NOTE: keep this file pure ASCII. Windows PowerShell 5.1 reads a BOM-less
# script in the ANSI code page, so one em-dash breaks the whole parse.
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest is 10x slower with the bar
$repo = '1ay1/rockbottom'

# Windows PowerShell 5.1 defaults to TLS 1.0/1.1, which GitHub refuses.
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12

# Only x64 is published. An ARM64 Windows runs x64 binaries under emulation,
# so it can use the same asset.
$arch = $env:PROCESSOR_ARCHITEW6432
if (-not $arch) { $arch = $env:PROCESSOR_ARCHITECTURE }
if ($arch -notin @('AMD64', 'ARM64')) {
    throw "no prebuilt rb for Windows/$arch. See https://github.com/$repo for source builds."
}
if ([Environment]::OSVersion.Version.Major -lt 10) {
    throw 'rb needs Windows 10 or newer.'
}

$asset = 'rb-windows-x86_64.exe'
switch -Regex ($Version) {
    '^latest$' { $base = "https://github.com/$repo/releases/latest/download" }
    '^v'       { $base = "https://github.com/$repo/releases/download/$Version" }
    default    { $base = "https://github.com/$repo/releases/download/v$Version" }
}

$tmp = Join-Path ([IO.Path]::GetTempPath()) ("rb-install-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $tmp | Out-Null
try {
    Write-Host "Downloading $asset..."
    Invoke-WebRequest -UseBasicParsing -Uri "$base/$asset" -OutFile (Join-Path $tmp $asset)
    Invoke-WebRequest -UseBasicParsing -Uri "$base/SHA256SUMS" -OutFile (Join-Path $tmp 'SHA256SUMS')

    $line = Get-Content (Join-Path $tmp 'SHA256SUMS') |
            Where-Object { ($_ -split '\s+', 2)[1] -replace '^\*', '' -eq $asset } |
            Select-Object -First 1
    if (-not $line) { throw "checksum for $asset is missing from the release" }
    $expected = ($line -split '\s+')[0].ToLower()
    $actual = (Get-FileHash -Algorithm SHA256 (Join-Path $tmp $asset)).Hash.ToLower()
    if ($expected -ne $actual) {
        throw "checksum mismatch for $asset (expected $expected, got $actual)"
    }

    New-Item -ItemType Directory -Force -Path $Prefix | Out-Null
    $dest = Join-Path $Prefix 'rb.exe'
    # The tray companion (rb --tray) keeps rb.exe open, which would block the
    # replace. Stop it here and start it again once the new binary is in.
    $trays = @(Get-CimInstance Win32_Process -Filter "Name='rb.exe'" -ErrorAction SilentlyContinue |
        Where-Object { $_.ExecutablePath -eq $dest -and $_.CommandLine -match '--tray-host' })
    foreach ($t in $trays) { Stop-Process -Id $t.ProcessId -Force -ErrorAction SilentlyContinue }
    if ($trays.Count -gt 0) { Start-Sleep -Milliseconds 500 }
    # Replacing a running rb.exe fails with a sharing violation; say why.
    try {
        Move-Item -Force (Join-Path $tmp $asset) $dest
    } catch {
        throw "could not replace $dest - is rb running? Close it and retry. ($($_.Exception.Message))"
    }
} finally {
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
}

Write-Host "Installed rb to $dest"
& $dest --version
if ($trays.Count -gt 0) {
    & $dest --tray | Out-Null
    Write-Host 'Restarted the rb tray icon.'
} else {
    Write-Host 'Tip: rb --tray keeps a live icon in the notification area.'
}

if (-not $NoPath) {
    # The USER Path, read raw from the registry so %VARS% inside it survive
    # (Environment.GetEnvironmentVariable would hand back the expanded form,
    # and writing that back would freeze them).
    $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment', $true)
    $userPath = $key.GetValue('Path', '', 'DoNotExpandEnvironmentNames')
    $parts = @($userPath -split ';' | Where-Object { $_ })
    $already = $parts | Where-Object { $_.TrimEnd('\') -ieq $Prefix.TrimEnd('\') }
    if (-not $already) {
        $kind = if ($userPath -match '%') { 'ExpandString' } else { 'String' }
        $key.SetValue('Path', (($parts + $Prefix) -join ';'), $kind)
        Write-Host "Added $Prefix to your user Path. Open a new terminal, then run: rb"
    } else {
        Write-Host 'rb is ready: run rb'
    }
    $key.Close()
    if (-not (($env:Path -split ';') -contains $Prefix)) { $env:Path = "$env:Path;$Prefix" }
} else {
    Write-Host "Not touching Path (-NoPath). Run: $dest"
}
