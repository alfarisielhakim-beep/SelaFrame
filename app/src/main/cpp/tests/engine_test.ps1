# Host test of the frame gen engine on this PC's GPU:
#   powershell -ExecutionPolicy Bypass -File app\src\main\cpp\tests\engine_test.ps1 [-Images <folder>]
param(
    [string]$Images = '',
    [string]$Build = (Join-Path $env:TEMP 'framegen-engine-test'),
    [string]$Ndk = 'D:\dev-tools\android-sdk\ndk\28.2.13676358',
    [string]$Gxx = 'D:\dev-tools\mingw64\bin\g++.exe'
)
$ErrorActionPreference = 'Stop'
$cpp = Split-Path $PSScriptRoot -Parent
$glslc = Join-Path $Ndk 'shader-tools\windows-x86_64\glslc.exe'
$sysroot = Join-Path $Ndk 'toolchains\llvm\prebuilt\windows-x86_64\sysroot\usr\include'

# Only the Vulkan headers: the rest of the Android sysroot must stay off the include path.
New-Item -ItemType Directory -Force (Join-Path $Build 'include') | Out-Null
Copy-Item -Recurse -Force (Join-Path $sysroot 'vulkan'), (Join-Path $sysroot 'vk_video') (Join-Path $Build 'include')

$shaders = @(Get-ChildItem (Join-Path $cpp 'shaders\fg_*.comp')) + (Get-Item (Join-Path $PSScriptRoot 'engine_readback.comp'))
foreach ($shader in $shaders) {
    & $glslc --target-env=vulkan1.1 -O -mfmt=c $shader.FullName -o (Join-Path $Build "$($shader.Name).inc")
    if ($LASTEXITCODE -ne 0) { exit 1 }
}

$exe = Join-Path $Build 'engine_test.exe'
$env:PATH = "$(Split-Path $Gxx);$env:PATH"
& $Gxx -std=c++20 -O2 -static -Wall -Wextra -Wno-missing-field-initializers -I (Join-Path $Build 'include') -I $Build -o $exe `
    (Join-Path $PSScriptRoot 'engine_test.cpp') (Join-Path $cpp 'engine\framegen.cpp') "$env:SystemRoot\System32\vulkan-1.dll"
if ($LASTEXITCODE -ne 0) { exit 1 }

if ($Images) {
    New-Item -ItemType Directory -Force $Images | Out-Null
    & $exe $Images
} else {
    & $exe
}
exit $LASTEXITCODE
