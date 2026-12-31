# FortScan

FortScan 是一个不依赖第三方库的 Fortran 源码扫描器，用于生成**项目接口与变量文档**，服务于求解器的二次开发（尤其是检查点/重启机制）。

它从 `main.f90` 中的 `PROGRAM` 单元出发，解析：

- 自由格式与固定格式 Fortran；
- `MODULE`、`SUBROUTINE`、`FUNCTION`、`PROGRAM` 与派生类型；
- `USE` 关联、别名和 `ONLY` 列表；
- `CALL` 语句以及表达式中的函数引用；
- 形参、函数结果、局部变量、模块变量、`COMMON` 成员；
- 显式 `INTERFACE`、命名通用接口及其具体过程；
- `INCLUDE` 与带引号的 `#include`；
- 变量的读、写、作为实参传递的位置；
- 从入口程序出发的静态可达性、未解析/间接/歧义调用；
- Markdown 按二级标题分区后按 10000 行上限切分，顺序编号为 `0001.md`、`0002.md` 等；
- 控制台两阶段进度条（扫描、生成 Markdown/JSON）。
- 附带 Markdown → TeX 批量转换和分片 TeX 编译合并 PDF 的脚本与 Pandoc 模板。

输出是一组顺序编号的本地 Markdown 文件和一份机器可读 JSON。扫描器没有网络代码、没有遥测；源码和生成的报告只留在本机。

## 交付内容（源码 release）

本仓库不提交预编译可执行文件。`release/` 中的压缩包是**源码 + Visual Studio 2017 工程**，用户在自己的 Windows 7 开发平台用 VS2017 编译。

Release 包包含：

- `src/forscan.cpp`：单文件 C++11 实现；
- `LICENSE`：MIT 许可证；
- `FortScan.sln`、`FortScan.vcxproj`、`FortScan.vcxproj.filters`：VS2017 / v141 工程；
- `build.bat`：使用 `cl` 的替代构建脚本；
- `CMakeLists.txt`；
- `tests/fixture/`：最小 Fortran 样例；
- `tests/check_fixture.py`：可选的回归脚本；
- `tools/pandoc-template.tex`、`tools/md_to_tex.py`、`tools/tex_to_pdf.py`、
  `tools/requirements.txt`：
  Markdown → TeX → PDF 辅助工具。

## 编译（Windows 7 + VS2017 v141）

推荐直接打开 `FortScan.sln`，选择 `Release | x64`（也可选 `Win32`），生成后运行。

工程设置：

- 平台工具集：`v141`（VS2017）；
- C++ 标准：默认 C++14，源码只使用 C++11 特性；
- 字符集：Unicode；
- 运行时库：静态 CRT（`/MT`），不需要额外部署 VC++ 运行库；
- 预处理器：`_WIN32_WINNT=0x0601`、`WINVER=0x0601`（Windows 7）；
- 子系统：控制台。

如果本机 VS2017 没有 Windows 8.1 SDK，项目会提示重新指定 Windows SDK。将“项目属性 → 常规 → Windows SDK 版本”改为本机已安装版本即可；源码只使用 Windows 7 已提供的 API。

也可以从“x64 Native Tools Command Prompt for VS 2017”运行：

```bat
build.bat
```

或使用 CMake（如已安装）：

```bat
cmake -S . -B build -G "Visual Studio 15 2017" -A x64
cmake --build build --config Release
```

## 使用

```bat
forscan.exe --input C:\work\solver
           --entry src\main.f90
           --output C:\work\solver_scan
           -I C:\work\solver\include
           -I C:\work\solver\src
```

选项：

- `--input DIR` / `-i DIR`：Fortran 工程根目录；
- `--entry FILE` / `-e FILE`：入口文件，默认 `main.f90`；可以是文件名，也可以相对 `--input` 的路径；
- `--output DIR` / `-o DIR`：输出目录，默认 `forscan_output`；
- `-I DIR` / `--include-dir DIR`：额外的 `INCLUDE` 搜索目录，可重复；
- `--max-md-lines N`：单个 Markdown 文件的最大行数，默认 `10000`，最小 `100`；
- `--help`、`--version`。

也支持位置参数：

```bat
forscan.exe C:\work\solver C:\work\solver_scan --entry src\main.f90
```

输出：

```text
solver_scan/
  0001.md
  0002.md
  0003.md
  ...
  project_model.json
```

Markdown 文件按文档顺序从 `0001.md` 开始连续编号。每个文件最多 `10000` 行
（可用 `--max-md-lines` 调整）。生成时以二级标题 `##` 为章节边界，超长章节继续按行数
切分；不会重复章节标题。超长表格在行边界处拆开，续片重复表头；围栏代码块会先闭合、
再在新文件中续写，保证每个 Markdown 文件都能单独解析。

工具不会自动删除输出目录中已有的 Markdown（包括旧版本的
`project_interfaces_and_variables.md`、`1. Scan summary.md`，以及上次生成的编号文件）。
建议每次使用新的输出目录；如果要复用目录，请先清理旧的 `.md`。

## 控制台进度条

扫描器在 `stderr` 输出两个阶段：

```text
[1/2] Scan      [###############.......]  62% 30/48 files
[2/2] Markdown  [###########...........]  45% 30/48 steps
```

- 扫描阶段：文件解析进度 + 过程调用/变量解析进度；
- Markdown 阶段：各章节、每个过程接口的生成进度以及按行数拆分的进度，结束时同时写出 JSON；
- 在真实控制台中用 `\r` 原地刷新；如果 `stderr` 被重定向，则只输出阶段的开始/结束行；
- 进度条只用 ASCII 字符，适配 Windows 7 控制台；
- 扫描器本身不内置 PDF 转换；`tools/` 提供可选的 Markdown → TeX → PDF 流程。

## 文档结构

顺序编号的 Markdown 文件包含：

1. 扫描摘要；
2. 从入口程序出发的可达调用链；
3. 模块及模块接口；
4. 派生类型；
5. 每个过程的完整接口、哑元、结果、局部变量、外部变量引用、调用和 I/O；
6. 变量索引（模块变量、COMMON 分组、局部/形参/结果变量）；
7. 检查点导向的状态清单：
   - 候选持久状态（模块变量、COMMON、SAVE 局部变量、程序级变量）；
   - 名称启发式筛选出的时间/步数/CFL/残差候选；
   - 可达过程中的 Fortran I/O 语句；
   - 名称中包含 checkpoint/restart/file/output 类词的调用；
8. 解析诊断，以及未解析、间接、类型绑定和歧义调用。

报告中每个变量都带有声明位置、所属模块/过程、类型、维度、属性、读写/实参使用位置。`project_model.json` 是同一模型的结构化版本，可供后续脚本或二次开发工具使用。

## Markdown → TeX → PDF 工具

`tools/` 下提供一套可选流程，分别处理 Markdown 批量转 TeX 和 TeX 分片
编译成册。它需要本机已安装 Python 3.7+、Pandoc 和 LaTeX 引擎（MiKTeX 或
TeX Live）；合并步骤还需要 Python 包 `pypdf`，可执行：

```bat
python -m pip install -r tools\requirements.txt
```

先批量转换编号 Markdown：

```bat
python tools\md_to_tex.py --input forscan_output --output forscan_output\tex
```

再逐片编译并合并成单个 PDF：

```bat
python tools\tex_to_pdf.py --input forscan_output\tex --output forscan_output\report.pdf
```

- 默认只处理 `0001.md`/`0001.tex` 这类数字文件；可用 `--all-md`、`--all-tex`
  处理任意名称；
- 默认引擎为自动探测（优先 `xelatex`，其次 `lualatex`、`pdflatex`），也可用
  `--engine xelatex` 明确指定；
- 模板关闭 Pandoc 代码高亮，生成的每个 `.tex` 都是可独立编译的完整文档；
- 模板允许最多 20 层嵌套列表，并使用带横向页的 `longtable` 布局；
  因此**每个包含表格的页面会单独转为横向页**，表格前后会新增分页；
- 编译脚本逐个编译 `.tex`，再把各片 PDF 按顺序合并，避免一次性载入完整大文档；
  **每个分片会从新的一页开始，分片末尾可能有空白**，这是分片编译的取舍；
- 合并由 `pypdf`（或 `PyPDF2`）完成，保留分片中的横向表格页和连续页码；
- 脚本会在每个分片编译时续接页码，最终 PDF 的页码连续；
- 中间文件和日志保存在 `--build-dir`（默认 `<input>/_tex_build`）中；
- 编号 Markdown 拆分逻辑不会改变；旧的非编号 `.md` 仍不会被自动删除。

## 验证情况

已用最小样例验证检查点状态、include、模块变量和形参，包括：

- `t`、`nstep` 等模块变量的写入位置；
- `state%q` 通过派生类型组件进行的写入；
- `SAVE`/初始化局部变量；
- PARAMETER 常量不会进入检查点候选清单。

已在 Wannier Tools 2.5.1 的 `src/` 源码目录（48 个 Fortran 源文件）上做过工程级回归：

- 识别 9 个模块、17 个派生类型、433 个过程/接口条目、7580 个变量；
- 从 `src/main.f90` 出发标记 249 个可达过程；
- 解析了显式接口和命名通用接口（例如模块 `sparse` 中的 `WTParCSRMatVec` 及其具体过程）；
- 缺少 `mpif.h`、`mkl_dss.f90` 或 ELPA/MKL 模块时，会将缺口作为诊断列出，而不是猜测其内容。
- 两阶段进度条可在 Windows 7 控制台中原地刷新，关闭重定向时输出简洁阶段行。
- `tools/md_to_tex.py` 和 `tools/tex_to_pdf.py` 已用 Pandoc 3.1.3、XeLaTeX、
  pdfLaTeX 和 pypdf 验证：深层列表可编译，表格页横向，合并后的 PDF 页码连续。

## 已知边界

FortScan 是静态源码分析器，不是 Fortran 编译器：

- 不进行类型检查，不理解全部预处理器宏；条件编译分支的代码都保留，可能导致重复或歧义；
- 代码中由宏拼出的调用、过程指针调用、哑过程调用无法静态解析，会标记为间接或未解析；
- `ABSTRACT INTERFACE` 会被跳过并计数，不展开其内部签名；
- 模块过程/函数重载通过参数个数过滤，仍可能留下歧义，报告中明确标出；
- 同一过程名在多个源文件中重复定义、或编译时通过构建系统二选一时，报告会列出所有候选并标记歧义；
- `COMMON` 成员在不同过程中的声明分开记录，检查点清单按块名聚合；
- 变量“写入”是按语法和符号表近似判断的；经未解析外部调用、指针别名或回调产生的副作用无法完整追踪。

这些边界都会在报告中明确呈现，不会把未知项伪装成已解析项。

## 安全与保密

- 工具不包含 socket、HTTP 或任何外发逻辑，不调用外部服务；
- 报告包含源码标识符、文件结构、类型和接口信息，应按源码同等机密级别保管；
- 扫描器本身不读取 GitHub 凭据，也与本仓库的发布脚本无关；
- 生成报告时不需要联网。

## 许可证

本项目采用 MIT 许可证，详见 [LICENSE](LICENSE)。
