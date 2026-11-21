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
    4. Microsoft driver signing: Windows 10/11 only loads the driver normally
       once Microsoft has signed it (attestation signing). With
       -CertThumbprint this makes the signed CAB to submit to Microsoft;
       -SignedDriver then packages the driver Microsoft sends back. Submitting
       is manual for now; see "MICROSOFT DRIVER SIGNING" below and the README.
    5. Zip:       <OutDir>\MPC-Virtual-Display-<version>-<commit>-Windows.zip
    6. Installer: <OutDir>\MPC-Virtual-Display-<version>-<commit>-Windows-Setup.exe
                  (Inno Setup 6; installer\MpcVirtualDisplay.iss)

.PARAMETER Sdk
    A Remote Screen SDK release zip or unzipped folder, with Windows libraries
    (not a "-macos-only" one). Default: the newest zip in
    ..\..\builds\remote-screen-sdk-release\dist (beside this repository).

.PARAMETER SignedDriver
    The Microsoft-signed driver package downloaded from Partner Center (its zip,
    or a folder) for this driver version. Its INF, DLL and catalog replace the
    ones just built, and the package then needs no test certificate.

.PARAMETER Installer
    Auto (default): build the installer if Inno Setup 6 is installed, else warn.
    Yes: Inno Setup is required (Jenkins). No: no installer.
#>
param(
    [string]$Sdk,
    [string]$OutDir = (Join-Path $PSScriptRoot 'build\dist'),
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [string]$BuildNumber = '0',
    [string]$CertThumbprint,
    [string]$SignedDriver,
    [ValidateSet('Auto', 'Yes', 'No')][string]$Installer = 'Auto',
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

# ISCC.exe (Inno Setup 6), or $null.
function Find-Iscc {
    $candidates = @()
    if ($env:INNO_DIR) { $candidates += Join-Path $env:INNO_DIR 'ISCC.exe' }
    $candidates += Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe'
    $candidates += Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe'
    foreach ($c in $candidates) { if (Test-Path $c) { return $c } }
    $cmd = Get-Command ISCC.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    return $null
}

function Find-SignTool {
    if ($env:SIGNTOOLPATH -and (Test-Path (Join-Path $env:SIGNTOOLPATH 'signtool.exe'))) {
        return Join-Path $env:SIGNTOOLPATH 'signtool.exe'
    }
    return Find-KitTool 'signtool.exe'
}

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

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

    #===========================================================================
    # MICROSOFT DRIVER SIGNING (attestation)  <-- the step still to finish
    #
    # Our signature (above) is not enough: 64-bit Windows 10/11 only loads the
    # driver, outside test-signing mode, once Microsoft has signed it. For a
    # driver like this one (no hardware, no WHQL tests) that is "attestation
    # signing", through the inMusic Partner Center (hardware dashboard) account:
    #
    #   a. Put the driver package (INF, DLL, catalog, signed by us) in a CAB and
    #      sign the CAB with the inMusic EV certificate, which must be registered
    #      with the Partner Center account.            Done below (-CertThumbprint).
    #   b. Submit the CAB to Partner Center for "attestation" signing.
    #   c. Wait for Microsoft (minutes to hours) and download the signed package.
    #   d. Package Microsoft's files instead of ours.  Done below (-SignedDriver).
    #
    # Today b and c are manual: take the CAB from the build's artifacts, submit
    # it in Partner Center (Hardware > Submit new hardware; requested signature:
    # Windows 10 and 11 x64), download the signed zip, and build again with
    # -SignedDriver <that zip>. Microsoft's signature covers exactly the files
    # submitted, so re-submit whenever the driver (or its INF version) changes.
    #
    # The commented-out code after the CAB automates b and c with the Partner
    # Center hardware dashboard API. It is a scaffold, not tested: check it
    # against Microsoft's "Hardware dashboard API" documentation, fill in the
    # TODOs, and provide the credentials (an Azure AD application added to the
    # Partner Center account with the Manager role; on Jenkins, through
    # withCredentials, never in the job configuration).
    #===========================================================================

    $Cab = $null
    if ($CertThumbprint -and -not $SignedDriver) {
        Banner 'Driver CAB for Microsoft attestation signing'

        $Cab = Join-Path $OutDir "MPC-Virtual-Display-$Version-Driver.cab"
        $Ddf = Join-Path $Build 'driver.ddf'
        $lines = @(
            '.OPTION EXPLICIT'
            '.Set CabinetFileCountThreshold=0'
            '.Set FolderFileCountThreshold=0'
            '.Set FolderSizeThreshold=0'
            '.Set MaxCabinetSize=0'
            '.Set MaxDiskFileCount=0'
            '.Set MaxDiskSize=0'
            '.Set CompressionType=MSZIP'
            '.Set Cabinet=on'
            '.Set Compress=on'
            '.Set InfFileName=NUL'
            '.Set RptFileName=NUL'
            ".Set CabinetNameTemplate=$([IO.Path]::GetFileName($Cab))"
            ".Set DiskDirectoryTemplate=`"$OutDir`""
            # Partner Center wants each driver in its own folder in the CAB.
            '.Set DestinationDir=MpcVirtualDisplay'
        )
        foreach ($f in 'MpcVirtualDisplay.inf', 'MpcVirtualDisplay.dll', 'MpcVirtualDisplay.cat') {
            $lines += "`"$(Join-Path $DriverStage $f)`""
        }
        Set-Content -Path $Ddf -Value $lines -Encoding Ascii
        Invoke-Native makecab.exe @('/F', $Ddf)
        Invoke-Native $SignTool ($SignArgs + @($Cab))
        Write-Host "Submit to Partner Center for attestation signing: $Cab"

        # ---- b and c: Partner Center submission (scaffold; not enabled) ---------
        #
        # if ($env:PARTNER_CENTER_CLIENT_ID) {
        #     Banner 'Microsoft attestation signing (Partner Center)'
        #
        #     function Get-PartnerCenterHeaders {
        #         # Tokens last about an hour: call again while polling.
        #         $token = (Invoke-RestMethod -Method Post `
        #             -Uri "https://login.microsoftonline.com/$($env:PARTNER_CENTER_TENANT_ID)/oauth2/token" `
        #             -Body @{
        #                 grant_type    = 'client_credentials'
        #                 client_id     = $env:PARTNER_CENTER_CLIENT_ID
        #                 client_secret = $env:PARTNER_CENTER_CLIENT_SECRET
        #                 resource      = 'https://manage.devcenter.microsoft.com'
        #             }).access_token
        #         return @{ Authorization = "Bearer $token" }
        #     }
        #     $api = 'https://manage.devcenter.microsoft.com/v2.0/my/hardware'
        #
        #     # 1. A product for this driver version.
        #     $product = Invoke-RestMethod -Method Post -Uri "$api/products" -Headers (Get-PartnerCenterHeaders) `
        #         -ContentType 'application/json' -Body (@{
        #             productName         = "MPC Virtual Display $Version"
        #             testHarness         = 'Attestation'
        #             announcementDate    = (Get-Date).ToString('yyyy-MM-ddTHH:mm:ss')
        #             deviceType          = 'internalExternal'
        #             firmwareVersion     = '0'
        #             isTestSign          = $false
        #             isFlightSign        = $false
        #             # TODO: the signature names Partner Center lists for Windows 10 (1809+) and 11, x64.
        #             requestedSignatures = @('WINDOWS_v100_X64_RS5_FULL')
        #         } | ConvertTo-Json)
        #
        #     # 2. A submission: upload the CAB to the URL it gives, then commit it.
        #     $submission = Invoke-RestMethod -Method Post -Uri "$api/products/$($product.id)/submissions" `
        #         -Headers (Get-PartnerCenterHeaders) -ContentType 'application/json' `
        #         -Body (@{ name = "MPC Virtual Display $Version"; type = 'initial' } | ConvertTo-Json)
        #     $uploadUrl = ($submission.downloads.items | Where-Object { $_.type -eq 'initialPackage' }).url
        #     Invoke-RestMethod -Method Put -Uri $uploadUrl -InFile $Cab -Headers @{ 'x-ms-blob-type' = 'BlockBlob' }
        #     Invoke-RestMethod -Method Post -Uri "$api/products/$($product.id)/submissions/$($submission.id)/commit" `
        #         -Headers (Get-PartnerCenterHeaders)
        #
        #     # 3. Wait for Microsoft to sign it.
        #     $deadline = (Get-Date).AddHours(3)
        #     do {
        #         if ((Get-Date) -gt $deadline) { throw 'Partner Center signing did not finish in time' }
        #         Start-Sleep -Seconds 120
        #         $submission = Invoke-RestMethod -Headers (Get-PartnerCenterHeaders) `
        #             -Uri "$api/products/$($product.id)/submissions/$($submission.id)"
        #         $status = $submission.workflowStatus
        #         Write-Host "Partner Center: $($status.currentStep) / $($status.state)"
        #         if ($status.state -eq 'failed') { throw "Partner Center signing failed: $($status.messages -join '; ')" }
        #     } until ($status.currentStep -eq 'finalizeIngestion' -and $status.state -eq 'completed')
        #
        #     # 4. Download the signed package; step d below packages it.
        #     $signedUrl = ($submission.downloads.items | Where-Object { $_.type -eq 'signedPackage' }).url
        #     $SignedDriver = Join-Path $Build 'driver-microsoft-signed.zip'
        #     Invoke-WebRequest -Uri $signedUrl -OutFile $SignedDriver
        # }
    }

    # ---- d: package the Microsoft-signed driver -------------------------------
    if ($SignedDriver) {
        Banner "Using the Microsoft-signed driver: $SignedDriver"

        $signedDir = $SignedDriver
        if ($SignedDriver -like '*.zip') {
            $signedDir = Join-Path $Build 'driver-microsoft-signed'
            if (Test-Path $signedDir) { Remove-Item -Recurse -Force $signedDir }
            Expand-Archive -Path $SignedDriver -DestinationPath $signedDir
        }
        $signedInf = Get-ChildItem -Path $signedDir -Filter 'MpcVirtualDisplay.inf' -Recurse | Select-Object -First 1
        if (-not $signedInf) { throw "No MpcVirtualDisplay.inf in $SignedDriver" }
        foreach ($f in 'MpcVirtualDisplay.inf', 'MpcVirtualDisplay.dll', 'MpcVirtualDisplay.cat') {
            $p = Join-Path $signedInf.DirectoryName $f
            if (-not (Test-Path $p)) { throw "$f is missing from $SignedDriver" }
            Copy-Item -Force $p $DriverStage
        }
        $testCer = Join-Path $DriverStage 'MpcVirtualDisplayTest.cer'
        if (Test-Path $testCer) { Remove-Item -Force $testCer }

        $signedVersion = (Select-String -Path (Join-Path $DriverStage 'MpcVirtualDisplay.inf') -Pattern '^\s*DriverVer\s*=' |
                          Select-Object -First 1).Line
        Write-Host "Microsoft-signed driver: $signedVersion (this build: $Version)"
    }
}

#-------------------------------------------------------------------------------
Banner 'Zipping'

$Commit = ''
try { $Commit = (& git -C $Here rev-parse --short HEAD 2>$null) } catch { }
$Name = "MPC-Virtual-Display-$Version" + $(if ($Commit) { "-$Commit" } else { '' }) + '-Windows'
$Zip = Join-Path $OutDir "$Name.zip"
if (Test-Path $Zip) { Remove-Item -Force $Zip }
Compress-Archive -Path $Stage -DestinationPath $Zip
Write-Host "Built: $Zip"

#-------------------------------------------------------------------------------
if ($Installer -ne 'No') {
    Banner 'Installer'

    $Iscc = Find-Iscc
    if (-not $Iscc) {
        if ($Installer -eq 'Yes') { throw 'Inno Setup 6 (ISCC.exe) not found. Install it, or set INNO_DIR.' }
        Write-Warning 'Inno Setup 6 (ISCC.exe) not found: no installer. Install it, or set INNO_DIR.'
    } else {
        $IsccArgs = @("/DStageDir=$Stage", "/DAppVersion=$Version",
                      "/DOutputDir=$OutDir", "/DOutputBaseFilename=$Name-Setup")
        if ($CertThumbprint) {
            # Signs the installer and its uninstaller. ISCC expands $q to a
            # quote and $f to the file to sign.
            $IsccArgs += '/DSign'
            $IsccArgs += '/Smpcvd=$q' + $SignTool + '$q ' + ($SignArgs -join ' ') + ' $f'
        }
        $IsccArgs += Join-Path $Here 'installer\MpcVirtualDisplay.iss'
        Invoke-Native $Iscc $IsccArgs
        Write-Host "Built: $(Join-Path $OutDir "$Name-Setup.exe")"
    }
}
