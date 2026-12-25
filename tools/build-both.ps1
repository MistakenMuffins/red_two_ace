# Builds the working folder (this tree) and the clean git checkout in one go:
#   powershell -ExecutionPolicy Bypass -File tools\build-both.ps1 [-Git <checkout>] [-NoPause]
# 1. tools\sync-to-git.ps1 copies this tree's source changes into the checkout.
# 2. This tree is built (tools\build.ps1), then the checkout with its own tools\build.ps1.
# 3. The checkout's build gets the menus, AceLoader files and level editor exactly as its source
#    has them (its game is the clean one: no mods, no user data of this tree), so a change made
#    here shows there too. Saved missions (mods\my_missions) there are kept.
param(
    [string]$Git = "",
    [switch]$NoPause
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $PSScriptRoot
if (-not $Git) { $Git = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) "Git" }
trap {
    Write-Host ""
    Write-Host "ERROR: $_" -ForegroundColor Red
    if (-not $NoPause) { Read-Host "Press Enter to close" | Out-Null }
    exit 1
}

# (each in its own PowerShell, as when run by hand; -Command so the empty -Disc, which keeps
# the disc CMake remembers, is passed on)
function Invoke-Step($what, $command) {
    Write-Host ""
    Write-Host "=== $what" -ForegroundColor Cyan
    & powershell -NoProfile -ExecutionPolicy Bypass -Command "$command; exit `$LASTEXITCODE"
    if ($LASTEXITCODE) { throw "$what failed" }
}

Invoke-Step "sync to $Git" "& '$here\tools\sync-to-git.ps1' -Git '$Git'"
Invoke-Step "build $here" "& '$here\tools\build.ps1' -Disc '' -NoPause"
Invoke-Step "build $Git" "& '$Git\tools\build.ps1' -Disc '' -NoPause"

$out = Join-Path $Git "build\windows"
robocopy "$Git\menus" "$out\menus" /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
if (Test-Path "$Git\aceloader") { robocopy "$Git\aceloader" "$out\aceloader" /MIR /NFL /NDL /NJH /NJS /NP | Out-Null }
elseif (Test-Path "$out\aceloader") { Remove-Item -Recurse -Force "$out\aceloader" }  # (the checkout has none)
robocopy "$Git\leveleditor" "$out\leveleditor" /E /NFL /NDL /NJH /NJS /NP | Out-Null
if ($LASTEXITCODE -ge 8) { throw "copying the menus / level editor into $out failed" }
# (and what the checkout no longer has goes there too: tool folders, _lib files, levels; the saved missions are in
# mods\my_missions, not touched)
$src = "$Git\leveleditor"
Get-ChildItem "$out\leveleditor" -Directory | Where-Object { -not (Test-Path (Join-Path $src $_.Name)) } | Remove-Item -Recurse -Force
Get-ChildItem "$out\leveleditor\_lib" -File -ErrorAction SilentlyContinue |
    Where-Object { -not (Test-Path (Join-Path "$src\_lib" $_.Name)) } | Remove-Item -Force
Get-Item "$out\leveleditor\*\levels" -ErrorAction SilentlyContinue |
    ForEach-Object {
        $tool = $_.Parent.Name
        Get-ChildItem $_.FullName -Directory | Where-Object { -not (Test-Path (Join-Path "$src\$tool\levels" $_.Name)) } |
            Remove-Item -Recurse -Force
    }

Write-Host ""
Write-Host "Both built: $here\build\windows (working) and $out (clean)." -ForegroundColor Green
if (-not $NoPause) { Read-Host "Press Enter to close" | Out-Null }
