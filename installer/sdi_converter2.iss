; FastVideo IO-SDI-OMT setup (Inno Setup 7); the program was called SDI Converter 2 before 2.1 and is updated in place (same AppId). Built by installer\build-setup.ps1, which publishes the program
; self-contained (no .NET needed on the target PC), adds the VC++ runtime next to the engine and passes:
;   ISCC /DMyAppVersion=2.0.0.1 /DPayload=<folder> sdi_converter2.iss
; The finished installer lands in ..\publish\.
;
; Layout on the target machine:
;   C:\Program Files\FastVideo IO-SDI-OMT         (an update stays in C:\Program Files\SDI Converter 2) program, engine, OMT libraries, .NET runtime (read only)
;     lanshare\                               LANshare (project OMT-Lanshare), a program of its own that the window switches on and off
;     fastvideo-update.exe                    the update note (project fastvideo_updater)
;   %APPDATA%\SDI Converter 2\channels.json   the channel settings of each user (kept on uninstall)
;   %LOCALAPPDATA%\FastVideoBrowser2          settings of LANshare, shared with the separately installed LANshare (kept on uninstall)
; Not included, installed by the user: Blackmagic Desktop Video (the card driver) and, only for NDI, NDI Tools.

#ifndef MyAppVersion
  #error Build with build-setup.ps1 (it passes MyAppVersion and Payload)
#endif
#ifndef Payload
  #error Build with build-setup.ps1 (it passes MyAppVersion and Payload)
#endif

#define MyAppName "FastVideo IO-SDI-OMT"
#define OldAppName "SDI Converter 2"
#define MyAppExe "fastvideo-io-sdi-omt.exe"
#define OldAppExe "SdiConverter2"
#define LanShareKey "Software\Microsoft\Windows\CurrentVersion\Uninstall\{C7B0E4A2-6F1D-4B7E-9C35-8A21D4F0B6E9}_is1"
#define EngineExe "sdi_converter_engine.exe"

[Setup]
AppId={{B3E61F0A-8C2D-4E57-9A41-6F2D0C7E5B19}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
VersionInfoVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher=Peter Aellig
DefaultDirName={autopf}\{#MyAppName}
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\publish
OutputBaseFilename=FastVideo-IO-SDI-OMT-Setup-{#MyAppVersion}
SetupIconFile=..\gui\Branding\sdi_converter.ico
UninstallDisplayIcon={app}\{#MyAppExe}
UninstallDisplayName={#MyAppName}
LicenseFile=..\LICENSE
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
; A running converter is closed before its files are replaced (its engines end with it).
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"

[CustomMessages]
en.TaskDesktop=Desktop shortcut
de.TaskDesktop=Verknüpfung auf dem Desktop
en.TaskFirewall=Windows Firewall: allow OMT and NDI for the converter engine
de.TaskFirewall=Windows-Firewall: OMT und NDI für die Converter-Engine erlauben
en.TaskShare=Windows Firewall: allow LANshare for the local network (port 8895 and its name)
de.TaskShare=Windows-Firewall: LANshare im lokalen Netz erlauben (Port 8895 und sein Name)
en.TaskLogon=Start FastVideo IO-SDI-OMT when a user logs in (channels marked «Start when the program opens» then start by themselves)
de.TaskLogon=FastVideo IO-SDI-OMT bei der Anmeldung starten (Kanäle mit «Start when the program opens» starten dann von selbst)
en.GroupOther=Other:
de.GroupOther=Weiteres:
en.StartNow=Start FastVideo IO-SDI-OMT
de.StartNow=FastVideo IO-SDI-OMT starten
en.NoDriver=The Blackmagic Desktop Video driver was not found on this PC.%n%nFastVideo IO-SDI-OMT needs it for the DeckLink card. It can be installed afterwards (blackmagicdesign.com, Desktop Video); the converter then finds the card when the ports are refreshed.%n%nContinue anyway?
de.NoDriver=Der Treiber Blackmagic Desktop Video wurde auf diesem PC nicht gefunden.%n%nFastVideo IO-SDI-OMT braucht ihn für die DeckLink-Karte. Er kann auch später installiert werden (blackmagicdesign.com, Desktop Video); der Converter findet die Karte dann beim Aktualisieren der Ports.%n%nTrotzdem weiter?
en.NoWebView=The Microsoft Edge WebView2 runtime was not found on this PC.%n%nFastVideo IO-SDI-OMT shows its window with it. It is part of Windows 11; on Windows 10 install it from Microsoft (WebView2 Runtime, Evergreen) before starting the program.%n%nContinue anyway?
de.NoWebView=Microsoft Edge WebView2 wurde auf diesem PC nicht gefunden.%n%nFastVideo IO-SDI-OMT zeigt damit sein Fenster. Bei Windows 11 ist es dabei; bei Windows 10 bitte vor dem Start von Microsoft installieren (WebView2 Runtime, Evergreen).%n%nTrotzdem weiter?
en.NoNdi=NDI Tools are not installed. OMT works without them; for NDI install NDI Tools from ndi.video/tools.
de.NoNdi=NDI Tools sind nicht installiert. OMT geht auch ohne; für NDI bitte NDI Tools von ndi.video/tools installieren.

[Tasks]
Name: "desktopicon"; Description: "{cm:TaskDesktop}"; GroupDescription: "{cm:GroupOther}"
Name: "firewall"; Description: "{cm:TaskFirewall}"; GroupDescription: "{cm:GroupOther}"
Name: "sharefirewall"; Description: "{cm:TaskShare}"; GroupDescription: "{cm:GroupOther}"
Name: "logon"; Description: "{cm:TaskLogon}"; GroupDescription: "{cm:GroupOther}"; Flags: unchecked

[Files]
Source: "{#Payload}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[InstallDelete]
; the shortcuts under the earlier name
Type: files; Name: "{autoprograms}\{#OldAppName}.lnk"
Type: files; Name: "{autodesktop}\{#OldAppName}.lnk"
; the program file under the earlier name (until 2.1); a running one is closed by CloseApplications
Type: files; Name: "{app}\{#OldAppExe}.exe"
Type: files; Name: "{app}\{#OldAppExe}.dll"
Type: files; Name: "{app}\{#OldAppExe}.pdb"
Type: files; Name: "{app}\{#OldAppExe}.deps.json"
Type: files; Name: "{app}\{#OldAppExe}.runtimeconfig.json"

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#MyAppExe}"; WorkingDir: "{app}"
Name: "{autodesktop}\{#MyAppName}"; Filename: "{app}\{#MyAppExe}"; WorkingDir: "{app}"; Tasks: desktopicon

[Registry]
Root: HKLM; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "{#OldAppName}"; Flags: deletevalue
Root: HKLM; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "{#MyAppName}"; ValueData: """{app}\{#MyAppExe}"""; Flags: uninsdeletevalue; Tasks: logon

[Run]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""{#OldAppName} engine"""; Flags: runhidden; Tasks: firewall
; The engine sends and receives OMT/NDI; one program rule covers both (and their discovery).
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""{#MyAppName} engine"""; Flags: runhidden; Tasks: firewall
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""{#MyAppName} engine"" dir=in action=allow program=""{app}\{#EngineExe}"" profile=any"; Flags: runhidden; Tasks: firewall
; The same rules as the separately installed LANshare; existing ones stay (a changed port).
Filename: "{sys}\WindowsPowerShell\v1.0\powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\lanshare\Firewall.ps1"""; Flags: runhidden; Tasks: sharefirewall
Filename: "{app}\{#MyAppExe}"; Description: "{cm:StartNow}"; WorkingDir: "{app}"; Flags: nowait postinstall skipifsilent runasoriginaluser

[UninstallRun]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""{#MyAppName} engine"""; Flags: runhidden; RunOnceId: "RemoveFirewallRule"

[Code]
function DriverInstalled: Boolean;
begin
  Result := FileExists(ExpandConstant('{commonpf64}\Blackmagic Design\Blackmagic Desktop Video\DeckLinkAPI64.dll')) or
            FileExists(ExpandConstant('{sys}\DeckLinkAPI64.dll'));
end;

function WebView2Installed: Boolean;
var
  V: String;
begin
  Result :=
    (RegQueryStringValue(HKLM, 'SOFTWARE\WOW6432Node\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', V) and (V <> '') and (V <> '0.0.0.0')) or
    (RegQueryStringValue(HKCU, 'Software\Microsoft\EdgeUpdate\Clients\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}', 'pv', V) and (V <> '') and (V <> '0.0.0.0'));
end;

function NdiInstalled: Boolean;
begin
  Result := (GetEnv('NDI_RUNTIME_DIR_V6') <> '') or (GetEnv('NDI_RUNTIME_DIR_V5') <> '') or
            FileExists(ExpandConstant('{commonpf64}\NDI\NDI 6 Tools\Runtime\Processing.NDI.Lib.x64.dll'));
end;

function InitializeSetup: Boolean;
begin
  Result := True;
  if not DriverInstalled and not WizardSilent then
    Result := MsgBox(CustomMessage('NoDriver'), mbConfirmation, MB_YESNO) = IDYES;
  if Result and not WebView2Installed and not WizardSilent then
    Result := MsgBox(CustomMessage('NoWebView'), mbConfirmation, MB_YESNO) = IDYES;
end;

{ Engines and the LANshare of THIS installation left over from a crashed program would keep their files locked. A separately installed LANshare goes on. }
procedure StopLeftovers;
var
  Code: Integer;
  Folder: String;
begin
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM {#EngineExe}', '', SW_HIDE, ewWaitUntilTerminated, Code);
  Folder := ExpandConstant('{app}\');
  StringChangeEx(Folder, '''', '''''', True);
  Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
    '-NoProfile -Command "Get-Process fvb,fvb-media,fastvideo-update -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith(''' +
    Folder + ''', [StringComparison]::OrdinalIgnoreCase) } | Stop-Process -Force; Start-Sleep -Milliseconds 300"',
    '', SW_HIDE, ewWaitUntilTerminated, Code);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Code: Integer;
begin
  if CurUninstallStep <> usUninstall then exit;
  StopLeftovers;
  { The firewall rules stay while the separately installed LANshare needs them. }
  if not RegKeyExists(HKLM, '{#LanShareKey}') then
    Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
      ExpandConstant('-NoProfile -ExecutionPolicy Bypass -File "{app}\lanshare\Firewall.ps1" -Remove'), '', SW_HIDE, ewWaitUntilTerminated, Code);
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then StopLeftovers;
  if (CurStep = ssPostInstall) and not NdiInstalled and not WizardSilent then
    MsgBox(CustomMessage('NoNdi'), mbInformation, MB_OK);
end;
