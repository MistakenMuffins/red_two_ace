# Configure and build from any shell: imports the MSVC environment (headers, libraries,
# linker) and compiles with clang-cl.
#   powershell -ExecutionPolicy Bypass -NoExit -File tools\build.ps1 [-Disc <game.rvz|.iso>] [-Configure] [-Target red_two]
# -Disc: the user's disc image (or main.dol) to recompile; CMake remembers it (R2_DOL).
# -BuildDir: another build tree (default build\windows, the one the player runs); -CMakeArgs:
# extra -D options when that tree is configured.
# A red_two.exe still running from the build tree is closed first (it would lock the link).
# The window stays open at the end (success or error) so the messages can be read; -NoPause
# skips that (scripts, CI). The build's output is also saved to debug\build-log.txt.
param(
    [string]$Disc = "game.rvz",
    [switch]$Configure,
    [string]$Target = "",
    [string]$Config = "RelWithDebInfo",
    [string]$ClangCl = "",
    [string]$BuildDir = "",
    [string[]]$CMakeArgs = @(),
    [switch]$NoPause
)
$ErrorActionPreference = "Stop"
function Wait-BeforeClose {
    if ($NoPause) { return }
    Write-Host ""
    Read-Host "Press Enter to close" | Out-Null
}
# any error: show it and keep the window open
trap {
    Write-Host ""
    Write-Host "ERROR: $_" -ForegroundColor Red
    Wait-BeforeClose
    exit 1
}
$root = Split-Path -Parent $PSScriptRoot
$build = if ($BuildDir) { $BuildDir } else { Join-Path $root "build\windows" }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw "Visual Studio C++ build tools not found" }
cmd /c "`"$vsPath\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
}

if (-not $ClangCl) {
    foreach ($c in @("$vsPath\VC\Tools\Llvm\x64\bin\clang-cl.exe", "$env:ProgramFiles\LLVM\bin\clang-cl.exe", "C:\msys64\ucrt64\bin\clang-cl.exe", "C:\msys64\clang64\bin\clang-cl.exe")) {
        if (Test-Path $c) { $ClangCl = $c; break }
    }
}
if (-not $ClangCl) { throw "clang-cl not found (install LLVM or pass -ClangCl)" }
$lld = Join-Path (Split-Path $ClangCl) "lld-link.exe"
if (Test-Path "$env:ProgramFiles\CMake\bin") { $env:PATH = "$env:ProgramFiles\CMake\bin;$env:PATH" }
$ninja = (Get-Command ninja -ErrorAction SilentlyContinue).Source
if (-not $ninja -and (Test-Path "C:\msys64\ucrt64\bin\ninja.exe")) { $ninja = "C:\msys64\ucrt64\bin\ninja.exe" }
if (-not $ninja) { throw "ninja not found" }

# Our fixes to Aurora (patches/aurora/*.patch) on top of the upstream submodule: on a clean
# checkout all of them are applied; otherwise each one that is not applied yet (a patch that
# reverse-applies cleanly is already in). Later patches can change the context of earlier ones,
# so on a modified tree a patch that neither reverses nor applies is reported, not fatal.
$auroraClean = -not (git -C "$root\extern\aurora" status --porcelain --untracked-files=no)
foreach ($patch in Get-ChildItem "$root\patches\aurora\*.patch" -ErrorAction SilentlyContinue | Sort-Object Name) {
    if (-not $auroraClean) {
        cmd /c "git -C `"$root\extern\aurora`" apply --reverse --check `"$($patch.FullName)`" 2>nul"
        if ($LASTEXITCODE -eq 0) { continue }
    }
    cmd /c "git -C `"$root\extern\aurora`" apply `"$($patch.FullName)`" 2>nul"
    if ($LASTEXITCODE -eq 0) { Write-Host "applied $($patch.Name)"; continue }
    if ($auroraClean) { throw "could not apply $($patch.Name) to extern/aurora" }
    Write-Host "note: $($patch.Name) neither applies nor reverses on the modified extern/aurora (assumed applied)"
}

if ($Disc) {
    $Disc = (Resolve-Path $Disc).Path
    $Configure = $true
}
if ($Configure -or -not (Test-Path "$build\build.ninja")) {
    # MSYS2/MinGW libraries (fmt, zstd, ...) are not usable from an MSVC-ABI build: keep CMake
    # from finding them through PATH or pkg-config so Aurora fetches its own.
    $ignore = "C:/msys64/ucrt64;C:/msys64/mingw64;C:/msys64/clang64;C:/msys64/usr"
    $args = @("-S", $root, "-B", $build, "-G", "Ninja", "-DCMAKE_BUILD_TYPE=$Config",
        "-DCMAKE_C_COMPILER=$ClangCl", "-DCMAKE_CXX_COMPILER=$ClangCl", "-DCMAKE_MAKE_PROGRAM=$ninja",
        "-DCMAKE_IGNORE_PREFIX_PATH=$ignore", "-DCMAKE_DISABLE_FIND_PACKAGE_PkgConfig=ON")
    if (Test-Path $lld) { $args += "-DCMAKE_LINKER=$lld" }
    if ($Disc) { $args += "-DR2_DOL=$Disc" }
    $args += $CMakeArgs
    cmake @args
    if ($LASTEXITCODE) { throw "configure failed" }
}
# A game still running from this build tree locks red_two.exe and the link fails ("permission
# denied"): close it first.
$running = Get-Process red_two -ErrorAction SilentlyContinue | Where-Object {
    $_.Path -and $_.Path.StartsWith((Resolve-Path $build).Path, [StringComparison]::OrdinalIgnoreCase)
}
if ($running) {
    Write-Host "closing the running game (red_two.exe) so the build can replace it"
    $running | Stop-Process -Force
    $running | Wait-Process -Timeout 10 -ErrorAction SilentlyContinue
    # (closed on purpose: its running marker would read as a crash at the next start, crash_report.h)
    $running | ForEach-Object { Remove-Item (Join-Path (Split-Path $_.Path) "User\logs\running.txt") -ErrorAction SilentlyContinue }
}
# (through cmd so the compiler's errors, on stderr, are shown and saved like the rest)
$logDir = Join-Path $root "debug"
if (-not (Test-Path $logDir)) { New-Item -ItemType Directory -Path $logDir | Out-Null }
$log = Join-Path $logDir "build-log.txt"
$targetArg = if ($Target) { "--target $Target" } else { "" }
cmd /c "cmake --build `"$build`" $targetArg 2>&1" | Tee-Object -FilePath $log
if ($LASTEXITCODE) { throw "build failed (the errors are above, and in $log)" }
# leveleditor\ is copied to the build only where a file is missing (tools\copy_missing.cmake), so a file the game
# wrote into the build's copy (the editor's TAKE PICTURES: images\pics) is in no source folder and a new build tree
# lacks it: name those, to copy into leveleditor\ (maps in custom_levels\levels are the player's, left out)
$srcEd = Join-Path $root "leveleditor"; $dstEd = Join-Path $build "leveleditor"
if ((Test-Path $srcEd) -and (Test-Path $dstEd)) {
    $only = Get-ChildItem $dstEd -Recurse -File | ForEach-Object { $_.FullName.Substring($dstEd.Length + 1) } |
        Where-Object { $_ -notlike "custom_levels\levels\*" -and -not (Test-Path -LiteralPath (Join-Path $srcEd $_)) }
    if ($only) {
        Write-Host ""
        Write-Host "Only in the build's leveleditor\ (copy into leveleditor\ to keep them):" -ForegroundColor Yellow
        $only | Select-Object -First 20 | ForEach-Object { Write-Host "  $_" }
        if (@($only).Count -gt 20) { Write-Host "  ... and $(@($only).Count - 20) more" }
    }
}
Write-Host ""
Write-Host "Build finished." -ForegroundColor Green
Wait-BeforeClose
