# Builds camprobe.exe as one static file (no runtime DLLs), so it can be copied
# to the streaming PC and run there as is.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$out = Join-Path $here 'bin'
New-Item -ItemType Directory -Force $out | Out-Null
cmd /c "`"$vcvars`" >nul 2>&1 && cl /nologo /std:c++17 /EHsc /O2 /MT /W4 /utf-8 `"$here\camprobe.cpp`" /Fo`"$out\\`" /Fe`"$out\camprobe.exe`""
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Host "Built $out\camprobe.exe"
