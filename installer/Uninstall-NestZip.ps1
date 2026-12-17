param([switch]$Quiet)
$ErrorActionPreference = 'Stop'
$env:PSModulePath = [IO.Path]::Combine($PSHOME, 'Modules')
$root = [IO.Path]::GetFullPath($PSScriptRoot).TrimEnd('\')
$app = Join-Path $root '7ZipContextApp.exe'
$entry = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{B8A0B7C1-7C5D-4B3A-9E1F-2A3B4C5D6E7F}_is1'
$user = [Microsoft.Win32.Registry]::CurrentUser
$lock = $null

function Owned-Path([string]$Relative) {
    $path = $root
    foreach ($part in $Relative.Split('/')) {
        if (-not $part -or $part -match '[\\:*?"<>|]|[. ]$' -or $part -like '.7zipcontext-*') { throw 'Invalid file path.' }
        $path = [IO.Path]::Combine($path, $part)
        if ((Test-Path -LiteralPath $path) -and ((Get-Item -LiteralPath $path -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw 'Unexpected link in application directory.'
        }
    }
    return $path
}

try {
    $location = [Microsoft.Win32.Registry]::GetValue("HKEY_CURRENT_USER\$entry", 'InstallLocation', '')
    if ($location -ne $root -or ((Get-Item -LiteralPath $root -Force).Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'This directory does not match the registered installation.'
    }
    if (-not $Quiet) {
        Add-Type -AssemblyName System.Windows.Forms
        $message = "Uninstall NestZip from $root?"
        if ([Globalization.CultureInfo]::CurrentUICulture.Name -like 'zh-*') { $message = "确定要从 $root 卸载 NestZip 吗？" }
        if ([Windows.Forms.MessageBox]::Show($message, 'NestZip', 'YesNo', 'Question') -ne 'Yes') { exit 0 }
    }
    $lock = [IO.File]::Open((Join-Path $root '.7zipcontext-update.lock'), 'OpenOrCreate', 'ReadWrite', 'None')
    if (Get-Process 7ZipContextApp -ErrorAction SilentlyContinue | Where-Object { $_.Path -eq $app }) {
        throw 'Please exit NestZip from the tray and try again.'
    }
    $manifestPath = Owned-Path 'update-manifest.json'
    $manifest = Get-Content -LiteralPath $manifestPath -Encoding UTF8 -Raw | ConvertFrom-Json
    if ($manifest.format -ne 1 -or $manifest.architecture -ne 'x64' -or '7ZipContextApp.exe' -notin $manifest.files.path) {
        throw 'Invalid NestZip file manifest.'
    }
    $owned = foreach ($file in $manifest.files) {
        $path = Owned-Path $file.path
        if ([IO.File]::Exists($path) -and (Get-FileHash -LiteralPath $path).Hash -eq $file.sha256) { $path }
    }
    if ((Owned-Path 'unregister.ps1') -in $owned) { & (Join-Path $root 'unregister.ps1') -InstallDir $root }
    $shortcut = Join-Path ([Environment]::GetFolderPath('Programs')) 'NestZip.lnk'
    if ([IO.File]::Exists($shortcut) -and (New-Object -ComObject WScript.Shell).CreateShortcut($shortcut).TargetPath -eq $app) {
        [IO.File]::Delete($shortcut)
    }
    foreach ($kind in '*','Directory') {
        $key = "Software\Classes\$kind\shell\7ZipContext"
        if ([Microsoft.Win32.Registry]::GetValue("HKEY_CURRENT_USER\$key", 'Icon', '') -eq "$app,0") {
            $user.DeleteSubKeyTree($key, $false)
        }
    }
    Set-Location -LiteralPath $env:SystemRoot
    $folders = @{}
    foreach ($path in $owned) {
        [IO.File]::Delete($path)
        for ($dir = [IO.Path]::GetDirectoryName($path); $dir -ne $root; $dir = [IO.Path]::GetDirectoryName($dir)) {
            $folders[$dir] = $true
        }
    }
    foreach ($dir in ($folders.Keys | Sort-Object -Descending)) {
        if (-not [IO.Directory]::GetFileSystemEntries($dir).Length) { [IO.Directory]::Delete($dir) }
    }
    $user.DeleteSubKeyTree($entry, $false)
    [IO.File]::Delete($manifestPath)
    [IO.File]::Delete($PSCommandPath)
    $lock.Dispose()
    [IO.File]::Delete((Join-Path $root '.7zipcontext-update.lock'))
    if (-not [IO.Directory]::GetFileSystemEntries($root).Length) { [IO.Directory]::Delete($root) }
} catch {
    if (-not $Quiet) { [void][Windows.Forms.MessageBox]::Show($_.Exception.Message, 'NestZip') }
    exit 1
} finally {
    if ($lock) { $lock.Dispose() }
}
