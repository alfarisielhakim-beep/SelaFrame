# Builds, checks, optionally signs, and packages a SelaFrame release into a new output directory.
param(
    [Parameter(Mandatory)] [string] $Out,
    [string] $Keystore,
    [string] $Alias
)

$ErrorActionPreference = 'Stop'

function Fail([string] $Message) {
    [Console]::Error.WriteLine("Gagal: $Message")
    exit 1
}

$outFull = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if (Test-Path -LiteralPath $outFull) {
    Fail "Folder tujuan sudah ada: $outFull"
}

$hasKeystore = -not [string]::IsNullOrWhiteSpace($Keystore)
$hasAlias = -not [string]::IsNullOrWhiteSpace($Alias)
if ($hasKeystore -xor $hasAlias) {
    Fail 'Parameter -Keystore dan -Alias harus diberikan bersama, atau keduanya dikosongkan.'
}
$keystoreFull = ''
if ($hasKeystore) {
    $keystoreFull = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Keystore)
    if (-not (Test-Path -LiteralPath $keystoreFull -PathType Leaf)) {
        Fail "File keystore tidak ditemukan: $keystoreFull"
    }
}

$repoRoot = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path -LiteralPath (Join-Path $repoRoot '.git'))) {
    Fail "Bukan direktori git yang valid: $repoRoot"
}

$dirty = & git -C $repoRoot status --porcelain
if ($LASTEXITCODE -ne 0) {
    Fail 'Gagal memeriksa status git.'
}
if ($dirty) {
    Write-Host 'Working tree tidak bersih:'
    $dirty | ForEach-Object { Write-Host "  $_" }
    Fail 'Bersihkan atau commit semua perubahan sebelum membuat rilis.'
}

$envScript = Join-Path $repoRoot 'tools\env.ps1'
if (-not (Test-Path -LiteralPath $envScript -PathType Leaf)) {
    Fail "File tidak ditemukan: $envScript"
}
. $envScript

$buildTools = Join-Path $env:ANDROID_HOME 'build-tools\35.0.0'
$zipalign = Join-Path $buildTools 'zipalign.exe'
$apksigner = Join-Path $buildTools 'apksigner.bat'
$aapt2 = Join-Path $buildTools 'aapt2.exe'
foreach ($tool in @($zipalign, $apksigner, $aapt2)) {
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
        Fail "Alat Android SDK build-tools 35.0.0 tidak ditemukan: $tool"
    }
}

Push-Location $repoRoot
try {
    & .\gradlew.bat testDebugUnitTest lintDebug assembleRelease
    if ($LASTEXITCODE -ne 0) {
        Fail "Gradle testDebugUnitTest / lintDebug / assembleRelease gagal (exit code $LASTEXITCODE)."
    }
} finally {
    Pop-Location
}

$releaseDir = Join-Path $repoRoot 'app\build\outputs\apk\release'
$rawApk = Join-Path $releaseDir 'app-release-unsigned.apk'
if (-not (Test-Path -LiteralPath $rawApk -PathType Leaf)) {
    $rawApk = Join-Path $releaseDir 'app-release.apk'
}
if (-not (Test-Path -LiteralPath $rawApk -PathType Leaf)) {
    Fail "APK hasil assembleRelease tidak ditemukan di: $releaseDir"
}

$version = '0.1'
$gradleFile = Join-Path $repoRoot 'app\build.gradle.kts'
$versionMatch = Select-String -LiteralPath $gradleFile -Pattern 'versionName\s*=\s*"([^"]+)"' | Select-Object -First 1
if ($versionMatch) {
    $version = $versionMatch.Matches.Groups[1].Value
}

New-Item -ItemType Directory -Path $outFull | Out-Null

$alignedApk = Join-Path $outFull 'aligned-temp.apk'
& $zipalign -p -f 4 $rawApk $alignedApk
if ($LASTEXITCODE -ne 0) {
    Fail "zipalign gagal (exit code $LASTEXITCODE)."
}

if ($hasKeystore) {
    $finalApk = Join-Path $outFull "selaframe-$version.apk"
    Write-Host 'Menandatangani APK. apksigner akan meminta password keystore secara langsung.'
    & $apksigner sign --ks $keystoreFull --ks-key-alias $Alias --out $finalApk $alignedApk
    if ($LASTEXITCODE -ne 0) {
        Fail "apksigner sign gagal (exit code $LASTEXITCODE)."
    }
    Remove-Item -LiteralPath $alignedApk -Force
    $idsig = "$finalApk.idsig"
    if (Test-Path -LiteralPath $idsig) {
        Remove-Item -LiteralPath $idsig -Force
    }
    & $apksigner verify --verbose $finalApk
    if ($LASTEXITCODE -ne 0) {
        Fail "Verifikasi tanda tangan APK gagal (exit code $LASTEXITCODE)."
    }
} else {
    $finalApk = Join-Path $outFull "selaframe-$version-unsigned.apk"
    Move-Item -LiteralPath $alignedApk -Destination $finalApk
    Write-Warning 'Parameter -Keystore tidak diberikan. APK ini BELUM DITANDATANGANI dan belum bisa dipasang di Android.'
}

$permissions = & $aapt2 dump permissions $finalApk
if ($LASTEXITCODE -ne 0) {
    Fail "aapt2 dump permissions gagal (exit code $LASTEXITCODE)."
}
if ($permissions -match 'android\.permission\.INTERNET') {
    Remove-Item -LiteralPath $finalApk -Force
    Fail 'Pemeriksaan gagal: APK memiliki izin android.permission.INTERNET.'
}

$sha256 = (Get-FileHash -LiteralPath $finalApk -Algorithm SHA256).Hash.ToLowerInvariant()
$apkName = Split-Path -Leaf $finalApk
$shaFile = "$finalApk.sha256"
Set-Content -LiteralPath $shaFile -Value "$sha256  $apkName" -Encoding Ascii

$sourceDir = Join-Path $outFull 'source'
New-Item -ItemType Directory -Path $sourceDir | Out-Null
$archiveZip = Join-Path $outFull 'source-temp.zip'
& git -C $repoRoot archive --format=zip --output $archiveZip HEAD
if ($LASTEXITCODE -ne 0) {
    Fail "git archive HEAD gagal (exit code $LASTEXITCODE)."
}
# ZipFile preserves dotfiles such as .gitignore and .github reliably in PowerShell 5.1.
Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::ExtractToDirectory($archiveZip, $sourceDir)
Remove-Item -LiteralPath $archiveZip -Force

$excludePaths = @(
    'docs',
    '.claude',
    '.superpowers',
    'CLAUDE.md',
    'AGENTS.md',
    'NOTES.md',
    'TODO.md',
    'tools\fixtures',
    'tools\measure.ps1',
    'tools\per_minute.mjs',
    'tools\timestats.mjs',
    'tools\timestats.test.mjs',
    'tools\vsync.mjs',
    'tools\watch_session.ps1'
)
foreach ($rel in $excludePaths) {
    $target = Join-Path $sourceDir $rel
    if (Test-Path -LiteralPath $target) {
        Remove-Item -LiteralPath $target -Recurse -Force
    }
}

Write-Host ''
Write-Host 'Rilis selesai:'
Write-Host "  APK    : $finalApk"
if (-not $hasKeystore) {
    Write-Host '  Status : BELUM DITANDATANGANI (unsigned)'
} else {
    Write-Host '  Status : Ditandatangani dan terverifikasi'
}
Write-Host "  SHA256 : $sha256"
Write-Host "  File   : $shaFile"
Write-Host "  Sumber : $sourceDir"
