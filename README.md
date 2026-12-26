# ![Folio 7 · 七页，iPod nano 7 小说与漫画阅读器](artwork/folio7-banner.png)

[**↓ 下载 Folio 7 · 1.0 RC3**](https://github.com/wxhwxhwxh2002/nano7-reader/releases/tag/v1.0.0-rc.3)

[**English community edition**](https://github.com/Pavel-4n/nano7-reader-English) by [@Pavel-4n](https://github.com/Pavel-4n) · [English installation guide](https://github.com/Pavel-4n/nano7-reader-English/blob/main/docs/install-and-use.md)

在 iPod nano 7 上看小说和漫画。可以直接复制 UTF-8 文本或图片，也可以用随附的 Folio 7 Studio 在电脑上把 EPUB、PDF、CBZ 整理成书库。漫画支持双击放大和日漫翻页方向，小说与漫画都能存书签；边读边听时音量键照常调音乐。

**RC3 支持带插图的小说和自选字体。** 在 Studio 导入 EPUB，正文插图会独立成页，宽图自动旋转，双击可放大 3 倍。也可以把自己的 TTF 或 OTF 转成四档字号的字体包，在 Nano 上预览和切换。这个版本还修复了书架超过 12 本时封面反复加载和末尾缺图的问题。[导入与使用方法](docs/安装与使用.md#插图和字体)

要腾出空间，在书架点「管理」可删整本书；在章节列表点「管理」可单独删一章。[操作与备份说明](docs/安装与使用.md#在-nano-上删书或删章节)

## 第一次使用

下载 [RC3 发布页](https://github.com/wxhwxhwxh2002/nano7-reader/releases/tag/v1.0.0-rc.3) 的 `Folio-7-1.0-RC3.zip` 并完整解压。普通用户只需要这个试用包。设备端已在 **2015 款 iPod nano 7，1.1.2（39A10023），NanoApps 1.0.1 / ABI 2** 上测试。

- [自己安装、导入第一本书和回退](docs/安装与使用.md)
- [交给本地 agent 安装，含可复制的任务说明](docs/给安装助手.md)

桌面名称为 **Folio 7**，安装目录沿用 `Apps/Reader Next.nanoapp`。旧用户沿原目录升级即可保留阅读进度和手动书签。

感谢 [Pavel-4n](https://github.com/wxhwxhwxh2002/nano7-reader/pull/1) 翻译阅读器、Studio 和安装指南，并分享英文 RC2 在 **2012 款 iPod nano 7** 上的实测结果与截图。

## 从源码构建

以下命令在 macOS 的仓库根目录执行。准备 Git、Make、ARM GNU Toolchain（含 arm-none-eabi-gcc 和 binutils）、Rust/Cargo（SDK 要求 Rust 1.85 或更新）和 Python 3。复核时使用 GCC 15.2.0、Python 3.12、Pillow 13.0.0 和 pyelftools 0.33。首次构建需要联网取得依赖。

```sh
git clone https://github.com/nfzerox/NanoApps.git ../NanoApps
git -C ../NanoApps checkout --detach 0c2bd815217b964f364edd527ae07c72b4217b94
export NANOAPPS_ROOT="$(cd ../NanoApps && pwd)"
python3 -m venv .venv
. .venv/bin/activate
python -m pip install Pillow==13.0.0 pyelftools==0.33
make -C device PYTHON="$(command -v python)"
python device/package_nanoapp.py
```

产物在 `device/build/Folio-7-ABI2.zip`。上游工具在 ZIP 中写入打包时间，比较独立构建时请核对解压后的三个文件。安装教程列有设备包和主程序指纹，完整包的 `SHA256SUMS.txt` 还列有图标与 manifest 的指纹。安装 macOS 命令行开发工具后可运行 `python tests/round12_polish_test.py`，用临时生成的样本复核 R12 的缩放锚点、触摸抢占、文本边界和书签角标。运行 `python tests/round13_delete_test.py` 可在临时书库复核删除按钮边界、章节保留、部分失败与每帧删除次数。

在 macOS 上运行以下测试。样书和测试字形在临时目录生成，无需连接 Nano。

```sh
python tests/round14_thumb_test.py
python tests/round15_epub_img_test.py
python tests/round16_fonts_zoom_test.py
```

浏览器写入测试需要 Node.js、可供 Node 加载的 Playwright 和桌面 Chrome。运行 `node tests/studio_manifest_test.cjs` 可在临时浏览器配置中验证冲突预检、写后校验和过期缓存清理顺序。

## 许可与试用范围

自有代码及图标采用 MIT。JPEG 解码器中的全尺寸 8×8 IDCT 沿用 MPEG-2 参考实现，系数及该函数适用 [MSSG 原声明](licenses/MSSG-IDCT.txt)。NanoApps、ipodhax 和 silverutil 的声明在 [SDK 许可](licenses/NanoApps-MIT.txt)，离线 PDF 组件的声明及构建方式在 [pdfjs](studio/pdfjs/BUILD.txt)。设备端验收、电脑端覆盖范围及待实测项目见[安装教程](docs/安装与使用.md)。

设备包还链接了 GCC 15.2 的部分 libgcc 整数运算例程，相关许可和运行库例外条款随附于 `licenses/GCC-*.txt`。
