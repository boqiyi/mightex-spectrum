# Requires Windows with Visual Studio (C++ desktop) and CMake.
[CmdletBinding()]
param([switch]$ModelChecks)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$source = Join-Path $root 'src'
$dist = Join-Path $root 'dist'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw '未找到 vswhere.exe，请安装 Visual Studio 的使用 C++ 的桌面开发工作负载。'
}

$instances = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json
if ($LASTEXITCODE -ne 0) { throw 'vswhere 查询失败。' }
$vs = $instances | ConvertFrom-Json | Select-Object -First 1
if (-not $vs) { throw '未找到可用的 MSVC x64。' }

$generator = switch (([version]$vs.installationVersion).Major) {
    18 { 'Visual Studio 18 2026' }
    17 { 'Visual Studio 17 2022' }
    16 { 'Visual Studio 16 2019' }
    default { throw "当前 Visual Studio 版本尚未配置：$($vs.installationVersion)" }
}

$cmake = Join-Path $vs.installationPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
if (-not (Test-Path -LiteralPath $cmake -PathType Leaf)) {
    $command = Get-Command cmake.exe -ErrorAction SilentlyContinue
    if (-not $command) { throw '未找到 CMake，请安装适用于 Windows 的 C++ CMake 工具。' }
    $cmake = $command.Source
}
$ctest = Join-Path (Split-Path -Parent $cmake) 'ctest.exe'
if (-not (Test-Path -LiteralPath $ctest -PathType Leaf)) { throw '未找到同版本的 CTest。' }

function Invoke-Checked {
    param([string]$Program, [string[]]$Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Program 退出码 $LASTEXITCODE"
    }
}

$tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$token = [guid]::NewGuid().ToString('N')
$build = Join-Path $tempRoot "MightexSpectrum-$token"
$staged = Join-Path $dist ".spectrum-$token.exe"
$target = Join-Path $dist '光谱仪采集.exe'

try {
    New-Item -ItemType Directory -Path $build | Out-Null
    Invoke-Checked $cmake @('-S', $source, '-B', $build, '-G', $generator, '-A', 'x64',
        "-DCMAKE_GENERATOR_INSTANCE=$($vs.installationPath)", '-DBUILD_TESTING=ON', "-DMODEL_CHECKS=$($ModelChecks.IsPresent)")
    Invoke-Checked $cmake @('--build', $build, '--config', 'Release', '--parallel')
    Invoke-Checked $ctest @('--test-dir', $build, '-C', 'Release', '--output-on-failure')

    $artifact = Join-Path $build 'Release\spectrum.exe'
    if (-not (Test-Path -LiteralPath $artifact -PathType Leaf)) {
        throw '编译输出 spectrum.exe 不存在。'
    }
    New-Item -ItemType Directory -Path $dist -Force | Out-Null
    Copy-Item -LiteralPath $artifact -Destination $staged
    # Stage the verified binary on the target volume before replacing the current executable.
    if (Test-Path -LiteralPath $target -PathType Leaf) {
        [IO.File]::Replace($staged, $target, [NullString]::Value)
    } else {
        [IO.File]::Move($staged, $target)
    }
    Write-Host "构建、自检通过，已更新：$target"
} finally {
    if (Test-Path -LiteralPath $staged -PathType Leaf) {
        Remove-Item -LiteralPath $staged -Force
    }
    if (Test-Path -LiteralPath $build -PathType Container) {
        $resolved = (Resolve-Path -LiteralPath $build).ProviderPath
        if ($resolved -eq [IO.Path]::GetFullPath($build) -and
            [IO.Path]::GetDirectoryName($resolved) -eq $tempRoot.TrimEnd('\')) {
            Remove-Item -LiteralPath $resolved -Recurse -Force
        }
    }
}
