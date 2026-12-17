# Assemble dist\ - a standalone runnable copy of the dev build:
# UtamsSakura.exe + resolved runtime DLLs beside it, plugins\, data\, and
# the Qt platform/imageformat plugins Qt needs at boot. Run by
# build_fork.bat after every successful build (best-effort: files
# locked by a running dist\UtamsSakura.exe are skipped with a warning).
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$build = Join-Path $root 'build'
$dist = Join-Path $root 'dist'
$qtBin = 'C:\Qt\6.8.3\msvc2022_64\bin'
$vcpkgBin = Join-Path $build 'vcpkg_installed\x64-windows\bin'
$qtPlugins = 'C:\Qt\6.8.3\msvc2022_64\plugins'

# Locate dumpbin (VS2022 Community, same install build_fork.bat uses)
$dumpbin = Get-ChildItem 'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe' |
    Select-Object -First 1 -ExpandProperty FullName
if (-not $dumpbin) { throw 'dumpbin.exe not found' }

function Copy-IfChanged($src, $dst) {
    $dstDir = Split-Path $dst -Parent
    if (-not (Test-Path $dstDir)) { New-Item -ItemType Directory -Force $dstDir | Out-Null }
    $need = $true
    if (Test-Path $dst) {
        $s = Get-Item $src; $d = Get-Item $dst
        $need = ($s.Length -ne $d.Length) -or ($s.LastWriteTime -gt $d.LastWriteTime)
    }
    if ($need) {
        try { Copy-Item $src $dst -Force }
        catch { Write-Warning "sync_dist: locked, skipped: $dst ($($_.Exception.Message))" }
    }
}

New-Item -ItemType Directory -Force $dist | Out-Null

# --- DLL closure via dumpbin dependents -------------------------------------
# Search only our own dirs (+ plugin subdirs for inter-plugin deps);
# anything resolving only in System32 is OS-provided and not copied.
$searchDirs = @($build, $qtBin, $vcpkgBin, (Join-Path $build 'plugins'))
$searchDirs += Get-ChildItem (Join-Path $build 'plugins') -Directory |
    ForEach-Object { $_.FullName }
$resolved = @{}
$queue = New-Object System.Collections.Generic.Queue[string]
$queue.Enqueue((Join-Path $build 'UtamsSakura.exe'))
Get-ChildItem (Join-Path $build 'plugins') -Recurse -Include *.dll, *.exe |
    ForEach-Object { $queue.Enqueue($_.FullName) }

$systemDlls = @('kernel32.dll','user32.dll','gdi32.dll','advapi32.dll','shell32.dll',
    'ole32.dll','oleaut32.dll','ws2_32.dll','winmm.dll','crypt32.dll','secur32.dll',
    'setupapi.dll','cfgmgr32.dll','powrprof.dll','dwmapi.dll','uxtheme.dll',
    'comdlg32.dll','msvcrt.dll','msvcp140.dll','vcruntime140.dll','vcruntime140_1.dll',
    'ucrtbase.dll','api-ms-win-crt-convert-l1-1-0.dll')

while ($queue.Count -gt 0) {
    $file = $queue.Dequeue()
    $lines = & $dumpbin /dependents $file 2>$null
    foreach ($line in $lines) {
        if ($line -match '^\s+([A-Za-z0-9_.\-]+\.dll)\s*$') {
            $name = $Matches[1]
            $key = $name.ToLower()
            if ($resolved.ContainsKey($key)) { continue }
            if ($systemDlls -contains $key -or $key.StartsWith('api-ms-') -or $key.StartsWith('ext-ms-')) {
                $resolved[$key] = $null
                continue
            }
            $found = $null
            foreach ($dir in $searchDirs) {
                $candidate = Join-Path $dir $name
                if (Test-Path $candidate) { $found = $candidate; break }
            }
            if ($found) {
                $resolved[$key] = $found
                $queue.Enqueue($found)
            } elseif (Test-Path (Join-Path "$env:WINDIR\System32" $name)) {
                $resolved[$key] = $null # OS-provided, never copy
            } else {
                $resolved[$key] = $null
                Write-Warning "sync_dist: unresolved dependency $name (from $file)"
            }
        }
    }
}
$copiedDlls = @()
foreach ($src in $resolved.Values) {
    if ($src) {
        Copy-IfChanged $src (Join-Path $dist (Split-Path $src -Leaf))
        $copiedDlls += $src
    }
}
Write-Host "sync_dist: $($copiedDlls.Count) runtime DLLs copied"

# --- Executable + plugins -----------------------------------------------------
Copy-IfChanged (Join-Path $build 'UtamsSakura.exe') (Join-Path $dist 'UtamsSakura.exe')

# --- ANGLE runtime for GPU widget painting (AA_UseOpenGLES) -------------------
foreach ($dll in @('libEGL.dll', 'libGLESv2.dll', 'd3dcompiler_47.dll')) {
    $src = Join-Path $qtBin $dll
    if (Test-Path $src) { Copy-IfChanged $src (Join-Path $dist $dll) }
}
Get-ChildItem (Join-Path $build 'plugins') -Recurse -Include *.dll, Remote*.exe |
    ForEach-Object {
        $rel = $_.FullName.Substring((Join-Path $build 'plugins').Length + 1)
        Copy-IfChanged $_.FullName (Join-Path $dist "plugins\$rel")
    }

# --- Qt plugins Qt needs at boot ---------------------------------------------
foreach ($sub in @('platforms', 'imageformats', 'styles')) {
    $srcDir = Join-Path $qtPlugins $sub
    if (Test-Path $srcDir) {
        Get-ChildItem $srcDir -Filter *.dll |
            ForEach-Object { Copy-IfChanged $_.FullName (Join-Path $dist "$sub\$($_.Name)") }
    }
}

# --- Data (real repo tree, with generated build files overlaid) --------------
# NOTE: build\data alone is a stub (locale/cmake files) - the dev build
# finds the real themes/presets/samples via CMakeCache source-dir
# detection, which dist\ does not have. So merge repo data\ first,
# then overlay generated build\data files (compiled locales etc).
Get-ChildItem (Join-Path $root 'data') -Recurse -File |
    Where-Object { $_.FullName -notmatch 'CMakeFiles' } |
    ForEach-Object {
        $rel = $_.FullName.Substring((Join-Path $root 'data').Length + 1)
        Copy-IfChanged $_.FullName (Join-Path $dist "data\$rel")
    }
Get-ChildItem (Join-Path $build 'data') -Recurse -File |
    Where-Object { $_.FullName -notmatch 'CMakeFiles' } |
    ForEach-Object {
        $rel = $_.FullName.Substring((Join-Path $build 'data').Length + 1)
        Copy-IfChanged $_.FullName (Join-Path $dist "data\$rel")
    }

# --- Portable settings (only seed once; never overwrite dist settings) -------
$rcSrc = Join-Path $build '.lmmsrc.xml'
$rcDst = Join-Path $dist '.lmmsrc.xml'
if ((Test-Path $rcSrc) -and -not (Test-Path $rcDst)) {
    Copy-Item $rcSrc $rcDst
    Write-Host 'sync_dist: seeded dist\.lmmsrc.xml from build settings'
}
Write-Host 'sync_dist: done -> dist\UtamsSakura.exe'
