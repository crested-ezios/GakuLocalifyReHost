#Requires -Version 5.1
param(
    [ValidateSet('Debug', 'Release')][string]$Configuration = 'Release',
    [string]$GakuLoaderRoot,
    [string]$GakuLoaderApiRoot
)
$ErrorActionPreference = 'Stop'

$root = $PSScriptRoot
$loaderRoot = if ($GakuLoaderRoot) {
    [IO.Path]::GetFullPath($GakuLoaderRoot)
} elseif ($env:GAKU_LOADER_ROOT) {
    [IO.Path]::GetFullPath($env:GAKU_LOADER_ROOT)
} else {
    $devCandidate = [IO.Path]::GetFullPath((Join-Path $root '..\GakuLoader\dev'))
    $mainCandidate = [IO.Path]::GetFullPath((Join-Path $root '..\GakuLoader\main'))
    if (Test-Path -LiteralPath $devCandidate) { $devCandidate }
    elseif (Test-Path -LiteralPath $mainCandidate) { $mainCandidate }
    else { $devCandidate }
}

$loaderApiRoot = if ($GakuLoaderApiRoot) {
    [IO.Path]::GetFullPath($GakuLoaderApiRoot)
} elseif ($env:GAKU_LOADER_API_ROOT) {
    [IO.Path]::GetFullPath($env:GAKU_LOADER_API_ROOT)
} else {
    $apiCandidate = [IO.Path]::GetFullPath((Join-Path $root '..\GakuLoader-API'))
    if (Test-Path -LiteralPath (Join-Path $apiCandidate 'include')) { $apiCandidate } else { $null }
}
$loaderApiInclude = if ($loaderApiRoot) { Join-Path $loaderApiRoot 'include' } else { $null }
if (($GakuLoaderApiRoot -or $env:GAKU_LOADER_API_ROOT) -and !(Test-Path -LiteralPath $loaderApiInclude)) {
    throw "GakuLoader-API include directory not found: $loaderApiInclude"
}

$loaderInclude = Join-Path $loaderRoot 'include'
$loaderDeps = Join-Path $loaderRoot 'deps'
$imguiDir = Join-Path $loaderDeps 'imgui'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vsRoot = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vsRoot) {
    $vsRoot = & $vswhere -latest -prerelease -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
if (!$vsRoot) { throw 'Visual Studio C++ x64 build tools are required.' }
$vcRoot = Get-ChildItem -LiteralPath (Join-Path $vsRoot 'VC\Tools\MSVC') -Directory |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1

$kitsRoot = (Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots' -Name KitsRoot10 -ErrorAction SilentlyContinue).KitsRoot10
if (!$kitsRoot -or !(Test-Path -LiteralPath (Join-Path $kitsRoot 'Include'))) {
    $kitsRoot = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10'
}
$sdk = Get-ChildItem -LiteralPath (Join-Path $kitsRoot 'Include') -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' -and (Test-Path -LiteralPath (Join-Path $_.FullName 'um\Windows.h')) } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1
if (!$sdk) { throw 'Windows SDK desktop headers are required.' }

$hostPack = Get-ChildItem -LiteralPath (Join-Path $env:ProgramFiles 'dotnet\packs\Microsoft.NETCore.App.Host.win-x64') -Directory |
    Sort-Object { [version]($_.Name -split '-')[0] }, { $_.Name -notmatch '-' } -Descending | Select-Object -First 1
$hostNative = Join-Path $hostPack.FullName 'runtimes\win-x64\native'

$outDir = Join-Path $root "build\$Configuration"
$objDir = Join-Path $root "obj\$Configuration"
[void][IO.Directory]::CreateDirectory($outDir)
[void][IO.Directory]::CreateDirectory($objDir)

$compiler = Join-Path $vcRoot.FullName 'bin\Hostx64\x64\cl.exe'
$savedInclude = $env:INCLUDE
$savedLib = $env:LIB
try {
    $includePaths = @(
        (Join-Path $vcRoot.FullName 'include'),
        (Join-Path $sdk.FullName 'ucrt'),
        (Join-Path $sdk.FullName 'shared'),
        (Join-Path $sdk.FullName 'um'),
        (Join-Path $sdk.FullName 'winrt'),
        $hostNative,
        (Join-Path $root 'include')
    )
    if ($loaderApiInclude) {
        $includePaths += $loaderApiInclude
    }
    $includePaths += @(
        $loaderInclude,
        $loaderDeps,
        $imguiDir
    )
    $env:INCLUDE = $includePaths -join ';'
    $sdkLib = Join-Path $kitsRoot ('Lib\' + $sdk.Name)
    $env:LIB = @(
        (Join-Path $vcRoot.FullName 'lib\x64'),
        (Join-Path $sdkLib 'ucrt\x64'),
        (Join-Path $sdkLib 'um\x64'),
        $hostNative
    ) -join ';'

    $opt = if ($Configuration -eq 'Debug') { '/Od' } else { '/O2' }
    $crt = if ($Configuration -eq 'Debug') { '/MTd' } else { '/MT' }
    $cfgDef = if ($Configuration -eq 'Debug') { '/D_DEBUG' } else { '/DNDEBUG' }
    $commonDefs = @('/DWIN32', '/D_WINDOWS', '/DUNICODE', '/D_UNICODE', '/D_CRT_SECURE_NO_WARNINGS', '/DNOMINMAX', $cfgDef)

    $imguiObjs = @()
    foreach ($imFile in @('imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp')) {
        $imObj = Join-Path $objDir ([IO.Path]::GetFileNameWithoutExtension($imFile) + '.obj')
        $imSrc = Join-Path $imguiDir $imFile
        [string[]]$imArgs = @('/nologo', '/c', $opt, $crt, '/EHsc', '/std:c++20', '/utf-8', '/W0') + $commonDefs + @(('/Fo' + $imObj), $imSrc)
        & $compiler @imArgs
        if ($LASTEXITCODE -ne 0) { throw "ImGui compilation failed: $imFile ($LASTEXITCODE)" }
        $imguiObjs += ,$imObj
    }

    $target = Join-Path $outDir 'GakuLocalifyReHost.dll'
    $src = Join-Path $root 'src\GakuLocalifyReHost.cpp'
    $mainObj = Join-Path $objDir 'GakuLocalifyReHost.obj'
    [string[]]$compileArgs = @(
        '/nologo', '/c', $opt, $crt, '/EHsc', '/std:c++20', '/utf-8', '/W4', '/WX'
    ) + $commonDefs + @(('/Fo' + $mainObj), $src)
    & $compiler @compileArgs
    if ($LASTEXITCODE -ne 0) { throw "GakuLocalifyReHost compile failed: $LASTEXITCODE" }

    [string[]]$linkArgs = @('/nologo', '/LD', $mainObj) + $imguiObjs + @(
        '/link', ('/OUT:' + $target),
        ('/IMPLIB:' + (Join-Path $objDir 'GakuLocalifyReHost.lib')),
        '/INCREMENTAL:NO',
        'kernel32.lib', 'libnethost.lib', 'advapi32.lib', 'ole32.lib', 'shell32.lib', 'user32.lib', 'imm32.lib'
    )
    & $compiler @linkArgs
    if ($LASTEXITCODE -ne 0) { throw "GakuLocalifyReHost link failed: $LASTEXITCODE" }
    Write-Output "Built: $target"
} finally {
    $env:INCLUDE = $savedInclude
    $env:LIB = $savedLib
}
