# Copies source changes from the working folder (this tree, e.g. RedTwo\api) into the clean
# git checkout (default: the Git folder beside this tree) so they can be committed and pushed from there.
#   powershell -ExecutionPolicy Bypass -File tools\sync-to-git.ps1 [-Git <checkout>] [-DryRun]
#   powershell -ExecutionPolicy Bypass -File tools\sync-to-git.ps1 -FromGit   (the other way)
# Git itself decides what counts as source: the checkout's repository is asked for the status of
# this tree (git --work-tree), so .gitignore applies and builds, logs, user data and disc files
# never move. Changed and new files are copied, files deleted here are deleted there, and so are files the
# checkout tracks that .gitignore here now leaves out. Submodules
# (extern/*) are skipped: changes to them live in patches\.
#
# Block-outs: code that only the working folder has (the level editor, the debug tools) is cut
# out of the checkout's copy of a file. Whole files: their folders are in .gitignore. Inside a
# shared file, a block:
#   C / C++:              #if R2_EDITOR ... [#else ...] #endif      (also R2_DEVTOOLS, and #if !R2_...)
#   Lua:                  --#if R2_EDITOR ... --#endif
#   CMake, .gitignore:    # #if R2_EDITOR ... # #endif
#   Markdown:             <!-- #if R2_EDITOR --> ... <!-- #endif -->
# The checkout gets the #else part (C / C++) or nothing, and none of the marker lines.
#
# -FromGit brings the checkout's committed state back here after a merge or pull there: files that
# differ from it are overwritten here (run the normal sync first so no work here is lost); files
# that exist only here are left alone, and so are files with block-outs (those are merged by hand:
# they are listed).
param(
    [string]$Git = "",
    [switch]$FromGit,
    [switch]$DryRun
)
$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $PSScriptRoot
if (-not $Git) { $Git = Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) "Git" }
$Git = (Resolve-Path $Git).Path
if (-not (Test-Path "$Git\.git")) { throw "$Git is not a git checkout" }
if ($here -eq $Git) { throw "run this from the working folder's copy, not from $Git" }

$blockNames = "R2_EDITOR|R2_DEVTOOLS"
$reBegin = "^\s*(?:--\s*|#\s+|<!--\s*)?#\s*if\s+(!?)($blockNames)\b"
$reIf    = "^\s*(?:--\s*|#\s+|<!--\s*)?#\s*if(?:n?def)?\b"
$reElse  = "^\s*(?:--\s*|#\s+|<!--\s*)?#\s*else\b"
$reElif  = "^\s*(?:--\s*|#\s+|<!--\s*)?#\s*elif\b"
$reEnd   = "^\s*(?:--\s*|#\s+|<!--\s*)?#\s*endif\b"
$utf8 = New-Object System.Text.UTF8Encoding($false)

# The file's bytes as the checkout gets them: block-outs removed (unchanged when it has none).
function Get-Stripped([string]$path, [string]$rel) {
    $bytes = [IO.File]::ReadAllBytes($path)
    $bom = $bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF
    $text = $utf8.GetString($bytes, $(if ($bom) { 3 } else { 0 }), $bytes.Length - $(if ($bom) { 3 } else { 0 }))
    if ($text -notmatch "#\s*if\s+!?($blockNames)\b") { return ,$bytes }
    $lines = $text -split "(?<=\n)"                # each line keeps its own line ending
    $out = New-Object System.Text.StringBuilder
    $block = $null                                 # inside a block-out: @{ keep; depth; line }
    for ($i = 0; $i -lt $lines.Count; $i++) {
        $line = $lines[$i]
        if (-not $block) {
            if ($line -match $reBegin) { $block = @{ keep = ($Matches[1] -eq "!"); depth = 0; line = $i + 1 }; continue }
            [void]$out.Append($line); continue
        }
        if ($line -match $reIf) { $block.depth++ }
        elseif ($line -match $reEnd) {
            if ($block.depth -eq 0) { $block = $null; continue }
            $block.depth--
        } elseif ($block.depth -eq 0 -and $line -match $reElse) { $block.keep = -not $block.keep; continue }
        elseif ($block.depth -eq 0 -and $line -match $reElif) { throw "$rel line $($i + 1): #elif in a block-out is not supported" }
        if ($block.keep) { [void]$out.Append($line) }
    }
    if ($block) { throw "$rel line $($block.line): block-out with no #endif" }
    $body = $utf8.GetBytes($out.ToString())
    if ($bom) { return ,([byte[]](0xEF, 0xBB, 0xBF) + $body) }
    return ,$body
}

function Test-SameBytes([byte[]]$a, [string]$path) {
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    $b = [IO.File]::ReadAllBytes($path)
    if ($a.Length -ne $b.Length) { return $false }
    for ($i = 0; $i -lt $a.Length; $i++) { if ($a[$i] -ne $b[$i]) { return $false } }
    return $true
}

$status = git --no-optional-locks --git-dir="$Git\.git" --work-tree="$here" -c core.quotepath=false `
    status --porcelain=v1 -z --untracked-files=all --ignore-submodules=all
if ($LASTEXITCODE -ne 0) { throw "git status failed" }
# files the checkout tracks that .gitignore here leaves out (working-folder only): never copied, deleted there below
$ignored = @(git --no-optional-locks --git-dir="$Git\.git" --work-tree="$here" -c core.quotepath=false `
    ls-files --cached --ignored --exclude-standard)
if ($LASTEXITCODE -ne 0) { throw "git ls-files failed" }
$ignoredSet = [Collections.Generic.HashSet[string]]::new([string[]]$ignored, [StringComparer]::OrdinalIgnoreCase)

$copied = 0; $deleted = 0; $byHand = @()
foreach ($entry in ($status -split "`0")) {
    if ($entry.Length -lt 4) { continue }
    $code = $entry.Substring(0, 2); $rel = $entry.Substring(3)
    if ($code[1] -eq ' ') { continue }             # only staged in the checkout: nothing differs here
    if ($ignoredSet.Contains($rel)) { continue }  # working-folder only
    $src = Join-Path $here $rel; $dst = Join-Path $Git $rel
    $have = Test-Path -LiteralPath $src
    if ($have) {
        $bytes = Get-Stripped $src $rel
        if (Test-SameBytes $bytes $dst) { continue }   # synced, not committed yet
    }
    if ($FromGit) {
        if ($code -eq "??" -or -not (Test-Path -LiteralPath $dst)) { continue }   # only here: new work, keep it
        if ($have -and $bytes.Length -ne (Get-Item -LiteralPath $src).Length) { $byHand += $rel; continue }
        Write-Host "  <- $rel"
        if (-not $DryRun) {
            New-Item -ItemType Directory -Force (Split-Path -Parent $src) | Out-Null
            Copy-Item -LiteralPath $dst -Destination $src -Force
        }
        $copied++
    } elseif ($have) {
        Write-Host "  -> $rel"
        if (-not $DryRun) {
            New-Item -ItemType Directory -Force (Split-Path -Parent $dst) | Out-Null
            [IO.File]::WriteAllBytes($dst, $bytes)
        }
        $copied++
    } elseif (Test-Path -LiteralPath $dst) {
        Write-Host "  x  $rel"
        if (-not $DryRun) { Remove-Item -LiteralPath $dst -Force }
        $deleted++
    }
}
if (-not $FromGit) {
    # files the checkout tracks that .gitignore here now leaves out (a file that became working-folder only, e.g. a
    # debug tool's script): deleted there too
    foreach ($rel in $ignored) {
        if (-not $rel -or -not (Test-Path -LiteralPath (Join-Path $Git $rel))) { continue }
        Write-Host "  x  $rel (ignored here)"
        if (-not $DryRun) { Remove-Item -LiteralPath (Join-Path $Git $rel) -Force }
        $deleted++
    }
    # new files copied over before and since deleted here (never committed there, so not in the status)
    foreach ($rel in (git -C $Git -c core.quotepath=false ls-files --others --exclude-standard)) {
        if (Test-Path -LiteralPath (Join-Path $here $rel)) { continue }
        Write-Host "  x  $rel"
        if (-not $DryRun) { Remove-Item -LiteralPath (Join-Path $Git $rel) -Force }
        $deleted++
    }
}
if (-not $FromGit -and -not $DryRun) {
    # folders the deletions left empty go too (git keeps no folders; a build copying the checkout's folders, as
    # tools\build-both.ps1 does, would still see them); not inside .git, build output or the submodules
    $skip = ".git", "build", "extern", "gen", ".tools"
    Get-ChildItem -LiteralPath $Git -Directory -Force | Where-Object { $skip -notcontains $_.Name } | ForEach-Object {
        @(Get-ChildItem -LiteralPath $_.FullName -Directory -Recurse -Force) + $_ | Sort-Object { $_.FullName.Length } -Descending |
            Where-Object { -not (Get-ChildItem -LiteralPath $_.FullName -Force | Select-Object -First 1) } |
            ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force; Write-Host "  x  $($_.FullName.Substring($Git.Length + 1))\ (empty)" }
    }
}
$what = if ($DryRun) { "would be" } else { "were" }
if ($FromGit) {
    Write-Host "$copied file(s) $what copied from $Git"
    if ($byHand) { Write-Host "Changed there but with block-outs here (merge these by hand):"; $byHand | % { Write-Host "  $_" } }
} else {
    Write-Host "$copied file(s) $what copied and $deleted deleted in $Git"
    $pending = (git -C $Git status --porcelain --ignore-submodules=all | Measure-Object).Count
    Write-Host "$Git now has $pending uncommitted change(s) (git -C $Git status to list them)"
}
