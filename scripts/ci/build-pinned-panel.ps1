[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateSet('ResolvePin', 'ValidateVersion', 'VerifyCheckout', 'InjectVersion', 'PackageArtifact')]
    [string]$Mode,

    [string]$Version,
    [string]$ExpectedCommit,
    [string]$RunId,
    [string]$RunAttempt
)

$ErrorActionPreference = 'Stop'
$Repository = 'https://github.com/LeiSureLyYrsc/foundation-panel-kanade.git'
$PanelPath = 'src_assets/common/sunshine-control-panel'
$CoreRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$PanelRoot = Join-Path $CoreRoot '.panel-source'

function Invoke-Git([string[]]$Arguments, [string]$Directory = $CoreRoot) {
    $result = & git -C $Directory @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "git $($Arguments -join ' ') failed in $Directory (exit $LASTEXITCODE)"
    }
    return $result
}

function Get-CommittedPanelCommit {
    $url = (Invoke-Git @('config', '--blob', 'HEAD:.gitmodules', '--get', "submodule.$PanelPath.url") | Out-String).Trim()
    if ($url -cne $Repository) {
        throw "The committed .gitmodules URL for $PanelPath is '$url', expected '$Repository'"
    }

    $entry = (Invoke-Git @('ls-tree', '--full-tree', 'HEAD', '--', $PanelPath) | Out-String).Trim()
    $match = [regex]::Match($entry, '^160000 commit (?<commit>[0-9a-f]{40})\t')
    if (-not $match.Success) {
        throw "HEAD has no committed Panel gitlink at $PanelPath"
    }
    return $match.Groups['commit'].Value
}

function Assert-ExpectedCommit([string]$Expected) {
    if ($Expected -cnotmatch '^[0-9a-f]{40}$') {
        throw 'Expected Panel commit must be a full lowercase 40-character git object id'
    }
    $committed = Get-CommittedPanelCommit
    if ($committed -cne $Expected) {
        throw "Panel gitlink changed during the job: expected $Expected, Core HEAD records $committed"
    }
    $actual = (Invoke-Git @('rev-parse', 'HEAD') $PanelRoot | Out-String).Trim()
    if ($actual -cne $Expected) {
        throw "Checked-out Panel HEAD is '$actual', Core gitlink requires '$Expected'"
    }
}

function Assert-Version([string]$Value) {
    # Restrict resource versions to ASCII SemVer without build metadata; the PE version resource
    # and Rust/Cargo manifests must all preserve the exact string.
    if ($Value -cnotmatch '^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z.-]+)?$' -or $Value -ceq '0.0.0-dev') {
        throw "Version '$Value' must be an ASCII SemVer other than 0.0.0-dev"
    }
}

function Set-ManifestPackageVersion([string]$Path, [string]$Value) {
    $text = [IO.File]::ReadAllText($Path)
    $newline = if ($text.Contains("`r`n")) { "`r`n" } else { "`n" }
    $lines = [regex]::Split($text, "\r?\n")
    $section = ''
    $replacements = 0
    for ($i = 0; $i -lt $lines.Length; $i++) {
        if ($lines[$i] -match '^\s*\[([^\]]+)\]\s*(?:#.*)?$') {
            $section = $Matches[1]
            continue
        }
        if ($section -ceq 'package' -and $lines[$i] -match '^(\s*version\s*=\s*)"[^"]+"(\s*(?:#.*)?)$') {
            $prefix = $Matches[1]
            $suffix = $Matches[2]
            $lines[$i] = "${prefix}`"$Value`"$suffix"
            $replacements++
        }
    }
    if ($replacements -ne 1) {
        throw "Expected one [package].version in $Path, found $replacements"
    }
    [IO.File]::WriteAllText($Path, ($lines -join $newline), [Text.UTF8Encoding]::new($false))
}

function Set-PanelVersion([string]$Value) {
    Assert-Version $Value
    Set-Location $PanelRoot

    $env:PANEL_BUILD_VERSION = $Value
    $nodeScript = @'
const fs = require('node:fs');
const version = process.env.PANEL_BUILD_VERSION;
for (const path of ['package.json', 'src-tauri/tauri.conf.json']) {
  const data = JSON.parse(fs.readFileSync(path, 'utf8'));
  data.version = version;
  fs.writeFileSync(path, `${JSON.stringify(data, null, 2)}\n`);
}
'@
    & node -e $nodeScript
    if ($LASTEXITCODE -ne 0) { throw "Updating Panel JSON versions failed (exit $LASTEXITCODE)" }

    Set-ManifestPackageVersion (Join-Path $PanelRoot 'src-tauri/Cargo.toml') $Value
    Set-ManifestPackageVersion (Join-Path $PanelRoot 'native-plugins/stylus/Cargo.toml') $Value

    # Refresh just the local workspace package entries; all third-party dependency versions
    # remain locked and both subsequent builds use --locked.
    & cargo update --workspace --manifest-path src-tauri/Cargo.toml
    if ($LASTEXITCODE -ne 0) { throw "Updating the GUI workspace lock entry failed (exit $LASTEXITCODE)" }
    & cargo update --workspace --manifest-path native-plugins/Cargo.toml
    if ($LASTEXITCODE -ne 0) { throw "Updating the Stylus workspace lock entry failed (exit $LASTEXITCODE)" }
}

function Write-Artifact([string]$Value, [string]$Commit, [string]$Id, [string]$Attempt) {
    Assert-Version $Value
    Assert-ExpectedCommit $Commit
    if ($Id -cnotmatch '^[0-9]+$' -or $Attempt -cnotmatch '^[0-9]+$' -or [int64]$Id -lt 1 -or [int]$Attempt -lt 1) {
        throw 'GitHub run id and attempt must be positive integers'
    }

    if (-not $env:CARGO_TARGET_DIR) { throw 'CARGO_TARGET_DIR is not set' }
    $releaseDir = Join-Path $env:CARGO_TARGET_DIR 'x86_64-pc-windows-msvc\release'
    $artifactDir = Join-Path $CoreRoot 'pinned-panel-input'
    if (Test-Path -LiteralPath $artifactDir) {
        throw "Refusing to overwrite existing artifact directory: $artifactDir"
    }
    New-Item -ItemType Directory -Path $artifactDir -Force | Out-Null

    $names = @('sunshine-gui.exe', 'alkaidlab-plugin-stylus.dll')
    foreach ($name in $names) {
        $source = Join-Path $releaseDir $name
        if (-not (Test-Path -LiteralPath $source -PathType Leaf) -or (Get-Item -LiteralPath $source).Length -le 0) {
            throw "Missing or empty required release output: $source"
        }
        Copy-Item -LiteralPath $source -Destination $artifactDir
    }

    $loader = Join-Path $releaseDir 'WebView2Loader.dll'
    if (Test-Path -LiteralPath $loader) {
        if (-not (Test-Path -LiteralPath $loader -PathType Leaf) -or (Get-Item -LiteralPath $loader).Length -le 0) {
            throw "WebView2Loader.dll exists but is not a nonempty file: $loader"
        }
        Copy-Item -LiteralPath $loader -Destination $artifactDir
        $names += 'WebView2Loader.dll'
    }

    $exe = Join-Path $artifactDir 'sunshine-gui.exe'
    $versionInfo = [Diagnostics.FileVersionInfo]::GetVersionInfo($exe)
    foreach ($field in @('FileVersion', 'ProductVersion')) {
        if ($versionInfo.$field -cne $Value) {
            throw "sunshine-gui.exe $field is '$($versionInfo.$field)', expected '$Value'"
        }
    }

    $files = [ordered]@{}
    foreach ($name in $names) {
        $path = Join-Path $artifactDir $name
        $files[$name] = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    $metadata = [ordered]@{
        repository = 'LeiSureLyYrsc/foundation-panel-kanade'
        commit = $Commit
        version = $Value
        run_id = [int64]$Id
        run_attempt = [int]$Attempt
        files = $files
    }
    $json = ConvertTo-Json -InputObject $metadata -Depth 10
    [IO.File]::WriteAllText((Join-Path $artifactDir 'panel-source.json'), "$json`n", [Text.UTF8Encoding]::new($false))
    Write-Host "Prepared pinned Panel inputs for $Commit at $artifactDir"
}

switch ($Mode) {
    'ResolvePin' {
        $commit = Get-CommittedPanelCommit
        if (-not $env:GITHUB_OUTPUT) { throw 'GITHUB_OUTPUT is not set' }
        Add-Content -LiteralPath $env:GITHUB_OUTPUT -Value "commit=$commit" -Encoding utf8
        Write-Host "Committed Panel source: $Repository at $commit"
    }
    'ValidateVersion' {
        Assert-Version $Version
        Write-Host "Validated Panel version $Version"
    }
    'VerifyCheckout' {
        Assert-ExpectedCommit $ExpectedCommit
        Write-Host "Verified checked-out Panel HEAD at $ExpectedCommit"
    }
    'InjectVersion' {
        Assert-ExpectedCommit $ExpectedCommit
        Set-PanelVersion $Version
        Write-Host "Injected Panel GUI and Stylus version $Version"
    }
    'PackageArtifact' {
        Write-Artifact $Version $ExpectedCommit $RunId $RunAttempt
    }
}
