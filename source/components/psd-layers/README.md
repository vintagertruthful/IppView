# PSD 图层组件

在本版 `ippview.exe` 所在目录找到或新建 `codecs` 文件夹，把 `ippview-layers.exe` 放进去。用查看器打开本地 PSD 或 PSB，右键单击画面，选择「PSD 图层…」。删除这个组件即可移除入口。组件与查看器分别构建，默认安装包和更新清单保持不变。

也可以单独运行组件，再拖入 PSD 或 PSB。旧版查看器没有菜单入口，压缩包内的文档需要先解压。命令行支持 `ippview-layers.exe [--en] [文件路径]`。

## 查看与导出

- 点击复选框或按空格切换图层与分组的可见性。隐藏分组会保留子层各自的开关。
- 勾选「单独预览所选图层」后，选中图层可查看自己的像素，包括隐藏组中的图层。单独查看分组时保留子层的可见性。点「还原」恢复打开时的状态。
- 「导出 PNG…」按原画布尺寸导出当前组合或单独预览结果，保留透明区域和图层位置。只写入新文件，不覆盖已有文件或修改源文档。
- 在图层列表里按 `Enter` 切换单独预览，`Esc` 退出单独预览或关闭窗口。`Ctrl + O` 打开文件，`Ctrl + S` 导出 PNG。

组件读取 Photoshop 保存的 8 位 RGB 栅格数据，支持普通、正片叠底、滤色、常见分组、像素蒙版与剪贴关系。文字、智能对象和部分形状依赖文档中已有的像素，不能在这里编辑。导出沿用原始 RGB 数值，不做 ICC 转换。

调整层、复杂效果、特殊混合模式或蒙版可能被跳过。窗口会标记这些图层，导出的组合也会缺少相关效果。核对最终外观时请对照主窗口里的文档合成图。文档最多读取 2048 条图层记录和 64 层分组。画布超过 4800 万像素时仅可预览，复杂组合还受解码工作量和临时内存限制。

## 构建

从仓库根目录使用 x64 MSVC 开发者命令行。已有配置完成的查看器构建目录且指定了 `IPPVIEW_CODEC_ROOT` 时，可以单独构建和安装组件。将以下路径替换为自己的构建目录与查看器所在目录。

```bat
cmake --build build --config Release --target ippview-layers
cmake --install build --config Release --component PhotoshopLayers --prefix D:\IppView
```

独立构建只需 CMake、Windows SDK、x64 MSVC 和使用静态运行库的 zlib 或兼容版 zlib-ng。下例的前缀目录包含 `include\zlib.h` 和 `lib\zlibstatic.lib`。

```bat
cmake -S source/components/psd-layers -B build-layers -G Ninja -DCMAKE_BUILD_TYPE=Release -DIPPVIEW_ZLIB_ROOT=D:\sdk
cmake --build build-layers
```

产物位于 `build-layers\codecs\ippview-layers.exe`。分发时请一并保留项目许可及所链接的 zlib 许可。
