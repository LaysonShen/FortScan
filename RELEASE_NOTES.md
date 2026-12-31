# FortScan 1.4.2

离线可用性修复：

- 移除 `pypdf`/`PyPDF2` 依赖，合并改回使用 LaTeX 自带的 `pdfpages`；
- 模板在编译日志中记录横向页范围，`tex_to_pdf.py` 据此逐页合并；
- 合并后仍保留横向表格页和连续页码；
- 所有 `.tex` 文件需要重新生成，以便模板写入横向页标记。

## FortScan 1.4.1

修复 TeX → PDF 工具在大型报告上的问题：

- 解除 LaTeX `itemize` 的深层嵌套限制，支持最多 20 层嵌套列表；
- 所有 `longtable` 表格所在页面改为横向排版；
- 用 `pypdf`（或 `PyPDF2`）合并分片 PDF，保留每页的尺寸和方向；
- 修复 `Path.write_text(..., newline=...)` 对 Python 3.8 及更早版本的兼容性；
- 合并后的 PDF 页码仍保持连续。

## FortScan 1.4.0

新增 Markdown → TeX → PDF 辅助工具：

- `tools/pandoc-template.tex`：完整的 Pandoc LaTeX 模板；
- `tools/md_to_tex.py`：把编号 Markdown 批量转换为独立 `.tex` 文件；
- `tools/tex_to_pdf.py`：逐个用 LaTeX 编译 `.tex`，再用 `pdfpages` 合并为单个 PDF；
- 分片独立编译，避免一次载入完整大文档；分片边界会自然另起一页；
- 各分片页码由编译脚本连续编号，合并后的 PDF 页码连续；
- 支持 `xelatex`、`lualatex`、`pdflatex`，默认自动探测。

## FortScan 1.3.0

控制 Markdown 输出行数，保证便于逐文件转换为 TeX/PDF：

- Markdown 文件按文档顺序编号为 `0001.md`、`0002.md` 等；
- 每个文件默认最多 10000 行，可使用 `--max-md-lines N` 调整（最小 100）；
- 以二级标题作为章节边界，超长章节继续切分；
- 不重复章节标题，避免拼接后出现重复内容；
- 超长表格按行拆分，续片重复表头；围栏代码块闭合后再续写；
- 不再生成单独的章节索引 Markdown。

## FortScan 1.2.0

Markdown 输出按二级标题拆分：

- 每个 `##` 章节单独保存为 Markdown 文件；
- 文件名直接使用章节标题，例如 `1. Scan summary.md`；
- 保留 `project_interfaces_and_variables.md` 作为章节索引；
- `project_model.json` 保持不变。

## FortScan 1.1.0

新增控制台进度条：

- 扫描阶段显示文件解析/过程解析进度；
- Markdown 阶段显示各章节与每个过程接口的生成进度（同时写出 JSON）；
- 进度条在真实控制台原地刷新，重定向时只输出阶段开始/结束；
- 不内置 PDF 转换。

许可证设置为 MIT（见 `LICENSE`）。

## FortScan 1.0.1

修复 Windows/MSVC 编译问题：

- 将目录遍历使用的字符串容器改为 `vector<string>`，修复 Windows 分支中
  `vector<wstring>::push_back(string)` 的 C2664 错误；
- 对 MSVC 的 `_wfopen` 关闭 C4996 安全警告，并在 VS 工程与 `build.bat`
  中同步加入 `_CRT_SECURE_NO_WARNINGS`。

功能与 1.0.0 相同，未包含预编译可执行文件。

## FortScan 1.0.0

首个源码版本，面向 Windows 7 + Visual Studio 2017 v141。

## 特性

- 从 `main.f90` 入口扫描 Fortran 工程，生成 Markdown + JSON 接口/变量文档；
- 支持自由格式、固定格式、`INCLUDE` 与带引号 `#include`；
- 解析模块、过程、派生类型、`USE`、别名、`ONLY` 和通用接口；
- 生成入口可达调用链，区分已解析、歧义、间接、类型绑定和未解析调用；
- 记录模块变量、COMMON、SAVE 局部变量、程序级变量的读写与实参传递位置；
- 面向检查点开发提供状态候选清单、时间命名启发式和 I/O 语句位置；
- 单文件 C++11 实现，无第三方依赖、无网络代码、无遥测。

## 构建

- 打开 `FortScan.sln`，使用 `Release|x64` 或 `Release|Win32`；
- 或运行 `build.bat`；
- 或使用 CMake 生成 VS2017 工程。

发布包不包含预编译可执行文件。

## 回归

- 最小 Fortran 样例；
- 现有 `mda_adapter.f90` 适配器模块的源码扫描；
- Wannier Tools 2.5.1 `src/` 目录的工程级扫描。

详见 `README.md`。
