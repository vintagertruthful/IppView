# IppView 0.5.10beta · Windows x64

经常读条漫，现在可以省去每次打开图片后再点一次「条漫连续阅读」的步骤。长截图和条漫的滚动速度也能单独调整了。

## 从双击的那一页开始读

在 **设置 → 浏览 → 长图阅读** 中打开 **默认开启条漫连续阅读**。比如一章有 30 张图片，双击第 12 张就从第 12 张开始，向上可以看前一页，向下可以接着读。

- 支持文件夹和压缩包。至少需要两张可读取的静态 JPEG、PNG、WebP 或 AVIF 图片。页数不足时仍按单图打开。
- 按 `Esc` 退出本次连续阅读。接下来手动翻图时不会反复进入，重新打开图片时再按设置生效。
- 默认保持关闭。偶尔读漫画，仍可在右键菜单中选择「条漫连续阅读」。需要记住位置时，可以另外开启「保存阅读进度」。

## 调整每格滚动的距离

在同一页选择 **阅读滚轮速度**，即可启用自定义速度。看文字密集的截图可以试试 **0.75×**，快速浏览长条漫画可以试试 **1.5×** 或 **2×**。

共七档可选，分别为 0.5×、0.75×、1×、1.25×、1.5×、2× 和 3×。关闭「自定义长图滚轮速度」会恢复 1×，重新开启时沿用上次选择。普通看图和 `Ctrl + 滚轮` 缩放不受影响。

![在浏览设置中开启条漫连续阅读并调整滚轮速度](https://raw.githubusercontent.com/vintagertruthful/IppView/v0.5.10beta/docs/screenshots/reading-settings.png)

## 下载与升级

| 系统 | 安装版 | 绿色版 |
| --- | --- | --- |
| Windows 11 x64 | [下载安装器](https://github.com/vintagertruthful/IppView/releases/download/v0.5.10beta/IppView-0.5.10beta-Win11-setup-x64.exe) | [下载 ZIP](https://github.com/vintagertruthful/IppView/releases/download/v0.5.10beta/IppView-0.5.10beta-Win11-portable-x64.zip) |
| Windows 10 x64 | [下载安装器](https://github.com/vintagertruthful/IppView/releases/download/v0.5.10beta/IppView-0.5.10beta-Win10-setup-x64.exe) | [下载 ZIP](https://github.com/vintagertruthful/IppView/releases/download/v0.5.10beta/IppView-0.5.10beta-Win10-portable-x64.zip) |

- **安装版**需要管理员权限。使用上一版 Inno 安装器的用户，可选择相同系统版本，沿用原目录升级。完成页可以选择创建桌面快捷方式和打开 IppView。
- **绿色版**请完整解压到可写目录，运行 `ippview.exe`。如果移动了解压目录，请在「设置 → 图片 → 支持的图片格式与文件关联」中重新应用关联。
- **离线 OCR** 仍可按需在设置中下载 [IppOCR x64](https://github.com/vintagertruthful/IppOCR/releases/tag/v0.1.0)。已装好的组件无需重复下载。
- 本版为 Beta 测试版，安装器未做代码签名。可用 PowerShell 的 `Get-FileHash` 与 [SHA256SUMS.txt](https://github.com/vintagertruthful/IppView/releases/download/v0.5.10beta/SHA256SUMS.txt) 对照。原生 Windows 10 仍待实机验证。

[图文介绍与快捷键](https://github.com/vintagertruthful/IppView#readme) · [反馈问题](https://github.com/vintagertruthful/IppView/issues) · [上一版](https://github.com/vintagertruthful/IppView/releases/tag/v0.5-beta.1-x64)
