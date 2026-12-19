# The patches' desktop regression tests.
#
# Every tests/*.csproj under a core module (core/patches/<module>/tests) or a
# game's patches (games/<name>/patches/tests) is built and run, then the
# Android half of the second screen (SecondaryDisplay's touch buffer) on the
# JVM. The C# tests run the real gesture recognizer, coordinate mapping and
# HUD routing against Unity's managed types; none of them needs a game depot or
# a running Unity player, only the player module (`make player`), an Android
# SDK and a JDK.
#
# Usage:  pwsh tools/patches/test.ps1 [-Game silksong]
#
# -Game limits the game tests to that game's; the core tests always run.
[CmdletBinding()]
param(
    [string]$Player = "$env:USERPROFILE\.cache\unitynative\unity-player\android\Variations\il2cpp\Managed",
    [string]$AndroidSdk = "$env:LOCALAPPDATA\Android\Sdk",
    [string]$Game
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$shell = Join-Path $repo 'tools\depot-to-apk\shell'
$unityJar = Join-Path (Split-Path -Parent $Player) 'Release\Classes\classes.jar'
$androidJar = Get-ChildItem (Join-Path $AndroidSdk 'platforms') -Recurse -Filter android.jar |
    Sort-Object FullName -Descending | Select-Object -First 1
if (-not $androidJar -or -not (Test-Path $unityJar)) {
    throw 'The tests need the Android SDK and Unity player module; see COPILOT.md.'
}

$roots = @(Join-Path $repo 'core\patches')
$roots += if ($Game) { Join-Path $repo "games\$Game\patches" } else { Get-ChildItem (Join-Path $repo 'games') -Directory | ForEach-Object { Join-Path $_.FullName 'patches' } }
$projects = @($roots | Where-Object { Test-Path $_ } |
    ForEach-Object { Get-ChildItem $_ -Recurse -Filter *.csproj -File } |
    Where-Object { $_.Directory.Name -eq 'tests' })
$javaTests = @(Get-ChildItem (Join-Path $repo 'core\patches') -Recurse -Filter *Test.java -File |
    Where-Object { $_.Directory.Name -eq 'tests' })

$work = [System.IO.Path]::GetFullPath((Join-Path ([System.IO.Path]::GetTempPath()) (
    'unitynative-patch-tests-' + [Guid]::NewGuid().ToString('N'))))
New-Item -ItemType Directory -Path $work | Out-Null
try {
    foreach ($project in $projects) {
        $name = $project.BaseName
        Write-Host "[test] $($project.FullName.Substring($repo.Length + 1))"
        $managed = Join-Path $work "managed\$name"
        dotnet build $project.FullName -o $managed `
            "-p:Player=$Player" "-p:BaseIntermediateOutputPath=$work\obj\$name\" `
            --nologo -v quiet -nodeReuse:false -p:UseSharedCompilation=false
        if ($LASTEXITCODE -ne 0) { throw "$name compilation failed" }
        dotnet (Join-Path $managed "$name.dll")
        if ($LASTEXITCODE -ne 0) { throw "$name regression tests failed" }
    }

    $javaOut = Join-Path $work 'java'
    New-Item -ItemType Directory -Path $javaOut | Out-Null
    $cp = $unityJar + [System.IO.Path]::PathSeparator + $androidJar.FullName
    foreach ($test in $javaTests) {
        Write-Host "[test] $($test.FullName.Substring($repo.Length + 1))"
        javac --release 17 -nowarn -cp $cp -d $javaOut `
            (Join-Path $shell 'PlayerActivity.java') (Join-Path $shell 'SecondaryDisplay.java') `
            (Join-Path $shell 'FrameDeadline.java') `
            $test.FullName
        if ($LASTEXITCODE -ne 0) { throw "$($test.BaseName) compilation failed" }
        java -cp ($javaOut + [System.IO.Path]::PathSeparator + $cp) "dev.unitynative.shell.$($test.BaseName)"
        if ($LASTEXITCODE -ne 0) { throw "$($test.BaseName) regression tests failed" }
    }
}
finally {
    Remove-Item -LiteralPath $work -Recurse -Force
}
