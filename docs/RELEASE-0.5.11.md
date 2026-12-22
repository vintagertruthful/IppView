# IppView 0.5.11 · Windows x64

查看 PSD 和 PSB 设计稿时，IppView 可以先显示文档里的缩略图，再自动切换到清晰画面。基础看图功能已内置，无需另装组件。

## 打开设计稿

- 本地文件超过 256 MiB 也可以尝试打开。超大画布按窗口尺寸生成预览，实际可读范围取决于压缩方式、画布尺寸和可用内存。
- 优先读取 Photoshop 保存的合成图。没有可用合成图时，尝试按正确顺序合成 8 位 RGB 栅格图层，支持常见分组、蒙版、剪贴图层、正片叠底和滤色。
- 修正部分 CMYK 文件的透明度和 RGB 半透明边缘，改进灰度、索引色、Lab 和高位深图像的显示。
- 在压缩包里也能查看 PSD 和 PSB。右键打开「图片信息」，可以查看文档尺寸、像素来源、位深、通道数和图层记录数。

## 画面与原稿有差异时

复杂图层样式、调整图层等效果可能无法完整重建。可以在 Photoshop 中开启「最大兼容性」后另存副本，保留合成图。如果只能读取缩略图或缩小预览，IppView 会标明「仅预览」，并停用原尺寸导出。

## 下载与升级

| 系统 | 安装版 | 绿色版 |
| --- | --- | --- |
| Windows 11 x64 | [下载安装器](https://github.com/vintagertruthful/IppView/releases/download/v0.5.11/IppView-0.5.11-Win11-setup-x64.exe) | [下载 ZIP](https://github.com/vintagertruthful/IppView/releases/download/v0.5.11/IppView-0.5.11-Win11-portable-x64.zip) |
| Windows 10 x64 | [下载安装器](https://github.com/vintagertruthful/IppView/releases/download/v0.5.11/IppView-0.5.11-Win10-setup-x64.exe) | [下载 ZIP](https://github.com/vintagertruthful/IppView/releases/download/v0.5.11/IppView-0.5.11-Win10-portable-x64.zip) |

- **安装版**需要管理员权限。使用上一版 Inno 安装器的用户，可选择相同系统版本，沿用原目录升级。完成页可以选择创建桌面快捷方式和打开 IppView。
- **绿色版**请完整解压到可写目录，运行 `ippview.exe`。如果移动了解压目录，请在「设置 → 图片 → 支持的图片格式与文件关联」中重新应用关联。
- **离线 OCR** 仍可按需在设置中下载 [IppOCR x64](https://github.com/vintagertruthful/IppOCR/releases/tag/v0.1.0)。已装好的组件无需重复下载。
- 本版为预发布版本，安装器未做代码签名。可用 PowerShell 的 `Get-FileHash` 与 [SHA256SUMS.txt](https://github.com/vintagertruthful/IppView/releases/download/v0.5.11/SHA256SUMS.txt) 对照。原生 Windows 10 仍待实机验证。

[图文介绍与快捷键](https://github.com/vintagertruthful/IppView#readme) · [反馈问题](https://github.com/vintagertruthful/IppView/issues) · [上一版](https://github.com/vintagertruthful/IppView/releases/tag/v0.5.10beta)
