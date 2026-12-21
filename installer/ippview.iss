#define Product "IppView-" + Edition
#define Prog Product + ".Image"
#ifdef Isolation
  #define Prefix "Software\" + Isolation + "\"
#else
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
AppName=IppView {#Edition}
AppVersion=0.5 Beta 1
AppPublisher=IppView contributors
AppPublisherURL=https://github.com/vintagertruthful/IppView
VersionInfoVersion=0.5.0.0
DefaultDirName={autopf}\{#Product}
DisableDirPage=no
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
zh.Explain=选择将 IppView 加入「打开方式」的格式。默认应用需在 Windows 设置中确认。
en.Explain=Choose formats for Open with. Confirm default apps in Windows Settings.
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
zh.Hint=下方按钮适用于所有分类。可以不选任何格式，稍后在 IppView 设置中调整。
en.Hint=These buttons affect all groups. You can skip associations and choose later in IppView.
zh.Defaults=打开 Windows 默认应用设置
en.Defaults=Open Windows Default Apps
zh.Conflict=该目录已有其他安装或便携版，请选择空目录。旧版安装器用户请先卸载旧版本。
en.Conflict=Choose an empty folder. Uninstall an older installer edition before continuing.
zh.Upgrade=请沿用已登记的安装目录，或先卸载当前版本。
en.Upgrade=Use the existing installation folder or uninstall this edition first.
zh.Image=IppView 图片
en.Image=IppView image
zh.View=使用 IppView 查看图片。
en.View=View images with IppView.

[Files]
#include Payload

#ifndef Isolation
[Icons]
Name: "{commonprograms}\{#Product}"; Filename: "{app}\ippview.exe"; WorkingDir: "{app}"

[Run]
Filename: "{app}\ippview.exe"; Parameters: "--windows-default-apps"; Description: "{cm:Defaults}"; Flags: postinstall skipifsilent runasoriginaluser nowait; Check: HasSelection
#endif

[Registry]
; Keep the location used by the viewer to detect a separate installation.
Root: HKA; Subkey: "{#Installed}"; ValueType: string; ValueName: "InstallLocation"; ValueData: "{app}"; Flags: uninsdeletevalue uninsdeletekeyifempty
Root: HKA; Subkey: "{#AppKey}"; Flags: uninsdeletekeyifempty
Root: HKA; Subkey: "{#Caps}"; ValueType: string; ValueName: "ApplicationName"; ValueData: "{#Product}"; Flags: uninsdeletekey
Root: HKA; Subkey: "{#Caps}"; ValueType: string; ValueName: "ApplicationDescription"; ValueData: "{cm:View}"
Root: HKA; Subkey: "{#Caps}"; ValueType: string; ValueName: "ApplicationIcon"; ValueData: """{app}\ippview.exe"",0"
Root: HKA; Subkey: "{#Classes}{#Prog}"; ValueType: string; ValueData: "{cm:Image}"; Flags: uninsdeletekey
Root: HKA; Subkey: "{#Classes}{#Prog}\DefaultIcon"; ValueType: string; ValueData: """{app}\ippview.exe"",0"
Root: HKA; Subkey: "{#Classes}{#Prog}\shell\open\command"; ValueType: string; ValueData: """{app}\ippview.exe"" ""%1"""
#include RegistryEntries
Root: HKA; Subkey: "{#Prefix}Software\RegisteredApplications"; ValueType: string; ValueName: "{#Product}"; ValueData: "Software\{#Product}\Capabilities"; Flags: uninsdeletevalue; Check: HasSelection
Root: HKA; Subkey: "{#Prefix}Software\RegisteredApplications"; ValueName: "{#Product}"; Flags: deletevalue; Check: not HasSelection

[Code]
var
  Formats: TWizardPage;
  Checks: array[0..85] of TNewCheckBox;
  Tabs: array[0..3] of TNewButton;
  Groups: array[0..85] of Integer;
  Totals: array[0..3] of Integer;
  CountLabel: TNewStaticText;
  Count: Integer;
  Existing: String;
  Updating: Boolean;

function Selected(Index: Integer): Boolean;
begin
  Result := Checks[Index].Checked;
end;

function HasSelection: Boolean;
begin
  Result := Count > 0;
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
var Box: TNewCheckBox; W, N: Integer;
begin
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
  #include Controls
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

function PrepareToInstall(var NeedsRestart: Boolean): String;
var Dir: String;
begin
  Dir := WizardDirValue;
  Result := '';
  if FileExists(AddBackslash(Existing)+'uninstall.exe') and (Existing <> '') then
    Result := CustomMessage('Conflict')
  else if Updating and (CompareText(Existing, Dir) <> 0) then
    Result := CustomMessage('Upgrade')
  else if FileExists(AddBackslash(Dir)+'portable.flag') or
    ((not Updating) and (FileExists(AddBackslash(Dir)+'ippview.exe') or
      FileExists(AddBackslash(Dir)+'uninstall.exe'))) then
    Result := CustomMessage('Conflict');
end;
