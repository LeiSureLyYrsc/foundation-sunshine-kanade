# Fetch the pinned binary inputs of the Windows installer into a fresh directory and verify each one:
#   gui      the Panel bundle (sunshine-gui.exe + its native plugin), a release asset of the Panel tag pinned in
#            installer-inputs.json; the pinned commit must be the committed Panel submodule, so the GUI and the setup UI
#            built from that submodule (build-setup-ui.ps1) are one Panel build boundary
# A changed hash fails the step: bump installer-inputs.json deliberately, never fetch "latest".
# The WebView2 bootstrapper is not an input: the installer worker downloads it from Microsoft when the Runtime is missing
# (tools/installer_webview2.h), so nothing of Microsoft's is pinned or shipped.
# usage: fetch-installer-inputs.ps1 -Destination <new dir>   -> <dir>/gui/

param([Parameter(Mandatory)][string]$Destination)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$pins = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'installer-inputs.json') | ConvertFrom-Json
$gui = $pins.gui
$panelPath = 'src_assets/common/sunshine-control-panel'
$repositoryRoot = Join-Path $PSScriptRoot '..'
if (Test-Path -LiteralPath $Destination) { throw 'Choose a fresh destination' }

# Validate the exact object used below to build the download URL and SHA check.
if ($gui.repository -isnot [string] -or $gui.tag -isnot [string] -or $gui.asset -isnot [string] -or
    $gui.commit -isnot [string] -or $gui.sha256 -isnot [string] -or
    $gui.repository -cnotmatch '\A[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+\z' -or
    $gui.asset -cne 'sunshine-gui-windows-x64.zip' -or $gui.tag -cnotmatch '\Av[0-9A-Za-z][0-9A-Za-z._+-]*\z' -or
    $gui.commit -cnotmatch '\A[0-9a-f]{40}\z' -or $gui.sha256 -cnotmatch '\A[0-9a-f]{64}\z') {
    throw 'Invalid Panel GUI pin: check repository, tag, asset, commit and sha256'
}
$url = git -C $repositoryRoot config --blob HEAD:.gitmodules --get "submodule.$panelPath.url"
if ($LASTEXITCODE -ne 0 -or $url -cne "https://github.com/$($gui.repository).git") {
    throw 'The committed Panel submodule URL does not match the authorized release source'
}
$entry = git -C $repositoryRoot ls-tree HEAD $panelPath
if ($LASTEXITCODE -ne 0 -or $entry -notmatch '^160000 commit ([0-9a-f]{40})\s') { throw 'Unable to resolve the committed Panel submodule' }
if ($Matches[1] -cne $gui.commit) {
    throw "Panel submodule is at $($Matches[1]) but scripts/installer-inputs.json pins the GUI of $($gui.commit) ($($gui.tag)); bump the pin together with the submodule"
}

function Get-Pinned([string]$Url, [string]$Path, [string]$Sha256) {
    Invoke-WebRequest -Uri $Url -OutFile $Path -MaximumRetryCount 4 -RetryIntervalSec 5
    $actual = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $Sha256) { throw "sha256 mismatch for ${Url}: expected $Sha256, got $actual" }
}

New-Item -ItemType Directory -Path $Destination | Out-Null

$guiZip = Join-Path $Destination $gui.asset
Get-Pinned "https://github.com/$($gui.repository)/releases/download/$($gui.tag)/$($gui.asset)" $guiZip $gui.sha256
Expand-Archive -LiteralPath $guiZip -DestinationPath (Join-Path $Destination 'gui')
Remove-Item -LiteralPath $guiZip
foreach ($name in @('sunshine-gui.exe', 'alkaidlab-plugin-stylus.dll')) {
    $file = Get-Item -LiteralPath (Join-Path $Destination "gui/$name")
    if ($file.Length -eq 0) { throw "Empty required GUI file: $name" }
}

Write-Output "GUI $($gui.tag) ($($gui.commit)) verified in $Destination"
