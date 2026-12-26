#define Product "IppView-" + Edition
#define Prog Product + ".Image"
#ifdef Isolation
  #define DesktopDir "{app}"
  #define Prefix "Software\" + Isolation + "\"
#else
  #define DesktopDir "{commondesktop}"
  #define Prefix ""
#endif
#define AppKey Prefix + "Software\" + Product
#define Caps AppKey + "\Capabilities"
#define Classes Prefix + "Software\Classes\"
#define Installed Prefix + "Software\Microsoft\Windows\CurrentVersion\Uninstall\" + Product

[Setup]
#ifdef Isolation
AppId={#Isolation}
PrivilegesRequired=lowest
CreateUninstallRegKey=no
#else
AppId={#Product}
PrivilegesRequired=admin
ChangesAssociations=yes
#endif
SetupArchitecture=x64
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0.10240
AppName=IppView
UninstallDisplayName=IppView
AppVersion=0.5.13
AppPublisher=IppView contributors
AppPublisherURL=https://github.com/vintagertruthful/IppView
VersionInfoVersion=0.5.13.0
VersionInfoProductVersion=0.5.13.0
VersionInfoProductTextVersion=0.5.13
DefaultDirName={autopf}\{#Product}
AppendDefaultDirName=no
DisableDirPage=no
DirExistsWarning=no
DisableProgramGroupPage=yes
DisableReadyPage=no
UninstallDisplayIcon={app}\ippview.exe
SetupIconFile={#AppIcon}
OutputDir={#Destination}
OutputBaseFilename={#BundleName}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ShowLanguageDialog=no
UsePreviousLanguage=yes
CloseApplications=yes
RestartApplications=no

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "zh"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[CustomMessages]
zh.Associations=关联图片格式
en.Associations=Image file associations
zh.Explain=选择要用 IppView 打开的图片格式。
en.Explain=Choose image formats to open with IppView.
zh.Common=常用格式
en.Common=Common
zh.Raw=相机 RAW
en.Raw=Camera RAW
zh.Special=专业格式
en.Special=Professional
zh.Other=其他格式
en.Other=Other
zh.Selected=已选 %1 / %2
en.Selected=Selected %1 / %2
zh.Restore=恢复常用
en.Restore=Use common
zh.All=全选
en.All=Select all
zh.None=全不选
en.None=Clear all
zh.Hint=若双击时弹出选择窗口，请选 IppView，再选“始终”或“仅一次”。
en.Hint=If Windows asks when you open an image, choose IppView, then Always or Just once. Existing defaults are kept.
zh.OtherEdition=另一版本已注册为 IppView。请先卸载该版本，再安装当前版本。
en.OtherEdition=Another edition is registered as IppView. Uninstall it before switching editions.
zh.ExistingDir=目标文件夹已存在，确定要将 IppView 安装到此处吗？
en.ExistingDir=This folder already exists. Install IppView here?
zh.Conflict=该目录已有其他安装或便携版，请选择空目录。旧版安装器用户请先卸载旧版本。
en.Conflict=Choose an empty folder. Uninstall an older installer edition before continuing.
zh.Upgrade=请沿用已登记的安装目录，或先卸载当前版本。
en.Upgrade=Use the existing installation folder or uninstall this edition first.
zh.Image=图片
en.Image=Image
zh.FileIcon=图标
en.FileIcon=Icon
zh.FileCursor=光标
en.FileCursor=Cursor
zh.View=使用 IppView 查看图片。
en.View=View images with IppView.

zh.DesktopLink=创建桌面快捷方式
en.DesktopLink=Create a desktop shortcut
zh.OpenViewer=打开 IppView
en.OpenViewer=Open IppView
zh.LinkConflict=桌面已有同名快捷方式，已保留原文件。
en.LinkConflict=A shortcut with this name already exists on the desktop. The existing file was kept.
zh.LinkFailed=无法创建桌面快捷方式。
en.LinkFailed=Could not create the desktop shortcut.
zh.OpenFailed=无法启动 IppView。
en.OpenFailed=Could not start IppView.

[Files]
#include Payload

#ifndef Isolation
[InstallDelete]
Type: files; Name: "{commonprograms}\{#Product}.lnk"; Check: HasPriorInstall

[Icons]
Name: "{commonprograms}\IppView"; Filename: "{app}\ippview.exe"; WorkingDir: "{app}"
#endif

[Registry]
; Keep the location used by the viewer to detect a separate installation.
Root: HKA; Subkey: "{#Installed}"; ValueType: string; ValueName: "InstallLocation"; ValueData: "{app}"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKA; Subkey: "{#AppKey}"; Flags: uninsdeletekeyifempty
Root: HKA; Subkey: "{#Caps}"; ValueType: string; ValueName: "ApplicationName"; ValueData: "IppView"; Flags: uninsdeletekey
Root: HKA; Subkey: "{#Caps}"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "{cm:View}"
Root: HKA; Subkey: "{#Caps}"; ValueType: string; ValueName: "ApplicationIcon"; ValueData: """{app}\ippview.exe"",0"
Root: HKA; Subkey: "{#Classes}{#Prog}"; ValueType: string; ValueData: "{cm:Image}"; Flags: uninsdeletekey
Root: HKA; Subkey: "{#Classes}{#Prog}"; ValueType: string; ValueName: "FriendlyTypeName"; ValueData: "{cm:Image}"
Root: HKA; Subkey: "{#Classes}{#Prog}\Application"; ValueType: string; ValueName: "ApplicationName"; ValueData: "IppView"
Root: HKA; Subkey: "{#Classes}{#Prog}\Application"; ValueType: string; ValueName: "ApplicationIcon"; ValueData: """{app}\ippview.exe"",0"
Root: HKA; Subkey: "{#Classes}{#Prog}\DefaultIcon"; ValueType: expandsz; ValueData: "{code:ShellImageIcon}"
Root: HKA; Subkey: "{#Classes}{#Prog}\shell\open\command"; ValueType: string; ValueData: """{app}\ippview.exe"" ""%1"""
#include RegistryEntries
Root: HKA; Subkey: "{#Prefix}Software\RegisteredApplications"; ValueType: string; ValueName: "IppView"; ValueData: "Software\{#Product}\Capabilities"; Check: HasSelection
Root: HKA; Subkey: "{#Prefix}Software\RegisteredApplications"; ValueName: "IppView"; Flags: deletevalue dontcreatekey; Check: RemoveCurrent
Root: HKA; Subkey: "{#Prefix}Software\RegisteredApplications"; ValueName: "{#Product}"; Flags: deletevalue dontcreatekey; Check: RemoveLegacy

[Code]
var
  Formats: TWizardPage;
  Checks: array[0..85] of TNewCheckBox;
  Handlers: array[0..85] of String;
  Tabs: array[0..3] of TNewButton;
  Groups: array[0..85] of Integer;
  Totals: array[0..3] of Integer;
  CountLabel: TNewStaticText;
  Count: Integer;
  Existing: String;
  Updating: Boolean;
  DesktopOption, OpenOption: TNewCheckBox;


function AssocQueryString(Flags, Kind: Cardinal; Extension: String; Extra: NativeInt;
  Buffer: String; var Size: Cardinal): Integer;
  external 'AssocQueryStringW@shlwapi.dll stdcall';

function UseSharedDefault(Ext: String): Boolean;
var Id, Previous, Suffix: String; Size: Cardinal;
begin
  Result := False;
  if RegQueryStringValue(HKA, '{#Caps}\FileAssociations', '.' + Ext, Previous) and
     (CompareText(Previous, '{#Prog}.' + Ext) = 0) then Exit;
  Size := 256;
  SetLength(Id, Size);
  // ASSOCSTR_PROGID reports the effective handler without changing user defaults.
#ifdef Isolation
  Suffix := '.{#Isolation}.' + Ext;
#else
  Suffix := '.' + Ext;
#endif
  if AssocQueryString(0, 20, Suffix, 0, Id, Size) <> 0 then Exit;
  if (Size > 1) and (Size <= 256) then
    Result := CompareText(Copy(Id, 1, Size - 1), '{#Prog}') = 0;
end;

function Handler(Param: String): String;
begin
  Result := Handlers[StrToInt(Param)];
end;

function ShellImageIcon(Param: String): String;
begin
  if not RegQueryStringValue(HKLM, 'Software\Classes\SystemFileAssociations\image\DefaultIcon', '', Result)
     or (Result = '') then Result := ExpandConstant('{sys}\shell32.dll,-16823');
end;

function Selected(Index: Integer): Boolean;
begin
  Result := Checks[Index].Checked;
end;

function UseTyped(Index: Integer): Boolean;
begin
  Result := Selected(Index) and (Handlers[Index] <> '{#Prog}');
end;

function UseShared(Index: Integer): Boolean;
begin
  Result := Selected(Index) and (Handlers[Index] = '{#Prog}');
end;

function HasSelection: Boolean;
begin
  Result := Count > 0;
end;

function RegisteredPath(Name: String): String;
begin
  Result := '';
  RegQueryStringValue(HKA, '{#Prefix}Software\RegisteredApplications', Name, Result);
end;

function HasPriorInstall: Boolean;
begin
  Result := Updating;
end;

function RemoveCurrent: Boolean;
begin
  Result := (not HasSelection) and
    (CompareText(RegisteredPath('IppView'), 'Software\{#Product}\Capabilities') = 0);
end;

function RemoveLegacy: Boolean;
begin
  Result := CompareText(RegisteredPath('{#Product}'), 'Software\{#Product}\Capabilities') = 0;
end;

function OwnsType(Ext: String): Boolean;
var Owner: String;
begin
  Result := RegQueryStringValue(HKA, '{#Classes}.' + Ext, '', Owner) and
    ((CompareText(Owner, '{#Prog}') = 0) or (CompareText(Owner, '{#Prog}.' + Ext) = 0));
end;

procedure RefreshCount(Sender: TObject);
var I: Integer;
begin
  Count := 0;
  for I := 0 to 85 do
    if Selected(I) then Count := Count + 1;
  CountLabel.Caption := FmtMessage(CustomMessage('Selected'), [IntToStr(Count), '86']);
end;

procedure SetSelection(Sender: TObject);
var I, Mode: Integer;
begin
  Mode := TNewButton(Sender).Tag;
  for I := 0 to 85 do
    Checks[I].Checked := (Mode = 1) or ((Mode = 2) and (Groups[I] = 0));
  RefreshCount(nil);
end;

procedure ChooseGroup(Sender: TObject);
var I, G: Integer;
begin
  G := TNewButton(Sender).Tag;
  for I := 0 to 3 do Tabs[I].Font.Style := [];
  Tabs[G].Font.Style := [fsBold];
  for I := 0 to 85 do Checks[I].Visible := Groups[I] = G;
end;

function AddButton(LabelName: String; X, Y, W, Id: Integer; Tab: Boolean): TNewButton;
begin
  Result := TNewButton.Create(Formats);
  Result.Parent := Formats.Surface;
  Result.Caption := CustomMessage(LabelName);
  Result.Tag := Id;
  Result.SetBounds(X, Y, W, ScaleY(26));
  if Tab then Result.OnClick := @ChooseGroup else Result.OnClick := @SetSelection;
end;

procedure AddFormat(I, G: Integer; Ext: String);
var Box: TNewCheckBox; W, N: Integer; Typed, Candidates, Command: String;
begin
  Typed := '{#Prog}.' + Ext;
  if IsUninstaller then begin
    // Settings can add file types that were not selected on installation.
    Candidates := '{#Classes}.' + Ext + '\OpenWithProgids';
    if RegDeleteValue(HKA, Candidates, '{#Prog}') then
      RegDeleteKeyIfEmpty(HKA, Candidates);
    if RegDeleteValue(HKA, Candidates, Typed) then
      RegDeleteKeyIfEmpty(HKA, Candidates);
    if RegQueryStringValue(HKA, '{#Classes}' + Typed + '\shell\open\command', '', Command) and
       (CompareText(Command, ExpandConstant('"{app}\ippview.exe" "%1"')) = 0) then
      RegDeleteKeyIncludingSubkeys(HKA, '{#Classes}' + Typed);
    if OwnsType(Ext) then
      RegDeleteValue(HKA, '{#Classes}.' + Ext, '');
    Exit;
  end;
  if UseSharedDefault(Ext) then Handlers[I] := '{#Prog}'
  else Handlers[I] := Typed;
  Groups[I] := G;
  N := Totals[G];
  Totals[G] := N + 1;
  W := Formats.SurfaceWidth div 6;
  Box := TNewCheckBox.Create(Formats);
  Checks[I] := Box;
  Box.Parent := Formats.Surface;
  Box.SetBounds((N mod 6)*W, ScaleY(40+(N div 6)*30), W, ScaleY(24));
  Box.Caption := Uppercase(Ext);
  if Updating then
    Box.Checked := RegValueExists(HKA, '{#Caps}\FileAssociations', '.' + Ext)
  else Box.Checked := G = 0;
  Box.OnClick := @RefreshCount;
end;

procedure AllFormats;
begin
  #include Controls
end;

function DesktopPath: String;
begin
  Result := ExpandConstant('{#DesktopDir}\IppView.lnk');
end;

function OwnDesktopLink: Boolean;
var Digest: String;
begin
  Result := False;
  if not RegQueryStringValue(HKA, '{#AppKey}', 'DesktopShortcutSHA256', Digest) then Exit;
  if not FileExists(DesktopPath) then Exit;
  try
    Result := CompareText(GetSHA256OfFile(DesktopPath), Digest) = 0;
  except
    Log(GetExceptionMessage);
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then begin
    if OwnDesktopLink then DeleteFile(DesktopPath);
    RegDeleteValue(HKA, '{#AppKey}', 'DesktopShortcutSHA256');
    AllFormats;
    if RemoveCurrent then RegDeleteValue(HKA, '{#Prefix}Software\RegisteredApplications', 'IppView');
  end;
end;

function FinishOption(const Caption: String; Top: Integer): TNewCheckBox;
begin
  Result := TNewCheckBox.Create(WizardForm);
  Result.Parent := WizardForm.FinishedPage;
  Result.SetBounds(WizardForm.FinishedLabel.Left, Top, WizardForm.FinishedLabel.Width, ScaleY(21));
  Result.Caption := Caption;
  Result.Checked := True;
end;

procedure CurPageChanged(CurPageID: Integer);
begin
  if (CurPageID <> wpFinished) or WizardSilent or Assigned(DesktopOption) then Exit;
  DesktopOption := FinishOption(CustomMessage('DesktopLink'),
    WizardForm.FinishedLabel.Top + WizardForm.FinishedLabel.Height + ScaleY(12));
  OpenOption := FinishOption(CustomMessage('OpenViewer'), DesktopOption.Top + ScaleY(25));
end;

procedure CurStepChanged(CurStep: TSetupStep);
var Viewer, Dir: String; Code: Integer;
begin
  if (CurStep <> ssDone) or WizardSilent or not Assigned(DesktopOption) then Exit;
  Dir := ExpandConstant('{app}');
  Viewer := AddBackslash(Dir) + 'ippview.exe';
  if DesktopOption.Checked then begin
    try
      if FileExists(DesktopPath) then begin
        if not OwnDesktopLink then MsgBox(CustomMessage('LinkConflict'), mbInformation, MB_OK);
      end else begin
        CreateShellLink(DesktopPath, 'IppView', Viewer, '', Dir, '', 0, SW_SHOWNORMAL);
        if not RegWriteStringValue(HKA, '{#AppKey}', 'DesktopShortcutSHA256', GetSHA256OfFile(DesktopPath)) then
          Log('Could not record the desktop shortcut.');
      end;
    except
      MsgBox(CustomMessage('LinkFailed') + #13#10 + GetExceptionMessage, mbError, MB_OK);
    end;
  end;
  if OpenOption.Checked then
    if not ExecAsOriginalUser(Viewer, '', Dir, SW_SHOWNORMAL, ewNoWait, Code) then
      MsgBox(CustomMessage('OpenFailed') + #13#10 + SysErrorMessage(Code), mbError, MB_OK);
end;

procedure InitializeWizard;
var W, Y: Integer; Hint: TNewStaticText;
begin
  Updating := RegQueryStringValue(HKA, '{#Installed}', 'InstallLocation', Existing) and
    RegValueExists(HKA, '{#Caps}', 'ApplicationName');
  Formats := CreateCustomPage(wpSelectDir, CustomMessage('Associations'), CustomMessage('Explain'));
  W := Formats.SurfaceWidth div 4;
  Tabs[0] := AddButton('Common', 0, 0, W-ScaleX(4), 0, True);
  Tabs[1] := AddButton('Raw', W, 0, W-ScaleX(4), 1, True);
  Tabs[2] := AddButton('Special', 2*W, 0, W-ScaleX(4), 2, True);
  Tabs[3] := AddButton('Other', 3*W, 0, W-ScaleX(4), 3, True);
  AllFormats;
  Y := ScaleY(170);
  CountLabel := TNewStaticText.Create(Formats);
  CountLabel.Parent := Formats.Surface;
  CountLabel.SetBounds(0, Y+ScaleY(4), W, ScaleY(22));
  AddButton('All', W, Y, W-ScaleX(4), 1, False);
  AddButton('None', 2*W, Y, W-ScaleX(4), 0, False);
  AddButton('Restore', 3*W, Y, W-ScaleX(4), 2, False);
  Hint := TNewStaticText.Create(Formats);
  Hint.Parent := Formats.Surface;
  Hint.AutoSize := False;
  Hint.WordWrap := True;
  Hint.SetBounds(0, Y+ScaleY(38), Formats.SurfaceWidth, ScaleY(44));
  Hint.Caption := CustomMessage('Hint');
  ChooseGroup(Tabs[0]);
  RefreshCount(nil);
end;

function FolderStillEmpty(const Dir: String): Boolean;
var Entry: TFindRec;
begin
  Result := False;
  if not FindFirst(AddBackslash(Dir) + '*', Entry) then Exit;
  try
    repeat
      if (Entry.Name <> '.') and (Entry.Name <> '..') then Exit;
    until not FindNext(Entry);
    Result := True;
  finally
    FindClose(Entry);
  end;
end;

function NextButtonClick(CurPageID: Integer): Boolean;
var Dir: String;
begin
  Result := True;
  if (CurPageID <> wpSelectDir) or WizardSilent then Exit;
  Dir := RemoveBackslashUnlessRoot(Trim(WizardForm.DirEdit.Text));
  if (CompareText(Dir, AddBackslash(ExtractFileDrive(Dir))) = 0) or
     (CompareText(Dir, ExpandConstant('{autopf}')) = 0) then begin
    Dir := AddBackslash(Dir) + '{#Product}';
    WizardForm.DirEdit.Text := Dir;
  end;
  if not DirExists(Dir) then Exit;
  if Updating and (CompareText(Dir, Existing) = 0) then Exit;
  if FolderStillEmpty(Dir) then Exit;
  Result := MsgBox(CustomMessage('ExistingDir') + #13#10#13#10 + Dir,
    mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var Dir: String;
begin
  Dir := WizardDirValue;
  Result := '';
  if (RegisteredPath('IppView') <> '') and
    (CompareText(RegisteredPath('IppView'), 'Software\{#Product}\Capabilities') <> 0) then
    Result := CustomMessage('OtherEdition')
  else if FileExists(AddBackslash(Existing)+'uninstall.exe') and (Existing <> '') then
    Result := CustomMessage('Conflict')
  else if Updating and (CompareText(Existing, Dir) <> 0) then
    Result := CustomMessage('Upgrade')
  else if FileExists(AddBackslash(Dir)+'portable.flag') or
    ((not Updating) and (FileExists(AddBackslash(Dir)+'ippview.exe') or
      FileExists(AddBackslash(Dir)+'uninstall.exe'))) then
    Result := CustomMessage('Conflict');
end;
