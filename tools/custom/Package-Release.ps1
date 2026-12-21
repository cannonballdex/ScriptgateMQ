<#
.SYNOPSIS
    Make the Scriptgate MQ release zip from a clean build, with program files and default data only.

.DESCRIPTION
    Build first from a clean checkout in a neutral folder (default C:\src\ScriptgateMQ), never from a folder
    under your user profile: the build records its source folder inside the DLLs.

    What goes in the zip: the contents of build\bin\release, except debug and link files (*.pdb, *.exp, *.lib,
    *.ilk, *.iobj, *.ipdb), Logs\, crash dumps, and any random-named launcher copy. Only plugins listed in
    -Plugins, plus the built-in ones, are kept.
    Then every file in the zip is checked for the user-profile path, a names list and the server name. If anything
    matches, NO zip is made.

.PARAMETER Repo      The clean checkout that was built.     Default C:\src\ScriptgateMQ
.PARAMETER OutDir    Where to write the zip.                Default <Repo>\release
.PARAMETER Version   Release name used in the zip's file name, e.g. 2026.12.21.
.PARAMETER Extra     Extra plugin DLLs (not built-in) allowed in the zip. Default MQ2DanNet.
.PARAMETER Leave     Files at the top of the build to leave out. Default MeshUpdater.exe: a prebuilt tool from
                     another project with no source in this repo, so it can't be shipped under the GPL.
.PARAMETER NamesFile Optional text file, one name per line, to check the zip against (keep it outside any repo).
.PARAMETER Server    Server name to check for (case-insensitive). Optional.
.PARAMETER ServerAllow  Game-data phrases that start with the server name and are fine (e.g. a zone name).
                     Each must start with the -Server text.
.PARAMETER SkipRepos Plugin repos left out of the player's plugin list because the zip already has them.
                     Default MQ2Dan.
.PARAMETER RepoUrl   Public repository players download the source from.
.PARAMETER MirrorUrl Backup copies of the plugin repositories, used when an author's repository is gone.
                     {repo} is replaced with the repository name.
.PARAMETER ServerAllowIn  Files (paths inside the zip) where the server name is only game data, such as the
                     built-in server list in eqlib.dll or the zone list. Look at the matches before adding one.

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\custom\Package-Release.ps1 -Version 2026.12.21 -NamesFile C:\path\names.txt -Server <name>
#>
[CmdletBinding()]
param(
    [string]$Repo = 'C:\src\ScriptgateMQ',
    [string]$OutDir,
    [Parameter(Mandatory)][string]$Version,
    [string[]]$Extra = @('MQ2DanNet'),
    [string[]]$Leave = @('MeshUpdater.exe'),
    [string]$NamesFile,
    [string]$Server,
    [string[]]$ServerAllow,
    [string[]]$ServerAllowIn,
    [string[]]$SkipRepos = @('MQ2Dan'),
    [string]$RepoUrl = 'https://github.com/cannonballdex/ScriptgateMQ.git',
    [string]$MirrorUrl = 'https://github.com/cannonballdex/{repo}.git'
)

$ErrorActionPreference = 'Stop'
# "powershell -File" passes a comma list as one string; split it here so both ways of calling work.
$Extra         = @($Extra | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$ServerAllow   = @($ServerAllow | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$Leave         = @($Leave | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$ServerAllowIn = @($ServerAllowIn | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
$SkipRepos     = @($SkipRepos | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ })
function Say([string]$m, [string]$c = 'Gray') { Write-Host $m -ForegroundColor $c }
function Fail([string]$m) { Say ''; Say "STOPPED: $m" 'Yellow'; exit 1 }

$bin = Join-Path $Repo 'build\bin\release'
if (-not (Test-Path (Join-Path $bin 'MQ2Main.dll'))) { Fail "No build found in $bin. Build src\MacroQuest.sln (Release x64) first." }
if ($Repo -like "$env:USERPROFILE*") { Fail "$Repo is under your user profile; build from a neutral folder such as C:\src\ScriptgateMQ." }
if (-not $OutDir) { $OutDir = Join-Path $Repo 'release' }

# built-in plugins = the ones whose projects are in the MacroQuest source tree
$builtIn = @(Get-ChildItem (Join-Path $Repo 'src\plugins') -Recurse -Filter *.vcxproj | ForEach-Object { $_.BaseName })
$allowed = @($builtIn + $Extra | ForEach-Object { $_.ToLower() })

$skipExt  = '.pdb', '.exp', '.lib', '.ilk', '.iobj', '.ipdb', '.dmp', '.log'
$launcher = (Get-Item (Join-Path $bin 'MacroQuest.exe')).VersionInfo.ProductName
$files = @()
foreach ($f in Get-ChildItem $bin -Recurse -File -Force) {
    $rel = $f.FullName.Substring($bin.Length).TrimStart('\')
    $top = $rel.Split('\')[0]
    if ($f.Extension -in $skipExt) { continue }
    if ($rel -in $Leave) { Say "  left out: $rel" 'DarkGray'; continue }
    if ($top -in 'Logs', 'crashes', 'CrashDumps') { continue }
    if ($rel -notmatch '\\' -and $f.Extension -eq '.exe' -and $f.Name -ne 'MacroQuest.exe' -and $f.VersionInfo.ProductName -eq $launcher) { continue }
    if ($top -eq 'plugins' -and $f.Extension -eq '.dll' -and ($f.BaseName.ToLower() -notin $allowed)) { Say "  left out (not allowed): $rel" 'DarkGray'; continue }
    $files += [pscustomobject]@{ Rel = $rel; Full = $f.FullName; Size = $f.Length }
}
# ---- plugin installer: script, plugin list and the source commit it builds against ----------------
# The zip's binaries must come from a commit that is on GitHub, or players can't build matching plugins.
$commit = (& git -C $Repo rev-parse HEAD).Trim()
if (& git -C $Repo status --porcelain --untracked-files=no) { Fail "$Repo has uncommitted changes; the zip must match a commit on GitHub." }
& git -C $Repo fetch -q origin
if (-not (& git -C $Repo branch -r --contains $commit)) { Fail "Commit $commit is not on GitHub yet; push it first." }
$stage = Join-Path $OutDir 'stage'
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
$null = New-Item -ItemType Directory -Force (Join-Path $stage 'tools')
Set-Content -Path (Join-Path $stage 'scriptgate-version.txt') -Encoding ascii -Value @("version=$Version", "commit=$commit", "repo=$RepoUrl", "mirror=$MirrorUrl")
$pluginList = @(Get-Content (Join-Path $Repo 'tools\custom\plugin-commits.txt') |
    Where-Object { $n = ($_ -split '\s*\|\s*')[0].Trim(); $_ -match '^\s*#' -or $n -notin $SkipRepos })
Set-Content -Path (Join-Path $stage 'tools\plugin-commits.txt') -Value $pluginList -Encoding UTF8
foreach ($g in @(@{ Rel = 'scriptgate-version.txt'; Full = Join-Path $stage 'scriptgate-version.txt' },
                 @{ Rel = 'tools\plugin-commits.txt'; Full = Join-Path $stage 'tools\plugin-commits.txt' },
                 @{ Rel = 'tools\Install-Plugins.ps1'; Full = Join-Path $Repo 'tools\player\Install-Plugins.ps1' },
                 @{ Rel = 'Install-Plugins.cmd'; Full = Join-Path $Repo 'tools\player\Install-Plugins.cmd' })) {
    $files += [pscustomobject]@{ Rel = $g.Rel; Full = $g.Full; Size = (Get-Item $g.Full).Length }
}

Say ("{0} files, {1:N1} MB before compression" -f $files.Count, (($files | Measure-Object Size -Sum).Sum / 1MB)) 'Cyan'

# ---- privacy check on every file ---------------------------------------------------------------
$checks = @(@{ Label = 'your user-profile path'; Pattern = [regex]::Escape($env:USERPROFILE) },
            @{ Label = 'your user-profile folder name'; Pattern = '\b' + [regex]::Escape((Split-Path $env:USERPROFILE -Leaf)) + '\b' })
if ($Server) {
    # Game data can use the same word (a zone or spell named like the server); list those phrases in -ServerAllow.
    $allow = @($ServerAllow | Where-Object { $_ } | ForEach-Object { '(?!' + [regex]::Escape($_.Substring($Server.Length)) + ')' }) -join ''
    $checks += @{ Label = 'the server name'; Pattern = [regex]::Escape($Server) + $allow }
}
if ($NamesFile) {
    $names = @(Get-Content $NamesFile | ForEach-Object { $_.Trim() } | Where-Object { $_ })
    if ($names.Count) { $checks += @{ Label = 'a name from the names list'; Pattern = '\b(' + (($names | ForEach-Object { [regex]::Escape($_) }) -join '|') + ')\b'; CaseSensitive = $true } }
}
$latin1 = [Text.Encoding]::GetEncoding(28591)
$hits = @()
foreach ($f in $files) {
    $bytes = [IO.File]::ReadAllBytes($f.Full)
    $a = $latin1.GetString($bytes)                                      # ASCII / UTF-8 text
    $w = [Text.Encoding]::Unicode.GetString($bytes)                     # UTF-16 strings inside binaries
    foreach ($c in $checks) {
        if ($c.Label -eq 'the server name' -and $f.Rel -in $ServerAllowIn) { continue }
        $opt = if ($c.CaseSensitive) { 'None' } else { 'IgnoreCase' }
        if ([regex]::IsMatch($a, $c.Pattern, $opt) -or [regex]::IsMatch($w, $c.Pattern, $opt)) { $hits += "$($f.Rel): $($c.Label)" }
    }
}
if ($hits.Count) {
    Say ''; Say 'Personal information found; no zip was made:' 'Yellow'
    $hits | Select-Object -First 30 | ForEach-Object { Say "  $_" 'Yellow' }
    exit 2
}
Say 'Privacy check: clean.' 'Green'

# ---- zip ---------------------------------------------------------------------------------------
$null = New-Item -ItemType Directory -Force $OutDir
$zip = Join-Path $OutDir "ScriptgateMQ-$Version.zip"
if (Test-Path $zip) { Remove-Item $zip }
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$z = [IO.Compression.ZipFile]::Open($zip, 'Create')
try {
    foreach ($f in $files) { $null = [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($z, $f.Full, ($f.Rel -replace '\\', '/'), 'Optimal') }
} finally { $z.Dispose() }
$hash = (Get-FileHash $zip -Algorithm SHA256).Hash
Set-Content -Path "$zip.sha256" -Value "$hash  $(Split-Path $zip -Leaf)" -Encoding ascii
$list = Join-Path $OutDir "ScriptgateMQ-$Version-files.txt"
$files | Sort-Object Rel | ForEach-Object { '{0,12:N0}  {1}' -f $_.Size, $_.Rel } | Set-Content $list -Encoding utf8
Say ''; Say ("Made {0} ({1:N1} MB)" -f $zip, ((Get-Item $zip).Length / 1MB)) 'Green'
Say "SHA-256: $hash"
Say "File list: $list"
exit 0
