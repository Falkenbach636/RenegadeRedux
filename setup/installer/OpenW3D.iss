; OpenW3D setup: builds OpenW3D for C&C Renegade from the player's own Renegade installation.
; Stage the payload and compile with:  python -I build.py
; The setup contains no file from Renegade; the original files are copied from the player's install.
;
; Silent use:  OpenW3D-Setup.exe /VERYSILENT /SUPPRESSMSGBOXES /DIR="D:\Games\OpenW3D"
;                 [/SOURCE="D:\...\Command & Conquer Renegade"] [/MERGETASKS="!hd,!desktopicon,dlss,fsr"]
;   dlss / fsr are off unless given; giving them counts as accepting the NVIDIA / AMD licence.

#define AppName "OpenW3D Renegade"
#define AppVer "1.0"
#define RefAlwaysSize "578539390"
#define RefAlways2Sha "6cec7388c51b5b8591d8aa0cce974243621701990576574eda28dcd03c5e1611"
#define HDNeedMB "2500"
#define BaseNeedMB "450"
#ifndef SourceURL
  #define SourceURL "https://github.com/Falkenbach636/RenegadeRedux"
#endif
; Vendor files, downloaded only when the player picks the option (never part of the setup). SHA-256 pinned.
#define DlssUrl "https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.16/lib/Windows_x86_64/rel/nvngx_dlss.dll"
#define DlssSha "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e"
#define FsrBase "https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/v2.4.0/Kits/FidelityFX/signedbin/"
#define FsrLoaderSha "38a56a01fb3565c0757d9f5c1e4e69de4b65e5f2e5769b323b200dc1f142bab9"
#define FsrUpscalerSha "4a7e895af6e0b615d40a84d59eb8c2b1054ad91cdd0c739567940270d51bdab7"

[Setup]
AppId={{6B0E5C1A-3F0D-4C7E-9A61-0F3D2E8B7A15}
AppName={#AppName}
AppVersion={#AppVer}
AppPublisher=OpenW3D
AppPublisherURL={#SourceURL}
AppSupportURL={#SourceURL}
DefaultDirName={autopf}\OpenW3D Renegade
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
DisableDirPage=no
DirExistsWarning=no
UsePreviousAppDir=no
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\out
OutputBaseFilename=OpenW3D-Setup
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
UninstallDisplayIcon={app}\renegade.exe
UninstallDisplayName={#AppName}
LicenseFile=stage\app\LICENSE.md

[Messages]
WelcomeLabel2=This sets up OpenW3D, a modernised engine for Command & Conquer Renegade, in a new folder.%n%nOpenW3D is a modified version of the C&C Renegade source code, not made or endorsed by Electronic Arts. It is free software under the GNU GPL v3; source code: {#SourceURL}%n%nYou need your own installation of C&C Renegade (the Steam version 1.037 is recommended). Setup copies the game data from it into the new folder and leaves the original installation unchanged.%n%nOptionally it generates HD textures from that data on your PC (this takes a while and needs a Vulkan graphics card).

[Tasks]
Name: "hd"; Description: "Generate HD textures (takes a while, needs a Vulkan GPU)"
Name: "dlss"; Description: "NVIDIA DLSS (downloaded from NVIDIA, NVIDIA licence)"; Flags: unchecked
Name: "fsr"; Description: "AMD FSR (downloaded from AMD, AMD licence)"; Flags: unchecked
Name: "desktopicon"; Description: "Create a desktop shortcut"

[Files]
Source: "stage\origlist.txt"; Flags: dontcopy
Source: "stage\opt\nvngx_dlss.license.txt"; Flags: dontcopy
Source: "stage\opt\AMD-FidelityFX-license.txt"; Flags: dontcopy
Source: "stage\opt\dlss\sl.dlss.dll"; DestDir: "{app}"; Flags: ignoreversion; Tasks: dlss
Source: "stage\app\*"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion
#include "stage\origfiles.iss"

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\renegade.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\renegade.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\renegade.exe"; WorkingDir: "{app}"; Description: "Start OpenW3D Renegade"; Flags: nowait postinstall skipifsilent unchecked

[UninstallDelete]
; Everything in the app folder: generated HD textures, copied originals, logs, configs. The folder was new/empty.
Type: filesandordirs; Name: "{app}"

[Code]
var
  SrcPage: TInputDirWizardPage;
  SrcCombo: TNewComboBox;
  Candidates: TStringList;
  OrigList: TStringList;
  SrcPath: String;
  OrigBytes: Int64;
  HDPage: TOutputProgressWizardPage;
  HDOut: TStringList;
  HDLastErr: String;
  DlssLicPage, FsrLicPage: TOutputMsgMemoWizardPage;
  DlssAccept, FsrAccept: TNewCheckBox;

function SrcDir(Param: String): String;
begin
  Result := SrcPath;
end;

function NormDir(P: String): String;
begin
  Result := Lowercase(AddBackslash(ExpandFileName(Trim(P))));
end;

{ ---------- source detection ---------- }

procedure AddCand(P: String);
var
  I: Integer;
begin
  P := Trim(P);
  StringChangeEx(P, '/', '\', True);
  if (P = '') or not FileExists(AddBackslash(P) + 'Data\always.dat') then Exit;
  P := RemoveBackslashUnlessRoot(ExpandFileName(P));
  for I := 0 to Candidates.Count - 1 do
    if CompareText(Candidates[I], P) = 0 then Exit;
  Candidates.Add(P);
end;

procedure AddSteamRoot(Root: String);
var
  Lines: TArrayOfString;
  I, Q: Integer;
  L, V: String;
begin
  if Root = '' then Exit;
  StringChangeEx(Root, '/', '\', True);
  AddCand(AddBackslash(Root) + 'steamapps\common\Command & Conquer Renegade');
  if not LoadStringsFromFile(AddBackslash(Root) + 'steamapps\libraryfolders.vdf', Lines) then Exit;
  for I := 0 to GetArrayLength(Lines) - 1 do
  begin
    L := Trim(Lines[I]);
    if Pos('"path"', Lowercase(L)) = 1 then
    begin
      L := Trim(Copy(L, 7, Length(L)));
      if (Length(L) > 2) and (L[1] = '"') then
      begin
        V := Copy(L, 2, Length(L));
        Q := Pos('"', V);
        if Q > 0 then
        begin
          V := Copy(V, 1, Q - 1);
          StringChangeEx(V, '\\', '\', True);
          AddCand(AddBackslash(V) + 'steamapps\common\Command & Conquer Renegade');
        end;
      end;
    end;
  end;
end;

procedure AddRegPath(RootKey: Integer; Key, Value: String);
var
  S: String;
begin
  if RegQueryStringValue(RootKey, Key, Value, S) then
  begin
    S := Trim(S);
    if (S <> '') and (S[1] = '"') then S := RemoveQuotes(S);
    if Lowercase(ExtractFileExt(S)) = '.exe' then S := ExtractFileDir(S);
    AddCand(S);
  end;
end;

procedure DetectInstalls;
var
  S: String;
begin
  if RegQueryStringValue(HKCU, 'Software\Valve\Steam', 'SteamPath', S) then AddSteamRoot(S);
  if RegQueryStringValue(HKLM32, 'SOFTWARE\Valve\Steam', 'InstallPath', S) then AddSteamRoot(S);
  if RegQueryStringValue(HKLM64, 'SOFTWARE\Valve\Steam', 'InstallPath', S) then AddSteamRoot(S);
  AddRegPath(HKLM32, 'SOFTWARE\Westwood\Renegade', 'InstallPath');
  AddRegPath(HKLM32, 'SOFTWARE\Westwood\Renegade', 'Install Dir');
  AddRegPath(HKCU, 'Software\Westwood\Renegade', 'InstallPath');
  AddRegPath(HKLM32, 'SOFTWARE\Electronic Arts\EA Games\Command and Conquer Renegade', 'Install Dir');
  AddCand('C:\Westwood\Renegade');
  AddCand(ExpandConstant('{commonpf32}\Steam\steamapps\common\Command & Conquer Renegade'));
  AddCand(ExpandConstant('{commonpf32}\EA Games\Command & Conquer Renegade'));
  AddCand(ExpandConstant('{commonpf32}\EA Games\Command & Conquer The First Decade\Command & Conquer Renegade(tm)\Renegade'));
  AddCand(ExpandConstant('{commonpf32}\Origin Games\Command and Conquer Renegade'));
  AddCand(ExpandConstant('{commonpf}\EA Games\Command and Conquer Renegade'));
end;

{ ---------- source validation ---------- }

function ValidateSource(P: String; var Err: String; var IsRef: Boolean): Boolean;
var
  Req: TStringList;
  I, Sz: Integer;
  F: String;
begin
  Result := False;
  IsRef := False;
  Err := '';
  P := Trim(P);
  if (P = '') or not DirExists(P) then
  begin
    Err := 'The folder does not exist.';
    Exit;
  end;
  P := AddBackslash(P);
  Req := TStringList.Create;
  try
    Req.CommaText := 'always.dat,always2.dat,M00_Tutorial.mix,M01.mix,M02.mix,M03.mix,M04.mix,M05.mix,M06.mix,' +
      'M07.mix,M08.mix,M09.mix,M10.mix,M11.mix,M13.mix,C&C_Canyon.mix,C&C_City.mix,C&C_City_Flying.mix,' +
      'C&C_Complex.mix,C&C_Field.mix,C&C_Glacier_Flying.mix,C&C_Hourglass.mix,C&C_Islands.mix,C&C_Mesa.mix,' +
      'C&C_Under.mix,C&C_Volcano.mix,C&C_Walls.mix,C&C_Walls_Flying.mix';
    for I := 0 to Req.Count - 1 do
      if not FileExists(P + 'Data\' + Req[I]) then
      begin
        if Err = '' then Err := 'Missing in the Data folder:';
        Err := Err + ' ' + Req[I];
      end;
  finally
    Req.Free;
  end;
  if Err <> '' then
  begin
    Err := 'This does not look like a complete C&C Renegade installation. ' + Err;
    Exit;
  end;
  if FileExists(P + 'openw3d.ini') then
  begin
    Err := 'This folder is an OpenW3D installation. Choose the original C&C Renegade installation.';
    Exit;
  end;
  if FileSize(P + 'Data\always.dat', Sz) and (Sz = {#RefAlwaysSize}) then
    IsRef := (GetSHA256OfFile(P + 'Data\always2.dat') = '{#RefAlways2Sha}');
  { size of the original files that will be copied }
  OrigBytes := 0;
  for I := 0 to OrigList.Count - 1 do
  begin
    F := P + OrigList[I];
    if FileSize(F, Sz) then OrigBytes := OrigBytes + Sz;
  end;
  Result := True;
end;

{ ---------- target checks ---------- }

function IsDirEmpty(D: String): Boolean;
var
  FR: TFindRec;
begin
  Result := True;
  if FindFirst(AddBackslash(D) + '*', FR) then
  try
    repeat
      if (FR.Name <> '.') and (FR.Name <> '..') then
      begin
        Result := False;
        Exit;
      end;
    until not FindNext(FR);
  finally
    FindClose(FR);
  end;
end;

function NeedMB(WithHD: Boolean): Int64;
begin
  Result := OrigBytes div (1024 * 1024) + {#BaseNeedMB};
  if WithHD then Result := Result + {#HDNeedMB};
end;

function FreeMB(T: String): Int64;
var
  Free, Total: Int64;
  D: String;
begin
  Result := -1;
  D := AddBackslash(ExtractFileDrive(ExpandFileName(T)));
  if GetSpaceOnDisk64(D, Free, Total) then Result := Free div (1024 * 1024);
end;

function CheckTarget(T: String; var Err: String): Boolean;
var
  NT, NS: String;
begin
  Result := False;
  NT := NormDir(T);
  NS := NormDir(SrcPath);
  if (SrcPath <> '') and ((Pos(NS, NT) = 1) or (Pos(NT, NS) = 1)) then
  begin
    Err := 'The new folder must not be your Renegade installation, a folder inside it or a folder containing it.';
    Exit;
  end;
  if DirExists(T) and not IsDirEmpty(T) then
  begin
    Err := 'The folder ' + T + ' already exists and is not empty. Choose a new folder.';
    Exit;
  end;
  if (FreeMB(T) >= 0) and (FreeMB(T) < NeedMB(False)) then
  begin
    Err := Format('Not enough free disk space: %d MB needed, %d MB free.', [NeedMB(False), FreeMB(T)]);
    Exit;
  end;
  Result := True;
end;

{ ---------- wizard ---------- }

procedure SrcComboChange(Sender: TObject);
begin
  if SrcCombo.ItemIndex >= 0 then SrcPage.Values[0] := SrcCombo.Items[SrcCombo.ItemIndex];
end;

function MakeLicPage(After: Integer; What, Vendor, FileName: String; var Box: TNewCheckBox): TOutputMsgMemoWizardPage;
var
  L: TStringList;
begin
  ExtractTemporaryFile(FileName);
  Result := CreateOutputMsgMemoPage(After, What + ' licence',
    What + ' is not part of OpenW3D. Setup downloads it from ' + Vendor + ' under ' + Vendor + #39 + 's licence.',
    'Please read the licence. To download ' + What + ' you have to accept it; otherwise click Back and untick the option.', '');
  L := TStringList.Create;
  try
    L.LoadFromFile(ExpandConstant('{tmp}\') + FileName);
    Result.RichEditViewer.Lines.Text := L.Text;
  finally
    L.Free;
  end;
  Box := TNewCheckBox.Create(Result);
  Box.Parent := Result.Surface;
  Box.Caption := 'I accept the ' + Vendor + ' licence';
  Box.Width := Result.SurfaceWidth;
  Box.Height := ScaleY(17);
  Box.Top := Result.SurfaceHeight - Box.Height;
  Result.RichEditViewer.Height := Box.Top - Result.RichEditViewer.Top - ScaleY(8);
end;

procedure InitializeWizard;
var
  Lbl: TNewStaticText;
  I: Integer;
begin
  SrcPage := CreateInputDirPage(wpLicense, 'Your C&C Renegade installation',
    'Where is Command & Conquer Renegade installed?',
    'Setup copies the game data from this folder. The folder itself is only read and never changed.' + #13#10 +
    'Select the folder that contains Data\always.dat, then click Next.', False, '');
  SrcPage.Add('');
  Lbl := TNewStaticText.Create(SrcPage);
  Lbl.Parent := SrcPage.Surface;
  Lbl.Top := SrcPage.Edits[0].Top + SrcPage.Edits[0].Height + ScaleY(20);
  Lbl.Caption := 'Installations found on this PC:';
  SrcCombo := TNewComboBox.Create(SrcPage);
  SrcCombo.Parent := SrcPage.Surface;
  SrcCombo.Style := csDropDownList;
  SrcCombo.Top := Lbl.Top + Lbl.Height + ScaleY(4);
  SrcCombo.Width := SrcPage.SurfaceWidth;
  for I := 0 to Candidates.Count - 1 do SrcCombo.Items.Add(Candidates[I]);
  if Candidates.Count = 0 then
  begin
    SrcCombo.Items.Add('(none found, use Browse)');
    SrcCombo.Enabled := False;
  end;
  SrcCombo.ItemIndex := 0;
  SrcCombo.OnChange := @SrcComboChange;
  if SrcPath <> '' then SrcPage.Values[0] := SrcPath
  else if Candidates.Count > 0 then SrcPage.Values[0] := Candidates[0];
  DlssLicPage := MakeLicPage(wpSelectTasks, 'NVIDIA DLSS', 'NVIDIA', 'nvngx_dlss.license.txt', DlssAccept);
  FsrLicPage := MakeLicPage(DlssLicPage.ID, 'AMD FSR', 'AMD', 'AMD-FidelityFX-license.txt', FsrAccept);
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := ((PageID = DlssLicPage.ID) and not WizardIsTaskSelected('dlss')) or
            ((PageID = FsrLicPage.ID) and not WizardIsTaskSelected('fsr'));
end;

function InitializeSetup: Boolean;
begin
  Candidates := TStringList.Create;
  OrigList := TStringList.Create;
  HDOut := TStringList.Create;
  ExtractTemporaryFile('origlist.txt');
  OrigList.LoadFromFile(ExpandConstant('{tmp}\origlist.txt'));
  DetectInstalls;
  SrcPath := ExpandConstant('{param:SOURCE|}');
  if (SrcPath = '') and (Candidates.Count > 0) then SrcPath := Candidates[0];
  Result := True;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var
  Err: String;
  IsRef: Boolean;
begin
  Result := True;
  if ((CurPageID = DlssLicPage.ID) and not DlssAccept.Checked) or ((CurPageID = FsrLicPage.ID) and not FsrAccept.Checked) then
  begin
    { Silent mode: choosing the option on the command line counts as accepting the licence. }
    if not WizardSilent then
    begin
      SuppressibleMsgBox('Please accept the licence, or click Back and untick the option.', mbError, MB_OK, IDOK);
      Result := False;
    end;
    Exit;
  end;
  if CurPageID = SrcPage.ID then
  begin
    if not ValidateSource(SrcPage.Values[0], Err, IsRef) then
    begin
      SuppressibleMsgBox(Err, mbError, MB_OK, IDOK);
      Result := False;
      Exit;
    end;
    if not IsRef then
      Result := SuppressibleMsgBox('This Renegade installation is not the version OpenW3D was tested with (Steam version 1.037).' + #13#10#13#10 +
        'OpenW3D may still work with it. Continue?', mbConfirmation, MB_YESNO, IDYES) = IDYES;
    if Result then SrcPath := RemoveBackslashUnlessRoot(ExpandFileName(Trim(SrcPage.Values[0])));
  end
  else if CurPageID = wpSelectDir then
  begin
    if not CheckTarget(WizardDirValue, Err) then
    begin
      SuppressibleMsgBox(Err, mbError, MB_OK, IDOK);
      Result := False;
    end
    else if (FreeMB(WizardDirValue) >= 0) and (FreeMB(WizardDirValue) < NeedMB(True)) then
      Result := SuppressibleMsgBox(Format('There is not enough free space for the HD textures (%d MB needed with them, %d MB free).' + #13#10 +
        'Continue anyway? You can switch the HD textures off on the next page.', [NeedMB(True), FreeMB(WizardDirValue)]),
        mbConfirmation, MB_YESNO, IDYES) = IDYES;
  end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Err: String;
  IsRef: Boolean;
begin
  Result := '';
  if not ValidateSource(SrcPath, Err, IsRef) then
  begin
    Result := 'C&C Renegade installation "' + SrcPath + '": ' + Err;
    Exit;
  end;
  if not IsRef then Log('Source is not the reference version (Steam 1.037); continuing.');
  if not CheckTarget(WizardDirValue, Err) then
  begin
    Result := Err;
    Exit;
  end;
  if WizardIsTaskSelected('hd') and (FreeMB(WizardDirValue) >= 0) and (FreeMB(WizardDirValue) < NeedMB(True)) then
    Result := Format('Not enough free disk space for the HD textures: %d MB needed, %d MB free. Untick the HD option or free some space.', [NeedMB(True), FreeMB(WizardDirValue)]);
  Log('Source: ' + SrcPath);
end;

{ ---------- HD textures ---------- }

procedure HDLog(const S: String; const Error, FirstLine: Boolean);
var
  L, A, B: String;
  P, Done, Total: Integer;
begin
  HDOut.Add(S);
  L := Trim(S);
  if Pos('PROGRESS ', L) = 1 then
  begin
    L := Copy(L, 10, Length(L));
    P := Pos(' ', L); A := Copy(L, 1, P - 1); L := Copy(L, P + 1, Length(L));
    P := Pos(' ', L);
    if P > 0 then begin B := Copy(L, 1, P - 1); L := Trim(Copy(L, P + 1, Length(L))); end
    else begin B := L; L := ''; end;
    Done := StrToIntDef(A, 0);
    Total := StrToIntDef(B, 0);
    if Total > 0 then
    begin
      HDPage.SetText('Generating HD textures: ' + L, Format('%d of %d', [Done, Total]));
      HDPage.SetProgress(Done, Total);
    end;
  end
  else if L <> '' then
    HDLastErr := L;
end;

function RunHD: Boolean;
var
  App, Py, Params: String;
  RC: Integer;
begin
  Result := False;
  App := ExpandConstant('{app}');
  Py := App + '\tools\python\python.exe';
  Params := '-I -u "' + App + '\tools\hd\make_hd.py" --game "' + App + '" --progress "' + ExpandConstant('{tmp}') + '\hd_progress.txt"';
  HDPage := CreateOutputProgressPage('HD textures', 'Generating HD textures from your game data. This takes a while.');
  HDPage.SetText('Starting...', '');
  HDPage.SetProgress(0, 1);
  HDPage.Show;
  try
    try
      if ExecAndLogOutput(Py, Params, App, SW_HIDE, ewWaitUntilTerminated, RC, @HDLog) then
        Result := (RC = 0)
      else
        HDLastErr := SysErrorMessage(RC);
      if not Result then Log(Format('make_hd.py exit code %d', [RC]));
    except
      HDLastErr := GetExceptionMessage;
    end;
  finally
    HDPage.Hide;
  end;
  HDOut.SaveToFile(App + '\tools\hd\make_hd.log');
end;

{ ---------- optional vendor downloads (DLSS, FSR) ---------- }

var
  DLPage: TOutputProgressWizardPage;
  DLErr: String;

function OnDl(const Url, FileName: String; const Progress, ProgressMax: Int64): Boolean;
begin
  if ProgressMax > 0 then DLPage.SetProgress(Progress div 1024, ProgressMax div 1024);
  Result := True;
end;

function GetVendorFile(Name, Url, Sha: String): Boolean;
begin
  Result := False;
  DLPage.SetText('Downloading ' + Name, Url);
  DLPage.SetProgress(0, 1);
  try
    DownloadTemporaryFile(Url, Name, Sha, @OnDl);
    Result := FileCopy(ExpandConstant('{tmp}\') + Name, ExpandConstant('{app}\') + Name, False);
    if not Result then DLErr := 'Could not copy ' + Name + '.';
  except
    DLErr := GetExceptionMessage;
  end;
  Log('Download ' + Url + ': ' + IntToStr(Ord(Result)) + ' ' + DLErr);
end;

procedure VendorFailed(What: String);
begin
  SuppressibleMsgBox(What + ' could not be downloaded:' + #13#10 + DLErr + #13#10#13#10 +
    'The game works without it and uses its own upscaler instead.', mbInformation, MB_OK, IDOK);
end;

procedure GetVendorFiles(Ini: String);
var
  App: String;
  DlssOk, FsrOk: Boolean;
begin
  App := ExpandConstant('{app}\');
  DlssOk := False;
  FsrOk := False;
  DLPage := CreateOutputProgressPage('Downloading', 'Downloading the optional files you chose from their vendors.');
  DLPage.Show;
  try
    if WizardIsTaskSelected('dlss') then
    begin
      DLErr := '';
      DlssOk := GetVendorFile('nvngx_dlss.dll', '{#DlssUrl}', '{#DlssSha}');
      if DlssOk then
        FileCopy(ExpandConstant('{tmp}\nvngx_dlss.license.txt'), App + 'nvngx_dlss.license.txt', False)
      else
      begin
        DeleteFile(App + 'sl.dlss.dll');
        VendorFailed('NVIDIA DLSS');
      end;
    end;
    if WizardIsTaskSelected('fsr') then
    begin
      DLErr := '';
      FsrOk := GetVendorFile('amd_fidelityfx_loader_vk.dll', '{#FsrBase}amd_fidelityfx_loader_vk.dll', '{#FsrLoaderSha}') and
               GetVendorFile('amd_fidelityfx_upscaler_vk.dll', '{#FsrBase}amd_fidelityfx_upscaler_vk.dll', '{#FsrUpscalerSha}');
      if FsrOk then
        FileCopy(ExpandConstant('{tmp}\AMD-FidelityFX-license.txt'), App + 'AMD-FidelityFX-license.txt', False)
      else
      begin
        DeleteFile(App + 'amd_fidelityfx_loader_vk.dll');
        DeleteFile(App + 'amd_fidelityfx_upscaler_vk.dll');
        VendorFailed('AMD FSR');
      end;
    end;
  finally
    DLPage.Hide;
  end;
  { Upscaler: 1 = the game's own TAAU (default in openw3d.ini), 2 = DLSS, 3 = FSR }
  if DlssOk then SetIniString('Options', 'Upscaler', '2', Ini)
  else if FsrOk then SetIniString('Options', 'Upscaler', '3', Ini);
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  Ini: String;
begin
  if CurStep <> ssPostInstall then Exit;
  Ini := ExpandConstant('{app}\openw3d.ini');
  if WizardIsTaskSelected('dlss') or WizardIsTaskSelected('fsr') then GetVendorFiles(Ini);
  if WizardIsTaskSelected('hd') then
  begin
    if not RunHD then
    begin
      SetIniString('Options', 'HDTextures', '0', Ini);
      DelTree(ExpandConstant('{app}\Data\HD'), True, True, True);
      DeleteFile(ExpandConstant('{app}\Data\mgwep_ag_2.w3d'));
      SuppressibleMsgBox('The HD textures could not be generated:' + #13#10 + HDLastErr + #13#10#13#10 +
        'The game works without them; the HD texture option has been switched off. ' +
        'Details: ' + ExpandConstant('{app}\tools\hd\make_hd.log'), mbInformation, MB_OK, IDOK);
    end;
  end
  else
    SetIniString('Options', 'HDTextures', '0', Ini);
end;
