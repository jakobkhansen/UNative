# The patches' desktop regression tests.
#
# Every tests/*.csproj under a core module (core/unity/patches/<module>/tests) or a
# game's patches (games/<name>/patches/tests) is built and run, then every
# tests/test_*.py there (python's unittest), then the Android half of the
# second screen (SecondaryDisplay's touch buffer) on the JVM. The C# tests run
# the real gesture recognizer, coordinate mapping and HUD routing against
# Unity's managed types; none of them needs a game depot or a running Unity
# player, only the player module (`make player`), an Android SDK, a JDK and
# Python.
#
# A game's tests are built against the player module for its Unity version
# when its depot is beside the repo and that module has been fetched (see
# common.ps1), else against -Player; the python tests get that directory as
# UNATIVE_PLAYER. Passing -Player uses it for every game.
#
# Usage:  pwsh tools/unity/patches/test.ps1 [-Game <id>]      (e.g. -Game silksong)
#
# -Game limits the game tests to that game's; the core tests always run.
[CmdletBinding()]
param(
    [string]$Player = "$env:USERPROFILE\.cache\unative\unity-player\android\Variations\il2cpp\Managed",
    # Unity 2022.3's player module, for the shell's second engine. Optional.
    [string]$Player2022 = "$env:USERPROFILE\.cache\unative\unity-player-2022.3.62f2\android\Variations\il2cpp\Managed",
    [string]$AndroidSdk = "$env:LOCALAPPDATA\Android\Sdk",
    [string]$Game
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
. (Join-Path $PSScriptRoot 'common.ps1')
$shell = Join-Path $repo 'tools\depot-to-apk\shell'
$unityJar = Join-Path (Split-Path -Parent $Player) 'Release\Classes\classes.jar'
$androidJar = Get-ChildItem (Join-Path $AndroidSdk 'platforms') -Recurse -Filter android.jar |
    Sort-Object FullName -Descending | Select-Object -First 1
if (-not $androidJar -or -not (Test-Path $unityJar)) {
    throw 'The tests need the Android SDK and Unity player module; see COPILOT.md.'
}

# Each root with the player its tests compile against.
$roots = @([pscustomobject]@{ Dir = (Join-Path $repo 'core\unity\patches'); Player = $Player })
$games = if ($Game) { @($Game) } else { Get-ChildItem (Join-Path $repo 'games') -Directory |
    Where-Object { Test-Path (Join-Path $_.FullName 'game.json') } | ForEach-Object Name }
foreach ($g in $games) {
    $gamePlayer = $Player
    if (-not $PSBoundParameters.ContainsKey('Player')) {
        $spec = Get-GameSpec $repo $g
        $data = Find-DepotData @(Get-DepotRoots $repo $spec) $spec
        $engine = Get-EngineVersion $spec (Get-DepotUnityVersion $data)
        if ($engine) {
            $specific = Resolve-PlayerManaged $engine
            if ($specific -match [regex]::Escape("unity-player-$engine")) { $gamePlayer = $specific }
        }
    }
    $roots += [pscustomobject]@{ Dir = (Join-Path $repo "games\$g\patches"); Player = $gamePlayer }
}
$roots = @($roots | Where-Object { Test-Path $_.Dir })
$projects = @($roots | ForEach-Object {
    $root = $_
    Get-ChildItem $root.Dir -Recurse -Filter *.csproj -File | Where-Object { $_.Directory.Name -eq 'tests' } |
        ForEach-Object { [pscustomobject]@{ File = $_; Player = $root.Player } }
})
$pythonTests = @($roots | ForEach-Object {
    $root = $_
    Get-ChildItem $root.Dir -Recurse -Directory -Filter tests |
        Where-Object { Get-ChildItem $_.FullName -Filter 'test_*.py' -File } |
        ForEach-Object { [pscustomobject]@{ Dir = $_; Player = $root.Player } }
})
$javaTests = @(Get-ChildItem (Join-Path $repo 'core\unity\patches') -Recurse -Filter *Test.java -File |
    Where-Object { $_.Directory.Name -eq 'tests' })

$work = [System.IO.Path]::GetFullPath((Join-Path ([System.IO.Path]::GetTempPath()) (
    'unative-patch-tests-' + [Guid]::NewGuid().ToString('N'))))
New-Item -ItemType Directory -Path $work | Out-Null
try {
    foreach ($test in $projects) {
        $project = $test.File
        $name = $project.BaseName
        Write-Host "[test] $($project.FullName.Substring($repo.Length + 1))"
        $managed = Join-Path $work "managed\$name"
        dotnet build $project.FullName -o $managed `
            "-p:Player=$($test.Player)" "-p:BaseIntermediateOutputPath=$work\obj\$name\" `
            --nologo -v quiet -nodeReuse:false -p:UseSharedCompilation=false
        if ($LASTEXITCODE -ne 0) { throw "$name compilation failed" }
        dotnet (Join-Path $managed "$name.dll")
        if ($LASTEXITCODE -ne 0) { throw "$name regression tests failed" }
    }

    foreach ($test in $pythonTests) {
        $dir = $test.Dir.FullName
        Write-Host "[test] $($dir.Substring($repo.Length + 1))\test_*.py"
        $env:UNATIVE_PLAYER = $test.Player
        $env:PYTHONDONTWRITEBYTECODE = '1'
        python -m unittest discover -s $dir -p 'test_*.py'
        if ($LASTEXITCODE -ne 0) { throw "$($dir.Substring($repo.Length + 1)) python tests failed" }
    }

    # The shell is compiled once, against Unity 6's classes.jar, and runs
    # every game with that game's own player classes. So it must also compile
    # against each other engine's jar that is present -- 2022.3's (Cult of the
    # Lamb) when its module has been fetched -- and the Unity 6 build of it,
    # the one that ships, is run against every one of them.
    $playerJars = @($unityJar)
    $unity2022Jar = Join-Path (Split-Path -Parent $Player2022) 'Release\Classes\classes.jar'
    if (Test-Path $unity2022Jar) { $playerJars += $unity2022Jar }
    $shellSources = (Get-ChildItem $shell -Filter *.java -File).FullName
    foreach ($test in $javaTests) {
        $shipped = $null
        for ($i = 0; $i -lt $playerJars.Count; $i++) {
            $javaOut = Join-Path $work "java$i"
            New-Item -ItemType Directory -Path $javaOut | Out-Null
            $cp = $playerJars[$i] + [System.IO.Path]::PathSeparator + $androidJar.FullName
            Write-Host "[test] compile $($test.FullName.Substring($repo.Length + 1)) and the shell against $($playerJars[$i])"
            javac --release 17 -nowarn -cp $cp -d $javaOut $shellSources $test.FullName
            if ($LASTEXITCODE -ne 0) { throw "$($test.BaseName) compilation failed against $($playerJars[$i])" }
            if ($i -eq 0) { $shipped = $javaOut }
        }
        foreach ($playerJar in $playerJars) {
            $cp = $playerJar + [System.IO.Path]::PathSeparator + $androidJar.FullName
            Write-Host "[test] run $($test.BaseName) with $playerJar"
            java -cp ($shipped + [System.IO.Path]::PathSeparator + $cp) "dev.unative.shell.$($test.BaseName)"
            if ($LASTEXITCODE -ne 0) { throw "$($test.BaseName) regression tests failed with $playerJar" }
        }
    }
}
finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
