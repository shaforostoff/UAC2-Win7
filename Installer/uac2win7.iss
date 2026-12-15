; The UAC2-Win7 installer. Build it with build.ps1, which builds everything this script
; packs; ISCC on its own works only once that has run.
;
; Copyright (c) 2026, the UAC2-Win7 contributors. BSD licence, see LICENSE-bsd.txt.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#define Root ".."

[Setup]
AppId={{7E3B1A5C-4F2D-4C8E-9A61-2D5B8C0F3E94}
AppName=UAC2-Win7
AppVersion={#AppVersion}
AppVerName=UAC2-Win7 {#AppVersion}
AppPublisher=UAC2-Win7 contributors
DefaultDirName={autopf}\UAC2-Win7
DefaultGroupName=UAC2-Win7
UninstallDisplayName=UAC2-Win7 ASIO driver
PrivilegesRequired=admin
MinVersion=6.1
ArchitecturesAllowed=x86compatible x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
LicenseFile={#Root}\LICENSE-bsd.txt
InfoBeforeFile=before-install.txt
OutputDir=Output
OutputBaseFilename=UAC2-Win7-{#AppVersion}-setup
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Tasks]
Name: bind; Description: "Bind connected UAC2 devices to libusbK (adds a driver certificate, see above)"

[Files]
; The 32-bit driver, with the libusbK.dll it loads: COM loads an in-process server with its
; own folder searched first, so the driver works before any device is bound.
Source: "{#Root}\Driver\Release\bin\asiouac2.dll"; DestDir: "{app}\x86"; Flags: ignoreversion regserver 32bit
Source: "{#Root}\libusbK-dev-kit\bin\dll\x86\libusbK.dll"; DestDir: "{app}\x86"; Flags: ignoreversion
; The 64-bit driver, on 64-bit Windows.
Source: "{#Root}\Driver\Release\bin64\asiouac264.dll"; DestDir: "{app}\x64"; Flags: ignoreversion regserver 64bit; Check: Is64BitInstallMode
Source: "{#Root}\libusbK-dev-kit\bin\dll\amd64\libusbK.dll"; DestDir: "{app}\x64"; Flags: ignoreversion; Check: Is64BitInstallMode
; Tools, all 32-bit.
Source: "{#Root}\uac2bind\Release\bin\uac2bind.exe"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "{#Root}\uac2probe\Release\bin\uac2probe.exe"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "{#Root}\uac2play\Release\bin\uac2play.exe"; DestDir: "{app}\tools"; Flags: ignoreversion
Source: "{#Root}\libusbK-dev-kit\bin\dll\x86\libusbK.dll"; DestDir: "{app}\tools"; Flags: ignoreversion
; Documents and licences. libwdi is LGPL v3: its licence and the patch applied to it go along.
Source: "{#Root}\README.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Root}\LICENSE-bsd.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "build\libwdi-1.5.1\COPYING"; DestDir: "{app}\licences\libwdi"; Flags: ignoreversion
Source: "build\libwdi-1.5.1\COPYING-LGPL"; DestDir: "{app}\licences\libwdi"; Flags: ignoreversion
Source: "libwdi\libwdi-1.5.1.patch"; DestDir: "{app}\licences\libwdi"; Flags: ignoreversion
Source: "libwdi\README.md"; DestDir: "{app}\licences\libwdi"; Flags: ignoreversion
Source: "{#Root}\libusbK-dev-kit\license\*.txt"; DestDir: "{app}\licences\libusbK"; Flags: ignoreversion

[Icons]
Name: "{group}\Bind a UAC2 device to libusbK"; Filename: "{app}\tools\uac2bind.exe"; Parameters: "install --pause"; WorkingDir: "{app}\tools"
Name: "{group}\README"; Filename: "{app}\README.md"
Name: "{group}\Uninstall UAC2-Win7"; Filename: "{uninstallexe}"

[UninstallDelete]
Type: files; Name: "{app}\uac2bind.log"

[Code]
procedure CurStepChanged(CurStep: TSetupStep);
var
  ResultCode: Integer;
  Log, Msg: String;
begin
  if (CurStep <> ssPostInstall) or not WizardIsTaskSelected('bind') then
    Exit;
  Log := ExpandConstant('{app}\uac2bind.log');
  WizardForm.StatusLabel.Caption := 'Binding UAC2 devices to libusbK (this can take a minute)...';
  if not Exec(ExpandConstant('{app}\tools\uac2bind.exe'), 'install --log "' + Log + '"',
    ExpandConstant('{app}\tools'), SW_HIDE, ewWaitUntilTerminated, ResultCode) then
  begin
    SuppressibleMsgBox('Could not run uac2bind: ' + SysErrorMessage(ResultCode), mbError, MB_OK, IDOK);
    Exit;
  end;
  case ResultCode of
    0: Exit;
    2: Msg := 'No UAC2 device was found to bind.' + #13#10#13#10 +
        'Plug the device in, put it in UAC2 mode, then run "Bind a UAC2 device to libusbK" from the Start menu.';
    3: Msg := 'Some UAC2 devices already have another driver and were left on it.' + #13#10#13#10 +
        'Details: ' + Log;
  else
    Msg := 'Binding a UAC2 device to libusbK failed.' + #13#10#13#10 + 'Details: ' + Log;
  end;
  SuppressibleMsgBox(Msg, mbInformation, MB_OK, IDOK);
end;
