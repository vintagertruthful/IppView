# 扩展格式构建

在 Visual Studio 2022 的目标架构开发终端中编译各依赖，使用 Release 和静态 MSVC 运行库。各架构分别安装到独立前缀，配置 IppView 时使用 `-DIPPVIEW_EXTENDED_ROOT=<prefix>`。此配置还需要原有的 `IPPVIEW_CODEC_ROOT`。

| 组件 | 构建选项与输出 |
| --- | --- |
| LunaSVG 3.5.0 | 源码包含配套 PlutoVG。每次从原版重建前在源码根目录应用 [补丁](patches/lunasvg-local-resources.patch)。设置 `BUILD_SHARED_LIBS=OFF`、`LUNASVG_BUILD_EXAMPLES=OFF`，安装两个静态库及头文件。 |
| DirectXTex October 2025 | 静态构建，关闭 `BUILD_TOOLS`、`BUILD_SAMPLE`、`BUILD_DX11`、`BUILD_DX12` 和 `BC_USE_OPENMP`。复制或安装 `DirectXTex.lib` 和头文件。 |
| libjxl 0.11.2 | 准备上游 `deps.sh` 锁定的 Highway、Brotli、skcms。静态配置并开启 `JPEGXL_ENABLE_SKCMS`，关闭测试、工具、示例、jpegli、SJPEG、OpenEXR、文档、基准和 JNI。生成 `jxl_dec` 和 `jxl_cms` 目标，将这两个库和 `hwy.lib`、`brotlidec.lib`、`brotlicommon.lib` 复制到 `lib`，并复制生成目录下的 `lib/include/jxl` 到 `include`。 |

扩展模块 ippview-codecs.dll 提供 SVG、JPEG XL 和配置启用的 JPEG 2000。使用同一架构的 EXE 和 DLL。[第三方声明](../THIRD-PARTY-NOTICES.md)
