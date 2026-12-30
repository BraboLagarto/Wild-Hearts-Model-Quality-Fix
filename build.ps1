#requires -Version 5.1
<#
    Build the minimal WILD HEARTS model-quality fix proxy: winmm.dll.
    Requires Visual Studio Build Tools (cl/ml64/link) and Python 3 (to read the local
    System32\winmm.dll export table and generate forwarding stubs).

    Output: build\proxy\winmm.dll (also copied to the repository root as winmm.dll)
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$outDir = Join-Path $here 'build\proxy'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vsPath = $null
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null | Select-Object -First 1
}
if (-not $vsPath) {
    foreach ($c in @(
        'C:\Program Files\Microsoft Visual Studio\18\Community',
        'C:\Program Files\Microsoft Visual Studio\18\BuildTools',
        'C:\Program Files\Microsoft Visual Studio\2022\Community',
        'C:\Program Files\Microsoft Visual Studio\2022\BuildTools')) {
        if (Test-Path (Join-Path $c 'VC\Auxiliary\Build\vcvars64.bat')) { $vsPath = $c; break }
    }
}
if (-not $vsPath) { throw 'Visual Studio C++ build tools not found.' }
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found at $vcvars" }

# Generate winmm forwarding stub/def/table files from the local System32\winmm.dll.
$sysWinmm = Join-Path $env:SystemRoot 'System32\winmm.dll'
& python (Join-Path $here 'tools\generate_proxy.py') $sysWinmm $outDir
if ($LASTEXITCODE -ne 0) { throw 'generate_proxy.py failed' }

$mh = Join-Path $here 'third_party\minhook'
$src = Join-Path $here 'src'
$obj = Join-Path $outDir 'winmm_fix.obj'
$expObj = Join-Path $outDir 'winmm_exports.obj'
$asmObj = Join-Path $outDir 'winmm_proxy.obj'
$dll = Join-Path $outDir 'winmm.dll'
$def = Join-Path $outDir 'winmm_proxy.def'

$mhObjects = @()
$steps = @()
$steps += 'call "' + $vcvars + '" >nul'
$steps += 'cd /d "' + $outDir + '"'
foreach ($f in @('src\buffer.c', 'src\hook.c', 'src\trampoline.c', 'src\hde\hde32.c', 'src\hde\hde64.c')) {
    $name = [IO.Path]::GetFileNameWithoutExtension($f)
    $o = Join-Path $outDir ("mh_" + $name + ".obj")
    $mhObjects += $o
    $steps += 'cl /nologo /MT /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /DMH_STATIC /I"' + (Join-Path $mh 'include') + '" /I"' + (Join-Path $mh 'src') + '" /c "' + (Join-Path $mh $f) + '" /Fo:"' + $o + '"'
}
$steps += 'cl /nologo /MT /std:c++20 /O2 /W4 /EHsc /DUNICODE /D_UNICODE /I"' + (Join-Path $mh 'include') + '" /I"' + $outDir + '" /c "' + (Join-Path $src 'winmm_fix.cpp') + '" /Fo:"' + $obj + '"'
$steps += 'cl /nologo /MT /std:c++20 /O2 /W3 /EHsc /I"' + $outDir + '" /c "' + (Join-Path $outDir 'winmm_exports.cpp') + '" /Fo:"' + $expObj + '"'
$steps += 'ml64 /nologo /c "' + (Join-Path $outDir 'winmm_proxy.asm') + '" /Fo:"' + $asmObj + '"'
$linkInputs = @($obj, $expObj, $asmObj) + $mhObjects
$linkArgs = ($linkInputs | ForEach-Object { '"' + $_ + '"' }) -join ' '
$steps += 'link /nologo /DLL /DEF:"' + $def + '" /OUT:"' + $dll + '" ' + $linkArgs + ' kernel32.lib user32.lib'

$bat = Join-Path $outDir 'build.bat'
[System.IO.File]::WriteAllLines($bat, (@('@echo off') + ($steps | ForEach-Object { $_ + ' || exit /b 1' })), [System.Text.Encoding]::Default)
& cmd.exe /d /c "$bat"
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }

Copy-Item $dll (Join-Path $here 'winmm.dll') -Force
Get-Item $dll, (Join-Path $here 'winmm.dll') | Select-Object FullName, Length, LastWriteTime | Format-Table -AutoSize
