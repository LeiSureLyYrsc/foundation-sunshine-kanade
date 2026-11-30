[CmdletBinding()]
param(
    [ValidatePattern('^[0-9]+$')][string]$RunId,
    [Parameter(Mandatory)][string]$Destination
)

$ErrorActionPreference = 'Stop'
$repository = 'LeiSureLyYrsc/foundation-panel-kanade'
$branch = 'main'
$artifactName = 'sunshine-gui-windows-x64'
$panelPath = 'src_assets/common/sunshine-control-panel'
$expectedLockBlob = 'c0c50ba9a92a72e27e1383243d410e37de9f6fe5'
$expectedUiUrl = 'https://codeload.github.com/AlkaidLab/foundation-ui/tar.gz/9c8109897ec0137e5a1ce671f794c8913fb02f0e'

function Invoke-GhApi([string[]]$Arguments) {
    $response = & gh api @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw 'GitHub API request failed while verifying the paired Panel build'
    }
    return $response
}

function Get-GitBlobOid([byte[]]$Bytes) {
    # Hash the exact Git blob framing and bytes, not decoded/re-encoded JSON text.
    $header = [Text.Encoding]::ASCII.GetBytes("blob $($Bytes.Length)`0")
    $inputBytes = [byte[]]::new($header.Length + $Bytes.Length)
    [Array]::Copy($header, 0, $inputBytes, 0, $header.Length)
    [Array]::Copy($Bytes, 0, $inputBytes, $header.Length, $Bytes.Length)
    $sha1 = [Security.Cryptography.SHA1]::Create()
    try { return ([BitConverter]::ToString($sha1.ComputeHash($inputBytes))).Replace('-', '').ToLowerInvariant() }
    finally { $sha1.Dispose() }
}

function Test-PairedRun($Run) {
    $Run.conclusion -ceq 'success' -and $Run.status -ceq 'completed' -and
        $Run.repository.full_name -ceq $repository -and $Run.head_repository.full_name -ceq $repository -and
        $Run.head_branch -ceq $branch -and $Run.head_sha -ceq $expectedCommit -and
        $Run.path -ceq '.github/workflows/build.yml' -and $Run.event -ceq 'workflow_dispatch'
}

function Get-PairedArtifacts([string]$Id) {
    $json = Invoke-GhApi @("repos/$repository/actions/runs/$Id/artifacts?per_page=100")
    ($json -join "`n" | ConvertFrom-Json).artifacts |
        Where-Object { $_.name -ceq $artifactName -and -not $_.expired }
}

# The Panel commit is read only from the committed Core gitlink and matched against GitHub's
# exact commit API response. The lock blob is pinned independently below and checked against
# GitHub's commit tree, contents API, and raw-byte Git OID. The checkout's configured origin
# is not a substitute for the committed .gitmodules URL, and a branch name is never used as a
# source revision.
$configuredUrl = git config --blob HEAD:.gitmodules --get "submodule.$panelPath.url"
if ($LASTEXITCODE -ne 0 -or $configuredUrl -cne "https://github.com/$repository.git") {
    throw 'The committed Panel submodule URL does not match the authorized artifact source'
}
$gitlink = git ls-tree HEAD $panelPath
if ($LASTEXITCODE -ne 0 -or $gitlink -notmatch '^160000 commit ([0-9a-f]{40})\s') {
    throw 'Unable to resolve the committed Panel submodule'
}
$expectedCommit = $Matches[1]

$commitJson = Invoke-GhApi @("repos/$repository/git/commits/$expectedCommit")
$apiCommit = $commitJson -join "`n" | ConvertFrom-Json
if ($apiCommit.sha -cne $expectedCommit) {
    throw 'GitHub API did not return the exact committed Panel gitlink revision'
}

$treeJson = Invoke-GhApi @("repos/$repository/git/trees/$($apiCommit.tree.sha)?recursive=1")
$tree = $treeJson -join "`n" | ConvertFrom-Json
if ($tree.truncated) {
    throw 'GitHub truncated the Panel commit tree; refusing to infer the package-lock.json entry'
}
$lockTreeEntry = @($tree.tree | Where-Object { $_.path -ceq 'package-lock.json' -and $_.type -ceq 'blob' })
if ($lockTreeEntry.Count -ne 1 -or $lockTreeEntry[0].sha -cnotmatch '^[0-9a-f]{40}$') {
    throw 'Panel commit tree does not contain exactly one package-lock.json blob'
}
$apiLockBlob = $lockTreeEntry[0].sha
if ($apiLockBlob -cne $expectedLockBlob) {
    throw 'Panel package-lock.json tree blob changed; review and update the explicitly pinned lock blob before using paired builds'
}

# Contents API returns JSON base64 with a Git blob SHA. Decode its original bytes, recompute
# the Git object id, and also record SHA-256 over those exact bytes. Newlines/encoding are not
# normalized before hashing. The API content field is the authoritative lock source; no large
# Panel artifact is needed for this trust check.
$contentsJson = Invoke-GhApi @("repos/$repository/contents/package-lock.json?ref=$expectedCommit")
$contents = $contentsJson -join "`n" | ConvertFrom-Json
if ($contents.sha -cne $expectedLockBlob -or $contents.encoding -cne 'base64' -or -not $contents.content) {
    throw 'GitHub contents response does not identify the pinned package-lock.json blob'
}
$lockBytes = [Convert]::FromBase64String(($contents.content -replace '\s', ''))
$lockBlob = Get-GitBlobOid $lockBytes
if ($lockBlob -cne $expectedLockBlob) {
    throw 'Raw package-lock.json bytes failed the pinned Git blob integrity check'
}
$sha256 = [Security.Cryptography.SHA256]::Create()
try { $lockSha256 = ([BitConverter]::ToString($sha256.ComputeHash($lockBytes))).Replace('-', '').ToLowerInvariant() }
finally { $sha256.Dispose() }
$lockText = [Text.Encoding]::UTF8.GetString($lockBytes)
# Windows PowerShell's ConvertFrom-Json cannot parse this npm lockfile reliably because
# it has an empty root package key and repeated nested property names. Use its JSON serializer
# as a dictionary parser; PowerShell 7 can use ConvertFrom-Json -AsHashtable instead.
if ($PSVersionTable.PSVersion.Major -ge 7) {
    $lock = $lockText | ConvertFrom-Json -AsHashtable
} else {
    Add-Type -AssemblyName System.Web.Extensions
    $serializer = [System.Web.Script.Serialization.JavaScriptSerializer]::new()
    $serializer.MaxJsonLength = [int]::MaxValue
    $lock = $serializer.DeserializeObject($lockText)
}
$packages = $lock['packages']
$uiPackage = $packages['node_modules/foundation-ui']
if (-not $uiPackage -or
    $packages['']['dependencies']['foundation-ui'] -cne $expectedUiUrl -or
    $uiPackage['resolved'] -cne $expectedUiUrl) {
    throw 'The verified Panel lock blob does not pin foundation-ui to the exact authorized 9c810989 source URL'
}
$uiIntegrity = $uiPackage['integrity']
if ($uiIntegrity -and $uiIntegrity -cnotmatch '^sha512-[A-Za-z0-9+/]+={0,2}$') {
    throw 'The verified foundation-ui integrity value is not a SHA-512 SRI value'
}

if (-not $RunId) {
    $runsJson = Invoke-GhApi @("repos/$repository/actions/workflows/build.yml/runs?head_sha=$expectedCommit&status=success&per_page=100")
    foreach ($candidate in (($runsJson -join "`n" | ConvertFrom-Json).workflow_runs)) {
        if ((Test-PairedRun $candidate) -and @(Get-PairedArtifacts ([string]$candidate.id)).Count -eq 1) {
            $RunId = [string]$candidate.id
            break
        }
    }
    if (-not $RunId) {
        throw "No successful, unexpired GUI artifact for Panel $expectedCommit. Build that Panel commit before packaging this release."
    }
}

$runJson = Invoke-GhApi @("repos/$repository/actions/runs/$RunId")
$run = $runJson -join "`n" | ConvertFrom-Json
if (-not (Test-PairedRun $run)) {
    throw "Panel run must be a successful build.yml dispatch from $repository/$branch at $expectedCommit"
}
$artifacts = @(Get-PairedArtifacts $RunId)
if ($artifacts.Count -ne 1) { throw "Expected exactly one unexpired $artifactName artifact in run $RunId" }
$artifact = $artifacts[0]
if ([string]$artifact.workflow_run.id -cne $RunId -or $artifact.workflow_run.head_sha -cne $expectedCommit -or
    $artifact.workflow_run.repository_id -ne $run.repository.id -or
    $artifact.workflow_run.head_repository_id -ne $run.head_repository.id) {
    throw 'Panel artifact metadata does not agree with the verified run'
}

# Keep the executable and its native plugin on one build boundary. Never use individual
# files from another release to fill gaps in this bundle.
if (Test-Path -LiteralPath $Destination) {
    throw 'Choose a fresh destination for the paired GUI bundle'
}
$download = Join-Path ([IO.Path]::GetTempPath()) ('paired-gui-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $download | Out-Null
gh run download $RunId --repo $repository --name $artifactName --dir $download
if ($LASTEXITCODE -ne 0) { throw "Unable to download Panel artifact; diagnostic files: $download" }
$archive = Join-Path $download "$artifactName.zip"
Expand-Archive -LiteralPath $archive -DestinationPath $Destination
$fileHashes = [ordered]@{}
foreach ($name in @('sunshine-gui.exe', 'alkaidlab-plugin-stylus.dll')) {
    $file = Get-Item -LiteralPath (Join-Path $Destination $name)
    if ($file.PSIsContainer -or $file.Length -eq 0) { throw "Invalid required GUI file: $name" }
    $fileHashes[$name] = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
}
[ordered]@{
    repository = $repository
    run_id = $RunId
    run_attempt = $run.run_attempt
    commit = $expectedCommit
    artifact_id = $artifact.id
    bundle_sha256 = (Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash.ToLowerInvariant()
    files = $fileHashes
    package_lock_blob = $expectedLockBlob
    package_lock_sha256 = $lockSha256
    foundation_ui_url = $expectedUiUrl
    foundation_ui_integrity = $uiIntegrity
} |
    ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Destination 'paired-build.json') -Encoding utf8
Write-Output "Paired GUI bundle verified at $expectedCommit in $Destination"
