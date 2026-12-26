# 构建 IppView 安装版和便携包

按 [x64 构建说明](../build-kit/README.md) 准备 Win11 和 Win10 的 portable-x64 目录。使用 PowerShell 7 和 [Inno Setup 7](https://jrsoftware.org/isinfo.php) 的 x64 版编译器，构建时需有简体中文语言文件。此版使用 7.1.1 x64。两个版本分别执行以下命令。

```powershell
foreach ($edition in 'Win11','Win10') {
    .\installer\package.ps1 -Edition $edition -BuildDirectory E:\ippview-build -Release -InnoCompiler 'C:\Tools\Inno7\ISCC.exe'
}
```

省略 `-InnoCompiler` 时只生成 ZIP。省略 `-Release` 时文件名包含 dev。两种包共用经过 AMD64 检查的程序和许可文件。只有便携包带 portable.flag。安装版采用 Inno Setup 原生 x64 外壳，旧版 NSIS 脚本不再用于打包。

安装器请求管理员授权，首次安装仍分别使用系统 Program Files 下的 IppView-Win11 和 IppView-Win10 文件夹。更新时保留用户原有目录，不移动或重命名。点击「浏览」，在「浏览文件夹」窗口左下角选择「新建文件夹」，可以直接在目录树内改名并选用。安装时才在磁盘创建新目录。选中已有目录时不会再自动追加系统版本后缀。

安装和升级时创建开始菜单快捷方式。在安装完成页可分别勾选「创建桌面快捷方式」和「打开 IppView」，两项默认开启，点击「完成」后执行。静默安装跳过这两项。卸载时只清理安装器创建且未被改动的公共桌面快捷方式。卸载列表和安装版默认应用登记名称为 IppView。覆盖同一系统版本的旧版时沿用原目录和已选格式，迁移旧的开始菜单入口和应用名称。安装器保留原有 AppId。每个新登记的扩展名使用固定的 ProgID，例如 IppView-Win11.Image.jpg 和 IppView-Win11.Image.png。若当前默认仍为旧版的共享标识，继续沿用它，保留先前的选择。切换系统构建时请先卸载另一版。旧 NSIS 安装请先卸载。

资源管理器的「类型」列按格式显示「JPEG 图片」「PNG 图片」等名称。安装版覆盖升级时会刷新已勾选格式的名称，便携版更新后可在设置中点击「应用关联」刷新。极早期多个格式共用同一标识的旧关联保留为「图片」，以保留 Windows 记住的打开方式。

文件图标跟随本机 Windows 的通用图片类型，开始菜单和应用列表保留 IppView 程序图标。此设置不改动资源管理器的图片内容缩略图或其他程序的文件图标。

安装版设置读取安装器登记的全机格式。点击「应用关联」时请求管理员许可，应用后查询 Windows Shell，区分当前默认、其他应用和待选择。便携版手动应用只登记当前用户，打开程序本身不会自动修改关联。便携版为新选格式使用独立的固定标识，例如 IppView-Win11.Portable.jpg，打开命令指向当前解压目录。与安装版并存时保留安装版在全机登记的路径。

首次安装默认勾选常用的 24 种扩展名。其余 62 种分为相机 RAW、专业格式和其他格式。所选扩展名会登记到全机 OpenWithProgids 和应用 Capabilities。没有文件类型映射的扩展名会补上 IppView 的文件类型。取消勾选及卸载时，仅当映射仍指向本版才移除。其他应用已有的映射和 Windows 用户选择保持不变。当 Windows 识别到新的候选程序时，即使原先由「照片」打开，首次双击也可能出现选择窗口。选中 IppView 并点击「始终」后，Windows 会对该扩展名记住选择。重复安装和应用关联使用相同标识，不主动重复提示。是否弹出由 Windows 版本、系统策略和此前的选择决定。查看本地图片时，用「文件 → 打开方式…」可主动调出系统选择窗口。安装和应用关联时不逐项弹窗。更换已有默认程序须经 [Windows 系统界面](https://learn.microsoft.com/en-us/windows/apps/develop/windows-integration/default-apps-platform) 确认。

`-TestIsolation IppViewQA-Example01` 仅用于测试。该构建将注册表操作限制在独立的 HKCU 测试前缀中，跳过管理员授权、系统卸载登记和开始菜单。请始终指定独立的测试目录，勿发布测试构建。
