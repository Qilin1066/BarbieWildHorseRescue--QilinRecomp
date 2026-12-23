# Builds the game in one go from the source, as the build scripts of
# ApbArcade-QilinRecomp and PunchOutWii-QilinRecomp do: the recompiler, the lift of your disc's
# default.xbe, then the game. Run it again after a `git pull`: only what
# changed is rebuilt (the lift leaves unchanged files alone).
#
#   powershell -ExecutionPolicy Bypass -File tools\build-wildhorse.ps1 [-Disc <folder>] [-Run] [-Pull] [-ChooseDisc] [-Play]
#
# On Windows, "Play Wild Horse Rescue.bat" and "Update Wild Horse Rescue.bat" in the project's
# folder run it for you: double-click them. It needs Visual Studio 2022
# 17.10 or newer (with "Desktop development with C++") and finds its CMake
# and Git itself, from any window. With no -Disc it uses the folder it used
# last (build-game\disc-folder.txt), else asks with a folder picker: the
# extracted disc, the folder holding default.xbe, or its disc image (.iso,
# .xiso or a split image's .001), extracted to build-game\disc. -Run starts the game after;
# -Pull fetches the latest code first; -Play starts it straight away if it's
# already built. The game's messages go to build-game\run.log.
param(
    [string]$Disc = "",
    [switch]$Run,
    [switch]$Pull,
    [switch]$ChooseDisc,
    [switch]$Play
)
$ErrorActionPreference = "Stop"
trap {
    Write-Host ""
    Write-Host "Stopped: $_" -ForegroundColor Red
    exit 1
}
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root "build-game"
$gen = Join-Path $build "gen"
$discFile = Join-Path $build "disc-folder.txt"

function Read-GameSelection([string]$path) {
    if (Test-Path -LiteralPath $path -PathType Leaf) {
        return ([string](Get-Content -LiteralPath $path -Raw)).Trim()
    }
    return ""
}

# One file by two paths: the same path, or (a project folder reached through
# a link) a file with the same times.
function Test-SameFile([string]$a, [string]$b) {
    if ($a.Replace('\', '/') -eq $b.Replace('\', '/')) { return $true }
    if (-not (Test-Path -LiteralPath $a -PathType Leaf) -or -not (Test-Path -LiteralPath $b -PathType Leaf)) { return $false }
    $x = Get-Item -LiteralPath $a -Force
    $y = Get-Item -LiteralPath $b -Force
    return $x.CreationTimeUtc -eq $y.CreationTimeUtc -and $x.LastWriteTimeUtc -eq $y.LastWriteTimeUtc
}

# Why a build folder's CMakeCache.txt can't be used any more, or nothing:
# CMake refuses one whose project folder was moved or renamed, or whose
# Visual Studio was removed since.
function Get-StaleCacheReason([string]$folder, [string]$project) {
    $cache = Join-Path $folder "CMakeCache.txt"
    if (-not (Test-Path -LiteralPath $cache -PathType Leaf)) { return "" }
    $said = @{}
    foreach ($line in (Get-Content -LiteralPath $cache -Encoding UTF8)) {
        if ($line -match '^(CMAKE_HOME_DIRECTORY|CMAKE_CACHEFILE_DIR|CMAKE_GENERATOR_INSTANCE):INTERNAL=(.+)$') { $said[$Matches[1]] = $Matches[2] }
    }
    foreach ($place in @(@("CMAKE_HOME_DIRECTORY", $project, "CMakeLists.txt"), @("CMAKE_CACHEFILE_DIR", $folder, "CMakeCache.txt"))) {
        $was = $said[$place[0]]
        if ($was -and -not (Test-SameFile "$was/$($place[2])" "$($place[1])/$($place[2])")) { return "the project folder was moved (it was built at $was)" }
    }
    $instance = $said["CMAKE_GENERATOR_INSTANCE"]
    if ($instance -and -not (Test-Path -LiteralPath $instance)) { return "the Visual Studio it was made with ($instance) isn't there any more" }
    return ""
}

# Runs a program for its exit code ($LASTEXITCODE) and returns what it said.
# Windows PowerShell makes an error of each line written to a redirected
# error stream, which "Stop" would end the script with.
function Invoke-Quietly([string]$program, [string[]]$arguments) {
    $ErrorActionPreference = "Continue"
    return ((& $program @arguments 2>&1 | ForEach-Object { "$_" }) -join "`n").Trim()
}

$log = Join-Path $build "run.log"
$onWindows = ($PSVersionTable.PSEdition -eq "Desktop") -or $IsWindows   # Windows PowerShell 5.1 has no $IsWindows
$exe = if ($onWindows) { ".exe" } else { "" }

function Find-Built([string]$name) {
    @((Join-Path $build "Release/$name$exe"), (Join-Path $build "$name$exe")) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}

# Start-Process joins ArgumentList into one command line. Escape backslashes
# before the closing quote so a directory root is passed intact.
function Quote-GamePath([string]$path) {
    '"' + [regex]::Replace($path, '(\\+)$', '$1$1') + '"'
}

function Start-Game([string]$game, [string]$disc) {
    if ($onWindows) {
        # Through cmd's redirection, not Start-Process's: Windows PowerShell
        # reads -WorkingDirectory and -RedirectStandard* as wildcards, so a
        # project folder with [ or ] in its path never started the game.
        $errors = Join-Path $build "run-errors.log"
        $start = New-Object System.Diagnostics.ProcessStartInfo
        $start.FileName = $env:ComSpec
        $start.Arguments = '/d /s /c ""' + $game + '" ' + (Quote-GamePath $disc) + ' >"' + $log + '" 2>"' + $errors + '""'
        $start.WorkingDirectory = Split-Path -Parent $game
        $start.UseShellExecute = $false
        $start.CreateNoWindow = $true
        [System.Diagnostics.Process]::Start($start) | Out-Null
    } else {
        Start-Process -FilePath $game -ArgumentList (Quote-GamePath $disc) -RedirectStandardOutput $log
    }
    Write-Host "The game's output goes to $log"
    if ($onWindows) { Write-Host "Game errors go to $(Join-Path $build 'run-errors.log')" }
}

if ($Play -and -not $Disc -and -not $ChooseDisc -and -not $Pull) {
    $built = Find-Built "qilin_run"
    if ($built -and (Test-Path -LiteralPath $discFile -PathType Leaf)) {
        $last = Read-GameSelection $discFile
        if (-not $last -or -not (Test-Path -LiteralPath (Join-Path $last "default.xbe") -PathType Leaf)) {
            throw "The remembered disc is incomplete or moved. Use -ChooseDisc to select it again."
        }
        Start-Game $built $last
        exit 0
    }
    Write-Host "Barbie Horse Adventures: Wild Horse Rescue isn't built yet: building it now. The first build takes 10 to 40 minutes."
}
if ($Play) { $Run = $true }

function Invoke-Step([string]$what, [string]$program, [string[]]$arguments) {
    Write-Host "== $what" -ForegroundColor Cyan
    & $program @arguments
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# CMake and Git: on the PATH, else the ones Visual Studio installs, else the usual places.
function Add-Tool([string]$name, [string[]]$folders) {
    if (Get-Command $name -ErrorAction SilentlyContinue) { return $true }
    foreach ($f in $folders) {
        if ($f -and (Test-Path (Join-Path $f "$name.exe"))) {
            $env:PATH = "$f;$env:PATH"
            return $true
        }
    }
    return $false
}
if ($onWindows) {
    $vs = ""
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    $vsAny = ""
    $vsLine = ""
    if (Test-Path -LiteralPath $vswhere) {
        # One with the C++ compiler ('Desktop development with C++'), as
        # analyse-game.ps1 finds it: an install without it found first only
        # failed later, in CMake.
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
        $vsLine = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property catalog_productLineVersion | Select-Object -First 1
        if (-not $vs) { $vsAny = & $vswhere -latest -products * -property installationPath | Select-Object -First 1 }
    }
    $ide = if ($vs) { Join-Path $vs "Common7\IDE\CommonExtensions\Microsoft" } else { "" }
    $haveCmake = Add-Tool "cmake" @($(if ($ide) { Join-Path $ide "CMake\CMake\bin" }), (Join-Path $env:ProgramFiles "CMake\bin"))
    $haveGit = Add-Tool "git" @((Join-Path $env:ProgramFiles "Git\cmd"), $(if ($ide) { Join-Path $ide "TeamFoundation\Team Explorer\Git\cmd" }))
    if (-not $vs -and $vsAny) { throw "Visual Studio ($vsAny) has no C++ compiler. In the Visual Studio Installer, add 'Desktop development with C++'." }
    if (-not $vs) { throw "Visual Studio 2022 wasn't found. Install it (the free Community edition) with 'Desktop development with C++'." }
    if (-not $haveCmake) { throw "CMake wasn't found. In the Visual Studio Installer, add 'C++ CMake tools for Windows'." }
    # Only -Pull uses Git: the build doesn't, so a player without it can still build and play.
    if ($Pull -and -not $haveGit) { throw "Git wasn't found (-Pull uses it). Install Git for Windows (git-scm.com), or add 'Git for Windows' in the Visual Studio Installer." }
} elseif (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw "CMake isn't installed."
}

if ($Pull) {
    Write-Host "== Getting the latest code" -ForegroundColor Cyan
    # Each reason a pull can't be done, said as it is.
    $said = Invoke-Quietly "git" @("-C", $root, "rev-parse", "--is-inside-work-tree")
    if ($LASTEXITCODE -ne 0 -and $said -match "dubious ownership") {
        throw "Git won't use this folder, because another Windows account owns it. To allow it, run: git config --global --add safe.directory `"$($root.Replace('\', '/'))`""
    }
    if ($LASTEXITCODE -ne 0) { throw "this folder isn't a git clone (a downloaded .zip, say), so it can't update itself: get the project with 'git clone https://github.com/Qilin1066/BarbieWildHorseRescue--QilinRecomp', or download the latest again." }
    Invoke-Quietly "git" @("-C", $root, "rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{u}") | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "this clone's branch follows no branch on GitHub, so there's nothing to pull: 'git checkout main' first." }
    & git -C $root pull --ff-only
    if ($LASTEXITCODE -ne 0) { throw "git pull failed (exit code $LASTEXITCODE). If you changed files in the project folder, that's why." }
}

# The extracted disc: the one used last, else ask.
if (-not $Disc -and -not $ChooseDisc) { $Disc = (Read-GameSelection $discFile) }
# The whole disc, as the game needs it: a folder with only default.xbe
# would build for many minutes and then stop at the game's first package.
function Test-DiscImage([string]$path) {
    (Test-Path -LiteralPath $path -PathType Leaf) -and ($path -match '\.(iso|xiso|001)$')
}
function Get-MissingDiscPart([string]$folder) {
    if (Test-DiscImage $folder) { return "" }   # (checked by qilin identify once qilin is built)
    if (-not (Test-Path -LiteralPath (Join-Path $folder "default.xbe") -PathType Leaf)) { return "default.xbe" }
    foreach ($part in @("Packages", "Video")) {
        if (-not (Test-Path -LiteralPath (Join-Path $folder $part) -PathType Container)) { return "the $part folder" }
    }
    return ""
}
# default.xbe itself, given for its folder.
if ($Disc -and [IO.Path]::GetFileName($Disc) -eq "default.xbe" -and (Test-Path -LiteralPath $Disc -PathType Leaf)) {
    $Disc = [IO.Path]::GetDirectoryName((Resolve-Path -LiteralPath $Disc).ProviderPath)
}
while (-not $Disc -or (Get-MissingDiscPart $Disc)) {
    if ($Disc) { Write-Host "$Disc has no $(Get-MissingDiscPart $Disc): choose the folder you extracted the whole disc into (it holds default.xbe, Packages and Video)." -ForegroundColor Yellow }
    if (-not $onWindows) { throw "give the extracted disc with -Disc <folder>" }
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = "Choose your extracted Barbie Horse Adventures: Wild Horse Rescue disc: the folder that holds default.xbe"
    $dialog.ShowNewFolderButton = $false
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) { throw "no disc folder chosen" }
    $Disc = $dialog.SelectedPath
}
$Disc = (Resolve-Path -LiteralPath $Disc).ProviderPath
# Whole: without the backslash at a folder's end, which Windows PowerShell
# gives a program escaping its closing quote ("D:\My Disc\" ran into the
# next argument).
if (-not $Disc.TrimEnd([char]'\', [char]'/').EndsWith(":")) { $Disc = $Disc.TrimEnd([char]'\', [char]'/') }
$image = if (Test-DiscImage $Disc) { $Disc } else { "" }
if ($image) { $Disc = Join-Path $build "disc" }
$xbe = Join-Path $Disc "default.xbe"
# Remembered now, as tools/build-wildhorse.sh does: a build that fails
# later doesn't ask for the disc again next time.
[System.IO.Directory]::CreateDirectory($build) | Out-Null
Set-Content -LiteralPath $discFile -Value $Disc -Encoding UTF8

$stale = Get-StaleCacheReason $build $root
if ($stale) {
    Write-Host "Setting the build up again: $stale." -ForegroundColor Yellow
    # CMake's own files only: the recompiled code and the chosen disc stay.
    $old = @((Join-Path $build "CMakeCache.txt"), (Join-Path $build "CMakeFiles"))
    $old += @(Get-ChildItem -LiteralPath (Join-Path $build "_deps") -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -like "*-subbuild" } | ForEach-Object { $_.FullName })
    foreach ($path in $old) {
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
    }
}

# The recompiler first, then the lift, then the game from the lifted code.
$configure = @("-S", $root, "-B", $build, "-DQILIN_GEN_DIR=$gen")
if ($onWindows -and -not (Test-Path -LiteralPath (Join-Path $build "CMakeCache.txt"))) {
    # The generator of the Visual Studio found (2026's is 18): naming 2022's
    # with only 2026 installed failed to configure.
    $generator = if ($vsLine -eq "2026") { "Visual Studio 18 2026" } else { "Visual Studio 17 2022" }
    $configure += @("-G", $generator, "-A", "x64")
}
if (-not $onWindows) { $configure += "-DCMAKE_BUILD_TYPE=Release" }
[System.IO.Directory]::CreateDirectory($gen) | Out-Null
try {
    Invoke-Step "Configuring" "cmake" $configure
} catch {
    throw "$_. The first build downloads SDL and other parts from GitHub: if the messages above speak of a download, check the internet connection, then start this again."
}
Invoke-Step "Building the recompiler" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin", "--parallel")
$qilin = Find-Built "qilin"
if (-not $qilin) { throw "built, but qilin$exe isn't where it should be" }
if ($image) {
    # What is wrong with the image (another release, cut short, not an Xbox
    # disc) in the player's words, before minutes of extraction.
    $ErrorActionPreference = "Continue"
    $identity = & $qilin identify $image --json --allow-disc-image 2>$null
    $status = $LASTEXITCODE
    $ErrorActionPreference = "Stop"
    if ($status -ne 0) {
        $message = try { ($identity | ConvertFrom-Json).message } catch { "$identity" }
        throw "$image can't be used: $message"
    }
    # Extracted once: again only for another image, or after an extraction
    # that didn't finish (the stamp is written after it).
    $stampFile = Join-Path $build "disc-image.txt"
    $item = Get-Item -LiteralPath $image
    $stamp = "$($item.FullName)|$($item.Length)|$($item.LastWriteTimeUtc.Ticks)"
    if (-not (Test-Path -LiteralPath $xbe -PathType Leaf) -or (Read-GameSelection $stampFile) -ne $stamp) {
        if (Test-Path -LiteralPath $stampFile) { Remove-Item -LiteralPath $stampFile -Force }
        Invoke-Step "Extracting the disc image (a minute or two)" $qilin @("extract", $image, "--out", $Disc)
        Set-Content -LiteralPath $stampFile -Value $stamp -Encoding UTF8
    }
}
Invoke-Step "Recompiling default.xbe into C++" $qilin @("lift", $xbe, "--out", $gen)
# As tools/build-wildhorse.sh: a function that didn't lift would stop the
# game when it's reached, long after the build.
$failures = Join-Path $gen "failures.txt"
if ((Test-Path -LiteralPath $failures -PathType Leaf) -and (Get-Item -LiteralPath $failures).Length -gt 0) {
    throw "qilin couldn't recompile all of default.xbe (see $failures)"
}
Invoke-Step "Configuring with the recompiled code" "cmake" @("-S", $root, "-B", $build)
Invoke-Step "Building Barbie Horse Adventures: Wild Horse Rescue (the first time compiles the whole game: 10 to 40 minutes)" "cmake" @("--build", $build, "--config", "Release", "--target", "qilin_run", "--parallel")
$game = Find-Built "qilin_run"
if (-not $game) { throw "built, but qilin_run$exe isn't where it should be" }

Write-Host "Built: $game" -ForegroundColor Green
if ($Run) {
    Write-Host "Starting Barbie Horse Adventures: Wild Horse Rescue..."
    Start-Game $game $Disc
} else {
    Write-Host "Run it with:  & `"$game`" `"$Disc`""
}
