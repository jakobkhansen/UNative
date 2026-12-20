# Compile a game's patch sources the way the DEVICE will.
#
# The on-device build compiles the core modules a game's game.json names
# (core/unity/patches/<module>/) together with the game's own patches
# (games/<game>/patches/) into one assembly, against the user's own depot,
# which is what lets that code call ToolItemManager or PlayerData as ordinary
# typed C# instead of by reflection. The catch is that a mistake in one of
# those calls is only discovered ~7 minutes later, on the phone, as a line in
# a log.
#
# This does the same compile locally in a few seconds. It is a CHECK, not a
# build: the assembly it produces is thrown away, because the device compiles
# the real one against the depot it already has.
#
# Usage:  pwsh tools/unity/patches/check.ps1 -Game <id> [-CoreOnly]     (e.g. -Game silksong)
#
# -CoreOnly compiles just the core modules the game names, against the engine
# plus UnityEngine.UI and Unity.InputSystem -- none of the game's assemblies.
# It is what proves the core has no coupling to any game: a core module that
# names a game type fails here even though it compiles in the full check.
#
# The engine assemblies are those of the Unity version the depot was made with
# (mapped through game.json's unity.engineForGame), from
# %USERPROFILE%\.cache\unative\unity-player-<version> when that has been
# fetched, else the default player module; see common.ps1.
#
# Run it BARE. Do not pipe its output -- not `| Select-Object -Last 5`, not
# `| Select-String error`. It hangs, with no output, looking exactly like a
# slow compile, and leaves a dotnet behind that the next run then waits on.
# The reason is the one described further down against the build call itself:
# MSBuild writes to the console handle while a PowerShell pipeline is
# buffering, and the two deadlock. It already prints only a few lines, so
# there is nothing worth filtering.
[CmdletBinding()]
param(
    # The game, as its directory under games/.
    [string]$Game,
    # Where the game's own assemblies live: its data directory, its Managed
    # directory, or the depot root around them. Any depot copy will do.
    [string]$Depot,
    # Unity's Android player assemblies. By default the player module for the
    # depot's Unity version (unity-player-<version>), else the one `make
    # player` fetches.
    [string]$Player,
    # Only the core modules, with no game assemblies referenced.
    [switch]$CoreOnly
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
. (Join-Path $PSScriptRoot 'common.ps1')
if (-not $Game) { Write-Error "Pass -Game: one of the folders under games/." }
$gameDir = Join-Path $repo "games\$Game"
$gameJson = Join-Path $gameDir 'game.json'
if (-not (Test-Path $gameJson)) {
    Write-Error "No game '$Game': $gameJson does not exist."
}
$spec = Get-GameSpec $repo $Game
$assembly = $spec.patches.assembly
$modules = @($spec.patches.core | Where-Object { $_ })

# The depot lives OUTSIDE the checkout -- it is gigabytes of somebody's game,
# and nothing in the repo should imply it belongs here. -Depot or
# UNATIVE_DEPOT wins; otherwise a sibling of the repo named <game id>-install
# (or game.json's dev.depot) is the convention, which is where `make dev` and
# DepotDownloader tend to leave it.
$roots = if ($Depot) { @($Depot) } else { @(Get-DepotRoots $repo $spec) }
$data = Find-DepotData $roots $spec
if (-not $data) {
    Write-Error @"
No depot found. Looked in:
$($roots | ForEach-Object { "  $_" } | Out-String)
Pass -Depot <path to the game's data or Managed directory>, or set
UNATIVE_DEPOT to the directory holding your depot.
"@
}
$Depot = Join-Path $data 'Managed'

if (-not $Player) {
    $unityVersion = Get-DepotUnityVersion $data
    $engine = Get-EngineVersion $spec $unityVersion
    $Player = Resolve-PlayerManaged $engine
    if ($engine -and $Player -notmatch [regex]::Escape("unity-player-$engine")) {
        Write-Host "[check] no unity-player-$engine module; using the default player module"
    }
}
if (-not (Test-Path (Join-Path $Player 'UnityEngine.CoreModule.dll'))) {
    Write-Error "No Android player assemblies at $Player. Run 'make player'."
}
Write-Host "[check] game:   $Game ($assembly; core: $($modules -join ', '))$(if ($CoreOnly) { ' -- core only' })"
Write-Host "[check] depot:  $Depot"
Write-Host "[check] player: $Player"

# What the device compiles: every .cs under each named core module, then every
# .cs under the game's patches -- except anything in a directory called
# tests, which holds desktop test harnesses rather than patches.
$parts = @()
foreach ($m in $modules) {
    $dir = Join-Path $repo "core\unity\patches\$m"
    if (-not (Test-Path $dir -PathType Container)) {
        Write-Error "$gameJson names core module '$m', but $dir does not exist."
    }
    $parts += $dir
}
if (-not $CoreOnly) { $parts += Join-Path $gameDir 'patches' }

function Get-PatchSources([string]$dir) {
    if (-not (Test-Path $dir)) { return @() }
    Get-ChildItem $dir -Recurse -Filter *.cs -File | Where-Object {
        $rel = $_.FullName.Substring($dir.Length).TrimStart('\', '/')
        -not ($rel -split '[\\/]' | Select-Object -SkipLast 1 | Where-Object { $_ -eq 'tests' })
    }
}

$files = @($parts | ForEach-Object { Get-PatchSources $_ })
$sources = $files | ForEach-Object { "    <Compile Include=`"$($_.FullName)`" />" }

$work = Join-Path $env:TEMP ("unative-patch-check-$Game" + $(if ($CoreOnly) { '-core' } else { '' }))
New-Item -ItemType Directory -Force -Path $work | Out-Null

# Engine assemblies from the Android player, game assemblies from the depot --
# the same split PackageCompiler.patchReferences uses on the device, where the
# player's copy of a name beats the depot's. Every engine module, rather than
# a hand-picked list, because that is what the device references too.
$engineDlls = Get-ChildItem $Player -Filter 'UnityEngine.*Module.dll' -File
$engineNames = @((Get-ChildItem $Player -Filter *.dll -File).Name)
$engineRefs = $engineDlls | ForEach-Object {
    "    <Reference Include=`"$($_.BaseName)`"><HintPath>$($_.FullName)</HintPath><Private>false</Private></Reference>"
}

# The depot's own assemblies, less the class library. Deliberately NOT the
# depot's netstandard.dll or mscorlib.dll: netstandard type-forwards to
# mscorlib, which the SDK does not supply, and the two together make
# System.Object resolve in a cycle -- ~2000 errors that all look like the class
# library is missing. On the device the class library comes from Unity's
# unityaot profile and the depot facade forwards into it; here the SDK's
# netstandard2.1 reference pack plays the same role, so the facade is
# redundant.
#
# With -CoreOnly, only the two Unity packages a core module may use.
$classLibrary = '^(mscorlib|netstandard|System(\..+)?|Mono\..+|Microsoft\..+|Accessibility)$'
$gameDlls = Get-ChildItem $Depot -Filter *.dll -File | Where-Object {
    $engineNames -notcontains $_.Name -and $_.BaseName -notmatch $classLibrary
}
if ($CoreOnly) {
    $gameDlls = $gameDlls | Where-Object { $_.BaseName -in @('UnityEngine.UI', 'Unity.InputSystem') }
}
$gameRefs = $gameDlls | ForEach-Object {
    "    <Reference Include=`"$($_.BaseName)`"><HintPath>$($_.FullName)</HintPath><Private>false</Private></Reference>"
}

@"
<Project Sdk="Microsoft.NET.Sdk">
  <PropertyGroup>
    <TargetFramework>netstandard2.1</TargetFramework>
    <LangVersion>9.0</LangVersion>
    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
    <EnableDefaultCompileItems>false</EnableDefaultCompileItems>
    <DefineConstants>UNITY_ANDROID;ENABLE_INPUT_SYSTEM</DefineConstants>
    <AssemblyName>$assembly</AssemblyName>
    <Nullable>disable</Nullable>
    <NoWarn>0169;0414;0649;0108;0114;0436</NoWarn>
    <DisableImplicitNamespaceImports>true</DisableImplicitNamespaceImports>
  </PropertyGroup>
  <ItemGroup>
$($sources -join "`n")
  </ItemGroup>
  <ItemGroup>
$($engineRefs -join "`n")
$($gameRefs -join "`n")
  </ItemGroup>
</Project>
"@ | Set-Content (Join-Path $work 'PatchCheck.csproj')

Write-Host "[check] compiling $($sources.Count) source(s) from $($parts.Count) part(s)..."

# dotnet's output goes to a FILE, not through the PowerShell pipeline.
#
# Piping it instead (`& dotnet ... 2>&1 | Select-String`) deadlocks
# intermittently: MSBuild writes to the console handle while the pipeline is
# buffering, and the whole thing stops with no output at all -- which looks
# exactly like a slow compile and wasted several minutes before it was
# understood.
#
# The other two flags are there for the same reason, and both are about
# processes that outlive the build:
#   -nodeReuse:false          MSBuild otherwise leaves workers alive holding a
#                             lock on the work directory, so the NEXT run hangs.
#   -p:UseSharedCompilation=false
#                             Roslyn otherwise starts a persistent compiler
#                             server (VBCSCompiler) and reuses it; when one is
#                             left in a bad state -- easy to do when a run is
#                             interrupted -- every later build waits on it
#                             forever. A throwaway compile gains nothing from
#                             either daemon.

$log = Join-Path $work 'build.log'
$proc = Start-Process dotnet `
    -ArgumentList 'build', (Join-Path $work 'PatchCheck.csproj'),
                  '-c', 'Release', '-o', (Join-Path $work 'bin'),
                  '--nologo', '-v', 'quiet', '-nodeReuse:false',
                  '-p:UseSharedCompilation=false' `
    -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err"

if (-not $proc.WaitForExit(180000)) {
    $proc.Kill()
    Write-Error "[check] dotnet build did not finish within 180s"
}

$out = @()
foreach ($f in @($log, "$log.err")) {
    if (Test-Path $f) { $out += Get-Content $f -ErrorAction SilentlyContinue }
}

# The compiler's own exit code decides, not a text search.
#
# This used to grep the log for 'error ', which PowerShell matches
# case-INSENSITIVELY and as a bare substring. On any machine with an
# authenticated NuGet feed configured, the restore prints lines like
# "warning : Error Message: IncorrectConfiguration" from the credential
# provider -- and a hundred of those turned a build that had reported
# "Build succeeded. 0 Error(s)" into "[check] FAILED (114 error(s))".
#
# The diagnostics are still printed, matched on MSBuild's actual format
# (`...: error CS1234: ...`), which needs an error CODE after the keyword and
# so cannot be satisfied by prose containing the word.
$diagnostics = $out | Select-String -Pattern ':\s+error\s+[A-Za-z]+[0-9]+' -CaseSensitive
if ($proc.ExitCode -ne 0) {
    if ($diagnostics) {
        $diagnostics | Select-Object -First 30 | ForEach-Object { Write-Host $_ -ForegroundColor Red }
    } else {
        # Failed without a recognisable diagnostic: show the tail, or the
        # failure is invisible.
        $out | Select-Object -Last 30 | ForEach-Object { Write-Host $_ -ForegroundColor Red }
    }
    Write-Host "[check] FAILED (dotnet build exit $($proc.ExitCode), $($diagnostics.Count) diagnostic(s))" -ForegroundColor Red
    exit 1
}
$against = if ($CoreOnly) { 'the engine alone (no game assemblies)' } else { 'the depot' }
Write-Host "[check] OK - $($sources.Count) sources compile against $against" -ForegroundColor Green

# The entry-point list is hand-written (a player does not scan for
# [RuntimeInitializeOnLoadMethod]), so an entry point that is added to a .cs
# file and not to entrypoints.json is silently never called. Printing the count
# beside a successful compile is a cheap reminder that the two are separate.
#
# The device concatenates each part's entrypoints.json in the same order as
# the sources: core modules as game.json lists them, then the game's. A row
# naming a class none of those sources declares would be a silent no-op on the
# device, so it fails the check instead.
$text = ($files | ForEach-Object { Get-Content $_.FullName -Raw }) -join "`n"
$counts = @()
$missing = @()
foreach ($dir in $parts) {
    $ep = Join-Path $dir 'entrypoints.json'
    if (-not (Test-Path $ep)) { continue }
    $rows = @((Get-Content $ep -Raw | ConvertFrom-Json).entryPoints)
    $label = if ($dir.StartsWith($gameDir)) { $Game } else { Split-Path -Leaf $dir }
    $counts += "$label $($rows.Count)"
    foreach ($r in $rows) {
        $declared = $text -match "(class|struct)\s+$([regex]::Escape($r.className))\b"
        if ($r.nameSpace) { $declared = $declared -and ($text -match "namespace\s+$([regex]::Escape($r.nameSpace))\b") }
        if (-not $declared) { $missing += "$($r.nameSpace).$($r.className).$($r.methodName)".TrimStart('.') }
    }
}
$total = ($counts | ForEach-Object { [int]($_ -split ' ')[-1] } | Measure-Object -Sum).Sum
Write-Host "[check] entry points: $total ($($counts -join ', '))"
if ($missing) {
    Write-Host "[check] FAILED - entry points name classes no source declares: $($missing -join ', ')" -ForegroundColor Red
    exit 1
}