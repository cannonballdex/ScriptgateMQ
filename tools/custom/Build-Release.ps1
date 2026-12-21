<#
.SYNOPSIS
    Build Scriptgate MQ for a release, from a clean checkout in a neutral folder.

.DESCRIPTION
    Builds src\MacroQuest.sln and the extra plugins (default MQ2DanNet) in Release x64, then run
    Package-Release.ps1 to make the zip.

    Use a fresh clone outside your user profile (default C:\src\ScriptgateMQ): the build records source
    folders inside the DLLs. Libraries are cached in a separate folder (default C:\src\vcpkg-cache) so no
    prebuilt library from another checkout, with that checkout's path inside, ends up in the release.

    Extra plugins must already be cloned into <Repo>\plugins at the commits in plugin-commits.txt.

.PARAMETER Repo      Clean checkout to build.                Default C:\src\ScriptgateMQ
.PARAMETER Cache     Library cache for release builds.       Default C:\src\vcpkg-cache
.PARAMETER Plugins   Extra plugin projects, relative to <Repo>\plugins.
.PARAMETER Log       Build log.                              Default <Repo>\release\build.log

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\custom\Build-Release.ps1
#>
[CmdletBinding()]
param(
    [string]$Repo = 'C:\src\ScriptgateMQ',
    [string]$Cache = 'C:\src\vcpkg-cache',
    [string[]]$Plugins = @('MQ2Dan\MQ2DanNet\MQ2DanNet.vcxproj'),
    [string]$Log
)

$ErrorActionPreference = 'Stop'
function Say([string]$m, [string]$c = 'Gray') { Write-Host $m -ForegroundColor $c }

if ($Repo -like "$env:USERPROFILE*") { throw "$Repo is under your user profile; use a neutral folder such as C:\src\ScriptgateMQ." }
if (-not (Test-Path "$Repo\src\MacroQuest.sln")) { throw "No checkout at $Repo." }
$Plugins = @($Plugins | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
if (-not $Log) { $Log = Join-Path $Repo 'release\build.log' }
$null = New-Item -ItemType Directory -Force (Split-Path $Log), $Cache

$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1
if (-not $msbuild) { throw 'MSBuild not found; install Visual Studio with C++.' }
$toolset = (Select-String -Path "$Repo\src\main\MQ2Main.vcxproj", "$Repo\src\*.props" -Pattern '<PlatformToolset>(v\d+)' | Select-Object -First 1).Matches.Groups[1].Value

$env:VCPKG_BINARY_SOURCES = "clear;files,$Cache,readwrite"
"=== $(Get-Date)" | Set-Content $Log

# eqlib needs Detours but only MQ2Main lists it, and eqlib builds first: install MQ2Main's libraries before
# the build, or a fresh clone fails with "Cannot open include file: 'detours/detours.h'".
Say 'Installing libraries...' 'Cyan'
& powershell.exe -ExecutionPolicy Bypass -NoProfile -NonInteractive -File "$Repo\tools\build_scripts\vcpkg_mq.ps1" `
    -ProjectName MQ2Main -ProjectDirectory "$Repo\src\main" -MQRoot $Repo -Platform x64 -Toolchain $toolset *>> $Log
if ($LASTEXITCODE) { throw "Library install failed; see $Log" }

$msArgs = @('/m', '/p:Configuration=Release', '/p:Platform=x64', '/v:minimal', '/nologo')
foreach ($project in @("$Repo\src\MacroQuest.sln") + @($Plugins | ForEach-Object { Join-Path "$Repo\plugins" $_ })) {
    Say "Building $(Split-Path $project -Leaf)..." 'Cyan'
    & $msbuild $project @msArgs *>> $Log
    if ($LASTEXITCODE) { throw "Build failed for $project; see $Log" }
}
Say "Build finished: $Repo\build\bin\release" 'Green'
Say 'Next: tools\custom\Package-Release.ps1 -Version <yyyy.mm.dd>'
