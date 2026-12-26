# IppView 主程序源码

版本为 IppView v0.5 Beta 1。主程序使用 C++20 和 Win32，图片呈现使用 Direct2D 与 DXGI。

| 位置 | 内容 |
| --- | --- |
| [src/app](src/app/) | 查看器入口、窗口、浏览、视口和设置 |
| [src/imaging](src/imaging/) | 解码、缩放补图、动画、缓存和色彩管理 |
| [src/archive](src/archive/) | 压缩包索引、密码处理和归档读取 |
| [src/ui](src/ui/) | 菜单、设置、编辑器、导航器和其他界面控件 |
| [src/vision](src/vision/) | 二维码、OCR、识别界面与组件接口 |
| [src/windows](src/windows/) | Windows 兼容、文件交互、关联和实况图 |
| [src/resources](src/resources/) | 应用图标、对话框和 Windows 版本资源 |
| [components](components/) | 归档助手、可选 OCR、SVG 桥接和 [PSD 图层组件](components/psd-layers/) |
| [tests](tests/) | 预览缓存、渐进式 JPEG 和 PSD/PSB 图层回归测试 |

当前发行变体使用 MSVC、Windows SDK 和对应架构的编解码库。 [构建说明](../build-kit/README.md) · [依赖布局](../dependencies/README.md) · [安装器工程](../installer/)

在配置好编解码 SDK 的构建目录中，可用下列命令开启测试。需要 Python 3 生成小型 PSD 和 PSB 样本，所有测试数据都在本地创建。正常构建不需要启用此选项。

```bat
cmake -S source -B build -DIPPVIEW_BUILD_TESTS=ON
cmake --build build --config Release --target test-preview-cache test-progressive-jpeg test-photoshop-layers
ctest --test-dir build -C Release --output-on-failure
```
