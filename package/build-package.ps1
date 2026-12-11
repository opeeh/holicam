# Builds the release files of HolicCam: the installer (.exe) and a zip for
# portable OBS, each with a .sha256 file.
#
#   powershell -File package\build-package.ps1 -ObsSourceDir <obs-studio tree with libobs built in build_x64>
#
# Needs Visual Studio 2022 (C++ build tools, CMake) and Inno Setup 6.
param(
    [Parameter(Mandatory = $true)][string]$ObsSourceDir,
    [string]$OutputDir = ''
)
$ErrorActionPreference = 'Stop'
if (-not $OutputDir) { $OutputDir = Join-Path $PSScriptRoot '..\release' }
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$build = Join-Path $repo 'build'

$version = (Select-String -Path (Join-Path $repo 'CMakeLists.txt') -Pattern 'set\(HOLICCAM_VERSION "([^"]+)"').Matches[0].Groups[1].Value
$fileVersion = ($version -split '-')[0]

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$cmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
& $cmake -S $repo -B $build -G 'Visual Studio 17 2022' -A x64 "-DOBS_SOURCE_DIR=$ObsSourceDir" "-DHOLICCAM_VERSION=$version" | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'cmake configure failed' }
& $cmake --build $build --config RelWithDebInfo
if ($LASTEXITCODE -ne 0) { throw 'build failed' }

$stage = Join-Path $build 'package\holiccam'
New-Item -ItemType Directory -Force $OutputDir | Out-Null
$OutputDir = (Resolve-Path $OutputDir).Path

$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 not found' }
& $iscc /Q "/DAppVersion=$version" "/DFileVersion=$fileVersion" "/DStageDir=$stage" "/DRepoDir=$repo" "/DOutputDir=$OutputDir" (Join-Path $PSScriptRoot 'installer.iss')
if ($LASTEXITCODE -ne 0) { throw 'installer build failed' }

# Zip for portable OBS: the plugin folder plus short instructions.
$zipRoot = Join-Path $build 'zip'
Remove-Item -Recurse -Force $zipRoot -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$zipRoot\obs-plugins\64bit", "$zipRoot\data\obs-plugins\holiccam" | Out-Null
Copy-Item "$stage\bin\64bit\holiccam.dll" "$zipRoot\obs-plugins\64bit\"
Copy-Item "$stage\data\*" "$zipRoot\data\obs-plugins\holiccam\" -Recurse
Copy-Item (Join-Path $repo 'LICENSE') $zipRoot
@"
HolicCam $version - camera settings for OBS Studio 33 (Windows x64)

Regular OBS: use holiccam-$version-windows-x64-obs33-setup.exe instead of this zip.

Portable OBS: close OBS and copy the "obs-plugins" and "data" folders from this zip
into the OBS folder (the one that contains "bin", "data" and "obs-plugins").

Then right-click your camera source -> Filters -> + -> "HolicCam: Camera Settings".
https://github.com/opeeh/holiccam
"@ | Set-Content (Join-Path $zipRoot 'README.txt') -Encoding utf8
$zip = Join-Path $OutputDir "holiccam-$version-windows-x64-obs33.zip"
Remove-Item $zip -ErrorAction SilentlyContinue
Compress-Archive -Path "$zipRoot\*" -DestinationPath $zip

foreach ($f in Get-ChildItem $OutputDir -File | Where-Object { $_.Name -like "holiccam-$version-*" -and $_.Extension -ne '.sha256' }) {
    "$((Get-FileHash $f.FullName -Algorithm SHA256).Hash.ToLower())  $($f.Name)" | Set-Content "$($f.FullName).sha256" -Encoding ascii
}
Get-ChildItem $OutputDir -File | Where-Object { $_.Name -like "holiccam-$version-*" } | Select-Object Name, Length
