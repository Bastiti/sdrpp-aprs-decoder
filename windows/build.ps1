<#
.SYNOPSIS
    Builds this SDR++ module on Windows 10/11 and packages it with a matching SDR++.

.DESCRIPTION
    1. Checks for Git, CMake and the Visual Studio C++ build tools (prints the winget command if one is missing).
    2. Installs the libraries SDR++'s core is built against, the same way SDR++'s own CI does:
       PothosSDR (VOLK) and vcpkg's fftw3, glfw3 and zstd.
    3. Clones SDR++ at the exact commit the current nightly was built from and builds the module inside
       that tree, like a built-in module.
    4. Downloads the SDR++ nightly for Windows (same commit) and drops the module DLL into its modules folder.

    Run from a normal PowerShell prompt:  powershell -ExecutionPolicy Bypass -File windows\build.ps1
    The only step that asks for administrator rights is the one-time PothosSDR install.

.PARAMETER WorkDir
    Where dependencies and build files go. Default: %LOCALAPPDATA%\<module>-build

.PARAMETER OutDir
    Where the ready-to-run SDR++ folder is written. Default: <repo>\dist

.PARAMETER SdrppDir
    Copy the DLL into this existing SDR++ folder instead of downloading the nightly. It must be the CURRENT nightly
    build: a DLL built for one SDR++ version crashes any other version (SDR++ has no plugin ABI check).
#>
param(
    [string]$WorkDir = '',
    [string]$OutDir = '',
    [string]$SdrppDir = ''
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # Invoke-WebRequest is very slow with the progress bar
$Repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
# The module (and DLL) name is the CMake project name
$Module = ([regex]::Match((Get-Content (Join-Path $Repo 'CMakeLists.txt') -Raw), 'project\((\w+)\)')).Groups[1].Value
if (-not $Module) { throw 'Could not read the module name from CMakeLists.txt' }
if (-not $WorkDir) { $WorkDir = Join-Path $env:LOCALAPPDATA "$Module-build" }
if (-not $OutDir) { $OutDir = Join-Path $Repo 'dist' }
$SdrppGit = 'https://github.com/AlexandreRouma/SDRPlusPlus'
$NightlyZip = "$SdrppGit/releases/download/nightly/sdrpp_windows_x64.zip"
$PothosUrl = 'https://downloads.myriadrf.org/builds/PothosSDR/PothosSDR-2020.01.26-vc14-x64.exe'
$PothosDir = 'C:\Program Files\PothosSDR'   # path hard-coded in SDR++'s core/CMakeLists.txt

function Step($msg) { Write-Host "`n==> $msg" -ForegroundColor Cyan }
function Run($exe, [string[]]$argList) {
    & $exe @argList
    if ($LASTEXITCODE -ne 0) { throw "$exe failed with exit code $LASTEXITCODE" }
}
function Require($cmd, $wingetId) {
    if (-not (Get-Command $cmd -ErrorAction SilentlyContinue)) {
        Write-Host "Missing '$cmd'. Install it with:" -ForegroundColor Yellow
        Write-Host "    winget install --id $wingetId -e"
        Write-Host 'then open a new PowerShell window and run this script again.'
        exit 1
    }
}

# ---- 1. Tools ----
Step "Checking build tools ($Module)"
Require git 'Git.Git'
Require cmake 'Kitware.CMake'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = $null
if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
if (-not $vs) {
    Write-Host 'Missing the Visual Studio C++ build tools. Install them with:' -ForegroundColor Yellow
    Write-Host '    winget install --id Microsoft.VisualStudio.2022.BuildTools -e --override "--quiet --wait --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"'
    exit 1
}
Write-Host "Visual Studio: $vs"
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null

# ---- 2. Libraries used by the SDR++ core ----
Step 'PothosSDR (VOLK)'
if (-not (Test-Path (Join-Path $PothosDir 'include\volk\volk.h'))) {
    $exe = Join-Path $WorkDir 'PothosSDR-installer.exe'
    if (-not (Test-Path $exe)) { Invoke-WebRequest -Uri $PothosUrl -OutFile $exe }
    $isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if ($isAdmin) {
        $p = Start-Process -FilePath $exe -ArgumentList '/S' -Wait -PassThru
    }
    else {
        Write-Host 'Installing PothosSDR silently (Windows will ask for administrator rights once)...'
        $p = Start-Process -FilePath $exe -ArgumentList '/S' -Verb RunAs -Wait -PassThru
    }
    if ($p.ExitCode -ne 0 -or -not (Test-Path (Join-Path $PothosDir 'include\volk\volk.h'))) {
        throw "PothosSDR install failed; install $PothosUrl manually into $PothosDir"
    }
}
else { Write-Host 'already installed' }

Step 'vcpkg: fftw3, glfw3, zstd'
$vcpkg = $env:VCPKG_ROOT
if (-not $vcpkg -or -not (Test-Path (Join-Path $vcpkg 'vcpkg.exe'))) {
    $vcpkg = Join-Path $WorkDir 'vcpkg'
    if (-not (Test-Path (Join-Path $vcpkg 'vcpkg.exe'))) {
        if (-not (Test-Path $vcpkg)) { Run git @('clone', '--depth', '1', 'https://github.com/microsoft/vcpkg', $vcpkg) }
        Run (Join-Path $vcpkg 'bootstrap-vcpkg.bat') @('-disableMetrics')
    }
}
Run (Join-Path $vcpkg 'vcpkg.exe') @('install', 'fftw3:x64-windows', 'glfw3:x64-windows', 'zstd:x64-windows')

# ---- 3. SDR++ source at the exact commit the nightly ZIP was built from ----
# The 'nightly' git tag is stale; the ZIP is rebuilt from master. Modules must be compiled against
# the same source as the sdrpp_core.dll they are loaded into, otherwise SDR++ crashes when the
# module is created. The ZIP comes from SDR++'s newest successful CI run that started before the
# ZIP was uploaded.
Step 'Finding the SDR++ commit of the current nightly build'
$api = 'https://api.github.com/repos/AlexandreRouma/SDRPlusPlus'
$hdr = @{ 'User-Agent' = "$Module-build" }
if ($env:GITHUB_TOKEN) { $hdr['Authorization'] = "Bearer $env:GITHUB_TOKEN" }
$asset = (Invoke-RestMethod "$api/releases/tags/nightly" -Headers $hdr).assets | Where-Object { $_.name -eq 'sdrpp_windows_x64.zip' }
$assetTime = [datetime]$asset.updated_at
$runs = (Invoke-RestMethod "$api/actions/workflows/build_all.yml/runs?branch=master&status=success&per_page=50" -Headers $hdr).workflow_runs
$run = $runs | Where-Object { [datetime]$_.created_at -le $assetTime } | Sort-Object { [datetime]$_.created_at } -Descending | Select-Object -First 1
if (-not $run) { throw 'Could not find the SDR++ commit of the nightly build' }
$sha = $run.head_sha
Write-Host "Nightly ZIP uploaded $($asset.updated_at), built from commit $sha"

$src = Join-Path $WorkDir 'SDRPlusPlus'
if (Test-Path $src) { Remove-Item -Recurse -Force $src }
Run git @('init', '-q', $src)
Run git @('-C', $src, 'fetch', '-q', '--depth', '1', $SdrppGit, $sha)
Run git @('-C', $src, 'checkout', '-q', 'FETCH_HEAD')
$commit = $sha.Substring(0, 7)

$mod = Join-Path $src "decoder_modules\$Module"
New-Item -ItemType Directory -Force -Path $mod | Out-Null
Copy-Item -Recurse -Force (Join-Path $Repo 'core') $mod
Copy-Item -Recurse -Force (Join-Path $Repo 'module') $mod
Copy-Item -Force (Join-Path $Repo 'CMakeLists.txt') $mod
Add-Content -Path (Join-Path $src 'CMakeLists.txt') -Value "`nadd_subdirectory(`"decoder_modules/$Module`")"

# Only the core and this module are needed: switch every optional SDR++ module off so no
# hardware SDK has to be installed.
$opts = Select-String -Path (Join-Path $src 'CMakeLists.txt') -Pattern 'option\((OPT_BUILD_\w+)' -AllMatches |
    ForEach-Object { $_.Matches } | ForEach-Object { "-D$($_.Groups[1].Value)=OFF" } | Sort-Object -Unique

Step 'Configure'
$build = Join-Path $WorkDir 'build'
if (Test-Path $build) { Remove-Item -Recurse -Force $build }
# CMAKE_POLICY_VERSION_MINIMUM: SDR++'s bundled libcorrect asks for a CMake version that CMake 4 no longer accepts
# Disable constexpr std::mutex construction to support the older msvcp140.dll used by some SDR++ builds.
Run cmake (@('-S', $src, '-B', $build, '-A', 'x64', "-DCMAKE_TOOLCHAIN_FILE=$vcpkg\scripts\buildsystems\vcpkg.cmake",
             '-DCMAKE_POLICY_VERSION_MINIMUM=3.5', '-DCMAKE_CXX_FLAGS=/D_DISABLE_CONSTEXPR_MUTEX_CONSTRUCTOR /EHsc') + $opts)

Step "Build $Module"
Run cmake @('--build', $build, '--config', 'Release', '--target', $Module, '--parallel')
$dll = Get-ChildItem -Path $build -Recurse -Filter "$Module.dll" | Select-Object -First 1
if (-not $dll) { throw "$Module.dll was not produced" }
Write-Host "Built $($dll.FullName)"

# ---- 4. Package with a matching SDR++ ----
if ($SdrppDir) {
    Step "Installing into $SdrppDir"
    Copy-Item -Force $dll.FullName (Join-Path $SdrppDir 'modules')
    $target = $SdrppDir
}
else {
    Step 'SDR++ nightly for Windows'
    $zip = Join-Path $WorkDir 'sdrpp_windows_x64.zip'
    Invoke-WebRequest -Uri $NightlyZip -OutFile $zip
    $target = Join-Path $OutDir 'sdrpp_windows_x64'
    if (Test-Path $target) { Remove-Item -Recurse -Force $target }
    New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
    Expand-Archive -Path $zip -DestinationPath $OutDir -Force
    if (-not (Test-Path (Join-Path $target 'modules'))) {
        # Archive layout changed: find the folder that holds sdrpp.exe
        $exe = Get-ChildItem -Path $OutDir -Recurse -Filter 'sdrpp.exe' | Select-Object -First 1
        $target = $exe.DirectoryName
    }
    Copy-Item -Force $dll.FullName (Join-Path $target 'modules')
}

Set-Content -Path (Join-Path $target "$($Module)_build.txt") -Value "$Module.dll built against SDR++ commit $sha. Only use it with this SDR++."
Write-Host "`nDone. SDR++ with $($Module): $target (SDR++ commit $commit)" -ForegroundColor Green
Write-Host "Start sdrpp.exe, open Module Manager, pick `"$Module`", give it a name and press `"+`"."
