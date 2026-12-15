;===============================================================================
; MpcVirtualDisplay.iss
; Copyright 2026 inMusic Brands
; SPDX-License-Identifier: GPL-3.0-or-later
;===============================================================================
;
; Inno Setup 6 script for the MPC Virtual Display installer. build.ps1 compiles
; it after staging the package, passing:
;
;   /DStageDir=<the staged package>   MpcVirtualDisplay.exe, SDK DLLs, driver\
;   /DAppVersion=<a.b.c.d>
;   /DOutputDir=<folder> /DOutputBaseFilename=<name without .exe>
;   /Smpcvd=<signtool command>        only when signing with a real certificate;
;                                     signs the installer and its uninstaller
;
; The installer copies the app to Program Files, then installs the display
; driver by running "MpcVirtualDisplay.exe --install-driver --quiet" (the same
; code as the tray menu's Install Display Driver). The uninstaller removes the
; driver first, with --uninstall-driver --quiet. Either may ask for a restart.
;
; The driver package in StageDir must already be signed. For it to load on a
; normal PC that means signed by Microsoft (attestation signing): see the
; "Microsoft driver signing" step in build.ps1. A test-signed package also
; includes driver\MpcVirtualDisplayTest.cer, and then the installer offers to
; trust that certificate (for test PCs in test-signing mode only).

#ifndef StageDir
  #error StageDir must be defined: build.ps1 passes it
#endif
#ifndef AppVersion
  #define AppVersion "0.1.0.0"
#endif
#ifndef OutputDir
  #define OutputDir "."
#endif
#ifndef OutputBaseFilename
  #define OutputBaseFilename "MPC-Virtual-Display-" + AppVersion + "-Windows-Setup"
#endif

#define AppName     "MPC Virtual Display"
#define AppExe      "MpcVirtualDisplay.exe"
#define HaveDriver  FileExists(StageDir + "\driver\MpcVirtualDisplay.inf")
#define HaveTestCert FileExists(StageDir + "\driver\MpcVirtualDisplayTest.cer")
#define TestCertSubject "MPC Virtual Display Test Signing"

; Exit code of --install-driver / --uninstall-driver when Windows must restart.
#define RebootRequired 3010

;===============================================================================

[Setup]
AppId={{6C1F4E2A-8B57-4D0E-9A3C-5F2D7E81B4A9}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
VersionInfoVersion={#AppVersion}
AppPublisher=inMusic Brands
AppPublisherURL=https://www.akaipro.com
UninstallDisplayName={#AppName}
UninstallDisplayIcon={app}\{#AppExe}

DefaultDirName={autopf}\Akai Pro\{#AppName}
DisableProgramGroupPage=yes
DisableDirPage=auto

; Program Files and the driver both need administrator rights.
PrivilegesRequired=admin
; "x64" rather than "x64compatible" so that Inno Setup releases before 6.3 work.
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
; IddCx 1.4 and synthetic touch input: Windows 10 1809 or later.
MinVersion=10.0.17763

; The tray app holds the driver open: it must not be running while we install.
AppMutex=Local\MpcVirtualDisplay.SingleInstance
CloseApplications=yes
RestartApplications=no

OutputDir={#OutputDir}
OutputBaseFilename={#OutputBaseFilename}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
SetupIconFile=..\app\AppIcon.ico

#ifdef Sign
; build.ps1 defines the "mpcvd" sign tool (ISCC /S) when given -CertThumbprint.
SignTool=mpcvd
SignedUninstaller=yes
#endif

[Tasks]
Name: "autostart"; Description: "Start {#AppName} when I sign in"
#if HaveTestCert
Name: "trusttestcert"; Description: "Trust the driver's TEST certificate (test PCs in test-signing mode only)"
#endif

[Files]
Source: "{#StageDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{commonstartup}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: autostart

[Run]
; Started as the signed-in user, not as the administrator running Setup.
Filename: "{app}\{#AppExe}"; Description: "Start {#AppName}"; Flags: nowait postinstall skipifsilent runasoriginaluser

;===============================================================================

[Code]

var
  RestartNeeded: Boolean;
  UninstallRestartNeeded: Boolean;

// Runs the app's driver tool ("--install-driver" or "--uninstall-driver")
// without any UI and returns its exit code (or -1 if it could not be run).
function RunDriverTool(const Command: String): Integer;
var
  Code: Integer;
begin
  if Exec(ExpandConstant('{app}\{#AppExe}'), Command + ' --quiet', '', SW_HIDE,
          ewWaitUntilTerminated, Code) then
    Result := Code
  else
    Result := -1;
end;

#if HaveTestCert
procedure RunCertUtil(const Params: String);
var
  Code: Integer;
begin
  Exec(ExpandConstant('{sys}\certutil.exe'), Params, '', SW_HIDE, ewWaitUntilTerminated, Code);
end;
#endif

procedure CurStepChanged(CurStep: TSetupStep);
var
  Code: Integer;
begin
  if CurStep <> ssPostInstall then
    exit;

#if HaveTestCert
  if WizardIsTaskSelected('trusttestcert') then
  begin
    WizardForm.StatusLabel.Caption := 'Trusting the test certificate...';
    RunCertUtil('-f -addstore Root "' + ExpandConstant('{app}\driver\MpcVirtualDisplayTest.cer') + '"');
    RunCertUtil('-f -addstore TrustedPublisher "' + ExpandConstant('{app}\driver\MpcVirtualDisplayTest.cer') + '"');
  end;
#endif

#if HaveDriver
  WizardForm.StatusLabel.Caption := 'Installing the display driver...';
  Code := RunDriverTool('--install-driver');
  if Code = {#RebootRequired} then
    RestartNeeded := True
  else if Code <> 0 then
    SuppressibleMsgBox('The MPC Virtual Display driver could not be installed (error ' + IntToStr(Code) + ').' + #13#10#13#10 +
                       'The app is installed, but cannot show a display until the driver is. ' +
                       'If this is a test build, Windows must be in test-signing mode and trust the test certificate (see the README). ' +
                       'You can try again from the app''s menu: Install Display Driver.',
                       mbError, MB_OK, IDOK);
#endif
end;

function NeedRestart(): Boolean;
begin
  Result := RestartNeeded;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  // usUninstall comes before any files are removed: the app is still there to
  // remove the driver.
  if CurUninstallStep <> usUninstall then
    exit;

  if FileExists(ExpandConstant('{app}\driver\MpcVirtualDisplay.inf')) then
    if RunDriverTool('--uninstall-driver') = {#RebootRequired} then
      UninstallRestartNeeded := True;

#if HaveTestCert
  // Only present if this was a test build; harmless if never trusted.
  RunCertUtil('-delstore Root "{#TestCertSubject}"');
  RunCertUtil('-delstore TrustedPublisher "{#TestCertSubject}"');
#endif
end;

function UninstallNeedRestart(): Boolean;
begin
  Result := UninstallRestartNeeded;
end;
