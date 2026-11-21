<#
.SYNOPSIS
    Builds MPC Virtual Display for Windows (app + display driver) and zips it.

.DESCRIPTION
    Run from a Visual Studio 2022 x64 developer shell (Jenkins calls
    vcvars64.bat first) on a machine with the Windows Driver Kit (WDK):

        windows\build.ps1 [-Sdk <SDK zip or folder>] [-BuildNumber <n>]

    1. App: CMake + MSVC  -> MpcVirtualDisplay.exe (+ the SDK DLLs)
    2. Driver: MSBuild/WDK -> MpcVirtualDisplay.dll; stampinf stamps the INF,
       Inf2Cat makes the catalog
    3. Signing:
         -CertThumbprint  signs the exe, the driver DLL and the catalog with a
                          certificate from the store (e.g. the inMusic one)
         otherwise        signs the driver with a self-signed TEST certificate
                          (created once in CurrentUser\My) and puts its .cer
                          in the package, for machines in test-signing mode
       Either way, Windows 10/11 only loads the driver normally once Microsoft
       has signed it (attestation signing); see the README.
    4. Zip: <OutDir>\MPC-Virtual-Display-<version>-Windows.zip

.PARAMETER Sdk
    A Remote Screen SDK release zip or unzipped folder, with Windows libraries
    (not a "-macos-only" one). Default: the newest zip in
    ..\..\builds\remote-screen-sdk-release\dist (beside this repository).
#>
param(
    [string]$Sdk,
    [string]$OutDir = (Join-Path $PSScriptRoot 'build\dist'),
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [string]$BuildNumber = '0',
    [string]$CertThumbprint,
    [switch]$SkipDriver
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$Here = $PSScriptRoot
$Build = Join-Path $Here 'build'
$Version = "0.1.0.$BuildNumber"
$UmdfVersion = '2.25.0' # Matches UMDF_VERSION_* in driver\MpcVirtualDisplay.vcxproj

function Banner($text) { Write-Host "`n==== $text" }

function Invoke-Native {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$([IO.Path]::GetFileName($Exe)) failed (exit code $LASTEXITCODE)" }
}

# The newest WDK tool with this name (bin\<version>\<arch>\<tool>).
function Find-KitTool([string]$Name, [string]$Arch = 'x64') {
    $kits = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
    $found = Get-ChildItem -Path $kits -Filter $Name -Recurse -ErrorAction SilentlyContinue |
        Where-Object { $_.Directory.Name -eq $Arch } |
        Sort-Object {
            # bin\10.0.22621.0\x64 -> 10.0.22621.0; the old bin\x64 layout sorts last.
            $v = [version]'0.0'
            [void][version]::TryParse($_.Directory.Parent.Name, [ref]$v)
            $v
        } -Descending |
        Select-Object -First 1
    if (-not $found) { throw "$Name not found under $kits. Is the Windows Driver Kit installed?" }
    return $found.FullName
}

function Find-SignTool {
    if ($env:SIGNTOOLPATH -and (Test-Path (Join-Path $env:SIGNTOOLPATH 'signtool.exe'))) {
        return Join-Path $env:SIGNTOOLPATH 'signtool.exe'
    }
    return Find-KitTool 'signtool.exe'
}

#-------------------------------------------------------------------------------
Banner 'Remote Screen SDK'

if (-not $Sdk) {
    $Sdk = Get-ChildItem -Path (Join-Path $Here '..\..\builds\remote-screen-sdk-release\dist') `
                         -Filter 'inmusic-remote-screen-sdk-*.zip' -ErrorAction SilentlyContinue |
           Where-Object { $_.Name -notlike '*-macos-only*' } |
           Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName
    if (-not $Sdk) { throw 'No -Sdk given, and no SDK zip with Windows libraries found in ..\..\builds\remote-screen-sdk-release\dist' }
}

if ($Sdk -like '*.zip') {
    $SdkUnzipped = Join-Path $Build 'sdk'
    if (Test-Path $SdkUnzipped) { Remove-Item -Recurse -Force $SdkUnzipped }
    Expand-Archive -Path $Sdk -DestinationPath $SdkUnzipped
    $Sdk = Get-ChildItem -Path $SdkUnzipped -Directory | Select-Object -First 1 -ExpandProperty FullName
}
$Sdk = (Resolve-Path $Sdk).Path

if (-not (Test-Path (Join-Path $Sdk 'include\inmusic\remote_screen.h'))) { throw "$Sdk is not a Remote Screen SDK" }
if (-not (Test-Path (Join-Path $Sdk 'lib\windows-x64\inmusic_remote_screen.lib'))) {
    throw "$Sdk has no Windows libraries (lib\windows-x64). Build the SDK with BUILD_WINDOWS ticked."
}
Write-Host "Using $Sdk"

#-------------------------------------------------------------------------------
Banner "App ($Configuration, x64)"

$AppBuild = Join-Path $Build 'app'
Invoke-Native cmake @('-S', $Here, '-B', $AppBuild, '-A', 'x64',
                      "-DREMOTE_SCREEN_SDK_DIR=$Sdk", "-DMPCVD_BUILD_NUMBER=$BuildNumber")
Invoke-Native cmake @('--build', $AppBuild, '--config', $Configuration, '--parallel')
$AppOut = Join-Path $AppBuild $Configuration

#-------------------------------------------------------------------------------
$Stage = Join-Path $Build 'package\MPC-Virtual-Display-Windows'
if (Test-Path $Stage) { Remove-Item -Recurse -Force $Stage }
New-Item -ItemType Directory -Force -Path $Stage | Out-Null

foreach ($f in 'MpcVirtualDisplay.exe', 'inmusic_remote_screen.dll', 'libusb-1.0.dll') {
    Copy-Item (Join-Path $AppOut $f) $Stage
}
Copy-Item (Join-Path $Here '..\README.md') $Stage
foreach ($f in 'LICENSE.txt', 'THIRD_PARTY_NOTICES.txt') {
    $p = Join-Path $Sdk $f
    if (Test-Path $p) { Copy-Item $p (Join-Path $Stage "SDK-$f") }
}

$SignTool = $null
$SignArgs = $null
if ($CertThumbprint) {
    $SignTool = Find-SignTool
    $SignArgs = @('sign', '/sha1', $CertThumbprint, '/fd', 'sha256', '/tr', 'http://timestamp.digicert.com', '/td', 'sha256')
    Banner 'Signing the app'
    Invoke-Native $SignTool ($SignArgs + @((Join-Path $Stage 'MpcVirtualDisplay.exe')))
}

if (-not $SkipDriver) {
    Banner "Driver ($Configuration, x64)"

    $MSBuild = (Get-Command msbuild.exe -ErrorAction SilentlyContinue).Source
    if (-not $MSBuild) { throw 'msbuild.exe not found: run from a Visual Studio x64 developer shell.' }
    Invoke-Native $MSBuild @((Join-Path $Here 'driver\MpcVirtualDisplay.vcxproj'), '/nologo', '/m',
                             "/p:Configuration=$Configuration", '/p:Platform=x64')

    $DriverStage = Join-Path $Stage 'driver'
    New-Item -ItemType Directory -Force -Path $DriverStage | Out-Null
    Copy-Item (Join-Path $Build "driver\$Configuration\MpcVirtualDisplay.dll") $DriverStage
    Copy-Item (Join-Path $Here 'driver\MpcVirtualDisplay.inf') $DriverStage
    $Inf = Join-Path $DriverStage 'MpcVirtualDisplay.inf'

    Banner 'Stamping the INF'
    Invoke-Native (Find-KitTool 'stampinf.exe') @('-f', $Inf, '-d', '*', '-a', 'amd64', '-v', $Version, '-u', $UmdfVersion)

    Banner 'Checking the INF'
    # Reported, not fatal: InfVerif's rules change between WDK versions.
    & (Find-KitTool 'infverif.exe') /w /v $Inf
    if ($LASTEXITCODE -ne 0) { Write-Warning "InfVerif reported problems (exit code $LASTEXITCODE)" }

    # Sign the DLL before making the catalog: the catalog holds its hash.
    if (-not $CertThumbprint) {
        Banner 'Test certificate'
        $Subject = 'CN=MPC Virtual Display Test Signing'
        $Cert = Get-ChildItem Cert:\CurrentUser\My |
            Where-Object { $_.Subject -eq $Subject -and $_.NotAfter -gt (Get-Date).AddDays(30) } |
            Select-Object -First 1
        if (-not $Cert) {
            $Cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $Subject `
                        -CertStoreLocation Cert:\CurrentUser\My -NotAfter (Get-Date).AddYears(5)
        }
        Export-Certificate -Cert $Cert -FilePath (Join-Path $DriverStage 'MpcVirtualDisplayTest.cer') | Out-Null
        $SignTool = Find-SignTool
        $SignArgs = @('sign', '/sha1', $Cert.Thumbprint, '/fd', 'sha256')
        Write-Host "Test-signing with $($Cert.Thumbprint)"
    }

    Banner 'Signing the driver'
    Invoke-Native $SignTool ($SignArgs + @((Join-Path $DriverStage 'MpcVirtualDisplay.dll')))
    Invoke-Native (Find-KitTool 'Inf2Cat.exe' 'x86') @("/driver:$DriverStage", '/os:10_X64', '/uselocaltime')
    Invoke-Native $SignTool ($SignArgs + @((Join-Path $DriverStage 'MpcVirtualDisplay.cat')))
}

#-------------------------------------------------------------------------------
Banner 'Zipping'

$Commit = ''
try { $Commit = (& git -C $Here rev-parse --short HEAD 2>$null) } catch { }
$Name = "MPC-Virtual-Display-$Version" + $(if ($Commit) { "-$Commit" } else { '' }) + '-Windows'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$Zip = Join-Path $OutDir "$Name.zip"
if (Test-Path $Zip) { Remove-Item -Force $Zip }
Compress-Archive -Path $Stage -DestinationPath $Zip
Write-Host "Built: $Zip"
