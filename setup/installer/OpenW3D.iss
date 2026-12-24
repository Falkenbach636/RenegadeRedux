; OpenW3D setup: builds OpenW3D for C&C Renegade from the player's own Renegade installation, or updates such an
; installation. Stage the payload and compile with:  python -I build.py
; The setup contains no file from Renegade; the original files are copied from the player's install.
;
; Silent use:  OpenW3D-Setup.exe /VERYSILENT /SUPPRESSMSGBOXES [/DIR="D:\Games\OpenW3D"] [/LANG=en|de]
;                 [/SOURCE="D:\...\Command & Conquer Renegade"] [/MERGETASKS="!hd,!desktopicon,dlss,fsr"]
;   /DIR = a folder with OpenW3D Renegade in it, or no /DIR and one is installed: updates it. Otherwise: new installation.
;   dlss / fsr are off unless given; giving them counts as accepting the NVIDIA / AMD licence.
; Silent uninstall: unins000.exe /VERYSILENT /SUPPRESSMSGBOXES   keeps savegames and settings; /DELETEALL deletes the folder.
;
; Update: the program files (tools\files.txt of the installed version, files-0.1.0.txt for 0.1.0, plus the new list) are
; moved to _update_backup, the new ones are installed, then the backup is deleted. If the update is cancelled or fails, the
; backup is moved back; if Setup itself is killed, the next run does that first. Nothing else in the folder is touched.

#define AppName "OpenW3D Renegade"
; The version is in setup/VERSION only. HDVersion and HDRepairFrom come from build.py (hd/hd_version.txt).
#define VerFile FileOpen(AddBackslash(SourcePath) + "..\VERSION")
#define AppVer Trim(FileRead(VerFile))
#expr FileClose(VerFile)
#ifndef HDVersion
  #error Compile with build.py
#endif
#define AppGuid "{6B0E5C1A-3F0D-4C7E-9A61-0F3D2E8B7A15}"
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
AppId={{#AppGuid}
AppName={#AppName}
AppVersion={#AppVer}
AppPublisher=OpenW3D
AppPublisherURL={#SourceURL}
AppSupportURL={#SourceURL}
VersionInfoVersion={#AppVer}
DefaultDirName={autopf}\OpenW3D Renegade
DefaultGroupName={#AppName}
DisableWelcomePage=no
DisableProgramGroupPage=yes
DisableDirPage=no
DirExistsWarning=no
UsePreviousAppDir=no
UsePreviousTasks=no
; Each installation or update writes a new uninstall log: the log of 0.1.0 would delete the whole folder.
UninstallLogMode=overwrite
; The script asks the player to close the game itself; nothing is ever closed by Setup.
CloseApplications=no
SetupMutex=OpenW3DRenegadeSetup
ShowLanguageDialog=yes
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

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"

#include "messages.iss"

[Tasks]
Name: "hd"; Description: "{cm:TaskHD}"; Check: OfferHD
Name: "dlss"; Description: "{cm:TaskDlss}"; Flags: unchecked; Check: OfferDlss
Name: "fsr"; Description: "{cm:TaskFsr}"; Flags: unchecked; Check: OfferFsr
Name: "desktopicon"; Description: "{cm:TaskIcon}"

[Files]
; Lists of our files, of the copied Renegade files and of the HD files: for Setup now, in tools\ for a later update or uninstall
Source: "stage\app\tools\files.txt"; Flags: dontcopy
Source: "stage\app\tools\origlist.txt"; Flags: dontcopy
Source: "stage\app\tools\hdlist.txt"; Flags: dontcopy
Source: "files-0.1.0.txt"; Flags: dontcopy
Source: "stage\opt\nvngx_dlss.license.txt"; Flags: dontcopy
Source: "stage\opt\AMD-FidelityFX-license.txt"; Flags: dontcopy
Source: "stage\opt\dlss\sl.dlss.dll"; DestDir: "{app}"; Flags: ignoreversion; Check: WantSlDlss
Source: "stage\app\*"; Excludes: "\openw3d.ini"; DestDir: "{app}"; Flags: recursesubdirs createallsubdirs ignoreversion
; The settings belong to the player: never replaced, and removed only by the script's uninstall part.
Source: "stage\app\openw3d.ini"; DestDir: "{app}"; Flags: onlyifdoesntexist uninsneveruninstall
#include "stage\origfiles.iss"

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\renegade.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\renegade.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\renegade.exe"; WorkingDir: "{app}"; Description: "{cm:StartGame}"; Flags: nowait postinstall skipifsilent unchecked

[Code]
const
  BakName = '_update_backup';
  OldHDName = 'Data\HD_old';
  KeptName = 'OpenW3D-saves.txt';
  UninstKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{#AppGuid}_is1';
  { what is in the folder: }
  stMissing = 0;
  stOther = 1;     { HD: made by another generator version; DLSS / FSR: not the pinned file }
  stCurrent = 2;
  stPart = 3;
  stRepair = 4;    { HD: complete, but its smaller levels must be made again (seconds) }

var
  SrcPage: TInputDirWizardPage;
  SrcCombo: TNewComboBox;
  Candidates: TStringList;
  OrigList, NewList, HDList: TStringList;
  SrcPath: String;
  OrigBytes: Int64;
  HDPage: TOutputProgressWizardPage;
  HDOut: TStringList;
  HDLastErr: String;
  DlssLicPage, FsrLicPage: TOutputMsgMemoWizardPage;
  DlssAccept, FsrAccept: TNewCheckBox;
  { update }
  ModePage: TWizardPage;
  ModeUpd, ModeNew: TNewRadioButton;
  ModeDir, ModeVers: TNewStaticText;
  TaskInfo: TNewStaticText;
  FoundDir: String;           { installation offered on ModePage, '' = none }
  IsUpd, UpdFromDirPage: Boolean;
  UpdDir, UpdVer: String;
  HDState, HDMissing, DlssState, FsrState: Integer;
  HDRepair: Boolean;          { also true for an incomplete set }
  Repair: Boolean;            { update of an installation with missing Renegade files }
  TasksFor: String;           { folder the task defaults were set for }
  BackupActive, Committed, HadIni: Boolean;
  Created: TStringList;       { files this run adds that Setup itself does not take back when it is cancelled (uninsneveruninstall) }
  CreatedIn: String;
  CreatedDir: Boolean;

function SrcDir(Param: String): String;
begin
  Result := SrcPath;
end;

function NormDir(P: String): String;
begin
  Result := Lowercase(AddBackslash(ExpandFileName(Trim(P))));
end;

{ ---------- file lists (relative paths, one per line; lines with ; are comments) ---------- }

function SafeRel(const R: String): Boolean;
begin
  Result := (R <> '') and (R[1] <> ';') and (R[1] <> '\') and (Pos('..', R) = 0) and (Pos(':', R) = 0) and (Pos('/', R) = 0);
end;

function LoadList(const F: String): TStringList;
var
  I: Integer;
begin
  Result := TStringList.Create;
  if FileExists(F) then Result.LoadFromFile(F);
  for I := Result.Count - 1 downto 0 do
    if not SafeRel(Result[I]) then Result.Delete(I);
end;

function TmpList(const Name: String): TStringList;
begin
  ExtractTemporaryFile(Name);
  Result := LoadList(ExpandConstant('{tmp}\') + Name);
end;

{ True if the file lies behind a link (junction) that leads out of the installation. }
function BehindLink(const Base, Rel: String): Boolean;
var
  FR: TFindRec;
  I: Integer;
begin
  Result := False;
  for I := 1 to Length(Rel) do
    if (Rel[I] = '\') and FindFirst(AddBackslash(Base) + Copy(Rel, 1, I - 1), FR) then
    begin
      Result := (FR.Attributes and $400) <> 0;
      FindClose(FR);
      if Result then Exit;
    end;
end;

{ Removes the folders of the listed files, deepest first, if they are empty (RemoveDir refuses others). }
procedure RemoveEmptyDirs(const Base: String; List: TStringList);
var
  Dirs: TStringList;
  I: Integer;
  D: String;
begin
  Dirs := TStringList.Create;
  try
    Dirs.Sorted := True;
    Dirs.Duplicates := dupIgnore;
    for I := 0 to List.Count - 1 do
    begin
      D := ExtractFileDir(List[I]);
      while D <> '' do
      begin
        Dirs.Add(D);
        D := ExtractFileDir(D);
      end;
    end;
    for I := Dirs.Count - 1 downto 0 do
      if not BehindLink(Base, Dirs[I] + '\') then RemoveDir(AddBackslash(Base) + Dirs[I]);
  finally
    Dirs.Free;
  end;
end;

procedure DeleteListed(const Base: String; List: TStringList);
var
  I: Integer;
begin
  for I := 0 to List.Count - 1 do
    if FileExists(AddBackslash(Base) + List[I]) and not BehindLink(Base, List[I]) then
      if not DeleteFile(AddBackslash(Base) + List[I]) then Log('Could not delete ' + List[I]);
end;

{ ---------- what is installed ---------- }

{ Version of the installation in D, '' if D holds none made by this setup. 0.1.0 had no list of its files. }
function InstalledVersion(D: String): String;
var
  L: TArrayOfString;
  F: String;
begin
  Result := '';
  D := AddBackslash(D);
  if not FileExists(D + 'Data\always.dat') then Exit;
  F := D + 'tools\files.txt';
  if DirExists(D + BakName) then F := D + BakName + '\tools\files.txt';    { an update was killed: the version before it }
  if FileExists(F) then
  begin
    if LoadStringsFromFile(F, L) and (GetArrayLength(L) > 0) and (Pos('; version ', L[0]) = 1) then
      Result := Trim(Copy(L[0], 11, 20));
  end
  else if (FileExists(D + 'tools\hd\make_hd.py') and FileExists(D + 'THIRD-PARTY-NOTICES.txt') and FileExists(D + 'renegade.exe')) or
          DirExists(D + BakName) then
    Result := '0.1.0';
end;

function CompareWithThis(V: String): Integer;
var
  A, B: Int64;
begin
  Result := 0;
  if StrToVersion(V, A) and StrToVersion('{#AppVer}', B) then Result := ComparePackedVersion(A, B);
end;

{ Game files the game cannot do without. }
function MissingGameFiles(P: String): String;
var
  Req: TStringList;
  I: Integer;
begin
  Result := '';
  Req := TStringList.Create;
  try
    Req.CommaText := 'always.dat,always2.dat,M00_Tutorial.mix,M01.mix,M02.mix,M03.mix,M04.mix,M05.mix,M06.mix,' +
      'M07.mix,M08.mix,M09.mix,M10.mix,M11.mix,M13.mix,C&C_Canyon.mix,C&C_City.mix,C&C_City_Flying.mix,' +
      'C&C_Complex.mix,C&C_Field.mix,C&C_Glacier_Flying.mix,C&C_Hourglass.mix,C&C_Islands.mix,C&C_Mesa.mix,' +
      'C&C_Under.mix,C&C_Volcano.mix,C&C_Walls.mix,C&C_Walls_Flying.mix';
    for I := 0 to Req.Count - 1 do
      if not FileExists(AddBackslash(P) + 'Data\' + Req[I]) then Result := Result + ' ' + Req[I];
  finally
    Req.Free;
  end;
end;

function VendorState(const D, Name, Sha: String): Integer;
begin
  if not FileExists(AddBackslash(D) + Name) then Result := stMissing
  else
  try
    if GetSHA256OfFile(AddBackslash(D) + Name) = Sha then Result := stCurrent else Result := stOther;
  except
    Result := stOther;
  end;
end;

{ The generator writes its version into the stamp when it has finished. A complete set without a stamp is from 0.1.0 = 1. }
function GetHDState(const D: String): Integer;
var
  I, Stamp: Integer;
  S: AnsiString;
begin
  HDMissing := 0;
  Stamp := 1;
  if LoadStringFromFile(AddBackslash(D) + 'Data\HD\version.txt', S) then Stamp := StrToIntDef(Trim(String(S)), 0)
  else
    for I := 0 to HDList.Count - 1 do
      if not FileExists(AddBackslash(D) + HDList[I]) then HDMissing := HDMissing + 1;
  HDRepair := (Stamp >= {#HDRepairFrom}) and (Stamp < {#HDVersion});
  if HDMissing >= HDList.Count - 1 then Result := stMissing   { the monitor repair alone is not a set }
  else if HDMissing > 0 then Result := stPart
  else if Stamp = {#HDVersion} then Result := stCurrent
  else if HDRepair then Result := stRepair
  else Result := stOther;
  if Result = stMissing then HDRepair := False;
end;

procedure SetNew;
begin
  IsUpd := False;
  UpdFromDirPage := False;
  UpdVer := '';
end;

procedure SetUpdate(const D: String; FromDirPage: Boolean);
begin
  IsUpd := True;
  UpdFromDirPage := FromDirPage;
  UpdDir := RemoveBackslashUnlessRoot(ExpandFileName(D));
  UpdVer := InstalledVersion(UpdDir);
  HDState := GetHDState(UpdDir);
  DlssState := VendorState(UpdDir, 'nvngx_dlss.dll', '{#DlssSha}');
  FsrState := VendorState(UpdDir, 'amd_fidelityfx_loader_vk.dll', '{#FsrLoaderSha}');
  if FsrState <> stMissing then
    case VendorState(UpdDir, 'amd_fidelityfx_upscaler_vk.dll', '{#FsrUpscalerSha}') of
      stMissing: FsrState := stMissing;
      stOther: FsrState := stOther;
    end;
  Repair := MissingGameFiles(UpdDir) <> '';
  WizardForm.DirEdit.Text := UpdDir;
  Log(Format('Update of %s, version %s; HD %d (%d missing), DLSS %d, FSR %d, repair %d', [
    UpdDir, UpdVer, HDState, HDMissing, DlssState, FsrState, Ord(Repair)]));
end;

function OfferHD: Boolean;
begin
  Result := not IsUpd or ((HDState <> stCurrent) and (HDState <> stRepair));
end;

function OfferDlss: Boolean;
begin
  Result := not IsUpd or (DlssState <> stCurrent);
end;

function OfferFsr: Boolean;
begin
  Result := not IsUpd or (FsrState <> stCurrent);
end;

function WantSlDlss: Boolean;
begin
  Result := WizardIsTaskSelected('dlss') or (IsUpd and (DlssState <> stMissing));
end;

function CopyOrig: Boolean;
begin
  Result := (SrcPath <> '') and (not IsUpd or Repair);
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
  I, Sz: Integer;
begin
  Result := False;
  IsRef := False;
  Err := '';
  P := Trim(P);
  if (P = '') or not DirExists(P) then
  begin
    Err := CustomMessage('SrcNoFolder');
    Exit;
  end;
  P := AddBackslash(P);
  Err := MissingGameFiles(P);
  if Err <> '' then
  begin
    Err := FmtMessage(CustomMessage('SrcIncomplete'), [Err]);
    Exit;
  end;
  if FileExists(P + 'openw3d.ini') then
  begin
    Err := CustomMessage('SrcIsOurs');
    Exit;
  end;
  if FileSize(P + 'Data\always.dat', Sz) and (Sz = {#RefAlwaysSize}) then
    IsRef := (GetSHA256OfFile(P + 'Data\always2.dat') = '{#RefAlways2Sha}');
  { size of the original files that will be copied }
  OrigBytes := 0;
  for I := 0 to OrigList.Count - 1 do
    if FileSize(P + OrigList[I], Sz) then OrigBytes := OrigBytes + Sz;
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

{ A folder where the uninstaller left savegames and settings can be used again. }
function UsableDir(D: String): Boolean;
begin
  Result := not DirExists(D) or IsDirEmpty(D) or
    (FileExists(AddBackslash(D) + KeptName) and not FileExists(AddBackslash(D) + 'renegade.exe'));
end;

function NeedMB(WithHD: Boolean): Int64;
begin
  Result := {#BaseNeedMB};
  if not IsUpd then Result := Result + OrigBytes div (1024 * 1024);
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
  if not IsUpd then
  begin
    NT := NormDir(T);
    NS := NormDir(SrcPath);
    if (SrcPath <> '') and ((Pos(NS, NT) = 1) or (Pos(NT, NS) = 1)) then
    begin
      Err := CustomMessage('DirInSource');
      Exit;
    end;
    if not UsableDir(T) then
    begin
      Err := FmtMessage(CustomMessage('DirNotEmpty'), [T]);
      Exit;
    end;
  end;
  if (FreeMB(T) >= 0) and (FreeMB(T) < NeedMB(False)) then
  begin
    Err := FmtMessage(CustomMessage('NoSpace'), [IntToStr(NeedMB(False)), IntToStr(FreeMB(T))]);
    Exit;
  end;
  Result := True;
end;

{ ---------- running game ---------- }

{ A program that runs cannot be opened for writing. }
function InUse(const F: String): Boolean;
var
  S: TFileStream;
begin
  Result := False;
  if not FileExists(F) then Exit;
  try
    S := TFileStream.Create(F, fmOpenReadWrite or fmShareExclusive);
    S.Free;
  except
    Result := True;
  end;
end;

{ Asks to close the game until no program of the installation runs; False = the player gave up. }
function WaitForGame(const D: String; List: TStringList; const Msg: String): Boolean;
var
  I: Integer;
  F: String;
begin
  repeat
    F := '';
    for I := 0 to List.Count - 1 do
      if (F = '') and (Lowercase(ExtractFileExt(List[I])) = '.exe') and InUse(AddBackslash(D) + List[I]) then
        F := AddBackslash(D) + List[I];
    Result := F = '';
    if not Result then
    begin
      Log('In use: ' + F);
      if SuppressibleMsgBox(FmtMessage(CustomMessage(Msg), [F]), mbError, MB_RETRYCANCEL, IDCANCEL) <> IDRETRY then Exit;
    end;
  until Result;
end;

{ ---------- program files: backup, restore ---------- }

{ Files of ours that are in the installation: the list of the installed version and the new one. }
function ProgramFiles(const D: String): TStringList;
var
  L: TStringList;
  I: Integer;
begin
  Result := TStringList.Create;
  Result.Sorted := True;
  Result.Duplicates := dupIgnore;
  if FileExists(AddBackslash(D) + 'tools\files.txt') then L := LoadList(AddBackslash(D) + 'tools\files.txt')
  else L := TmpList('files-0.1.0.txt');
  for I := 0 to L.Count - 1 do Result.Add(L[I]);
  L.Free;
  for I := 0 to NewList.Count - 1 do Result.Add(NewList[I]);
end;

{ Moves every file below From to the same place below Dest, replacing what is there. }
function MoveBack(const From, Dest: String): Boolean;
var
  FR: TFindRec;
begin
  Result := True;
  if FindFirst(AddBackslash(From) + '*', FR) then
  try
    repeat
      if (FR.Name = '.') or (FR.Name = '..') then Continue;
      if (FR.Attributes and FILE_ATTRIBUTE_DIRECTORY) <> 0 then
      begin
        if not MoveBack(AddBackslash(From) + FR.Name, AddBackslash(Dest) + FR.Name) then Result := False;
      end
      else
      begin
        ForceDirectories(Dest);
        DeleteFile(AddBackslash(Dest) + FR.Name);
        if not RenameFile(AddBackslash(From) + FR.Name, AddBackslash(Dest) + FR.Name) then
        begin
          Log('Could not restore ' + AddBackslash(Dest) + FR.Name);
          Result := False;
        end;
      end;
    until not FindNext(FR);
  finally
    FindClose(FR);
  end;
  RemoveDir(From);
end;

function RestoreProgram(const D: String): Boolean;
begin
  Result := True;
  if not DirExists(AddBackslash(D) + BakName) then Exit;
  Result := MoveBack(AddBackslash(D) + BakName, D);
  Log(Format('Restored the program files of the installed version: %d', [Ord(Result)]));
end;

function BackupProgram(const D: String; var Failed: String): Boolean;
var
  L: TStringList;
  I: Integer;
  Src, Bak: String;
begin
  Failed := '';
  { left by an update that was killed: first back to the installed version }
  if not RestoreProgram(D) then Failed := AddBackslash(D) + BakName;
  if Failed = '' then
  begin
    BackupActive := True;
    L := ProgramFiles(D);
    { The uninstaller is replaced by Setup itself. }
    for I := 0 to 2 do
    begin
      Src := AddBackslash(D) + 'unins000' + Copy('.exe.dat.msg', I * 4 + 1, 4);
      Bak := AddBackslash(D) + BakName + '\' + ExtractFileName(Src);
      if FileExists(Src) then
      begin
        ForceDirectories(ExtractFileDir(Bak));
        if not FileCopy(Src, Bak, False) then Failed := Src;
      end;
    end;
    for I := 0 to L.Count - 1 do
    begin
      if Failed <> '' then Break;
      Src := AddBackslash(D) + L[I];
      Bak := AddBackslash(D) + BakName + '\' + L[I];
      if FileExists(Src) and not BehindLink(D, L[I]) then
        if not ForceDirectories(ExtractFileDir(Bak)) or not RenameFile(Src, Bak) then Failed := Src;
    end;
    L.Free;
    if Failed <> '' then BackupActive := not RestoreProgram(D);
  end;
  Result := Failed = '';
end;

{ The new files are in place: delete the old ones and folders of ours that are empty now. }
procedure CommitProgram(const D: String);
var
  L: TStringList;
begin
  BackupActive := False;
  if FileExists(AddBackslash(D) + BakName + '\tools\files.txt') then L := LoadList(AddBackslash(D) + BakName + '\tools\files.txt')
  else L := TmpList('files-0.1.0.txt');
  RemoveEmptyDirs(D, L);
  L.Free;
  if not DelTree(AddBackslash(D) + BakName, True, True, True) then Log('Could not delete ' + BakName);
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
  Result := CreateOutputMsgMemoPage(After, FmtMessage(CustomMessage('LicTitle'), [What]),
    FmtMessage(CustomMessage('LicDesc'), [What, Vendor]), FmtMessage(CustomMessage('LicText'), [What]), '');
  L := TStringList.Create;
  try
    L.LoadFromFile(ExpandConstant('{tmp}\') + FileName);
    Result.RichEditViewer.Lines.Text := L.Text;
  finally
    L.Free;
  end;
  Box := TNewCheckBox.Create(Result);
  Box.Parent := Result.Surface;
  Box.Caption := FmtMessage(CustomMessage('LicAccept'), [Vendor]);
  Box.Width := Result.SurfaceWidth;
  Box.Height := ScaleY(17);
  Box.Top := Result.SurfaceHeight - Box.Height;
  Result.RichEditViewer.Height := Box.Top - Result.RichEditViewer.Top - ScaleY(8);
end;

function AddText(Page: TWizardPage; Top, Left: Integer; S: String): TNewStaticText;
begin
  Result := TNewStaticText.Create(Page);
  Result.Parent := Page.Surface;
  Result.ShowAccelChar := False;
  Result.AutoSize := False;
  Result.WordWrap := True;
  Result.Left := Left;
  Result.Top := Top;
  Result.Width := Page.SurfaceWidth - Left;
  Result.Caption := S;
  Result.AdjustHeight;
end;

procedure ShowFound;
var
  C: Integer;
begin
  C := CompareWithThis(InstalledVersion(FoundDir));
  if C < 0 then ModeUpd.Caption := CustomMessage('ModeUpdate')
  else if C = 0 then ModeUpd.Caption := CustomMessage('ModeRepair')
  else ModeUpd.Caption := CustomMessage('ModeDowngrade');
  ModeDir.Caption := MinimizePathName(FoundDir, ModeDir.Font, ModeDir.Width);
  ModeVers.Caption := FmtMessage(CustomMessage('ModeVersions'), [InstalledVersion(FoundDir)]);
end;

procedure OtherClick(Sender: TObject);
var
  D: String;
begin
  D := FoundDir;
  if not BrowseForFolder(CustomMessage('ModeOtherPrompt'), D, False) then Exit;
  if InstalledVersion(D) = '' then
    MsgBox(FmtMessage(CustomMessage('NotOurs'), [D]), mbError, MB_OK)
  else
  begin
    FoundDir := RemoveBackslashUnlessRoot(D);
    ModeUpd.Checked := True;
    ShowFound;
  end;
end;

procedure MakeModePage;
var
  Info: TNewStaticText;
  Btn: TNewButton;
  Indent: Integer;
begin
  Indent := ScaleX(18);
  ModePage := CreateCustomPage(wpWelcome, CustomMessage('ModeTitle'), CustomMessage('ModeDesc'));
  ModeUpd := TNewRadioButton.Create(ModePage);
  ModeUpd.Parent := ModePage.Surface;
  ModeUpd.Width := ModePage.SurfaceWidth;
  ModeUpd.Height := ScaleY(17);
  ModeUpd.Font.Style := [fsBold];
  ModeUpd.Checked := True;
  ModeDir := AddText(ModePage, ModeUpd.Top + ModeUpd.Height + ScaleY(4), Indent, 'X');
  ModeVers := AddText(ModePage, ModeDir.Top + ModeDir.Height + ScaleY(2), Indent, 'X');
  Info := AddText(ModePage, ModeVers.Top + ModeVers.Height + ScaleY(6), Indent, CustomMessage('ModeUpdateInfo'));
  Btn := TNewButton.Create(ModePage);
  Btn.Parent := ModePage.Surface;
  Btn.Caption := CustomMessage('ModeOther');
  Btn.Left := Indent;
  Btn.Top := Info.Top + Info.Height + ScaleY(8);
  Btn.Height := WizardForm.NextButton.Height;
  Btn.Width := WizardForm.CalculateButtonWidth([Btn.Caption]);
  Btn.OnClick := @OtherClick;
  ModeNew := TNewRadioButton.Create(ModePage);
  ModeNew.Parent := ModePage.Surface;
  ModeNew.Caption := CustomMessage('ModeNew');
  ModeNew.Font.Style := [fsBold];
  ModeNew.Top := Btn.Top + Btn.Height + ScaleY(20);
  ModeNew.Width := ModePage.SurfaceWidth;
  ModeNew.Height := ScaleY(17);
  AddText(ModePage, ModeNew.Top + ModeNew.Height + ScaleY(4), Indent, CustomMessage('ModeNewInfo'));
end;

{ First free name: a second installation must not land in the first one. }
function FreeDir(const D: String): String;
var
  I: Integer;
begin
  Result := D;
  I := 2;
  while not UsableDir(Result) and (I < 100) do
  begin
    Result := D + ' ' + IntToStr(I);
    I := I + 1;
  end;
end;

procedure InitializeWizard;
var
  Lbl: TNewStaticText;
  I: Integer;
  D: String;
begin
  WizardForm.WelcomeLabel2.Height := WizardForm.WelcomePage.Height - WizardForm.WelcomeLabel2.Top - ScaleY(8);
  MakeModePage;
  SrcPage := CreateInputDirPage(wpLicense, CustomMessage('SrcTitle'), CustomMessage('SrcDesc'), CustomMessage('SrcText'), False, '');
  SrcPage.Add('');
  Lbl := AddText(SrcPage, SrcPage.Edits[0].Top + SrcPage.Edits[0].Height + ScaleY(20), 0, CustomMessage('SrcFound'));
  SrcCombo := TNewComboBox.Create(SrcPage);
  SrcCombo.Parent := SrcPage.Surface;
  SrcCombo.Style := csDropDownList;
  SrcCombo.Top := Lbl.Top + Lbl.Height + ScaleY(4);
  SrcCombo.Width := SrcPage.SurfaceWidth;
  for I := 0 to Candidates.Count - 1 do SrcCombo.Items.Add(Candidates[I]);
  if Candidates.Count = 0 then
  begin
    SrcCombo.Items.Add(CustomMessage('SrcNone'));
    SrcCombo.Enabled := False;
  end;
  SrcCombo.ItemIndex := 0;
  SrcCombo.OnChange := @SrcComboChange;
  if SrcPath <> '' then SrcPage.Values[0] := SrcPath
  else if Candidates.Count > 0 then SrcPage.Values[0] := Candidates[0];
  DlssLicPage := MakeLicPage(wpSelectTasks, 'NVIDIA DLSS', 'NVIDIA', 'nvngx_dlss.license.txt', DlssAccept);
  FsrLicPage := MakeLicPage(DlssLicPage.ID, 'AMD FSR', 'AMD', 'AMD-FidelityFX-license.txt', FsrAccept);
  { state of the optional parts, below the list of options }
  TaskInfo := TNewStaticText.Create(WizardForm);
  TaskInfo.Parent := WizardForm.TasksList.Parent;
  TaskInfo.ShowAccelChar := False;
  TaskInfo.AutoSize := False;
  TaskInfo.WordWrap := True;
  TaskInfo.Left := WizardForm.TasksList.Left;
  TaskInfo.Width := WizardForm.TasksList.Width;
  TaskInfo.Height := ScaleY(76);
  TaskInfo.Top := WizardForm.TasksList.Top + WizardForm.TasksList.Height - TaskInfo.Height;
  WizardForm.TasksList.Height := WizardForm.TasksList.Height - TaskInfo.Height - ScaleY(8);
  { /DIR decides; otherwise the installation known to Windows is offered for an update. }
  D := ExpandConstant('{param:DIR|}');
  if D = '' then
  begin
    if not RegQueryStringValue(HKCU, UninstKey, 'Inno Setup: App Path', D) then D := '';
    WizardForm.DirEdit.Text := FreeDir(WizardForm.DirEdit.Text);
  end;
  if (D <> '') and (InstalledVersion(D) <> '') then
  begin
    FoundDir := RemoveBackslashUnlessRoot(ExpandFileName(D));
    ShowFound;
  end;
end;

function ShouldSkipPage(PageID: Integer): Boolean;
begin
  Result := False;
  if PageID = ModePage.ID then Result := FoundDir = ''
  else if (PageID = wpLicense) or (PageID = SrcPage.ID) or (PageID = wpSelectDir) then Result := IsUpd and not UpdFromDirPage
  else if PageID = DlssLicPage.ID then Result := not WizardIsTaskSelected('dlss')
  else if PageID = FsrLicPage.ID then Result := not WizardIsTaskSelected('fsr');
end;

function InitializeSetup: Boolean;
begin
  Candidates := TStringList.Create;
  HDOut := TStringList.Create;
  OrigList := TmpList('origlist.txt');
  HDList := TmpList('hdlist.txt');
  NewList := TmpList('files.txt');
  DetectInstalls;
  SrcPath := ExpandConstant('{param:SOURCE|}');
  if (SrcPath = '') and (Candidates.Count > 0) then SrcPath := Candidates[0];
  Result := True;
end;

{ Line about an optional part on the options page. }
function VendorLine(const Name: String; State: Integer): String;
begin
  case State of
    stCurrent: Result := FmtMessage(CustomMessage('StVendorKept'), [Name]) + #13#10;
    stOther: Result := FmtMessage(CustomMessage('StVendorOther'), [Name]) + #13#10;
  else
    Result := '';
  end;
end;

{ One by one: in a single call a later "!hd" would not take back an earlier "hd". }
procedure SelectTasks(const T: String);
var
  L: TStringList;
  I: Integer;
begin
  L := TStringList.Create;
  L.CommaText := T;
  for I := 0 to L.Count - 1 do WizardSelectTasks(L[I]);
  L.Free;
end;

{ Defaults of the options for a new installation or an update; the command line has the last word. }
procedure SetTaskDefaults;
var
  T, S: String;
begin
  T := 'hd,!dlss,!fsr,desktopicon';
  S := '';
  if IsUpd then
  begin
    if (HDState = stMissing) or ((HDState = stPart) and not DirExists(AddBackslash(UpdDir) + '_hd_work')) then T := '!' + T;
    if not FileExists(ExpandConstant('{autodesktop}\{#AppName}.lnk')) then StringChangeEx(T, 'desktopicon', '!desktopicon', True);
    case HDState of
      stCurrent: S := CustomMessage('StHDKept') + #13#10;
      stRepair: S := CustomMessage('StHDRepair') + #13#10;
      stOther: S := CustomMessage('StHDOld') + #13#10;
      stPart: S := FmtMessage(CustomMessage('StHDPart'), [IntToStr(HDMissing), IntToStr(HDList.Count)]) + #13#10;
    end;
    S := S + VendorLine('NVIDIA DLSS', DlssState) + VendorLine('AMD FSR', FsrState);
  end;
  TaskInfo.Caption := S;
  if TasksFor = UpdVer + '|' + WizardDirValue then Exit;    { the player has been here and may have changed them }
  TasksFor := UpdVer + '|' + WizardDirValue;
  if ExpandConstant('{param:TASKS|-}') <> '-' then T := '!hd,!dlss,!fsr,!desktopicon,' + ExpandConstant('{param:TASKS|}');
  T := T + ',' + ExpandConstant('{param:MERGETASKS|}');
  Log('Options: ' + T);
  SelectTasks(T);
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if CurPageID = wpSelectTasks then SetTaskDefaults;
  if CurPageID = wpSelectDir then
  begin
    SetNew;
    WizardForm.DiskSpaceLabel.Caption := FmtMessage(CustomMessage('DirSpace'), [IntToStr(NeedMB(False)), IntToStr(NeedMB(True))]);
  end;
end;

{ False = the player does not want an older version. }
function VersionOk: Boolean;
begin
  Result := CompareWithThis(UpdVer) <= 0;
  if not Result then
    Result := SuppressibleMsgBox(FmtMessage(CustomMessage('AskDowngrade'), [UpdVer]), mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES;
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
      SuppressibleMsgBox(CustomMessage('LicNeeded'), mbError, MB_OK, IDOK);
      Result := False;
    end;
    Exit;
  end;
  if CurPageID = ModePage.ID then
  begin
    if ModeUpd.Checked then
    begin
      SetUpdate(FoundDir, False);
      Result := VersionOk;
      if not Result then Exit;
      if not WaitForGame(UpdDir, NewList, 'GameRunning') then Result := False;
    end
    else
    begin
      if IsUpd or (NormDir(WizardDirValue) = NormDir(FoundDir)) then
        WizardForm.DirEdit.Text := FreeDir(ExpandConstant('{autopf}\OpenW3D Renegade'));
      SetNew;
    end;
  end
  else if CurPageID = SrcPage.ID then
  begin
    if not ValidateSource(SrcPage.Values[0], Err, IsRef) then
    begin
      SuppressibleMsgBox(Err, mbError, MB_OK, IDOK);
      Result := False;
      Exit;
    end;
    if not IsRef then
      Result := SuppressibleMsgBox(CustomMessage('SrcOtherVersion'), mbConfirmation, MB_YESNO, IDYES) = IDYES;
    if Result then SrcPath := RemoveBackslashUnlessRoot(ExpandFileName(Trim(SrcPage.Values[0])));
  end
  else if CurPageID = wpSelectDir then
  begin
    SetNew;
    if InstalledVersion(WizardDirValue) <> '' then
    begin
      Result := SuppressibleMsgBox(FmtMessage(CustomMessage('AskUpdate'), [InstalledVersion(WizardDirValue)]), mbConfirmation, MB_YESNO, IDYES) = IDYES;
      if not Result then Exit;
      SetUpdate(WizardDirValue, True);
      Result := VersionOk;
      if not Result then
      begin
        SetNew;
        Exit;
      end;
    end;
    if not CheckTarget(WizardDirValue, Err) then
    begin
      SuppressibleMsgBox(Err, mbError, MB_OK, IDOK);
      Result := False;
    end
    else if not IsUpd and (FreeMB(WizardDirValue) >= 0) and (FreeMB(WizardDirValue) < NeedMB(True)) then
      Result := SuppressibleMsgBox(FmtMessage(CustomMessage('AskNoSpaceHD'), [IntToStr(NeedMB(True)), IntToStr(FreeMB(WizardDirValue))]),
        mbConfirmation, MB_YESNO, IDYES) = IDYES;
  end;
end;

function UpdateReadyMemo(Space, NewLine, MemoUserInfoInfo, MemoDirInfo, MemoTypeInfo, MemoComponentsInfo, MemoGroupInfo, MemoTasksInfo: String): String;
begin
  if IsUpd then
  begin
    Result := CustomMessage('MemoUpdate') + NewLine + Space + UpdDir + NewLine + Space + FmtMessage(CustomMessage('MemoVersions'), [UpdVer]) +
      NewLine + NewLine + CustomMessage('MemoKept') + NewLine + Space + CustomMessage('MemoKeptList') + NewLine + Space + CustomMessage('MemoKeptGame');
    if HDState <> stMissing then Result := Result + NewLine + Space + CustomMessage('MemoKeptHD');
  end
  else
    Result := MemoDirInfo + NewLine + NewLine + CustomMessage('MemoSource') + NewLine + Space + SrcPath;
  if MemoTasksInfo <> '' then Result := Result + NewLine + NewLine + MemoTasksInfo;
end;

procedure NoteCreated;
var
  I: Integer;
begin
  CreatedIn := AddBackslash(WizardDirValue);
  CreatedDir := not DirExists(CreatedIn);
  Created := TStringList.Create;
  if CopyOrig then Created.Assign(OrigList);
  Created.Add('openw3d.ini');
  for I := Created.Count - 1 downto 0 do
    if FileExists(CreatedIn + Created[I]) then Created.Delete(I);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Err: String;
  IsRef: Boolean;
begin
  Result := '';
  if not IsUpd then
  begin
    if not ValidateSource(SrcPath, Err, IsRef) then
    begin
      Result := FmtMessage(CustomMessage('SrcErr'), [SrcPath, Err]);
      Exit;
    end;
    if not IsRef then Log('Source is not the reference version (Steam 1.037); continuing.');
  end
  else if Repair and not ValidateSource(SrcPath, Err, IsRef) then
    SrcPath := '';    { nothing to repair the missing game files from }
  if not CheckTarget(WizardDirValue, Err) then
  begin
    Result := Err;
    Exit;
  end;
  if WizardIsTaskSelected('hd') and (FreeMB(WizardDirValue) >= 0) and (FreeMB(WizardDirValue) < NeedMB(True)) then
  begin
    Result := FmtMessage(CustomMessage('NoSpaceHD'), [IntToStr(NeedMB(True)), IntToStr(FreeMB(WizardDirValue))]);
    Exit;
  end;
  Log('Source: ' + SrcPath);
  HadIni := FileExists(AddBackslash(WizardDirValue) + 'openw3d.ini');
  if IsUpd then
  begin
    if not WaitForGame(UpdDir, NewList, 'GameRunning') then Result := CustomMessage('GameRunningErr')
    else if not BackupProgram(UpdDir, Err) then Result := FmtMessage(CustomMessage('BackupErr'), [Err]);
  end;
  if Result = '' then NoteCreated;
end;

{ After a cancelled or failed installation or update everything is as before. Setup has undone its own part by now. }
procedure DeinitializeSetup;
begin
  if (Created <> nil) and not Committed then
  begin
    DeleteListed(CreatedIn, Created);
    RemoveEmptyDirs(CreatedIn, Created);
    if CreatedDir then RemoveDir(CreatedIn);
  end;
  if BackupActive then
    if not RestoreProgram(UpdDir) then SuppressibleMsgBox(CustomMessage('RestoreErr'), mbError, MB_OK, IDOK);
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
      if L = 'repair' then L := CustomMessage('HDRepairStep') else L := FmtMessage(CustomMessage('HDStep'), [L]);
      HDPage.SetText(L, FmtMessage(CustomMessage('HDCount'), [IntToStr(Done), IntToStr(Total)]));
      HDPage.SetProgress(Done, Total);
    end;
  end
  else if L <> '' then
    HDLastErr := L;
end;

function RunHD(const Args, Desc: String): Boolean;
var
  App, Py, Params: String;
  RC: Integer;
begin
  Result := False;
  App := ExpandConstant('{app}');
  Py := App + '\tools\python\python.exe';
  Params := '-I -u "' + App + '\tools\hd\make_hd.py" ' + Args + ' --progress "' + ExpandConstant('{tmp}') + '\hd_progress.txt"';
  HDPage := CreateOutputProgressPage(CustomMessage('HDTitle'), CustomMessage(Desc));
  HDPage.SetText(CustomMessage('HDStart'), '');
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

{ Old set out of the way of the new one, or back. Only the listed files: the folder may hold textures of the player. }
procedure MoveHD(const D: String; Back: Boolean);
var
  I: Integer;
  F, O: String;
begin
  if Back then
  begin
    if DirExists(D + OldHDName) then MoveBack(D + OldHDName, D);
    Exit;
  end;
  for I := 0 to HDList.Count - 1 do
  begin
    F := D + HDList[I];
    O := D + OldHDName + '\' + HDList[I];
    if FileExists(F) and not FileExists(O) then
    begin
      ForceDirectories(ExtractFileDir(O));
      RenameFile(F, O);
    end;
  end;
  if FileExists(D + 'Data\HD\version.txt') then RenameFile(D + 'Data\HD\version.txt', D + OldHDName + '\Data\HD\version.txt');
end;

procedure MakeHD(const Ini: String);
var
  D, LogFile: String;
  Old: Boolean;
begin
  D := ExpandConstant('{app}\');
  LogFile := D + 'tools\hd\make_hd.log';
  Old := (IsUpd and (HDState = stOther)) or DirExists(D + OldHDName);
  if Old then MoveHD(D, False);
  if RunHD('--game "' + RemoveBackslash(D) + '"', 'HDDesc') then
  begin
    DelTree(D + OldHDName, True, True, True);
    if not Old then SetIniString('Options', 'HDTextures', '1', Ini);    { the player asked for them just now }
    Exit;
  end;
  DeleteListed(D, HDList);
  DeleteFile(D + 'Data\HD\version.txt');
  DelTree(D + '_hd_work', True, True, True);
  RemoveEmptyDirs(D, HDList);
  if Old then
  begin
    MoveHD(D, True);
    SuppressibleMsgBox(FmtMessage(CustomMessage('HDFailedKept'), [HDLastErr, LogFile]), mbInformation, MB_OK, IDOK);
  end
  else
  begin
    SetIniString('Options', 'HDTextures', '0', Ini);
    SuppressibleMsgBox(FmtMessage(CustomMessage('HDFailed'), [HDLastErr, LogFile]), mbInformation, MB_OK, IDOK);
  end;
end;

{ Makes the smaller levels of the existing textures again. Each file is replaced in one step and the version is written last,
  so after a failure or a killed setup the textures still work and the next update tries again. }
procedure RepairHD;
var
  D: String;
begin
  D := ExpandConstant('{app}\');
  HDLastErr := '';
  if not RunHD('--repair "' + D + 'Data\HD" --listed', 'HDRepairDesc') then
    SuppressibleMsgBox(FmtMessage(CustomMessage('HDRepairFailed'), [HDLastErr, D + 'tools\hd\make_hd.log']), mbInformation, MB_OK, IDOK);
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
  DLPage.SetText(FmtMessage(CustomMessage('DlFile'), [Name]), Url);
  DLPage.SetProgress(0, 1);
  try
    DownloadTemporaryFile(Url, Name, Sha, @OnDl);
    Result := True;
  except
    DLErr := GetExceptionMessage;
  end;
  Log('Download ' + Url + ': ' + IntToStr(Ord(Result)) + ' ' + DLErr);
end;

function PutVendorFile(Name, As_: String): Boolean;
begin
  Result := FileCopy(ExpandConstant('{tmp}\') + Name, ExpandConstant('{app}\') + As_, False);
  if not Result then DLErr := FmtMessage(CustomMessage('DlCopyErr'), [As_]);
end;

procedure VendorFailed(What: String; Kept: Boolean);
var
  M: String;
begin
  if Kept then M := 'DlFailedKept' else M := 'DlFailed';
  SuppressibleMsgBox(FmtMessage(CustomMessage(M), [What, DLErr]), mbInformation, MB_OK, IDOK);
end;

procedure GetVendorFiles(Ini: String);
var
  App: String;
  Ok, NewDlss, NewFsr: Boolean;
begin
  App := ExpandConstant('{app}\');
  NewDlss := False;
  NewFsr := False;
  DLPage := CreateOutputProgressPage(CustomMessage('DlTitle'), CustomMessage('DlDesc'));
  DLPage.Show;
  try
    if WizardIsTaskSelected('dlss') then
    begin
      DLErr := '';
      Ok := GetVendorFile('nvngx_dlss.dll', '{#DlssUrl}', '{#DlssSha}') and PutVendorFile('nvngx_dlss.dll', 'nvngx_dlss.dll') and
            PutVendorFile('nvngx_dlss.license.txt', 'nvngx_dlss.license.txt');
      NewDlss := Ok and (not IsUpd or (DlssState = stMissing));
      if not Ok then
      begin
        if not FileExists(App + 'nvngx_dlss.dll') then DeleteFile(App + 'sl.dlss.dll');
        VendorFailed('NVIDIA DLSS', FileExists(App + 'nvngx_dlss.dll'));
      end;
    end;
    if WizardIsTaskSelected('fsr') then
    begin
      DLErr := '';
      { both files first, then both into the folder: they belong together }
      Ok := GetVendorFile('amd_fidelityfx_loader_vk.dll', '{#FsrBase}amd_fidelityfx_loader_vk.dll', '{#FsrLoaderSha}') and
            GetVendorFile('amd_fidelityfx_upscaler_vk.dll', '{#FsrBase}amd_fidelityfx_upscaler_vk.dll', '{#FsrUpscalerSha}') and
            PutVendorFile('amd_fidelityfx_loader_vk.dll', 'amd_fidelityfx_loader_vk.dll') and
            PutVendorFile('amd_fidelityfx_upscaler_vk.dll', 'amd_fidelityfx_upscaler_vk.dll') and
            PutVendorFile('AMD-FidelityFX-license.txt', 'AMD-FidelityFX-license.txt');
      NewFsr := Ok and (not IsUpd or (FsrState = stMissing));
      if not Ok then
      begin
        if not IsUpd or (FsrState = stMissing) then
        begin
          DeleteFile(App + 'amd_fidelityfx_loader_vk.dll');
          DeleteFile(App + 'amd_fidelityfx_upscaler_vk.dll');
        end;
        VendorFailed('AMD FSR', IsUpd and (FsrState <> stMissing));
      end;
    end;
  finally
    DLPage.Hide;
  end;
  { Upscaler: 1 = the game's own TAAU (default in openw3d.ini), 2 = DLSS, 3 = FSR. An update sets it only if the vendor's
    files were not there before: then the player has just asked for them. }
  if NewDlss then SetIniString('Options', 'Upscaler', '2', Ini)
  else if NewFsr then SetIniString('Options', 'Upscaler', '3', Ini);
end;

{ Removes one line of a section and leaves every other byte of the file alone. }
procedure RemoveIniLine(const F, Section, Line: String);
var
  S, L: AnsiString;
  I, J: Integer;
  Sec: String;
begin
  if not LoadStringFromFile(F, S) then Exit;
  I := 1;
  while I <= Length(S) do
  begin
    J := I;
    while (J <= Length(S)) and (S[J] <> #10) do J := J + 1;
    L := Copy(S, I, J - I);
    if Pos('[', Trim(String(L))) = 1 then Sec := Trim(String(L))
    else if (CompareText(Sec, Section) = 0) and (CompareText(Trim(String(L)), Line) = 0) then
    begin
      if SaveStringToFile(F + '.new', Copy(S, 1, I - 1), False) and SaveStringToFile(F + '.new', Copy(S, J + 1, Length(S)), True) and
         DeleteFile(F) and RenameFile(F + '.new', F) then Log('Removed from ' + F + ': ' + Line);
      Exit;
    end;
    I := J + 1;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  App, Ini: String;
begin
  if CurStep <> ssPostInstall then Exit;
  App := ExpandConstant('{app}\');
  Ini := App + 'openw3d.ini';
  Committed := True;
  { 0.1.0 gave everyone a HUD of 100 %, tiny on large screens. Without the line the game picks the size. Any other value is
    the player's choice, and so is 100 % from now on. }
  if IsUpd and (UpdVer = '0.1.0') then RemoveIniLine(Ini, '[Options]', 'HudScale=100');
  if BackupActive then CommitProgram(App);
  DeleteFile(App + KeptName);
  if WizardIsTaskSelected('dlss') or WizardIsTaskSelected('fsr') then GetVendorFiles(Ini);
  if WizardIsTaskSelected('hd') then MakeHD(Ini)
  else if IsUpd then
  begin
    MoveHD(App, True);     { left by an HD run that was killed }
    if HDRepair then RepairHD;
  end
  else if not HadIni then
    SetIniString('Options', 'HDTextures', '0', Ini);
end;

{ ---------- uninstall ---------- }

var
  UnFiles, UnOrig, UnHD: TStringList;
  UnKeep: Boolean;
  { Another installation that is newer and owns the entry in Windows' list of apps: it must survive. }
  OtherDir: String;
  OtherNames, OtherTexts: TStringList;

procedure SaveOther;
var
  Names: TArrayOfString;
  I: Integer;
  S: String;
  N: Cardinal;
begin
  OtherNames := TStringList.Create;
  OtherTexts := TStringList.Create;
  if not RegQueryStringValue(HKCU, UninstKey, 'Inno Setup: App Path', OtherDir) then OtherDir := '';
  if (OtherDir = '') or (NormDir(OtherDir) = NormDir(ExpandConstant('{app}'))) or not DirExists(OtherDir) then
  begin
    OtherDir := '';
    Exit;
  end;
  if RegGetValueNames(HKCU, UninstKey, Names) then
    for I := 0 to GetArrayLength(Names) - 1 do
      if RegQueryStringValue(HKCU, UninstKey, Names[I], S) then
      begin
        OtherNames.Add('S' + Names[I]);
        OtherTexts.Add(S);
      end
      else if RegQueryDWordValue(HKCU, UninstKey, Names[I], N) then
      begin
        OtherNames.Add('D' + Names[I]);
        OtherTexts.Add(IntToStr(N));
      end;
  FileCopy(ExpandConstant('{autoprograms}\{#AppName}.lnk'), ExpandConstant('{tmp}\p.lnk'), False);
  FileCopy(ExpandConstant('{autodesktop}\{#AppName}.lnk'), ExpandConstant('{tmp}\d.lnk'), False);
end;

procedure RestoreOther;
var
  I: Integer;
  N: String;
begin
  if OtherDir = '' then Exit;
  for I := 0 to OtherNames.Count - 1 do
  begin
    N := Copy(OtherNames[I], 2, 200);
    if OtherNames[I][1] = 'S' then RegWriteStringValue(HKCU, UninstKey, N, OtherTexts[I])
    else RegWriteDWordValue(HKCU, UninstKey, N, StrToInt64Def(OtherTexts[I], 0));
  end;
  FileCopy(ExpandConstant('{tmp}\p.lnk'), ExpandConstant('{autoprograms}\{#AppName}.lnk'), True);
  FileCopy(ExpandConstant('{tmp}\d.lnk'), ExpandConstant('{autodesktop}\{#AppName}.lnk'), True);
end;

function InitializeUninstall: Boolean;
var
  T: String;
begin
  T := ExpandConstant('{app}\tools\');
  UnFiles := LoadList(T + 'files.txt');
  UnOrig := LoadList(T + 'origlist.txt');
  UnHD := LoadList(T + 'hdlist.txt');
  Result := WaitForGame(ExpandConstant('{app}'), UnFiles, 'UnRunning');
end;

{ Removes what this setup, the HD generator and the game itself made; savegames, settings and unknown files stay. }
procedure RemoveAllButPlayerFiles(const App: String);
var
  L: TStringList;
  I: Integer;
  F: String;
begin
  DeleteListed(App, UnHD);
  L := TStringList.Create;
  L.CommaText := 'Data\HD\version.txt,nvngx_dlss.dll,nvngx_dlss.license.txt,sl.dlss.dll,amd_fidelityfx_loader_vk.dll,' +
    'amd_fidelityfx_upscaler_vk.dll,AMD-FidelityFX-license.txt,tools\hd\make_hd.log,_logfile.txt,_asserts.txt,_except.txt,' +
    '_vulkan.log,_hdtextures.log,_textureload.log,_menu.log,_audio.log,_weather.log,_flashlights.log,_smoke_names.log,' +
    'sysinfo.txt,commands.txt,asset_report.txt,profile_log.txt';
  for I := 0 to UnOrig.Count - 1 do
  begin
    F := Lowercase(UnOrig[I]);
    { settings that come with Renegade and are changed by the game or the player }
    if (F = 'server.ini') or (F = 'banlist.txt') or (F = 'data\svrcfg_cnc.ini') then Continue;
    L.Add(UnOrig[I]);
    if (ExtractFileExt(F) = '.mix') or (ExtractFileExt(F) = '.dat') then L.Add(ChangeFileExt(UnOrig[I], '.thu'));
  end;
  DeleteListed(App, L);
  DeleteListed(App, UnFiles);
  DelTree(AddBackslash(App) + '_hd_work', True, True, True);
  DelTree(AddBackslash(App) + OldHDName, True, True, True);
  DelTree(AddBackslash(App) + 'Data\HD\_repair', True, True, True);
  DelTree(AddBackslash(App) + BakName, True, True, True);
  RemoveEmptyDirs(App, UnHD);
  RemoveEmptyDirs(App, UnFiles);
  L.Add('Data\save\x');
  L.Add('Data\config\x');
  RemoveEmptyDirs(App, L);
  L.Free;
end;

{ Caption and note of a large button, separated by a single #10. }
function ButtonText(const Msg: String): String;
begin
  Result := CustomMessage(Msg);
  StringChangeEx(Result, #13, '', True);
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  App: String;
begin
  App := ExpandConstant('{app}');
  if CurUninstallStep = usUninstall then
  begin
    SaveOther;
    UnKeep := SuppressibleTaskDialogMsgBox(CustomMessage('UnAskTitle'), FmtMessage(CustomMessage('UnAskText'), [App]), mbConfirmation,
      MB_YESNO, [ButtonText('UnKeep'), ButtonText('UnDelete')], 0, IDYES) = IDYES;
    if UninstallSilent and (Pos('/deleteall', Lowercase(GetCmdTail)) > 0) then UnKeep := False;
    { Without our own list this is not a folder the setup knows: keep what it does not know. }
    if (UnFiles.Count = 0) or (Length(App) < 4) then UnKeep := True;
  end
  else if CurUninstallStep = usPostUninstall then
  begin
    if UnKeep then RemoveAllButPlayerFiles(App)
    else DelTree(App, True, True, True);
    if not RemoveDir(App) and DirExists(App) and UnKeep then
      SaveStringsToUTF8File(AddBackslash(App) + KeptName, [CustomMessage('KeptNote')], False);
    RestoreOther;
  end;
end;
