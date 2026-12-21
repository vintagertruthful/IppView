# 构建依赖

当前版本仅构建 Windows x64。按 [构建说明](../build-kit/README.md) 准备工具链和外部源码。仓库未包含预编译 SDK 和独立的 M1 JPEG 核心，仅克隆本仓库还无法完成构建。

| 相对路径 | 需要的内容 |
| --- | --- |
| `sdk/x64` | 编解码头文件、静态库及相关组件。目录和库名见 [x64.cmake](../build-kit/x64.cmake)。 |
| `build-source` | libarchive-headers 和 minizip。 |
| `build-kit/runtime/x64`（仓库根目录下） | 如需复用预编译归档助手，请将 ippview-archive-reader.exe 放在这里。 |

M1 的 core 目录包含 decoder.hpp、input.cpp、input.hpp、pixel.cpp、pixel.hpp、scan.cpp 和 scan_bits.hpp。将 IPPVIEW_M1_CORE 指向该目录。IPPVIEW_IPPSTILL_SOURCE 需指向包含 heif_view.cpp 的目录。IPPVIEW_JXL_SOURCE 指向含有匹配依赖的 libjxl 源码根目录。

[组件版本与许可](../THIRD-PARTY-NOTICES.md) · [Rust 依赖清单](RUST-PACKAGES.md)
