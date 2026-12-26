# IppView 第三方声明

IppView 有权授权的原创代码采用 MIT，应用图标由项目作者原创绘制。随包第三方组件的许可、版权、声明和专利文本见 `licenses`。

## 图片解码与显示

This software is based in part on the work of the Independent JPEG Group.

- JPEG、PNG、TIFF 和 WebP 使用 libjpeg-turbo 3.2.0、libpng 1.6.58、zlib-ng 2.3.3、libtiff 4.7.2，以及 libwebp、libwebpdemux 和 libsharpyuv 1.6.0。WebP 专利声明随包提供。
- 相机 RAW 完整解码按需加载独立组件 codecs/ippview-raw.dll。LibRaw 0.23.0-Snapshot202611（a8f6488）选用 CDDL 1.0。完整原始源码随包提供于 licenses/LibRaw-0.23.0-Snapshot202611-a8f6488.tar.gz。详见同目录的 LibRaw-SOURCE.txt、LibRaw-CDDL.txt、LibRaw-COPYRIGHT.txt、LibRaw-NOTICES.txt。组件复用 libjpeg-turbo 和 zlib-ng。
- JPEG XL 使用 libjxl 0.11.2 的解码目标及对应的 Highway、Brotli 和 skcms。IppView 在构建时对 libjxl 的 dec_frame.cc 和 low_memory_render_pipeline.cc 做了局部修改，允许数据齐全的超大多遍图像按组完成系数重建，并为符合条件的静态图按批复用瓦块边界。libjxl 的许可和专利文本随包提供。
- SVG／SVGZ 使用 LunaSVG 3.5.0 及随附的 PlutoVG 和 stb，并可使用 resvg 0.47.0。Rust 运行库和依赖的许可见 `licenses/resvg`。
- TGA／DDS 使用 DirectXTex October 2025，JPEG 2000 使用 OpenJPEG 2.5.4，OpenEXR 和 Radiance HDR 使用 TinyEXR 1.0.12 及该源码树的 stb_image。浮点 ICC 转换使用 Little CMS 2.18。
- HEIC、HEIF、HIF 和 AVIF 优先使用内置 IppStill，MIT 许可见 licenses/IppStill-MIT.txt。部分 HEIF 回退使用 Windows Imaging Component 及系统扩展。AV1 相关专利文本见 licenses/AOMedia-AV1-PATENTS.txt。部分相机 RAW 可以读取文件内已有的 JPEG。程序使用 Windows 提供的 Win32、WIC、Direct2D、D3D11、DXGI、GDI、GDI+ 和字体。

## 归档与识图

- ZIP／CBZ 使用 minizip-ng 4.2.2。7z／CB7 和 RAR 读取使用 libarchive 3.8.11 和 XZ Utils 5.8.1 的 liblzma。普通包使用原生读取器。加密 7z 的索引解析和数据流由 IppView 实现，使用 Windows BCrypt 及上述 liblzma（0BSD，随源码附精简的 5.8.1 接口头文件）。libarchive 的版权与许可见 licenses/libarchive-COPYING.txt、libarchive-file-NOTICES.txt 和 libarchive-compress-NOTICES.txt。RAR 的独立助手使用 rardecode v2.4.6，TAR 读取使用 Go 1.27.4 的 archive/tar。
- 二维码读取使用 [ZXing-C++ 3.2.2](https://github.com/zxing-cpp/zxing-cpp/releases/tag/v3.2.2)（Apache-2.0），仅启用二维码读取和 Unicode 转换。随附的 librscpp 版权所有 © 2016 ZXing authors、© 2017–2026 Axel Waggershauser。许可与字符转换库声明见 `licenses/ZXing-LICENSE.txt` 和 `licenses/libzueci-NOTICES.txt`。
- 离线文字识别可调用用户单独安装的 IppOCR。IppView 不随包分发 OCR 引擎、模型或字典，相关许可与声明见 IppOCR 独立包。

项目源码附有完整的组件来源与构建说明。重新分发时请保留包内相应的版权与许可文本。
