<#
.SYNOPSIS
    Build the extra Scriptgate MQ plugins (Nav, EasyFind, MoveUtils and others) on this PC and install them.

.DESCRIPTION
    The release zip holds Scriptgate MQ and its built-in plugins. The other plugins come from their own
    authors' public repositories, so they are not in the zip: this script downloads their source and
    builds them here, against the exact Scriptgate MQ source your install was made from.

    Steps:
      1. Checks that Git and the Microsoft C++ Build Tools are installed, and offers to install them.
      2. Downloads the Scriptgate MQ source at the commit in scriptgate-version.txt.
      3. Downloads each plugin at the commit listed in tools\plugin-commits.txt.
      4. Builds MQ2Main and the plugins.
      5. Checks each plugin was built for the same EverQuest client as your install, then copies it into
         your plugins folder. Replaced files are backed up first.

    The first run takes a long time (often 30-60 minutes, longer if the Build Tools must be installed).
    Later runs reuse the downloads and are much faster. Run it again after each new Scriptgate MQ release.

    The launcher can stay open. Plugins loaded in EverQuest can't be replaced, so close EverQuest (or unload
    those plugins) before the install step; the script waits for that.

.PARAMETER InstallDir  Your Scriptgate MQ folder.        Default: the folder this script was unzipped into.
.PARAMETER WorkDir     Where source and builds are kept. Default: C:\ScriptgateMQ-Source
.PARAMETER Only        Build only these plugins (repo names from plugin-commits.txt, e.g. MQ2Nav,MQ2EasyFind),
                       without asking.
.PARAMETER All         Build every plugin on the list, without asking.
.PARAMETER Menu        Show the plugin list to choose from, even when a choice was saved.
.PARAMETER List        Show the plugins that can be built, then stop.
.PARAMETER Yes         Answer yes to the install questions (Git, Build Tools) and build the saved choice
                       (or the recommended plugins) without asking.

    Without -Only or -All, a numbered list lets you pick the plugins. Your choice is saved in
    config\scriptgate-plugin-choice.txt and used again next time.
.PARAMETER DryRun      Show what would happen. Downloads, builds and copies nothing.

.EXAMPLE
    Double-click Install-Plugins.cmd in your Scriptgate MQ folder.
.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\Install-Plugins.ps1 -Only MQ2Nav
#>
[CmdletBinding()]
param(
    [string]$InstallDir,
    [string]$WorkDir = 'C:\ScriptgateMQ-Source',
    [string[]]$Only,
    [switch]$List,
    [switch]$All,
    [switch]$Menu,
    [switch]$Yes,
    [switch]$DryRun,
    # Used by the launcher's plugin window:
    [switch]$ListJson,     # print the plugin list (with descriptions and the saved choice) as JSON, then stop
    [switch]$SaveChoice    # with -Only: remember that list as the saved choice
)

$ErrorActionPreference = 'Stop'
# "powershell -File" passes a comma list as one string; split it here so both ways of calling work.
if ($Only) { $Only = @($Only | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim() } | Where-Object { $_ }) }

if (-not $InstallDir) { $InstallDir = Split-Path -Parent $PSScriptRoot }
$InstallDir = $InstallDir.TrimEnd('\')
$WorkDir    = $WorkDir.TrimEnd('\')
$stamp      = Get-Date -Format 'yyyyMMdd-HHmmss'
$logFile    = Join-Path $WorkDir "install-plugins-$stamp.log"

function Say([string]$m, [string]$c = 'Gray') {
    Write-Host $m -ForegroundColor $c
    if (-not $DryRun -and (Test-Path $WorkDir)) { Add-Content -Path $logFile -Value $m -ErrorAction SilentlyContinue }
}
function Fail([string]$m) { Say ''; Say "STOPPED: $m" 'Red'; exit 1 }
# Reads a line from the console (or from piped input).
function Read-Line([string]$prompt) {
    Write-Host "$prompt`: " -NoNewline -ForegroundColor White
    $l = [Console]::In.ReadLine()
    if ($null -eq $l) { $l = '' }
    if ([Console]::IsInputRedirected) { Write-Host $l }
    return $l
}
function Ask([string]$q) {
    if ($Yes) { return $true }
    return ((Read-Line "$q (Y/N)") -match '^\s*y')
}

# Plugins checked the first time the list is shown.
$Recommended = @('MQ2Nav', 'MQ2EasyFind', 'MQ2MoveUtils', 'MQ2Cast', 'MQ2Exchange', 'MQ2Relocate', 'MQ2Rez',
                 'MQ2AdvPath', 'MQ2PortalSetter', 'MQ2LinkDB', 'MQ2Rewards')
$Descriptions = @{
    MQ2AASpend      = 'Spends AA points for you'
    MQ2AdvPath      = 'Follow players; record and play back paths'
    MQ2AutoAccept   = 'Accepts group and trade invites from listed characters'
    MQ2AutoClaim    = 'Claims free monthly rewards'
    MQ2AutoForage   = 'Forages and keeps or destroys items by list'
    MQ2AutoSize     = 'Changes how big characters look'
    MQ2Boxr         = 'One set of commands for class automation plugins'
    MQ2Cast         = 'Cast spells, items and abilities with retries'
    MQ2EasyFind     = 'Travel to zones and places: /travelto, /easyfind'
    MQ2Exchange     = 'Swap items in and out of equipment slots'
    MQ2GroupInfo    = 'Extra buttons and info in the group window'
    MQ2KissTemplate = 'Helpers for KissAssist macros'
    MQ2LinkDB       = 'Item link database: /link'
    MQ2Melee        = 'Melee automation'
    MQ2MoveUtils    = 'Movement: /stick, /moveto, /makecamp'
    MQ2Nav          = 'Navigation meshes: /nav (most scripts need this)'
    MQ2PortalSetter = 'Guild hall portal buttons'
    MQ2Relocate     = 'Gate, origin and translocation items: /relocate'
    MQ2Rewards      = 'Claim reward selections from scripts'
    MQ2Rez          = 'Accepts resurrections'
    MQ2Say          = 'Separate window for /say chat'
    MQ2SpawnMaster  = 'Alerts when chosen mobs spawn'
    MQ2SQLite       = 'SQLite databases for macros'
    MQ2Status       = 'Reports character status'
    MQ2Twist        = 'Bard song twisting'
    MQ2XAssist      = 'Extended target and assist info for scripts'
}

# Numbered list: type numbers to check or uncheck, Enter to go on. Returns the checked names.
function Show-PluginMenu($list, [string[]]$checked) {
    $sel = @{}; foreach ($n in $checked) { $sel[$n] = $true }
    while ($true) {
        Write-Host ''
        Write-Host 'Choose the plugins to build ([x] = will be built):' -ForegroundColor Cyan
        for ($i = 0; $i -lt $list.Count; $i++) {
            $n = $list[$i].Name
            $mark = if ($sel[$n]) { '[x]' } else { '[ ]' }
            $inst = if (Test-Path (Join-Path $InstallDir "plugins\$n.dll")) { ' (installed)' } else { '' }
            Write-Host ("  {0} {1,2}  {2,-16} {3}{4}" -f $mark, ($i + 1), $n, $Descriptions[$n], $inst) -ForegroundColor $(if ($sel[$n]) { 'Green' } else { 'Gray' })
        }
        Write-Host ''
        Write-Host '  Numbers check or uncheck plugins (e.g. 3,7 or 1-5). A = all, N = none, R = recommended.'
        $a = (Read-Line '  Press Enter when done').Trim()
        if (-not $a) {
            $picked = @($list | Where-Object { $sel[$_.Name] } | ForEach-Object Name)
            if ($picked) { return $picked }
            Write-Host '  Nothing is checked.' -ForegroundColor Yellow; continue
        }
        switch -regex ($a) {
            '^[aA]$' { foreach ($p in $list) { $sel[$p.Name] = $true }; continue }
            '^[nN]$' { $sel = @{}; continue }
            '^[rR]$' { $sel = @{}; foreach ($n in $Recommended) { $sel[$n] = $true }; continue }
            default {
                foreach ($part in ($a -split '[,\s]+' | Where-Object { $_ })) {
                    $from = $null; $to = $null
                    if ($part -match '^(\d+)-(\d+)$') { $from = [int]$Matches[1]; $to = [int]$Matches[2] }
                    elseif ($part -match '^\d+$') { $from = $to = [int]$part }
                    if (-not $from -or $from -gt $to -or $to -gt $list.Count) { Write-Host "  Skipped '$part' (use numbers 1-$($list.Count))" -ForegroundColor Yellow; continue }
                    foreach ($k in $from..$to) { $n = $list[$k - 1].Name; $sel[$n] = -not $sel[$n] }
                }
            }
        }
    }
}

# Runs git, never throws; returns @{ Ok; Out }.
function Invoke-Git([string[]]$gitArgs, [string]$dir) {
    $prev = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
        if ($dir) { $out = & git -C $dir @gitArgs 2>&1 | ForEach-Object { "$_" } }
        else      { $out = & git @gitArgs 2>&1 | ForEach-Object { "$_" } }
        $ok = ($LASTEXITCODE -eq 0)
    } finally { $ErrorActionPreference = $prev }
    if (Test-Path $WorkDir) { Add-Content -Path $logFile -Value ("git $($gitArgs -join ' ')`n" + ($out -join "`n")) -ErrorAction SilentlyContinue }
    return @{ Ok = $ok; Out = ($out -join "`n") }
}

# Downloads are anonymous: a missing repository must fail, not pop up a GitHub sign-in window.
$env:GIT_TERMINAL_PROMPT = '0'
$env:GCM_INTERACTIVE = 'never'

function Test-FileHasText([string]$path, [string]$text) {
    return [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($path)).Contains($text)
}

function Update-PathFromRegistry {
    $env:Path = [Environment]::GetEnvironmentVariable('Path', 'Machine') + ';' + [Environment]::GetEnvironmentVariable('Path', 'User')
}

function Find-MSBuild {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path $vswhere)) { return $null }
    # The projects use the VS 2022 compiler (v143). Newer Visual Studio versions don't include it unless
    # added, so pick an install that has it.
    foreach ($vs in @(& $vswhere -products * -sort -property installationPath 2>$null)) {
        if (-not (Test-Path "$vs\MSBuild\Microsoft\VC\*\Platforms\x64\PlatformToolsets\v143")) { continue }
        $p = Join-Path $vs 'MSBuild\Current\Bin\MSBuild.exe'
        if (Test-Path $p) { return $p }
    }
    return $null
}

# ---- what this install is ------------------------------------------------------------------------
$versionFile = Join-Path $InstallDir 'scriptgate-version.txt'
$commitsFile = Join-Path $PSScriptRoot 'plugin-commits.txt'
if (-not (Test-Path $versionFile)) { Fail "Missing $versionFile. Run this from the tools folder of a Scriptgate MQ release." }
if (-not (Test-Path $commitsFile)) { Fail "Missing $commitsFile." }

$info = @{}
foreach ($l in Get-Content $versionFile) { if ($l -match '^\s*(\w+)\s*=\s*(.+?)\s*$') { $info[$Matches[1]] = $Matches[2] } }
foreach ($k in 'version', 'commit', 'repo') { if (-not $info[$k]) { Fail "$versionFile has no '$k=' line." } }

$plugins = @()
foreach ($l in Get-Content $commitsFile) {
    if ($l -match '^\s*#' -or -not $l.Trim()) { continue }
    $p = $l -split '\s*\|\s*'
    if ($p.Count -ge 3) { $plugins += [pscustomobject]@{ Name = $p[0].Trim(); Commit = $p[1].Trim(); Url = $p[2].Trim() } }
}
if ($List) {
    Write-Host "Plugins this script can build for Scriptgate MQ $($info.version):" -ForegroundColor Cyan
    $plugins | ForEach-Object { Write-Host ("  {0,-18} {1}" -f $_.Name, $_.Url) }
    exit 0
}
$choiceFile = Join-Path $InstallDir 'config\scriptgate-plugin-choice.txt'
function Save-Choice($names) {
    $null = New-Item -ItemType Directory -Force (Split-Path $choiceFile)
    Set-Content -Path $choiceFile -Encoding UTF8 -Value (@('# Plugins Install-Plugins builds. Run it and choose C to change, or edit this list.') + $names)
}
if ($ListJson) {
    $saved = @()
    if (Test-Path $choiceFile) { $saved = @(Get-Content $choiceFile | ForEach-Object { $_.Trim() } | Where-Object { $_ -and $_ -notmatch '^#' -and $_ -in $plugins.Name }) }
    $doc = [ordered]@{
        version = $info.version
        saved   = [bool]$saved
        plugins = @($plugins | ForEach-Object {
            [ordered]@{
                name        = $_.Name
                description = [string]$Descriptions[$_.Name]
                recommended = ($_.Name -in $Recommended)
                installed   = (Test-Path (Join-Path $InstallDir "plugins\$($_.Name).dll"))
                selected    = $(if ($saved) { $_.Name -in $saved } else { $_.Name -in $Recommended })
            } })
    }
    [Console]::Out.WriteLine(($doc | ConvertTo-Json -Depth 4 -Compress))
    exit 0
}
if ($Only) {
    $unknown = @($Only | Where-Object { $o = $_; -not ($plugins | Where-Object { $_.Name -like $o }) })
    if ($unknown) { Fail ("Not in the plugin list: " + ($unknown -join ', ') + ". Use -List to see the names.") }
    $plugins = @($plugins | Where-Object { $n = $_.Name; $Only | Where-Object { $n -like $_ } })
    if ($SaveChoice -and $plugins -and -not $DryRun) { Save-Choice $plugins.Name }
} elseif (-not $All) {
    $catalog = $plugins
    $saved = @()
    if (Test-Path $choiceFile) { $saved = @(Get-Content $choiceFile | ForEach-Object { $_.Trim() } | Where-Object { $_ -and $_ -notmatch '^#' -and $_ -in $catalog.Name }) }
    $pick = if ($saved) { $saved } else { @($Recommended | Where-Object { $_ -in $catalog.Name }) }
    if ($Yes -or [Console]::IsInputRedirected -and -not $Menu) {
        # no one to ask: use the saved choice, or the recommended set
    } elseif ($saved -and -not $Menu) {
        Write-Host ''; Write-Host "Last time you built: $($saved -join ', ')" -ForegroundColor Cyan
        $a = Read-Line 'Press Enter to build the same plugins, or C to change the list'
        if ($a -match '^\s*c') { $pick = Show-PluginMenu $catalog $pick }
    } else {
        $pick = Show-PluginMenu $catalog $pick
    }
    $plugins = @($catalog | Where-Object { $_.Name -in $pick })
    if ($plugins -and -not $DryRun) { Save-Choice $plugins.Name }
}
if (-not $plugins) { Fail 'No plugins to build.' }

$mainDll = Join-Path $InstallDir 'MQ2Main.dll'
if (-not (Test-Path $mainDll)) { Fail "No MQ2Main.dll in $InstallDir. Is this your Scriptgate MQ folder?" }
if ($WorkDir -like "$InstallDir\*" -or $InstallDir -like "$WorkDir\*" -or $WorkDir -eq $InstallDir) { Fail 'WorkDir and InstallDir must be separate folders.' }

Write-Host "Scriptgate MQ plugin installer" -ForegroundColor Cyan
Write-Host "  install : $InstallDir   (version $($info.version))"
Write-Host "  source  : $WorkDir"
Write-Host "  plugins : $(($plugins | ForEach-Object Name) -join ', ')"

# Windows will not let a plugin that is loaded in game be replaced. Only the plugins being built matter;
# the launcher itself can stay open.
function Get-LockedPlugins {
    $locked = @()
    foreach ($p in $plugins) {
        $dll = Join-Path $InstallDir "plugins\$($p.Name).dll"
        if (-not (Test-Path $dll)) { continue }
        try { $s = [IO.File]::Open($dll, 'Open', 'ReadWrite', 'None'); $s.Close() } catch { $locked += $p.Name }
    }
    return $locked
}
if (-not $DryRun) {
    while ($locked = @(Get-LockedPlugins)) {
        Write-Host ''
        Write-Host ("These plugins are loaded in EverQuest: " + ($locked -join ', ')) -ForegroundColor Yellow
        if ($Yes -or [Console]::IsInputRedirected) {
            Write-Host ("LOCKED-PLUGINS: " + ($locked -join ','))   # read by the launcher's plugin window
            Write-Host 'Close EverQuest (or unload these plugins in game), then run this again.' -ForegroundColor Yellow
            exit 5
        }
        $a = Read-Line 'Close EverQuest (or unload them in game), then press Enter to check again, or Q to quit'
        if ($a -match '^\s*q') { exit 1 }
    }
}

# ---- 1. tools ----------------------------------------------------------------------------------
Write-Host ''; Write-Host 'Checking tools...' -ForegroundColor Cyan
$haveWinget = [bool](Get-Command winget -ErrorAction SilentlyContinue)

# With no one at the keyboard (the launcher's plugin window), report what is missing instead of asking;
# the window asks the player and runs this again with -Yes.
if ([Console]::IsInputRedirected -and -not $Yes -and -not $DryRun) {
    $missing = @()
    if (-not (Get-Command git -ErrorAction SilentlyContinue)) { $missing += 'Git' }
    if (-not (Find-MSBuild)) { $missing += 'BuildTools' }
    if ($missing) {
        Write-Host ("MISSING-TOOLS: " + ($missing -join ',') + "; winget=" + $(if ($haveWinget) { 'yes' } else { 'no' }))
        exit 4
    }
}

if (-not (Get-Command git -ErrorAction SilentlyContinue)) {
    Write-Host '  Git is not installed. It is used to download the source code.' -ForegroundColor Yellow
    if ($DryRun) { Write-Host '  (dry run: would offer to install Git)' -ForegroundColor DarkYellow }
    elseif (-not $haveWinget) { Fail 'Install Git from https://git-scm.com/download/win, then run this again.' }
    elseif (Ask '  Install Git now with winget? This accepts the Git license (GPL v2).') {
        & winget install --id Git.Git -e --source winget --accept-package-agreements --accept-source-agreements
        Update-PathFromRegistry
        if (-not (Get-Command git -ErrorAction SilentlyContinue)) { Fail 'Git still not found. Close this window, open a new one and run this again.' }
    } else { Fail 'Git is needed. Install it from https://git-scm.com/download/win, then run this again.' }
}
if (Get-Command git -ErrorAction SilentlyContinue) { Write-Host '  Git: found' -ForegroundColor Green }

$msbuild = Find-MSBuild
if (-not $msbuild) {
    Write-Host '  The Microsoft C++ Build Tools for Visual Studio 2022 are not installed. They compile the plugins (free, about 6 GB).' -ForegroundColor Yellow
    if ($DryRun) { Write-Host '  (dry run: would offer to install the Build Tools)' -ForegroundColor DarkYellow }
    elseif (-not $haveWinget) { Fail 'Install "Build Tools for Visual Studio 2022" with "Desktop development with C++" from https://visualstudio.microsoft.com/downloads/, then run this again.' }
    elseif (Ask '  Install the Build Tools now with winget? This accepts the Visual Studio Build Tools license. It can take 20 minutes or more.') {
        & winget install --id Microsoft.VisualStudio.2022.BuildTools -e --source winget --accept-package-agreements --accept-source-agreements `
            --override '--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended'
        $msbuild = Find-MSBuild
        if (-not $msbuild) { Fail 'Build Tools still not found. If the installer asked to restart Windows, restart and run this again.' }
    } else { Fail 'The Build Tools are needed to compile the plugins.' }
}
if ($msbuild) { Write-Host "  Build Tools: $msbuild" -ForegroundColor Green }

if ($DryRun) {
    Write-Host ''
    Write-Host "Would download Scriptgate MQ source $($info.commit) from $($info.repo) into $WorkDir"
    $plugins | ForEach-Object { Write-Host ("Would download {0} at {1} from {2}" -f $_.Name, $_.Commit.Substring(0, 8), $_.Url) }
    Write-Host "Would build and copy into $InstallDir\plugins"
    Write-Host ''; Write-Host 'Dry run: nothing downloaded, built or copied.' -ForegroundColor Green
    exit 0
}

# ---- 2. Scriptgate MQ source ---------------------------------------------------------------------
$null = New-Item -ItemType Directory -Force $WorkDir
Say "=== Install-Plugins $(Get-Date)  install=$InstallDir  version=$($info.version)" 'DarkGray'
Say ''; Say "Downloading Scriptgate MQ source ($($info.version))..." 'Cyan'
$src = Join-Path $WorkDir 'ScriptgateMQ'
if (Test-Path (Join-Path $src '.git')) {
    $f = Invoke-Git @('fetch', '--tags', 'origin') $src
    if (-not $f.Ok) { Fail "Could not update the source: $($f.Out)" }
} else {
    if ((Test-Path $src) -and (Get-ChildItem $src -Force | Select-Object -First 1)) { Fail "$src exists and is not a Scriptgate MQ download. Move it away or pick another -WorkDir." }
    $c = Invoke-Git @('clone', '--no-checkout', $info.repo, $src)
    if (-not $c.Ok) { Fail "Could not download $($info.repo): $($c.Out)" }
}
$co = Invoke-Git @('checkout', '--force', '--detach', $info.commit) $src
if (-not $co.Ok) { Fail "Could not find source commit $($info.commit). $($co.Out)" }
# The Lua tests and luarocks are only used by the Lua plugin, which comes prebuilt in the zip.
$null = Invoke-Git @('config', 'submodule.data/lua/IntegrationTests.update', 'none') $src
$null = Invoke-Git @('config', 'submodule.contrib/luarocks.update', 'none') $src
Say '  Downloading submodules (eqlib, vcpkg)...'
$sm = Invoke-Git @('submodule', 'update', '--init', '--recursive', '--force') $src
if (-not $sm.Ok) { Fail "Could not download submodules: $($sm.Out)" }
Say "  source at $((Invoke-Git @('rev-parse', '--short', 'HEAD') $src).Out.Trim())" 'Green'

# The source must be for the same client as the installed MQ2Main.dll, or the plugins will not load.
$header = Join-Path $src 'src\eqlib\include\eqlib\offsets\eqgame.h'
$h = Get-Content $header -Raw
$d = [regex]::Match($h, '#define\s+__ExpectedVersionDate\s+"([^"]+)"')
$t = [regex]::Match($h, '#define\s+__ExpectedVersionTime\s+"([^"]+)"')
if (-not ($d.Success -and $t.Success)) { Fail "Could not read the client version from $header" }
$expected = "$($d.Groups[1].Value) $($t.Groups[1].Value)"
if (-not (Test-FileHasText $mainDll $expected)) {
    Fail "The source is for client '$expected', but your MQ2Main.dll is not. Download the latest Scriptgate MQ release and run this from it."
}
Say "  client  : $expected (matches your install)" 'Green'

# ---- 3. plugin source --------------------------------------------------------------------------
$plugRoot = Join-Path $src 'plugins'
$ready = @()
Say ''; Say 'Downloading plugins...' 'Cyan'
foreach ($p in $plugins) {
    $dir = Join-Path $plugRoot $p.Name
    if (-not (Test-Path (Join-Path $dir '.git'))) {
        if ((Test-Path $dir) -and (Get-ChildItem $dir -Force | Select-Object -First 1)) { Say "  $($p.Name): folder exists and is not a download, skipped" 'Yellow'; continue }
        $null = New-Item -ItemType Directory -Force $dir
        $null = Invoke-Git @('init', '-q') $dir
    }
    # From the author's repository first; if it is gone or private, from the Scriptgate MQ backup copy.
    $from = $p.Url
    $f = Invoke-Git @('fetch', '--depth', '1', $from, $p.Commit) $dir
    if (-not $f.Ok -and $info.mirror) {
        $from = $info.mirror -replace '\{repo\}', (($p.Url -replace '\.git$', '') -split '/')[-1]
        $f = Invoke-Git @('fetch', '--depth', '1', $from, $p.Commit) $dir
        if ($f.Ok) { Say "  $($p.Name): the author's repository was not available, using the backup copy" 'Yellow' }
    }
    if (-not $f.Ok) { Say "  $($p.Name): download failed, skipped ($(($f.Out -split "`n")[-1]))" 'Red'; continue }
    $co = Invoke-Git @('checkout', '--force', '--detach', 'FETCH_HEAD') $dir
    if (-not $co.Ok) { Say "  $($p.Name): checkout failed, skipped" 'Red'; continue }
    $null = Invoke-Git @('clean', '-fdq') $dir
    $null = Invoke-Git @('submodule', 'update', '--init', '--recursive', '--force') $dir
    Say ("  {0,-18} {1}" -f $p.Name, $p.Commit.Substring(0, 8)) 'Green'
    $ready += $p
}
if (-not $ready) { Fail 'No plugin could be downloaded.' }

# ---- 4. build ----------------------------------------------------------------------------------
$msArgs  = @('/m', '/p:Configuration=Release', '/p:Platform=x64', '/v:minimal', '/nologo')
$toolset = (Select-String -Path (Join-Path $src 'src\main\MQ2Main.vcxproj') -Pattern '<PlatformToolset>(v\d+)' | Select-Object -First 1).Matches.Groups[1].Value
$env:VCPKG_DISABLE_METRICS = '1'
# Runs a program, logs its output and returns its error lines. Tools print warnings on stderr, which
# must not stop this script.
function Invoke-Logged([string]$exe, [string[]]$exeArgs) {
    $prev = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
        $out  = @(& $exe @exeArgs 2>&1 | ForEach-Object { "$_" })
        $code = $LASTEXITCODE
    } finally { $ErrorActionPreference = $prev }
    try { [IO.File]::AppendAllLines($logFile, [string[]]$out) } catch { }
    $errs = $out | Where-Object { $_ -match ': (fatal )?error ' } | Select-Object -First 5
    $errs | ForEach-Object { Say "    $_" 'Red' }
    return ($code -eq 0)
}
function Invoke-Build([string]$project) { return (Invoke-Logged $msbuild (@($project) + $msArgs)) }

Say ''; Say 'Building MQ2Main (the first time this also builds its libraries and takes the longest)...' 'Cyan'
# eqlib needs Detours, which only MQ2Main's library list names; install that list first.
$ok = Invoke-Logged 'powershell.exe' @('-ExecutionPolicy', 'Bypass', '-NoProfile', '-NonInteractive', '-File',
    (Join-Path $src 'tools\build_scripts\vcpkg_mq.ps1'), '-ProjectName', 'MQ2Main', '-ProjectDirectory', (Join-Path $src 'src\main'),
    '-MQRoot', $src, '-Platform', 'x64', '-Toolchain', $toolset)
if (-not $ok) { Fail "Installing libraries failed. Details: $logFile" }
if (-not (Invoke-Build (Join-Path $src 'src\main\MQ2Main.vcxproj'))) { Fail "MQ2Main failed to build. Details: $logFile" }
# Every plugin also links pluginapi.lib.
if (-not (Invoke-Build (Join-Path $src 'src\plugins\pluginapi\pluginapi.vcxproj'))) { Fail "pluginapi failed to build. Details: $logFile" }

$outPlugins = Join-Path $src 'build\bin\release\plugins'
$built = @(); $failed = @()
foreach ($p in $ready) {
    $projects = @(Get-ChildItem (Join-Path $plugRoot $p.Name) -Recurse -Filter *.vcxproj |
        Where-Object { (Get-Content $_.FullName -Raw) -match 'src\\Plugin\.props' })
    if (-not $projects) { Say "  $($p.Name): no plugin project found, skipped" 'Yellow'; continue }
    foreach ($proj in $projects) {
        Say "Building $($proj.BaseName)..." 'Cyan'
        if (-not (Invoke-Build $proj.FullName)) { $failed += $proj.BaseName; Say "  $($proj.BaseName) failed to build, continuing" 'Red'; continue }
        $dll = Join-Path $outPlugins "$($proj.BaseName).dll"
        if (-not (Test-Path $dll)) { $failed += $proj.BaseName; Say "  no $($proj.BaseName).dll was made" 'Red'; continue }
        if (-not (Test-FileHasText $dll $expected)) { $failed += $proj.BaseName; Say "  $($proj.BaseName).dll is for a different client, not installed" 'Red'; continue }
        $built += [pscustomobject]@{ Repo = $p; Name = $proj.BaseName; Dll = $dll; ProjectDir = $proj.DirectoryName }
    }
}

# ---- 5. install --------------------------------------------------------------------------------
$installed = @()
if ($built) {
    $backup = Join-Path $InstallDir "backup\plugins-$stamp"
    Say ''; Say "Installing into $InstallDir\plugins..." 'Cyan'
    foreach ($b in $built) {
        $dest = Join-Path $InstallDir "plugins\$($b.Name).dll"
        try {
            if (Test-Path $dest) { $null = New-Item -ItemType Directory -Force $backup; Copy-Item $dest $backup -Force }
            Copy-Item $b.Dll $dest -Force
            $installed += $b.Name
            Say "  installed $($b.Name).dll" 'Green'
        } catch { $failed += $b.Name; Say "  could not copy $($b.Name).dll: $($_.Exception.Message)" 'Red' }

        # Files the plugin ships with: settings are never overwritten, the rest only when newer.
        foreach ($kind in 'resources', 'lua', 'macros', 'config') {
            $from = Join-Path $b.ProjectDir $kind
            if (-not (Test-Path $from)) { continue }
            foreach ($f in Get-ChildItem $from -Recurse -File) {
                $to = Join-Path (Join-Path $InstallDir $kind) $f.FullName.Substring($from.Length).TrimStart('\')
                if ((Test-Path $to) -and ($kind -eq 'config' -or (Get-Item $to).LastWriteTime -ge $f.LastWriteTime)) { continue }
                $null = New-Item -ItemType Directory -Force (Split-Path $to)
                Copy-Item $f.FullName $to -Force
            }
        }
    }
    $record = @("# Plugins built by Install-Plugins on $(Get-Date -Format 'yyyy-MM-dd HH:mm') for Scriptgate MQ $($info.version), client '$expected'")
    $record += ($built | Where-Object { $_.Name -in $installed } | ForEach-Object { "$($_.Name) | $($_.Repo.Commit) | $($_.Repo.Url)" })
    Set-Content -Path (Join-Path $InstallDir 'config\scriptgate-plugins.txt') -Value $record -Encoding UTF8
}

Say ''
if ($installed) { Say "Installed $($installed.Count) plugins: $($installed -join ', ')" 'Green' }
if ($failed)    { Say "Not installed: $($failed -join ', ')  (details in $logFile)" 'Yellow' }
if ($installed) {
    Say 'Plugins in the default list load on their own. Load any other one in game with /plugin <name>, e.g. /plugin MQ2Cast' 'Gray'
    if (Test-Path (Join-Path $InstallDir "backup\plugins-$stamp")) { Say "Replaced files were backed up to $InstallDir\backup\plugins-$stamp" 'Gray' }
}
if ($failed) { exit 3 }
exit 0
