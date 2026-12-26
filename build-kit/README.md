# 构建 IppView v0.5.13

主程序采用 MSVC 和 Windows SDK。发行构建使用 Visual Studio 2022 Build Tools、Windows SDK 10.0.26100.0、CMake 3.31.8 和 Ninja 1.12.1。归档助手使用 Go。准备 [匹配架构的依赖路径](../dependencies/README.md)，将 CMake、Ninja 和 Go 加入构建终端的 PATH。离线构建可先放入已编译的对应架构归档助手。

扩展格式构建复用自研 M1 的 JPEG 核心（已验证 `new-decoder2` 提交 `cbfd11f`）。默认读取工作区 `new-decoder2/core`。独立构建时将环境变量 `IPPVIEW_M1_CORE` 指向同一版本的 `core` 目录，直接使用 CMake 时可传 `-DIPPVIEW_M1_CORE=<core>`。只读编译，不复制源码，也无需运行独立解码器项目。

x64 构建在共享输出目录的 libraw-sdk 下准备 LibRaw 0.23.0-Snapshot202611。首次构建从官方 GitHub 获取固定提交的源码并校验 SHA-256，离线时可预放同一份 LibRaw-0.23.0-Snapshot202611-a8f6488.tar.gz。两版复用同一 DLL 和源码包，不向 Git 提交依赖或产物。单独配置扩展格式构建需先运行 build-path.ps1 和 prepare-libraw.ps1，再传入 -DIPPVIEW_LIBRAW_ROOT=<输出根>/libraw-sdk。配置与许可见 [LibRaw 声明](../source/licenses/LibRaw-SOURCE.txt)。

超大 JPEG XL 使用与共享 SDK 匹配的 libjxl 0.11.2 及其 Highway 源码。在其他机器上请将 IPPVIEW_JXL_SOURCE 指向带第三方依赖的 libjxl 源码根目录。直接使用 CMake 时传入同名路径参数。构建只在输出目录生成修改的帧调度和瓦块边界处理单元，保持上游 /std:c++17 和 /MT 设置。JxlGroups.cmake 核对原始帧源码、低内存渲染管线源码、Highway 头文件和 jxl_dec.lib 的 SHA-256。升级 SDK 时应将它们作为一组复核，并验证多遍、单遍及动画样本。

二维码读取使用 [ZXing-C++ 3.2.2](https://github.com/zxing-cpp/zxing-cpp/releases/tag/v3.2.2) 的 QR 读取器和 Unicode 转换。首次配置会下载并校验发行源码包。离线构建可先将 `zxing-cpp-3.2.2.zip` 放在输出根目录，供 Win10 和 Win11 共用。直接运行 CMake 时可传入 `-DIPPVIEW_ZXING_ARCHIVE=<源码包绝对路径>`。旧依赖目录中的 zxing 不再使用。

在匹配架构的 Visual Studio 开发者命令提示符，从仓库根目录运行。输出根目录使用 ASCII 路径。

```bat
build-kit\build.cmd x64 E:\ippview-build Win11
build-kit\build.cmd x64 E:\ippview-build Win10
```

仅支持 x64，输出目录为 `Win10/portable-x64` 和 `Win11/portable-x64`。打包步骤见 [安装器工程](../installer/README.md)。

两个预设使用 libarchive 读取 7z／CB7，JPEG 增益图显示基础图。请通过 IPPVIEW_IPPSTILL_SOURCE 指定 [IppStill](https://github.com/vintagertruthful/IppStill) 的源码目录。IppStill 提供 HEIC、HEIF、HIF 与 AVIF 解码。部分 HEIF 可回退至系统，相机 RAW 完整解码使用 LibRaw。

主程序和安装器的 Windows 数字版本为 `0.5.13.0`，显示版本为 `0.5.13`。正式发放新构建时使用与验证材料对应的新标签和版本文件名。
