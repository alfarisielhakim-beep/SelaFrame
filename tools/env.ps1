# Dot-source before building: . .\tools\env.ps1
# Affects the current PowerShell process only; no system settings are changed.
# Without this folder the variables you have set yourself are used.
if (-not (Test-Path 'D:\dev-tools')) { return }
$env:JAVA_HOME = 'D:\dev-tools\jdk-17'
$env:ANDROID_HOME = 'D:\dev-tools\android-sdk'
$env:GRADLE_USER_HOME = 'D:\dev-tools\gradle-home'
$env:PATH = "$env:JAVA_HOME\bin;$env:ANDROID_HOME\platform-tools;$env:PATH"
