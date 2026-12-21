# 构建 IppView 安装版和便携包

按 [x64 构建说明](../build-kit/README.md) 准备 Win11 和 Win10 的 portable-x64 目录。使用 PowerShell 7 和 [Inno Setup 7](https://jrsoftware.org/isinfo.php) 的 x64 版编译器，构建时需有简体中文语言文件。此版使用 7.1.1 x64。两个版本分别执行以下命令。

```powershell
foreach ($edition in 'Win11','Win10') {
    .\installer\package.ps1 -Edition $edition -BuildDirectory E:\ippview-build -Release -InnoCompiler 'C:\Tools\Inno7\ISCC.exe'
}
```

省略 `-InnoCompiler` 时只生成 ZIP。省略 `-Release` 时文件名包含 dev。两种包共用经过 AMD64 检查的程序和许可文件。只有便携包带 portable.flag。安装版采用 Inno Setup 原生 x64 外壳，旧版 NSIS 脚本不再用于打包。

安装器请求管理员授权，默认目录为系统 Program Files 下的 IppView-Win11 或 IppView-Win10。两版分别登记安装目录、卸载项、开始菜单入口和文件关联候选。覆盖安装时保留已有路径和格式选择。旧 NSIS 安装请先卸载。

首次安装默认勾选常用的 24 种扩展名。其余 62 种分为相机 RAW、专业格式和其他格式。所选扩展名登记到全机的 OpenWithProgids 和应用 Capabilities。安装器不改写 UserChoice。用户可在完成页打开 [Windows 默认应用](https://learn.microsoft.com/windows/apps/develop/launch/launch-default-apps-settings) 自行确认。卸载仅移除本版登记和安装文件，保留个人文件。

`-TestIsolation IppViewQA-Example01` 仅用于测试。该构建将注册表操作限制在独立的 HKCU 测试前缀中，跳过管理员授权、系统卸载登记、开始菜单和启动默认应用设置。请始终指定独立的测试目录，勿发布测试构建。
