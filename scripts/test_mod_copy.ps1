# Offline test of install-guard.ps1 Copy-ModDist over a mod folder whose program is running (no Cubase, no profile).
# The program is a copy of ping.exe put into the test folder; only the processes started here are stopped.
param([string]$Root = "")
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "install-guard.ps1")

if (-not $Root) { $Root = Join-Path ([IO.Path]::GetTempPath()) ("cubays-mod-copy-test-" + [Guid]::NewGuid().ToString("N").Substring(0, 8)) }
$Root = [IO.Path]::GetFullPath($Root)
New-Item -ItemType Directory -Force $Root | Out-Null

$passed = 0
$failed = 0
$started = New-Object System.Collections.ArrayList

function Test-Case([string]$Name, [scriptblock]$Body) {
    try {
        & $Body
        $script:passed++
        Write-Host "PASS  $Name"
    } catch {
        $script:failed++
        Write-Host "FAIL  ${Name}: $($_.Exception.Message)" -ForegroundColor Red
    }
    foreach ($p in $script:started) { if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; $p.WaitForExit() } }
    $script:started.Clear()
}

function Assert-True([bool]$Cond, [string]$Msg) { if (-not $Cond) { throw $Msg } }

function Write-Text([string]$Path, [string]$Text) {
    [IO.Directory]::CreateDirectory((Split-Path $Path -Parent)) | Out-Null
    [IO.File]::WriteAllText($Path, $Text)
}

function Read-Text([string]$Path) { if (Test-Path -LiteralPath $Path -PathType Leaf) { return [IO.File]::ReadAllText($Path) } return "" }

# <case>\dist-<v>\demo: mod.json, demo.dll, only-<v>.txt, sub\data.txt and (with -Exe) helper.exe, all marked with <v>.
function New-Dist([string]$Case, [string]$V, [switch]$Exe) {
    $dist = Join-Path $Root "$Case\dist-$V"
    $mod = Join-Path $dist "demo"
    foreach ($f in "demo.dll", "only-$V.txt", "sub\data.txt") { Write-Text (Join-Path $mod $f) $V }
    Write-Text (Join-Path $mod "mod.json") "{`"id`":`"demo`",`"version`":`"$V`"}"
    if ($Exe) {
        $path = Join-Path $mod "helper.exe"
        Copy-Item -LiteralPath (Join-Path $env:WINDIR "System32\PING.EXE") -Destination $path -Force
        $s = [IO.File]::Open($path, 'Append')
        try { $b = [Text.Encoding]::ASCII.GetBytes("build-$V"); $s.Write($b, 0, $b.Length) } finally { $s.Dispose() }
    }
    return $dist
}

function Start-Helper([string]$Exe, [string]$WorkDir) {
    $p = Start-Process -FilePath $Exe -ArgumentList "-n 120 127.0.0.1" -WorkingDirectory $WorkDir -PassThru -WindowStyle Hidden
    [void]$script:started.Add($p)
    Start-Sleep -Milliseconds 300
    Assert-True (-not $p.HasExited) "helper did not stay running"
    return $p
}

# Every file of <dist>\demo is installed as it is, and nothing else is in the folder.
function Assert-Same([string]$Dist, [string]$Mods) {
    $src = Join-Path $Dist "demo"
    $dst = Join-Path $Mods "demo"
    $a = @(Get-ChildItem -LiteralPath $src -Recurse -File | ForEach-Object { $_.FullName.Substring($src.Length + 1) } | Sort-Object)
    $b = @(Get-ChildItem -LiteralPath $dst -Recurse -File | ForEach-Object { $_.FullName.Substring($dst.Length + 1) } | Sort-Object)
    Assert-True (($a -join ",") -eq ($b -join ",")) "installed files [$($b -join ',')], expected [$($a -join ',')]"
    foreach ($rel in $a) {
        $same = (Get-FileHash -LiteralPath (Join-Path $src $rel)).Hash -eq (Get-FileHash -LiteralPath (Join-Path $dst $rel)).Hash
        Assert-True $same "$rel is not the one from the dist"
    }
}

function Get-Parked([string]$Mods) { return @(Get-ChildItem -LiteralPath (Join-Path $Mods ".trash") -Directory -Force -ErrorAction SilentlyContinue) }

function Get-Staged([string]$Mods) { return @(Get-ChildItem -LiteralPath (Join-Path $Mods ".staging") -Force -ErrorAction SilentlyContinue) }

Test-Case "first install" {
    $mods = Join-Path $Root "first\mods"
    $v1 = New-Dist "first" "1.0.0" -Exe
    $keys = @(Copy-ModDist $v1 "demo" $mods)
    Assert-Same $v1 $mods
    Assert-True ($keys.Count -eq 5) "expected 5 record keys, got $($keys.Count)"
}

foreach ($inside in $false, $true) {
    $where = if ($inside) { "inside" } else { "outside" }
    Test-Case "update while the program runs (its working directory $where the mod folder); left-overs go at a later install" {
        $case = "run-$where"
        $mods = Join-Path $Root "$case\mods"
        $v1 = New-Dist $case "1.0.0" -Exe
        $v2 = New-Dist $case "2.0.0" -Exe
        [void](Copy-ModDist $v1 "demo" $mods)
        $live = Join-Path $mods "demo"
        $cwd = if ($inside) { $live } else { $Root }
        $p = Start-Helper (Join-Path $live "helper.exe") $cwd
        $keys = @(Copy-ModDist $v2 "demo" $mods)
        Assert-Same $v2 $mods
        Assert-True ($keys.Count -eq 5) "expected 5 record keys, got $($keys.Count)"
        Assert-True (-not $p.HasExited) "the running program was stopped"
        Assert-True ((Get-Staged $mods).Count -eq 0) "staging left behind"
        $p2 = Start-Helper (Join-Path $live "helper.exe") $Root      # the client's next start gets the new program
        Stop-Process -Id $p2.Id -Force; $p2.WaitForExit()
        Stop-Process -Id $p.Id -Force; $p.WaitForExit()
        [void](Copy-ModDist $v2 "demo" $mods)
        Assert-True ((Get-Parked $mods).Count -eq 0) "old files stayed in .trash: $((Get-Parked $mods).Name -join ', ')"
    }
}

Test-Case "downgrade while the program runs" {
    $mods = Join-Path $Root "down\mods"
    $v1 = New-Dist "down" "1.0.0" -Exe
    $v2 = New-Dist "down" "2.0.0" -Exe
    [void](Copy-ModDist $v2 "demo" $mods)
    $p = Start-Helper (Join-Path $mods "demo\helper.exe") $Root
    [void](Copy-ModDist $v1 "demo" $mods)
    Assert-Same $v1 $mods
    Assert-True (-not $p.HasExited) "the running program was stopped"
}

Test-Case "the new version has no program any more, the old one still runs" {
    $mods = Join-Path $Root "gone\mods"
    $v1 = New-Dist "gone" "1.0.0" -Exe
    $v2 = New-Dist "gone" "2.0.0"
    [void](Copy-ModDist $v1 "demo" $mods)
    $p = Start-Helper (Join-Path $mods "demo\helper.exe") $Root
    [void](Copy-ModDist $v2 "demo" $mods)
    Assert-Same $v2 $mods
    Assert-True (-not $p.HasExited) "the running program was stopped"
}

Test-Case "read-only files are replaced and pruned, with and without a program" {
    foreach ($exe in $false, $true) {
        $case = "ro-$([int]$exe)"
        $mods = Join-Path $Root "$case\mods"
        $v1 = New-Dist $case "1.0.0" -Exe:$exe
        $v2 = New-Dist $case "2.0.0" -Exe:$exe
        [void](Copy-ModDist $v1 "demo" $mods)
        foreach ($f in "demo.dll", "only-1.0.0.txt") { Set-ItemProperty -LiteralPath (Join-Path $mods "demo\$f") -Name IsReadOnly -Value $true }
        [void](Copy-ModDist $v2 "demo" $mods)
        Assert-Same $v2 $mods
    }
}

Test-Case "a file that cannot be moved: the old version stays whole, the running program goes on" {
    $mods = Join-Path $Root "held\mods"
    $v1 = New-Dist "held" "1.0.0" -Exe
    $v2 = New-Dist "held" "2.0.0" -Exe
    [void](Copy-ModDist $v1 "demo" $mods)
    $p = Start-Helper (Join-Path $mods "demo\helper.exe") $Root
    $h = [IO.File]::Open((Join-Path $mods "demo\sub\data.txt"), 'Open', 'Read', 'Read')
    try {
        $threw = ""
        try { [void](Copy-ModDist $v2 "demo" $mods) } catch { $threw = $_.Exception.Message }
        Assert-True ([bool]$threw) "the install did not fail"
        Assert-Same $v1 $mods
        Assert-True ((Get-Staged $mods).Count -eq 0) "staging left behind"
    } finally { $h.Dispose() }
    Assert-True (-not $p.HasExited) "the running program was stopped"
    [void](Copy-ModDist $v2 "demo" $mods)
    Assert-Same $v2 $mods
}

Test-Case "killed in the middle: no mod.json is left to load a mix; the next install completes it" {
    $mods = Join-Path $Root "killed\mods"
    $v1 = New-Dist "killed" "1.0.0" -Exe
    $v2 = New-Dist "killed" "2.0.0" -Exe
    [void](Copy-ModDist $v1 "demo" $mods)
    Assert-True ([bool](Get-Command Move-ModFile -ErrorAction SilentlyContinue)) "Copy-ModDist moves nothing aside (no Move-ModFile)"
    $live = Join-Path $mods "demo"
    # A child that ends itself in the middle of the swap: 5 old files out, then 2 of the 5 new ones in.
    $child = Join-Path $Root "killed\child.ps1"
    Write-Text $child @"
`$ErrorActionPreference = "Stop"
. '$(Join-Path $PSScriptRoot "install-guard.ps1")'
`$real = `${function:Move-ModFile}
`$script:n = 0
function Move-ModFile([string]`$From, [string]`$To) { if (`$script:n -ge 7) { [Environment]::Exit(9) }; `$script:n++; & `$real `$From `$To }
[void](Copy-ModDist '$v2' "demo" '$mods')
"@
    & powershell -NoProfile -ExecutionPolicy Bypass -File $child | Out-Null
    Assert-True ($LASTEXITCODE -eq 9) "child exit $LASTEXITCODE"
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $live "mod.json"))) "a half installed folder has a mod.json"
    Assert-True (@(Get-Parked $mods | Where-Object { (Read-Text (Join-Path $_.FullName "demo.dll")) -eq "1.0.0" }).Count -eq 1) "the old files are not in .trash"
    [void](Copy-ModDist $v2 "demo" $mods)
    Assert-Same $v2 $mods
}

Test-Case "a mod without a program is copied in place as before (no .trash, no .staging)" {
    $mods = Join-Path $Root "plain\mods"
    $v1 = New-Dist "plain" "1.0.0"
    $v2 = New-Dist "plain" "2.0.0"
    [void](Copy-ModDist $v1 "demo" $mods)
    $made = (Get-Item -LiteralPath (Join-Path $mods "demo")).CreationTimeUtc
    [void](Copy-ModDist $v2 "demo" $mods)
    Assert-Same $v2 $mods
    Assert-True ((Get-Item -LiteralPath (Join-Path $mods "demo")).CreationTimeUtc -eq $made) "the folder was replaced"
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $mods ".trash")) -and -not (Test-Path -LiteralPath (Join-Path $mods ".staging"))) ".trash or .staging was made"
}

Test-Case "a parked folder that still has its mod.json stays while its mod is missing" {
    $mods = Join-Path $Root "keep\mods"
    Write-Text (Join-Path $mods ".trash\other-123-456\mod.json") "{`"id`":`"other`"}"
    Write-Text (Join-Path $mods ".trash\left-123-456\helper.exe") "remains"
    Write-Text (Join-Path $mods ".trash\by-hand\notes.txt") "mine"
    [void](Copy-ModDist (New-Dist "keep" "1.0.0") "demo" $mods)
    Assert-True (Test-Path -LiteralPath (Join-Path $mods ".trash\other-123-456\mod.json")) "the only copy of a mod was deleted"
    Assert-True (Test-Path -LiteralPath (Join-Path $mods ".trash\by-hand\notes.txt")) "a folder that is not a parked one was deleted"
    Assert-True (-not (Test-Path -LiteralPath (Join-Path $mods ".trash\left-123-456"))) "the remains of an uninstall stayed"
}

Write-Host "$passed passed, $failed failed ($Root)"
if ($failed) { exit 1 }
