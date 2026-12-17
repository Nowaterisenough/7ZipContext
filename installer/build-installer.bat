@echo off
setlocal
pushd "%~dp0.."
pwsh -NoProfile -Command "$ErrorActionPreference = 'Stop'; $version = [Diagnostics.FileVersionInfo]::GetVersionInfo((Resolve-Path 'build/install/7ZipContextApp.exe').Path).ProductVersion; & ./scripts/ci/Build-WindowsPackages.ps1 -Version $version -Toolchain msvc -InstallDir build/install -OutputDir build/installer -SelfInstallerOnly"
set "result=%errorlevel%"
popd
exit /b %result%
