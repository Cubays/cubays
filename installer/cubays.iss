; Cubays setup (Inno Setup 6). Build: installer\build-installer.ps1 (needs dist\ from scripts\build.ps1).
;
; What it places:
;   Cubays.dll (the stub)      -> <Shared Components>\Cubays.dll   (needs admin; Cubase closed)
;   CubaysCore.dll, ui.dll,    -> %APPDATA%\Cubays\runtime\...
;   licenses, CHANGELOG*.md
;   uninstaller + license text -> %ProgramFiles%\Cubays
; Cubase's own program folder is never written. No registry value of Cubase or Steinberg is written; the only registry
; entry is the standard Windows "Apps" uninstall key that Inno Setup creates for this program.
;
; Command-line switches (silent / scripted installs and tests):
;   /SHAREDDIR=<dir>  stub folder (default: the Shared Components folder named by HKLM\SOFTWARE\Steinberg\Shared Components\Path)
;   /DATADIR=<dir>    replaces %APPDATA%\Cubays        /LOCALDIR=<dir>  replaces %LOCALAPPDATA%\Cubays
;   /CUBASEDIR=<dir>  the Cubase 16 folder to check (default: found under Program Files\Steinberg)
;   uninstall (silent): /REMOVEDATA also removes the data; without it the data is kept
; The chosen folders are recorded in {app}\cubays-paths.ini so that the uninstaller removes what this setup placed.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef DistDir
  #define DistDir "..\dist"
#endif
#ifdef TestBuild
  #define Suffix "-test"
#else
  #define Suffix ""
#endif
#ifndef OutDir
  #define OutDir "out"
#endif

[Setup]
AppId={{6F1D2B7A-3C54-4E0B-9A1E-7B0C5D9E2A41}
AppName=Cubays
AppVersion={#AppVersion}
AppVerName=Cubays {#AppVersion}
AppPublisher=Cubays
AppPublisherURL=https://github.com/Cubays/cubays
AppSupportURL=https://github.com/Cubays/cubays/issues
DefaultDirName={autopf}\Cubays
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=admin
#ifdef TestBuild
PrivilegesRequiredOverridesAllowed=commandline
#endif
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
LicenseFile=..\LICENSE
OutputDir={#OutDir}
OutputBaseFilename=Cubays-Setup-{#AppVersion}{#Suffix}
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=Cubays {#AppVersion}
VersionInfoVersion={#AppVersion}
VersionInfoCompany=Cubays
VersionInfoDescription=Cubays setup
MinVersion=10.0

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
; the stub: Cubase loads it from Shared Components as a "Service" component
Source: "{#DistDir}\SharedComponents\Cubays.dll"; DestDir: "{code:SharedDir}"; Flags: ignoreversion
; the core and the Settings -> Mods page
Source: "{#DistDir}\runtime\CubaysCore.dll"; DestDir: "{code:DataDir}\runtime"; Flags: ignoreversion
Source: "{#DistDir}\runtime\ui\ui.dll"; DestDir: "{code:DataDir}\runtime\ui"; Flags: ignoreversion
Source: "{#DistDir}\runtime\licenses\*"; DestDir: "{code:DataDir}\runtime\licenses"; Flags: ignoreversion
; the changelog of this version (Settings > Mods > Cubays > Changelog)
Source: "{#DistDir}\runtime\CHANGELOG.md"; DestDir: "{code:DataDir}\runtime"; Flags: ignoreversion
Source: "{#DistDir}\runtime\CHANGELOG.zh-CN.md"; DestDir: "{code:DataDir}\runtime"; Flags: ignoreversion
; the license texts next to the uninstaller
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE-EXCEPTION"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\THIRD_PARTY_NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion

[UninstallDelete]
; always: what the installer placed and what Cubase rebuilds from it
Type: filesandordirs; Name: "{code:DataDir}\runtime"
Type: filesandordirs; Name: "{code:LocalDir}\runtime"
Type: filesandordirs; Name: "{code:LocalDir}\shadow"
Type: files; Name: "{app}\cubays-paths.ini"

[Code]
var
  CubasePage: TInputDirWizardPage;
  PathsLoaded: Boolean;
  UPaths: array[0..2] of String;   // uninstall: shared, data, local
  KeepData: Boolean;

function CmdParam(const Name: String): String;
begin
  Result := ExpandConstant('{param:' + Name + '|}');
end;

function SharedComponentsDir: String;
begin
  Result := '';
  if not RegQueryStringValue(HKLM64, 'SOFTWARE\Steinberg\Shared Components', 'Path', Result) then
    Result := '';
  if Result = '' then
    Result := ExpandConstant('{commoncf64}') + '\Steinberg\Shared Components';
end;

// Installer and uninstaller both land here; the uninstaller answers from the record written at install time.
function SharedDir(Param: String): String;
begin
  if PathsLoaded then Result := UPaths[0]
  else begin
    Result := Trim(CmdParam('SHAREDDIR'));
    if Result = '' then Result := SharedComponentsDir;
  end;
end;

function DataDir(Param: String): String;
begin
  if PathsLoaded then Result := UPaths[1]
  else begin
    Result := Trim(CmdParam('DATADIR'));
    if Result = '' then Result := ExpandConstant('{userappdata}') + '\Cubays';
  end;
end;

function LocalDir(Param: String): String;
begin
  if PathsLoaded then Result := UPaths[2]
  else begin
    Result := Trim(CmdParam('LOCALDIR'));
    if Result = '' then Result := ExpandConstant('{localappdata}') + '\Cubays';
  end;
end;

function HasSwitch(const Name: String): Boolean;
var
  I: Integer;
begin
  Result := False;
  for I := 1 to ParamCount do
    if CompareText(ParamStr(I), Name) = 0 then Result := True;
end;

// True when Cubase / Nuendo has the stub loaded: the file cannot be opened for writing then. (A running Cubase that has not
// loaded it, as before the first install, does not block anything; it just has to be restarted.)
function StubInUse(const Dir: String): Boolean;
var
  Code: Integer;
  F: String;
begin
  Result := False;
  F := Dir + '\Cubays.dll';
  if not FileExists(F) then Exit;
  StringChangeEx(F, '''', '''''', True);      // a quote inside a PowerShell single-quoted string
  if not Exec(ExpandConstant('{sys}\WindowsPowerShell\v1.0\powershell.exe'),
      '-NoProfile -NonInteractive -Command "try { $s = [IO.File]::Open(''' + F + ''', ''Open'', ''ReadWrite'', ''None''); $s.Close(); exit 0 } catch { exit 1 }"',
      '', SW_HIDE, ewWaitUntilTerminated, Code) then
    Code := 0;
  Result := Code = 1;
end;

function FindCubase16: String;
var
  Cand: array[0..1] of String;
  I: Integer;
begin
  Result := '';
  Cand[0] := ExpandConstant('{autopf64}') + '\Steinberg\Cubase 16';
  Cand[1] := ExpandConstant('{autopf32}') + '\Steinberg\Cubase 16';
  for I := 0 to 1 do
    if FileExists(Cand[I] + '\Cubase 16.exe') then begin
      Result := Cand[I];
      Exit;
    end;
end;

function CubaseVersion(const Dir: String): String;
var
  S: String;
begin
  if GetVersionNumbersString(Dir + '\Cubase 16.exe', S) then Result := S else Result := '';
end;

procedure InitializeWizard;
var
  Found: String;
begin
  Found := Trim(CmdParam('CUBASEDIR'));
  if Found = '' then Found := FindCubase16;
  if Found = '' then Found := ExpandConstant('{autopf64}') + '\Steinberg\Cubase 16';   // not found: the user browses, or confirms
  CubasePage := CreateInputDirPage(wpLicense, 'Cubase 16',
    'Where is Cubase 16 installed?',
    'Cubays works with Cubase 16. Setup only looks at this folder to check the version; it does not write there. ' +
    'The one program file Cubays adds to the system goes to the Steinberg Shared Components folder, which is why ' +
    'setup needs administrator rights.' + #13#10 + #13#10 + 'Select the Cubase 16 folder (the one that contains "Cubase 16.exe"), then click Next.',
    False, '');
  CubasePage.Add('');
  CubasePage.Values[0] := Found;
end;

// a silent / scripted install does not ask
function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := (PageID = CubasePage.ID) and WizardSilent;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Dir, Ver: String;
begin
  Result := True;
  if CurPageID = CubasePage.ID then begin
    Dir := RemoveBackslashUnlessRoot(Trim(CubasePage.Values[0]));
    if not FileExists(Dir + '\Cubase 16.exe') then begin
      Result := SuppressibleMsgBox('"Cubase 16.exe" was not found in this folder.' + #13#10 +
        'Cubays is made for Cubase 16 and does nothing without it. Install anyway?', mbConfirmation, MB_YESNO, IDNO) = IDYES;
    end else begin
      Ver := CubaseVersion(Dir);
      if (Ver <> '') and (Copy(Ver, 1, 3) <> '16.') then
        Result := SuppressibleMsgBox('This is Cubase ' + Ver + ', not version 16.' + #13#10 +
          'Cubays only supports Cubase 16 and will stay inactive in other versions. Install anyway?',
          mbConfirmation, MB_YESNO, IDNO) = IDYES;
    end;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  while StubInUse(SharedDir('')) do
    if SuppressibleMsgBox('Cubase (or Nuendo) is using the Cubays component. Close it so that setup can replace it, then click Retry.',
        mbError, MB_RETRYCANCEL, IDCANCEL) = IDCANCEL then begin
      Result := 'Close Cubase and run setup again.';
      Exit;
    end;
  ForceDirectories(SharedDir(''));
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Ini: String;
begin
  if CurStep = ssPostInstall then begin
    // what was placed where, for the uninstaller (also covers a different elevated account or the test switches)
    Ini := ExpandConstant('{app}\cubays-paths.ini');
    SetIniString('paths', 'shared', SharedDir(''), Ini);
    SetIniString('paths', 'data', DataDir(''), Ini);
    SetIniString('paths', 'local', LocalDir(''), Ini);
  end;
end;

// ---------------------------------------------------------------- uninstall


function InitializeUninstall: Boolean;
var
  Ini: String;
  Btn: Integer;
begin
  Result := True;
  Ini := ExpandConstant('{app}\cubays-paths.ini');
  UPaths[0] := GetIniString('paths', 'shared', SharedComponentsDir, Ini);
  UPaths[1] := GetIniString('paths', 'data', ExpandConstant('{userappdata}') + '\Cubays', Ini);
  UPaths[2] := GetIniString('paths', 'local', ExpandConstant('{localappdata}') + '\Cubays', Ini);
  PathsLoaded := True;
  while StubInUse(UPaths[0]) do
    if SuppressibleMsgBox('Cubase (or Nuendo) is using the Cubays component. Close it so that it can be removed, then click Retry.',
        mbError, MB_RETRYCANCEL, IDCANCEL) = IDCANCEL then begin
      Result := False;
      Exit;
    end;
  if UninstallSilent then begin
    // silent uninstall: keep the data unless /REMOVEDATA is given
    KeepData := not HasSwitch('/REMOVEDATA');
    Exit;
  end;
  Btn := MsgBox('Cubays itself (the Cubase component, the core and the Settings page) will be removed.' + #13#10 + #13#10 +
    'Do you want to KEEP your Cubays data?' + #13#10 +
    'It is: settings, installed mods, logs and per-project records in ' + UPaths[1] + ', and the Terminal browser data in ' +
    UPaths[2] + '.' + #13#10 + #13#10 +
    'Yes = keep it (if you may use Cubays again)' + #13#10 +
    'No = remove it as well (a clean slate)' + #13#10 +
    'Cancel = do not uninstall' + #13#10 + #13#10 +
    'Folders named "Cubays" inside your project folders cannot be found by this uninstaller and stay. To clear them, ' +
    'choose Cancel and use Settings > Mods > "Clear for All Projects" in Cubase first.',
    mbConfirmation, MB_YESNOCANCEL or MB_DEFBUTTON1);
  if Btn = IDCANCEL then begin
    Result := False;
    Exit;
  end;
  KeepData := Btn = IDYES;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if (CurUninstallStep = usUninstall) and not KeepData then begin
    DelTree(UPaths[1], True, True, True);
    DelTree(UPaths[2], True, True, True);
  end;
  if CurUninstallStep = usPostUninstall then begin
    // leave no empty Cubays folders behind (RemoveDir only removes an empty folder)
    RemoveDir(UPaths[1] + '\runtime\ui');
    RemoveDir(UPaths[1] + '\runtime');
    RemoveDir(UPaths[1]);
    RemoveDir(UPaths[2] + '\runtime');
    RemoveDir(UPaths[2]);
  end;
end;
