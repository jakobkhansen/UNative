# Shared by check.ps1 and test.ps1: what a game is, where its depot is on
# this PC, and which Unity player module matches it. Dot-source it.
#
# Games are on different Unity versions (Silksong 6000.0, Cult of the Lamb
# 2022.3), and patches must compile against the engine assemblies of the
# player the device builds the game with. The depot says which Unity made it
# (globalgamemanagers' header); game.json's unity.engineForGame can map that
# to the engine actually used. A player module fetched for that version lives
# at %USERPROFILE%\.cache\unitynative\unity-player-<version>\android; the one
# `make player` fetches, at unity-player\android, is the fallback.

$script:UnityNativeCache = Join-Path $env:USERPROFILE '.cache\unitynative'

function Get-GameSpec([string]$repo, [string]$game) {
    $gameJson = Join-Path $repo "games\$game\game.json"
    if (-not (Test-Path $gameJson)) { throw "No game '$game': $gameJson does not exist." }
    Get-Content $gameJson -Raw | ConvertFrom-Json
}

# The depot roots to look in, best first: -Depot / UNITYNATIVE_DEPOT, then a
# sibling of the repo. The sibling is <id>-install by convention, or what
# game.json's dev.depot names (read only by these scripts).
function Get-DepotRoots([string]$repo, $spec) {
    $roots = @()
    if ($env:UNITYNATIVE_DEPOT) { $roots += $env:UNITYNATIVE_DEPOT }
    $parent = Split-Path -Parent $repo
    if ($spec.dev -and $spec.dev.depot) { $roots += (Join-Path $parent $spec.dev.depot) }
    $roots += (Join-Path $parent "$($spec.id)-install")
    $roots | Select-Object -Unique
}

# The depot's data directory (the one holding Managed\Assembly-CSharp.dll and
# globalgamemanagers), or $null. dataDir is relative to the depot root and may
# contain '/' ("Cult Of The Lamb.app/Contents/Resources/Data"); a root that is
# a wrapper around the depot (<id>-install\<build id>\..., e.g. a DepotDownloader
# download) is searched.
function Find-DepotData([string[]]$roots, $spec) {
    $isData = { param($d) Test-Path (Join-Path $d 'Managed\Assembly-CSharp.dll') }
    $dataDir = if ($spec.dataDir) { $spec.dataDir -replace '/', '\' } else { $null }
    foreach ($root in $roots) {
        if (-not (Test-Path $root -PathType Container)) { continue }
        if (& $isData $root) { return (Resolve-Path $root).Path }
        $managedParent = Split-Path -Parent $root
        if ((Split-Path -Leaf $root) -eq 'Managed' -and (& $isData $managedParent)) { return $managedParent }
        if ($dataDir) {
            $direct = Join-Path $root $dataDir
            if (& $isData $direct) { return (Resolve-Path $direct).Path }
            foreach ($sub in Get-ChildItem $root -Directory -ErrorAction SilentlyContinue) {
                $nested = Join-Path $sub.FullName $dataDir
                if (& $isData $nested) { return (Resolve-Path $nested).Path }
            }
        }
        $managed = Get-ChildItem $root -Recurse -Directory -Filter 'Managed' -ErrorAction SilentlyContinue |
                   Where-Object { Test-Path (Join-Path $_.FullName 'Assembly-CSharp.dll') } |
                   Select-Object -First 1
        if ($managed) { return $managed.Parent.FullName }
    }
    $null
}

# The Unity version in a data directory's globalgamemanagers header, or $null.
function Get-DepotUnityVersion([string]$data) {
    if (-not $data) { return $null }
    $ggm = Join-Path $data 'globalgamemanagers'
    if (-not (Test-Path $ggm)) { return $null }
    $stream = [System.IO.File]::OpenRead($ggm)
    try {
        $bytes = New-Object byte[] 256
        $n = $stream.Read($bytes, 0, $bytes.Length)
    } finally { $stream.Dispose() }
    $m = [regex]::Match([System.Text.Encoding]::ASCII.GetString($bytes, 0, $n), '\d{4}\.\d+\.\d+[abfpx]\d+[\w.-]*')
    if ($m.Success) { $m.Value } else { $null }
}

# The engine the game is built with: its own Unity version, unless game.json
# maps it to another.
function Get-EngineVersion($spec, [string]$depotVersion) {
    if (-not $depotVersion) { return $null }
    $map = if ($spec.unity) { $spec.unity.engineForGame } else { $null }
    if ($map -and $map.PSObject.Properties[$depotVersion]) { return $map.$depotVersion }
    $depotVersion
}

# Unity's Android il2cpp player assemblies for that engine, or the default
# player module's when no version-specific one has been fetched.
function Resolve-PlayerManaged([string]$engineVersion) {
    $suffix = 'android\Variations\il2cpp\Managed'
    if ($engineVersion) {
        $specific = Join-Path $script:UnityNativeCache "unity-player-$engineVersion\$suffix"
        if (Test-Path (Join-Path $specific 'UnityEngine.CoreModule.dll')) { return $specific }
    }
    Join-Path $script:UnityNativeCache "unity-player\$suffix"
}
