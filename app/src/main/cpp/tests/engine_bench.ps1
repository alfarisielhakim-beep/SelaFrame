# Builds engine_bench, contention_bench and engine_test for an arm64 phone. They are headless and run from
# /data/local/tmp; this script only builds.
#   powershell -ExecutionPolicy Bypass -File app\src\main\cpp\tests\engine_bench.ps1 -Build <folder>
param(
    [string]$Build = (Join-Path $env:TEMP 'framegen-engine-arm64'),
    [string]$Ndk = 'D:\dev-tools\android-sdk\ndk\28.2.13676358'
)
$ErrorActionPreference = 'Stop'
$cpp = Split-Path $PSScriptRoot -Parent
$glslc = Join-Path $Ndk 'shader-tools\windows-x86_64\glslc.exe'
$clang = Join-Path $Ndk 'toolchains\llvm\prebuilt\windows-x86_64\bin\clang++.exe'
New-Item -ItemType Directory -Force $Build | Out-Null

$shaders = @(Get-ChildItem (Join-Path $cpp 'shaders\fg_*.comp')) + (Get-Item (Join-Path $PSScriptRoot 'engine_readback.comp'), (Join-Path $PSScriptRoot 'bench_load.frag'), (Join-Path $cpp 'shaders\fullscreen.vert'), (Join-Path $cpp 'shaders\blit.frag'))
foreach ($shader in $shaders) {
    & $glslc --target-env=vulkan1.1 -O -mfmt=c $shader.FullName -o (Join-Path $Build "$($shader.Name).inc")
    if ($LASTEXITCODE -ne 0) { exit 1 }
}

foreach ($name in 'engine_bench', 'contention_bench', 'engine_test') {
    & $clang --target=aarch64-linux-android34 -std=c++20 -O2 -static-libstdc++ -Wall -Wextra `
        -Wno-missing-field-initializers -Wno-unused-function -I $Build -o (Join-Path $Build $name) `
        (Join-Path $PSScriptRoot "$name.cpp") (Join-Path $cpp 'engine\framegen.cpp') -lvulkan
    if ($LASTEXITCODE -ne 0) { exit 1 }
}
Write-Output "built in $Build"
