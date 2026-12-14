param(
    [string]$Rom,
    [string]$BuildDirectory = 'build',
    [string]$RuntimeDirectory,
    [string]$SdlDirectory,
    [switch]$Package
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$previousPath = $env:PATH
$runtimeCommit = 'cdf5abbd5026fef5c364c676e4667c45e42b6863'
$sdlVersion = '2.32.10'

function Invoke-Checked {
    param([string]$Program, [string[]]$Arguments)
    # Windows PowerShell routes normal CMake status lines through stderr
    # when the caller redirects output. Use the program's exit code.
    $ErrorActionPreference = 'Continue'
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}

# Resolve caller-supplied paths before changing directories.
if (!$Rom) { $Rom = Join-Path $repo 'data\yoshis_story.z64' }
if (!(Test-Path -LiteralPath $Rom -PathType Leaf)) {
    throw 'Supply your US .z64 ROM with -Rom or put it at data\yoshis_story.z64.'
}
$sourceRom = (Resolve-Path -LiteralPath $Rom).Path
if ($RuntimeDirectory) { $RuntimeDirectory = (Resolve-Path -LiteralPath $RuntimeDirectory).Path }
if ($SdlDirectory) { $SdlDirectory = (Resolve-Path -LiteralPath $SdlDirectory).Path }

Push-Location $repo
try {
    # Load the x64 SDK, linker and C++ standard library even from ordinary PowerShell.
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (!(Test-Path -LiteralPath $vswhere)) { throw 'Install Visual Studio 2022 Desktop development with C++ first.' }
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw 'Visual Studio C++ build tools were not found.' }
    & "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
    $toolDirs = @(
        "$repo\.deps\llvm\bin",
        "$env:ProgramFiles\LLVM\bin",
        "$vs\VC\Tools\Llvm\x64\bin",
        "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin",
        "$vs\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
    )
    $env:PATH = "$previousPath;" + ($toolDirs -join ';') + ';' + $env:PATH
    foreach ($tool in @('git', 'cmake', 'ctest', 'cpack', 'ninja', 'clang-cl', 'clang', 'lld-link', 'python')) {
        if (!(Get-Command $tool -CommandType Application -ErrorAction SilentlyContinue)) { throw "Missing $tool. See docs/windows.md." }
    }

    # Reuse populated dependencies without checking out over local changes.
    if (!(Test-Path -LiteralPath 'rt64/CMakeLists.txt')) {
        Invoke-Checked git @('submodule', 'update', '--init', '--recursive')
    }
    if (!$RuntimeDirectory) {
        $RuntimeDirectory = Join-Path $repo '.deps\N64ModernRuntime'
        if (!(Test-Path -LiteralPath "$RuntimeDirectory/.git")) {
            Invoke-Checked git @('clone', 'https://github.com/N64Recomp/N64ModernRuntime', $RuntimeDirectory)
            Invoke-Checked git @('-C', $RuntimeDirectory, 'checkout', $runtimeCommit)
        }
    }
    $actualCommit = & git -C $RuntimeDirectory rev-parse HEAD
    if ($LASTEXITCODE -ne 0 -or $actualCommit -ne $runtimeCommit) {
        throw "N64ModernRuntime must be at $runtimeCommit. Your existing checkout was left intact."
    }
    if (!(Test-Path -LiteralPath "$RuntimeDirectory/N64Recomp/CMakeLists.txt")) {
        Invoke-Checked git @('-C', $RuntimeDirectory, 'submodule', 'update', '--init', '--recursive')
    }

    if (!$SdlDirectory) {
        $SdlDirectory = Join-Path $repo ".deps\SDL2-$sdlVersion"
        if (!(Test-Path -LiteralPath "$SdlDirectory/cmake/sdl2-config.cmake")) {
            $downloads = New-Item -ItemType Directory -Force '.deps/downloads'
            $archive = Join-Path $downloads.FullName "SDL2-devel-$sdlVersion-VC.zip"
            if (!(Test-Path -LiteralPath $archive)) {
                $url = "https://github.com/libsdl-org/SDL/releases/download/release-$sdlVersion/SDL2-devel-$sdlVersion-VC.zip"
                Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $archive
            }
            $expectedHash = 'AF347939395A58B365846AAEA27391E69F9EC9D4DD650D6AC40802159B418A6E'
            if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $expectedHash) {
                throw "SDL2 checksum mismatch. Check $archive before retrying."
            }
            Expand-Archive -LiteralPath $archive -DestinationPath '.deps'
        }
    }
    if (!(Test-Path -LiteralPath "$SdlDirectory/cmake/sdl2-config.cmake")) {
        throw "SDL2 development package not found in $SdlDirectory."
    }

    $packageOption = if ($Package) { 'ON' } else { 'OFF' }
    Invoke-Checked cmake @('-S', '.', '-B', $BuildDirectory, '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_C_COMPILER=clang-cl', '-DCMAKE_CXX_COMPILER=clang-cl',
        "-DN64MR_PATH=$RuntimeDirectory", "-DSDL2_DIR=$SdlDirectory/cmake",
        "-DYOSHI_ROM=$sourceRom", '-DBUILD_TESTING=ON', "-DYOSHI_WINDOWS_PACKAGE=$packageOption")
    Invoke-Checked cmake @('--build', $BuildDirectory, '--parallel', '8')
    Invoke-Checked ctest @('--test-dir', $BuildDirectory, '--output-on-failure')
    if ($Package) {
        Invoke-Checked cpack @('--config', "$BuildDirectory/CPackConfig.cmake", '-B', 'dist', '-C', 'Release')
        Invoke-Checked python @('tools/check_package.py', 'dist/yoshis-story-recomp-windows-x64.zip')
    }
    Write-Host "Built $BuildDirectory/yoshis_story_recomp.exe"
} finally {
    $env:PATH = $previousPath
    Pop-Location
}
