# Build the installer UI in a fresh CI checkout, using the Panel's own locked npm dependency.
param([Parameter(Mandatory)][string]$Output)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$relative = 'src_assets/common/sunshine-control-panel'
$panel = Join-Path $repo $relative
$Output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$expected = git -C $repo rev-parse "HEAD:$relative"
if ($LASTEXITCODE -ne 0) { throw 'Cannot resolve committed Panel gitlink' }
$actual = git -C $panel rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $actual -cne $expected) { throw 'Installer UI must be built from the committed Panel gitlink' }

Push-Location $panel
try {
    npm ci --no-audit --no-fund
    if ($LASTEXITCODE -ne 0) { throw 'Panel npm dependency install failed' }
    # vite.installer.config.js substitutes Placeholder.vue when its locked library lacks real installer pages.
    if (-not (Test-Path -LiteralPath 'node_modules/foundation-ui/src/vue/installer/MInstaller.vue' -PathType Leaf)) {
        throw 'The locked Panel dependency has no installer UI; refusing a placeholder'
    }
    npm run build:installer-pages
    if ($LASTEXITCODE -ne 0) { throw 'Installer pages build failed' }
    python (Join-Path $repo 'scripts/ci/prune-setup-ui.py') --dist (Join-Path $panel 'dist-installer')
    if ($LASTEXITCODE -ne 0) { throw "prune-setup-ui.py failed with exit code $LASTEXITCODE" }
    cargo build --release --locked --manifest-path installer-ui/Cargo.toml --target-dir installer-ui/target
    if ($LASTEXITCODE -ne 0) { throw 'Native installer UI build failed' }
    $built = Get-Item -LiteralPath 'installer-ui/target/release/foundation-setup-ui.exe'
    if (-not $built.Length) { throw 'Empty installer UI' }
    New-Item -ItemType Directory -Force -Path (Split-Path $Output -Parent) | Out-Null
    Copy-Item -LiteralPath $built.FullName -Destination $Output -Force
    python (Join-Path $repo 'tools/pe_symbols.py') $Output
    if ($LASTEXITCODE -ne 0) { throw "pe_symbols.py failed with exit code $LASTEXITCODE" }
} finally { Pop-Location }
Write-Output "Installer UI built from Panel $actual at $Output"
