# 本地游戏 · Qt Minecraft 启动器（非官方）

> **非官方项目**：与 Mojang Studios、Microsoft 无关联，未经其批准或背书。Minecraft 是 Mojang/Microsoft 的商标。本项目不分发游戏本体、Java 运行时、模组或加载器文件；请使用自己合法取得的游戏。

一个使用 **C++17 + Qt 6（全量 Kirigami/QML 界面，不链接 Qt Widgets）** 编写的本地 Minecraft Java 版启动器，在 Linux 桌面（AMD64）上开发并完成实机验证；支持本地游戏检查与启动、官方版本清单与安装、自动 Java 管理、离线/微软账号、实例隔离与导入、实验版压缩包、旧版/远古版、Fabric/Quilt/Forge/NeoForge/LiteLoader/Legacy Fabric、OptiFine、模组前置库、锁定下载源与断点续传、按实例生效的版本组件（核心补丁、客户端替换与 LWJGL 切换），以及 HMCL 式版本分区下载页、树形 LQJ 导出、关闭确认与优雅退出、低占用软件渲染开关、KDE 主题同步与界面语言（内置简体中文，可加载外置 `.lang`）。微软登录使用本机未跟踪文件提供的项目自有 Client ID；真实登录与 Mojang 白名单联测待验证。

**主要功能**

- **Kirigami/QML 界面**。首页可启动当前实例。通过「实例」打开独立的新建与管理窗口。
- **关闭与退出**：点关闭先弹确认（空闲/有在途任务/游戏运行中三种说明）；确认后取消在途登录、下载/安装、元数据、启动准备等请求，保留下载 `.part` 断点，游戏继续运行（`detach()`），启动器有界等待后退出；设置页提供「关闭时确认」开关（默认开）。
- **HMCL 式下载页**：版本按正式版/快照版/远古版本/愚人节版本/其他分区（默认仅正式版展开，搜索跨区并自动展开），愚人节版本单独成区；自动安装（推荐版本 + 加载器）与手动安装（分类浏览、选版本、加载器/OptiFine、安装清单五分组、预计下载/已可复用）；进度含在途字节，取消保留断点可续传。整合包可从文件、目录或 HTTPS 直链导入。
- **下载引擎**：连接复用、按慢换源与来源健康度、动态分块与并发档位（平衡/低占用/高速，可限速）、元数据并行与 Java/游戏下载重叠、in-flight 进度。
- **低占用与主题**：未指定渲染方式时默认使用 Qt Quick 软件渲染；保留已保存的选择。滚动不够流畅时，在设置页关闭「低占用模式」并重启即可回到硬件渲染。启动器跟随 KDE 配色、图标与字体；应用内浅色、深色选择覆盖系统配色。
- **界面语言**：设置页可切换界面语言，立即生效。内置简体中文（`zh_CN`）与英文（`en_US`），其他语言通过应用数据目录的 `lang/<code>.lang` 提供；整合包作者描述、实例备注等原始数据不翻译。详见[界面语言](#界面语言)。
- 官方清单浏览与原版安装：校验下载、断点续传、逐文件自动换源，可锁定官方源/BMCLAPI；本地补件与单文件临时换源。
- Java 自动匹配与下载；实例级 Java 指定。
- 多实例隔离、已有游戏导入、官方实验版 ZIP 导入、模组依赖自动补齐。
- 旧版布局与远古 Alpha/Beta；Fabric、Quilt、Forge、NeoForge、LiteLoader、Legacy Fabric；OptiFine 独立安装与 Forge/NeoForge 组合（按发布方依据拦截已知冲突）。
- **版本组件与核心补丁/替换**：实例管理窗口「版本」分区列出 Minecraft、LWJGL、加载器、OptiFine、替换客户端 JAR 与核心补丁；补丁后者优先、可上下移；冲突先说明原因，可查看有依据的兼容候选并在确认后生效；只保留一步「回滚上次变更」；改动只作用于当前实例，不写共享原版 JAR。详见[版本组件、核心补丁与替换](#版本组件核心补丁与替换)。
- **树形 LQJ 导出**：按实例目录树选择随包、仅写清单或排除；核心补丁逐项确认可分发后才随包；替换客户端 JAR（含同内容改名副本）与探针不随包；OptiFine 二进制（安装包/受管模组 JAR 及改名副本）不随包，但 `config/optifine`、资源包内 `optifine` 配置/资源与 `OptiFabric` 等普通模组可正常选择；共享游戏本体目录不进入导出树，原版核心文件名（含当前实例版本对应的客户端/服务端 JAR 与改名副本）既不能作为随包补丁，也不会进入 `data/`。详见[LQJ 整合包格式](docs/lqj.md)。
- 启动准备移出界面线程；启动诊断与凭据脱敏。
- 微软账号登录协议流程已实现（系统浏览器 PKCE / 设备码 → Xbox Live/XSTS → Minecraft 资格与档案），支持凭据库/本地加密持久化、自动静默刷新、多账号并存与刷新失败要求重新登录；真实登录联测与公开分发接入方式见 [ADR-0005](docs/adr/0005-local-client-id-conflict.md)、[工单 36](.scratch/qt-minecraft-launcher/issues/36-microsoft-login-experience.md) 与 [微软登录接入教程](docs/guides/microsoft-login-setup.md)。

**截图（2026-12-26，真实 KDE Wayland 会话，暗色 Breeze 配色）**

![启动器首页](docs/evidence/screenshots/home-final.png)

![HMCL 式下载页](docs/evidence/screenshots/download-final.png)

![设置页](docs/evidence/screenshots/settings-final.png)

> 截图来自 Linux AMD64 真实 KDE Wayland 会话（1040×720），启动器界面里显示的本机路径已隐藏。6 页最终截图（首页/下载/设置/账号/实例/模组）与更多实测记录见 [docs/evidence/qml-rewrite-validation.md](docs/evidence/qml-rewrite-validation.md) §5.4 与 [docs/evidence/](docs/evidence/)。

**本地验证状态（2027-01-01；LQJ/组件/界面语言合入候选）**：在 Linux AMD64 上，启动器与 CLI 均从当前工作树构建成功；`scripts/check-i18n.py` 通过（简中/英文各 4915 键、36 个 QML 文件、1 个 JS 文件、119 个 C++ 文件）；按 `scripts/check.sh` 登记的全部 **61 个套件分批以 `JOBS=2` 构建运行，累计 1151 passed / 0 failed / 2 skipped**（真实实验包 `importzip`、官方目录缓存 `compat` 缺失时按设计跳过）。这些批次覆盖完整套件列表，但因单次工具执行时限而未由单个 `scripts/check.sh` 进程贯穿完成；没有把已有 2026-12-26 的 KDE 会话记录当作本轮语言切换实测。`desktop-file-validate` 通过；本轮未完成真实 KDE 会话、外置语言图形渲染或 Windows/macOS 交叉编译复测。历史下载、性能和平台边界见 [docs/evidence/qml-rewrite-validation.md](docs/evidence/qml-rewrite-validation.md) §5。**未达标**：硬件渲染空闲 RSS +10.5%、二进制 +15.6%；**未做**：1.20.1 真实 UI 全量安装到完成、HMCL 同机对比、真实微软登录/KWallet 联测。

此前 2026-12-22 的实机记录仍作为历史证据保留：Linux AMD64 完成真实下载、安装与实机启动（1.20.1、1.12.2、1.6.4、13w41a、a1.2.6、b1.7.3、1.17.1/Java 16、1.21.11/Java 21、26.4.1/Java 25 及多个加载器与 OptiFine 组合）；Windows x86_64、Windows ARM64 与 Linux ARM64 完成真实交叉编译（**未运行**）；macOS 未编译（缺 Apple SDK）。这些记录属于 Widgets 时代树；本轮 QML-only 树未在真实会话启动游戏进入主菜单，也未重新执行交叉编译。完整范围与未完成项见 [docs/spec-status.md](docs/spec-status.md) 与 [docs/evidence/qml-rewrite-validation.md](docs/evidence/qml-rewrite-validation.md) §5.6。

## 构建与运行

软件显示名、包名与可执行文件均使用 GitHub 仓库名 `laoqijun-minecraft-launcher`；应用数据目录仍沿用 `Local Launcher` 以兼容既有账号与实例。

使用 C++17、Qt 6.5 或更新版本、qmake 及对应编译工具。需要 Qt 的 Core、Gui、Qml、Quick、Concurrent、Network 与 SVG（`launcher.pro`：`QT += concurrent svg network qml quick`；`ldd` 另有 DBus、OpenGL 等间接链接）以及 Qt Test；**不链接 Qt Widgets**（`launcher.pro` 无 `widgets`，`ldd` 无 `libQt6Widgets`）。运行还需要 QML 模块：Kirigami（如 `qml6-module-org-kde-kirigami`）与 Qt Quick Controls 2（随 Qt Declarative 提供）；KDE 桌面建议安装 `qqc2-desktop-style`（提供 `org.kde.desktop` 风格；缺失时回退 Qt 默认风格，不阻断启动）。以下命令适用于安装了 `qmake6` 和 GNU Make 的 Linux 桌面。

整合包读写需要支持 ZIP、7z 与 LZMA2 的 libarchive 开发库（Linux 和 macOS 链接 `-larchive`，MSVC 链接 `archive.lib`）。

原生库解压使用 zlib。Linux 与 macOS 链接系统提供的 zlib（开发包通常已随系统安装）；Windows 构建需要自备 zlib 开发库：MSVC 提供 `zlib.lib`（例如用 vcpkg 安装 `zlib` 并把库目录加入 `LIB`），MinGW 与 llvm-mingw（`win32-g++`、`win32-clang-g++`）提供 `-lz`。

可选凭据依赖（qmake 自动探测头文件/库或 `pkg-config`，缺失时仍可构建，但对应保护级别不可用）：
- OpenSSL 开发库（`libcrypto`，`openssl/evp.h`）：本地 AES-256-GCM 加密凭据回退；缺失时凭据持久化不可用。
- Qt6Keychain（Linux 上 `qt6keychain/keychain.h` + `libqt6keychain`，如 `qt6keychain-dev`）：优先使用系统凭据库（libsecret/KWallet）；缺失时退回本地加密文件。Windows/macOS 使用系统凭据 API，无需 Qt6Keychain。

```sh
mkdir -p build/app
qmake6 -o build/app/Makefile launcher.pro CONFIG+=release
make -C build/app -j4
./build/app/laoqijun-minecraft-launcher
```

测试与测量：

```sh
# 构建应用与 CLI，并运行 scripts/check.sh 中的全部 61 个套件（需要 offscreen 平台插件）
JOBS=2 ./scripts/check.sh

# 界面测量（真实 KDE Wayland 会话；脚本使用临时 HOME，不修改真实配置）
python3 scripts/measure-ui-rewrite.py attach  --bin build-clean/app/laoqijun-minecraft-launcher --runs 7
python3 scripts/measure-ui-rewrite.py startup --bin build-clean/app/laoqijun-minecraft-launcher --runs 7
python3 scripts/measure-ui-rewrite.py idle    --bin build-clean/app/laoqijun-minecraft-launcher --runs 3
python3 scripts/measure-ui-rewrite.py idle    --bin build-clean/app/laoqijun-minecraft-launcher --render software --runs 3
```

历史单批结果：2026-12-26 的 45 套件为 **747 passed / 0 failed / 2 skipped**；其后加入目录/实例文件、整合包、版本组件与界面语言套件，`scripts/check.sh` 现有 61 个套件。最新候选的完整分批验证结果见上方验证状态；`packrecovery` 当前完整套件为 **7 passed / 0 failed / 0 skipped**（5 个用例 + init/cleanup，需 `CURSEFORGE_API_KEY` 为空）。构建输出仍含若干现有弃用/初始化警告；改动 QML 文件的单文件 `qmllint` 无错误。

Windows x86_64 可在 Linux 上交叉编译（仅编译验证，不运行）：`./scripts/cross-build-windows.sh --fetch`，说明、产物与边界见 [Windows x86_64 交叉编译记录](docs/evidence/cross-compile-windows.md)。Linux ARM64 同样可在 Linux AMD64 上交叉编译（仅编译验证，不运行）：`./scripts/cross-build-linux-arm64.sh`，见 [Linux ARM64 交叉编译记录](docs/evidence/cross-compile-linux-arm64.md)。Windows ARM64 的真实完整编译与 macOS x86_64/arm64 的可行性/阻塞（缺 Apple SDK，未编译）见 [其他目标交叉编译记录](docs/evidence/cross-compile-other-targets.md)。**注意**：上述交叉编译记录与脚本来自 2026-12-22（Widgets 时代树）；本轮 QML-only 树未在本机执行交叉编译（环境无 llvm-mingw / Qt 目标包），沿用「非本机架构/系统只做编译验证、不做运行测试」的约定。交叉编译产物与临时工作树不入库，可用对应脚本复现。

### Arch / CachyOS 本机打包（x86_64）

在仓库根目录用普通用户运行 `makepkg`。默认在 `build-pacman/` 独立构建，不复制工作树，也不把源码目录 `src/` 当成临时目录。已有同名包时，确认要覆盖它再用 `makepkg --force`。

```sh
makepkg
pacman -Qip ./laoqijun-minecraft-launcher-0.1.0-10-x86_64.pkg.tar.zst
```

**仅限本机自用，请勿公开发布。** 构建时若存在 `src/auth_local.h`，其中的微软应用 Client ID 会编入主程序。若没有该文件，微软登录需另行配置 `LAUNCHER_MS_CLIENT_ID`。

[PKGBUILD](PKGBUILD) 使用 `-Oz`、LTO、链接时移除未使用的节、strip 和 Zstd `--ultra -22`。包内只安装主程序、桌面入口、图标和许可证；Qt 6、Kirigami 等由系统提供，不捆绑 Java 或游戏文件。安装、升级或卸载后若 KDE 菜单未及时刷新，可运行 `kbuildsycoca6 --noincremental`。

2026-12-28 构建的 `0.1.0-9` 压缩包为 **836,651 B**，安装文件合计 **2,384,001 B**（不含系统依赖）。

## 界面导航

主窗口保留六项导航。新建实例和管理实例使用独立窗口，同一实例只打开一个管理窗口。首次运行引导仍在主窗口内完成。

| 页面 | 主要内容 |
| --- | --- |
| 首页 | 当前实例、启动和取消、失败诊断、游戏目录、当前身份与快捷入口 |
| 下载 | 游戏目录、搜索与下载源状态；自动安装（推荐版本 + 加载器）；手动安装（正式版/快照版/远古版本/愚人节版本分区、预览、加载器/OptiFine、安装清单五分组、预计下载/已可复用）；安装确认、进度/取消/续传；模组和整合包导入入口 |
| 实例 | 单击选择，右下角启动。顶部添加实例，双击打开管理窗口（「版本」分区管理版本组件、核心补丁与替换、一步回滚）。可导入已有游戏或整合包 |
| 模组 | 选择实例，查询 Fabric API 等前置库（Modrinth 官方，校验 SHA1/大小），预览并补齐到实例 `mods/` 目录；进度/取消/失败恢复 |
| 账号 | 离线账号新建/重命名/选择/删除；微软账号浏览器登录（授权码 + PKCE 回环）与设备码登录（代码、倒计时、复制/打开、取消）；刷新、登出、多账号并存与凭据保护说明 |
| 设置 | 外观（跟随系统/深色/浅色）；下载源（自动/仅官方/仅 BMCLAPI）；代理（跟随系统/直连/HTTP/SOCKS5）；下载档位（平衡/低占用/高速）与限速；窗口行为与关闭时确认；游戏完整性验证、Java 兼容性验证、Java 路径；低占用模式（默认开启，软件渲染，重启生效）；语言（内置简体中文、英文与 `lang/` 外置语言，立即生效）；重新运行首次运行引导 |

### 选择文件夹

「游戏目录 → 更改目录… → 浏览…」和「导入本地游戏 → 选择目录」共用一个按需打开的目录窗口。单击或按 ↑ / ↓ 选中，选中行有描边、加粗文字和「已选」标记。双击或按 Enter 进入子目录，按 Backspace 返回上级，也可输入完整路径后点「转到」。隐藏目录会标出「隐藏」。

点击选择按钮回填路径，Esc 或「取消」保留原值。更改安装位置还需单独点击「确认并归并」。Java、压缩包等文件仍使用原文件选择器。

### 界面语言

设置页的「语言」用于切换界面语言：选定后立即生效，并把所选代码写入应用数据目录下的 `language.txt`。内置语言为简体中文（`zh_CN`）与英文（`en_US`），设置页显示为「简体中文（zh_CN）」「English (en_US)」；其他语言由玩家放入应用数据目录的 `lang/` 作为外置语言文件提供，设置页按文件名中的代码（如 `ja_JP`）显示。没有有效保存选择时按系统语言决定默认：`zh*` → `zh_CN`，其余 → `en_US`。

外置语言目录是应用数据目录（`QStandardPaths::AppDataLocation`）下的 `lang/`，Linux 上是 `~/.local/share/Local Launcher/lang`；`AppDataLocation` 为空时回退 `~/.local-launcher/lang`。文件名去掉 `.lang` 即语言代码，须为 `_` 分段的 ASCII 标识：首段 2–8 个字母，后续段 2–8 个字母或数字。符号链接、目录、非 `.lang` 文件以及不符合代码规则的名称都不进入可选列表。设置页的「重新扫描语言目录」刷新可选语言，「打开语言目录」直接打开该目录。

在设置页选定语言后立即生效：代码经 `availableLanguages()` 校验后原子写入 `language.txt`，当前界面热切换为新语言（已打开的页面刷新）；无效选项或保存失败会报错并保留原选择。已保存语言对应的 `.lang` 被删除后，下次启动按系统语言回退（`zh*` → 内置简体中文，其余 → 内置英文 `en_US`）。外置 `lang/zh_CN.lang` 永不加载，也不能覆盖内置简体中文；外置 `lang/en_US.lang` 叠加在内置 `en_US` 之上，缺项仍回退内置 `en_US` 再回退简体中文。

`.lang` 文件是 UTF-8 文本，允许开头 BOM 和 CRLF 换行；空行与首个非空白字符为 `#` 的行忽略。每行一条 `稳定键=显示值`：

- 以**第一个 `=`** 分割，值原样保留空格与其中的 `=`；键只允许 ASCII 字母、数字、`_`、`.`、`-`，须为点分域键（如 `home.launch`），不随译文改变，不使用行号、序号或哈希。
- 值中的反斜杠转义：`\\` 为字面反斜杠，`\n` 为换行，`\t` 为制表，`\r` 为回车，`\s` 为空格（需要连续或末尾空格时使用）。未知转义、末尾悬空反斜杠、空值、非法键与重复键的后继行都按坏条目忽略（重复键以首条为准）。
- 占位符（如 `%1`、`%2`）须与内置简中同键文案的占位符集合一致，允许调序，不允许增删或改号。

内置英文 `assets/en_US.lang` 覆盖 `assets/zh_CN.lang` 的全部启动器自有键（键集一致、占位符集合一致，由 `scripts/check-i18n.py` 检查）；英文缺项时逐条回退内置简体中文，未知键忽略。外置语言只覆盖内置简中已有的键，并**逐条回退**：缺项、坏条目或占位符不兼容时，该条显示内置简体中文，整个文件不会因单行损坏而失效；外置文件里多出的未知键被忽略，不进入文案表。只有界面文案经稳定键查表；整合包作者的 `description`（作者描述）、实例备注、实例名、模组名、文件名、路径与版本号等外部/用户数据不翻译、不做占位符格式化、不写入文案表，界面把本地化的标签与原始值分开：导入预览展示的整合包作者描述、实例管理窗口的备注等均原样显示。LQJ `name.txt` 中 `description` 的换行与反斜杠转义仍按 [LQJ 整合包格式](docs/lqj.md) 保存与解析，不因界面语言改变。决策与取舍见 [ADR-0010](docs/adr/0010-launcher-language.md)。

命令行工具 `launcher-cli` 也在启动时用同一语言核心载入界面语言（`i18n::initialize()`）：按系统区域设置（如 `LC_ALL`）选择 `zh_CN` / `en_US`，也可用 `--lang <code>` 指定内置或 `lang/` 外置语言代码，输出与界面共用同一套语言包。桌面入口的 `Comment[zh_CN]` / `Comment[en_US]` 在 qmake 构建时由 `org.laoqijun2.local-launcher.desktop.in` 模板和 `zh_CN.lang` / `en_US.lang` 的 `desktop.comment` 键生成（安装构建目录中的副本）；源码 `org.laoqijun2.local-launcher.desktop` 保持英文通用描述。

## 游戏目录与旧实例归并

**游戏目录就是安装位置。** 首页和下载页共用一个「游戏目录」。默认位置为 `~/.local/share/Local Launcher/game`。要换盘，点击「更改目录…」，在对话框中选择或输入一个空目录（「浏览…」打开目录窗口）。启动时由控制器按实例或全局检查设置自动核对，没有单独的「检查与启动路径」入口。

1. 升级后若检测到以前单独保存的实例，启动器会提示「归并旧实例到游戏目录」。保持原值可将旧实例归并到默认位置，也可以填写新位置。点击「取消」会保留旧布局，之后可在首页或下载页点「归并旧实例…」。
2. 关闭游戏和其他启动器窗口，等待下载、检查和导入结束。确认路径和可用空间后，点击「确认并归并」。复制和校验期间请保持磁盘连接。
3. 成功后，启动器会记住新位置，并按它重新计算下载清单。原文件保留作为备份。重启后可检查旧实例的存档，再在安装确认框核对新版本的目标路径。

游戏目录下的 `versions/`、`assets/` 和 `libraries/` 存放托管的游戏文件，`instances/<id>/` 分别保存每个实例的存档、模组和配置。归并保留外部导入的来源引用，请保留这些来源。账号、启动器设置和 Java 运行时位置不变。

若目标存在同名内容、磁盘空间不足、目录相互嵌套或遇到无法安全重建的链接，归并会停止并保留原位置。请根据提示检查，再选择空目录重试。自选磁盘离线时请先重新连接，不要在挂载点新建同名目录。

## 启动验证

设置页的「游戏完整性验证」与「Java 兼容性验证」默认都开启。前者核对游戏文件，后者核对选定的 Java 与游戏需要的版本和架构。自动检测 Java、自动下载运行时是独立选项。

双击实例打开管理窗口，在「设置」分区调整这两项验证。新实例默认使用全局设置。关闭「使用全局设置」后可以单独调整这两项验证，再次跟随全局时保留本地选择。关闭验证后仍需读取版本描述、定位可执行的 Java 和准备启动参数。

## 旧版正式版与快照

官方清单里 1.13 之前的版本使用旧的 `minecraftArguments` 启动参数字符串，没有现代版本的条件参数；部分旧快照的资源索引还使用 `virtual` 或 `map_to_resources` 布局。启动器按版本描述补齐旧启动器提供的 JVM 参数（classpath、原生库路径、日志配置），从 `downloads.classifiers` 中解压本平台原生库，并在启动时为旧资源索引建立游戏读取的目录（`assets/virtual/<索引>/`，或实例自己的 `resources/`）。代表性样例 1.12.2、1.6.4、13w41a 已在本机完成安装、检查并实际启动到主菜单。

远古 Alpha 与 Beta（如官方清单中的 `a1.2.6`、`b1.7.3`）走同一套旧格式流程：保留原始版本标识，按版本声明准备 Java 8（`jre-legacy`），使用 `pre-1.6` 资源索引，并在启动时把资源对象映射到实例自己的 `resources/`。这些 pre-1.6 版本会忽略 `--gameDir` 而读写默认 home 下的 `.minecraft`（macOS 为 `Library/Application Support/minecraft`），因此启动器把旧版进程的 `-Duser.home`、`HOME` 与 `APPDATA` 重定向到实例内的 `.launcher/legacy-home`，并让旧版默认目录指向实例根目录：存档、配置、资源与原生库都留在各自实例里，不改写玩家的默认 home、游戏根目录或现代实例。旧版的运行信号只认资源重载与窗口/输入初始化之后才输出的 `Starting up SoundSystem...`；`Setting user:`、`LWJGL Version` 等前置行不会单独触发「游戏已启动」，未知旧版没有命中可信信号时保守按启动失败报告，避免在初始化失败时隐藏窗口或退出。

少数 2013 年版本（1.6–1.6.4、13w24a–13w38c）的版本描述没有 `javaVersion` 声明。对这些版本按当时官方启动器默认的 Java 8（`jre-legacy`）准备运行时，并在安装清单与检查提示里标明这是兼容兜底、不是版本描述声明的硬性要求；有兼容的本机 Java 8 时优先复用。旧版与现代版本共用同一套实例、检查、启动与窗口流程，各自实例的存档、模组和配置互不影响；逐版本的实机结果记录在工单 14 的 Comments。

## 离线账号

账号页「离线账号」区域管理本机保存的自定义离线账号：输入玩家名后新建离线账号，或在已保存的账号之间切换。启动时使用当前选中的身份，游戏收到的 `--username` 与 `--uuid` 都由这个账号决定。身份由玩家名推导：同名账号始终是同一名本地玩家，不同账号（包括仅大小写不同的名字）之间互不混淆。

账号列表和上次的选择保存在应用数据目录下的 `accounts.json`（Linux 上为 `~/.local/share/Local Launcher/accounts.json`），重启启动器后恢复上次的有效选择。文件中与玩家名不一致的条目会被丢弃，过期的选择不会被恢复成别的身份。账号只读写本地文件，不访问网络，断网时仍可切换账号并启动本地游戏。

离线身份只适用于本机已合法取得的游戏，以及允许离线身份的环境。微软登录见下一节；登录失败同样不会自动改用离线账号，由玩家决定重试还是改选身份。

## 微软账号登录

账号页与首次运行引导均提供两种**微软账号**登录方式：

- **浏览器登录**：授权码 + PKCE，经系统浏览器打开微软官方页面，授权结果由 `http://localhost:<随机端口>/` 本机环回回调送回；回调不可用时自动回退**设备码登录**。
- **设备码登录**：微软签发一次性用户码，启动器显示大号代码、复制按钮、官方验证链接、有效期倒计时与取消按钮；玩家在浏览器打开 `https://www.microsoft.com/link` 输入代码即可完成登录。

登录成功或失败都会在界面上显示真实阶段提示（不会出现只显示「已请求登录」却无后续反馈的情况）；脱敏阶段日志写入应用数据目录的 `diagnostics.log`（权限 0600，不含授权码、设备码、令牌或 URL 查询参数），可在「查看详情」中查看。取消登录会中断后台等待且不切换身份。成功后依次经 Xbox Live、XSTS 与 Minecraft 官方服务确认游戏资格并读取档案，自动选中这个在线身份；「启动游戏」以该身份启动已就绪实例，游戏收到的 `--username`、`--uuid`、`--accessToken`、`--userType msa`、`--xuid` 与 `--clientId` 都来自这次确认过的在线身份。

本机环回回调使用 `http://localhost:<随机端口>/`，与 Microsoft Entra 公共客户端登记的 `http://localhost` 匹配（localhost 忽略端口，路径归一化为 `/`）；若应用注册的是带路径的 URI，需在 Azure 门户补登记 `http://localhost` 或同步调整 `src/authfetch.cpp`。

登录只使用项目自己的应用接入配置，启动器不内置任何第三方 Client ID。按用户要求，本机 Client ID 由 `scripts/setup-local-client-id.sh` 写入被 `.gitignore` 排除的 `src/auth_local.h`（不随公开仓库同步），可用环境变量 `LAUNCHER_MS_CLIENT_ID` 覆盖（需要时用 `LAUNCHER_MS_TENANT` 指定租户，默认 `consumers`）；没有配置时登录入口会说明缺少接入配置，不发出任何请求。正式登录还要求该应用在 Minecraft 应用白名单中登记，因此**真实登录与白名单联测尚未完成**；当前验证全部使用可控官方响应与虚构凭据，真实登录仍待白名单获批与账号持有人授权的测试账号。这一实现与「普通玩家无需配置 Client ID」的公开分发目标存在明确冲突，见 [ADR-0005](docs/adr/0005-local-client-id-conflict.md)；注册与申请步骤见 [微软登录接入教程](docs/guides/microsoft-login-setup.md)。

失败时（取消授权、登录请求失败、无法确认游戏资格、缺少接入配置、刷新失败）界面说明原因与恢复建议，可以重试或手动改选已保存的离线账号；登录或刷新失败绝不会自动改用离线身份，刷新失败会保留所选微软账号并标记为「需重新登录」。在线身份不写入 `accounts.json`；刷新令牌由 `CredentialStore` 优先保存在系统凭据库（QtKeychain / Secret Service / Windows 凭据管理器 / macOS Keychain），不可用时退回仅当前用户可读的本地 AES-256-GCM 加密文件（0600 主密钥）。启动时自动静默刷新并恢复上次所选微软账号，可与多个微软账号及自定义离线账号并存；详见 [ADR-0003](docs/adr/0003-microsoft-oauth-and-encrypted-credentials.md) 与 [ADR-0005](docs/adr/0005-local-client-id-conflict.md)。身份验证信息只发往 `login.microsoftonline.com`、`user.auth.xboxlive.com`、`xsts.auth.xboxlive.com` 与 `api.minecraftservices.com` 等官方地址，下载镜像不接触登录凭据；登录请求的跨主机重定向不会被跟随，设备码验证地址必须是微软 HTTPS 官方入口。窗口提示、日志和复制出的诊断内容经 `redactSecrets` 脱敏，不显示访问令牌、刷新令牌、授权码或原始响应。

应用接口在 `src/auth.h` / `src/auth.cpp`：`MicrosoftAuth` 是界面与自动化测试共用的登录入口，网络取数、系统浏览器与本地回调都是可注入接缝；真实实现放在 `src/authfetch.cpp`（仅主程序链接，显式应用 `effectiveProxyConfig()` 代理），测试套件注入 `AuthHttp`、不发起真实认证请求。

## 游戏实例

在「实例」选中一行后，点击右下角「启动」。双击会打开该实例的独立管理窗口。可以同时管理多个实例，启动器一次只运行一个游戏。

点击「添加实例」，设置名称、图标、分组，选择游戏版本与加载器。所有实例沿用当前游戏目录，切换位置会走已有的迁移确认流程。同一版本可以创建多套实例，每套实例拥有独立的 `saves/`、`mods/` 和 `config/`。

实例索引 `instances.json` 保存在应用数据目录中，与 `accounts.json` 同级。启动器按索引恢复游戏目录和上一次选择的实例。删除实例只删除它自己的目录，其他实例共享的版本、资源、依赖库和 Java 会保留。

管理窗口始终跟随打开时的实例。可以查看游戏日志、版本与其他日志，管理模组、资源包、光影包、备注、世界、服务器、截图和设置。日志只在本地查看、复制或导出。

## 版本组件、核心补丁与替换

实例管理窗口的「版本」分区展示并管理该实例的版本组件，顺序固定为：Minecraft（基础版本）、LWJGL、模组加载器、OptiFine、替换客户端 JAR、核心补丁（按覆盖顺序）。左侧列表可搜索，每行显示名称、版本、启用状态与说明；选中一行后，右侧按钮按该行实际可用的操作启用或置灰。

- **基础 Minecraft 与必要 LWJGL** 不能禁用、不能删除；选中它们时「删除」等按钮不可用并说明原因。LWJGL 行在本机存在可换版本时，可用下拉框换成同代兼容版本或「自动选择」（跟随版本默认）；没有可用候选时不提供更换，也不会显示假的选项。
- **加载器、OptiFine、替换客户端 JAR、补丁**可以启用/禁用、删除；禁用后保留以便重新启用，删除后需重新选择或安装。补丁可「上移」「下移」调整顺序：**越靠后优先级越高**，后面的补丁覆盖前面补丁中的同名内容；首个补丁不能上移、末个不能下移，按钮不会假装可用。
- **更改版本**：从官方清单或本机已有版本切换游戏版本，可同时调整加载器与 OptiFine（仍受下面的冲突规则约束）。**安装 Mod 加载器**保持当前游戏版本；**管理 OptiFine**保持当前版本与加载器。OptiFine 与加载器组合时使用受管的官方组合模组；独立安装时使用独立的 OptiFine 版本目录。
- **新增到 Minecraft.jar**：选择一个本地 `.jar`/`.zip` 作为核心补丁加入；**替换 Minecraft.jar**：选择一个本地 `.jar` 作为该实例的客户端替换 JAR。两者都不会改写共享的原版客户端 JAR。
- **回滚上次变更**：撤销上一次成功的组件变更，恢复当时的组件方案、版本/Java 选择与受管 OptiFine 模组。只保留一步撤销，回滚后清空，不提供多级历史；失败、取消或校验不通过的操作不写入历史。按钮在没有可回滚的变更时不可用并说明原因。
- **全部下载**：补齐并校验当前组件所需的文件（已校验内容复用）；**重新加载**重新读取组件列表；**打开 .minecraft 文件夹**、**打开 libraries 目录**分别打开实例目录与库目录；底部保留打开版本目录与「导出 LQJ 整合包…」。

### 冲突与兼容

组件的改动只对当前实例生效；出现冲突时先说明原因并保留现状。

- **OptiFine 与加载器**：只有发布方明确兼容的组合才允许（与下载页同一套依据，见下文 [OptiFine 组合与冲突拦截](#optifine-组合与冲突拦截工单-28)）。没有依据或已知冲突的组合会在应用前被拒绝，并区分「依据不足」与「已知冲突」。
- **OptiFine 本地包**：启动器不登记自动来源、不下载、不转载 OptiFine 安装包；安装或更改 OptiFine 时，需要玩家从官网下载对应发行版的本地安装包。LQJ 不携带 OptiFine 安装包，导入带 `optiFine` 的包时通常要选择本地的官方安装包；本机已有同版本、同构建且检查完整的独立 OptiFine 版本目录时可直接复用。受管的组合模组也不随包。
- **核心补丁/替换与加载器**：Forge 1.13 及以上与 NeoForge 使用 `BootstrapLauncher`，原版客户端 JAR 不在启动类路径，核心补丁与核心替换无法生效。实例有启用的补丁或替换时，切换或安装这类加载器会被拒绝并说明原因；启动时若仍存在这种搭配也会报错并保留实例。可改用使用原版客户端 JAR 的加载器（如 Fabric、Quilt），或禁用/移除补丁与替换后再切换。
- **换成兼容版本**：出现冲突时，可点「换成兼容版本」查看有依据的候选；选择候选并点「确认换成兼容版本」只会调整当前面板的选择，仍需再点「安装并应用」才会改动实例。没有可证明兼容的候选时，界面提示无法证明兼容并保留现状，不会自动替换或猜测版本。
- **LWJGL 候选**：只列出本机已安装版本描述中、与当前 LWJGL 同代（主版本、次版本与构建后缀一致）、覆盖原有组件集合、且当前平台实际使用的文件存在并通过大小/SHA1 核对的可换版本；不联网。这只证明本机文件齐全、元数据同代且组件集合完整，**不保证**游戏或模组运行正常；无法确认时按不可用处理。换用只影响当前实例，可随时切回「自动选择」跟随版本默认。
- **核心覆盖顺序与合成**：启用替换时以替换 JAR 为基底，否则以基础客户端 JAR 为基底；启用的补丁按列表顺序依次覆盖，后者优先。仅启用替换、没有启用补丁时直接使用替换 JAR 原文件；没有启用的替换或补丁时直接使用共享原版客户端 JAR；其余情况在实例自己的缓存中合成客户端 JAR。合成结果会去掉 `META-INF` 签名文件与过期的 `META-INF/INDEX.LIST`，保留 `MANIFEST.MF` 主信息（后来源的主属性覆盖前者）；**合并后的 JAR 不再带有原签名**。共享的游戏版本、原版客户端 JAR 和其他实例不被改写。

本轮不提供探针、添加空项、导入组件、手工编写/编辑组件 JSON、恢复默认；界面不显示这些按钮。

## 整合包导入与导出

选择「添加实例」中的整合包导入入口，打开本机压缩包或文件夹，也可以输入 HTTPS 文件直链。支持 MultiMC、HMCL、FTB、CurseForge、Modrinth、MCBBS 和 LQJ。先核对识别出的游戏及加载器版本，确认文件选择再创建独立实例。请只导入来自可信作者的模组和配置。带版本组件的 LQJ 会先核对加载器/OptiFine 组合与 LWJGL 可换用性，再补齐缺失的组件文件。

CurseForge 的 API 密钥默认留空，可在本机设置环境变量 `CURSEFORGE_API_KEY` 后启动；密钥只随 CurseForge API 请求发送，不写入整合包。必要文件无法自动取得时，按缺件提示手动选择本地文件，再继续导入；有校验信息的文件必须匹配，缺件时不会提交新实例。下载源锁定为「仅 BMCLAPI」时，不会自动从 Modrinth、CurseForge 等平台下载模组或自动识别来源，可在缺件列表手动选择本地文件（或切换下载源）。

从实例管理窗口打开 LQJ 导出，列表按实例目录实际层级显示为可展开的树。每个条目有三种状态：**随包**（放入 `data/`，导入时直接复制）、**仅写清单**（只把来源写入 `mods.txt`，导入时按来源下载）与**排除**（都不写）；普通文件、补丁与目录在界面上把「排除」显示为「不导出」。模组用行内状态下拉框在三者间切换；普通文件、补丁与目录用勾选/半选。`config`、`defaultconfigs`、`kubejs`、`scripts`、`resourcepacks`、`shaderpacks` 默认随包，`saves` 默认不选；`mods/` 下启用的 `.jar`（含嵌套）才是模组，`.jar.disabled` 与其他文件是普通文件、默认不选；未随包且未排除的模组必须有完整来源 ID，否则导出会拒绝。`mods.txt` 始终写出，没有远程模组时是零字节文件。

```text
补丁 example-patch.jar   [不导出]  勾选「确认可分发」后才随包放入 data/.lqj-patches/
▾ config/                [随包]
▾ saves/                 [不导出]
▾ mods/
    example.jar          [仅写清单]
    offline.jar          [随包]
    broken.jar.disabled  [不导出]
```

实例的版本组件写入 `game.txt` 的 `components=` 行：核心补丁默认不随包、只记 SHA256 与纯文件名；只有逐项勾选确认可分发时才放入 `data/.lqj-patches/`。替换客户端 JAR、OptiFine 安装包/二进制与探针永不随包；共享的 `versions/`、`libraries/`、`assets/` 不进入导出树，原版核心文件名也不能作为随包补丁。缺件的补丁、替换与 OptiFine 安装包在导入预览中手动选择匹配的本地文件（补丁与替换按 SHA256 核对，OptiFine 只接受匹配的官方安装包）。旧 LQJ 包没有 `components=` 时按原行为导入。详见 [LQJ 整合包格式](docs/lqj.md)。

模拟测试用假 Java 核对 `--gameDir` 与工作目录指向所选实例；真实游戏中对存档、模组和配置的实际隔离效果仍需合法游戏文件在实机上验证。

## 导入已有游戏

首页或实例页的「导入本地游戏」打开导入对话框，可选两类来源：`versions/` 下的单个版本文件夹（或版本描述文件），或包含 `versions/` 的游戏目录。预览列出可识别的内容：版本描述、客户端、按平台规则与架构筛选的依赖库、资源索引与资源文件，以及来源游戏目录中的存档、模组和配置；来源含多个版本时可在窗口里改选要导入的版本。导入前显示目标实例名称、只读复用与可复制的项数及大小，以及待处理项。

可复制的内容是存档、模组和配置，默认全部勾选，可以取消勾选不需要的存档或模组，未选内容不会复制。版本目录、`assets/` 和 `libraries/` 按 `docs/adr/0001-isolate-game-instances.md` 只读复用原件：记录路径、不复制进实例目录，也从不写入来源。缺少客户端、依赖库、资源索引或资源文件，或者没有可用的 Java 运行时、来源无法确定游戏根目录时，待处理项会逐条列出并阻止导入，不会只导入一半。

复制先写入实例根目录下的临时目录，全部成功后才用 `InstanceStore` 建立实例并把内容改名进实例目录。取消（导入窗口中随时可用）或复制中断（来源文件不可读、预览后来源发生变化、改名失败）都会清理临时产物：不产生半成品实例，首页实例列表保持不变，来源与已有实例不受影响，窗口里说明原因。导入成功后首页切到新实例并重新检查当前版本，检查通过即可从新实例启动；导入的实例与新建实例一样拥有自己的 `saves/`、`mods/` 和 `config/`，修改它的世界或配置不会影响来源。导入的原件完整性与真实游戏中的隔离效果仍需合法游戏文件在实机上验证。

应用接口在 `src/import.h` / `src/import.cpp`：`ImportApp` 负责预览与导入；`src/importcontroller.*` 是对话层控制器，`qml/dialogs/ImportDialog.qml` 是首页/实例页共用、按需加载的 QML 对话框，自动化测试驱动 `ImportController`。

## 导入实验版压缩包

官方发布的实验版包（例如 `1_19_deep_dark_experimental_snapshot-1.zip`、`1_16_combat-6.zip`）通常只有一个版本描述文件，没有客户端与资源。导入窗口的「选择压缩包」把这类包当作本地导入的第三类来源：预览显示**描述里的真实版本标识**（可能与压缩包里的目录名不同，例如目录名 `1_19_...`、标识 `1.19_...`）、可识别内容与待补内容；因为导入不查询官方清单，清单里没有的标识同样可以导入。

缺失文件按**包内描述声明的有效来源**准备，复用安装模块的下载清单与下载引擎（`buildInstallPlan` / `downloadFiles`），不重写一套下载器：

- 包内已有的描述、客户端、依赖库、资源索引与日志配置先写进托管目录，安装清单据此把对应文件视为已就绪。
- 其余文件按描述里声明的官方地址取回并校验 SHA1 与大小；已有游戏目录中校验通过的文件直接链接复用，不复制。没有下载实现时只复用已有文件，缺项按待补内容列出，导入前就说明哪些需要补齐。
- 导入结果放进启动器管理的隔离目录 `instances/.games/<版本标识>/`：`versions/`、`assets/`、`libraries/` 都在这里，已有游戏目录只读复用（链接），压缩包原封不动。`--version` 使用描述里的实验版标识。
- 早期版本描述用 `libraries[].natives` + `downloads.classifiers` 声明原生库：导入时按包内描述补成独立的 `<名称>:<分类>条目，写入托管目录的描述因此能被启动与安装清单直接使用，不需要改写压缩包。
- 描述声明 `inheritsFrom` 时按父版本补齐为一份独立描述（依赖库取并集，子版本没有提供启动参数时沿用父版本），父版本在本机复用来源里即可；找不到父版本时在待处理项中说明限制，不会留下半成品实例。

安全与失败路径：只读取压缩包中央目录与需要的那几个条目，不整包解压；条目路径含 `..`、反斜杠、盘符或绝对路径，条目数、单条目大小与累计解压量超限时拒绝整个压缩包。压缩包损坏、内容越出目标范围、描述缺少主类或标识无法用作目录名时给出可处理的原因。导入先在临时工作目录组装完整托管树（重复导入同一实验版时克隆旧托管树，保留已准备的客户端/依赖库/资源，再覆盖本包内容）；全部就绪后才用旧根的备份做整体切换，切换成功后才删除备份。失败或取消只丢弃工作目录，旧托管内容、已建立实例与存档保持可用，不留下半成品；压缩包与其他实例保持原样。

## 下载页与版本分类（HMCL 式）

下载页读取 Mojang 的 `version_manifest_v2.json`，按类型分区展示：**正式版 / 快照版 / 远古版本 / 愚人节版本 / 其他**；快照行内标「预发布」「候选」，远古行内标 Alpha/Beta；默认只展开「正式版」，快照/远古/愚人节折叠并显示数量。搜索跨全部分区匹配版本号（不区分大小写）并自动展开命中分区，无结果有空态与「清空搜索」。愚人节版本按内置静态名单从正式版、快照版与远古版本中剥离并单独成区（名单 `26w14a` 待人工复核）。

- **自动安装**：选择推荐版本（默认最新正式版，可切最新快照）与加载器（原版/Forge/NeoForge/Fabric/Quilt/OptiFine/LiteLoader/Legacy Fabric）后进入安装清单。
- **手动安装**：左侧版本分区列表，右侧预览所选版本的 Java 要求、类型、发布日期、加载器/OptiFine 选项与安装清单；安装清单按「必需项·游戏本体 / 必需项·游戏资源 / 必需项·运行环境 / 附加组件（可选）/ 已可复用」分组，显示条目数、大小、可复用/未知与「预计下载 X · 已可复用 Y」。
- 选中版本后异步取版本描述并产出预览；切换选择会丢弃先返回的旧请求，预览始终对应当前选择。版本描述缺少 `javaVersion` 等声明时列为未知项而不是猜测。
- 「其他下载」的整合包入口可打开导入界面。资源包和光影包的在线下载仍未开放。

版本清单与版本描述缓存在 `QStandardPaths::AppDataLocation` 下的 `catalog` 目录；取数失败时回落到上次缓存的清单，连缓存也没有时显示错误和「重试」。真实取数使用 Qt Network；自动化测试注入录制好的响应，不联网。

## 窗口行为与启动诊断

设置页「窗口行为与关闭确认」可选三种启动成功后的处理方式：保持原样（默认）、隐藏启动器并在游戏正常结束或崩溃后恢复、完全退出启动器让游戏独立继续运行；「关闭时确认」默认开启，可在设置页关闭。三种窗口设置都只在取得游戏已开始运行的可信信号后生效；仅有 Java 进程创建信号时，窗口保持可操作。启动成功前失败（含提前退出）时窗口始终保留，并显示原因、恢复建议和日志。

点击「启动游戏」后的启动准备（版本描述解析、运行架构与缺失文件核对、原生库解压、旧版资源准备）在后台线程完成：界面立即进入「准备启动」并保持可操作，Java 进程仍由启动器线程创建。准备失败时不会创建进程，实例原有原生库与存档保持不变，首页给出原因与恢复建议；改选版本、实例、账号或关闭窗口会取消在途准备，迟到的结果不会启动游戏。

偏好保存在应用数据目录下的 `window.json`（Linux 上为 `~/.local/share/Local Launcher/window.json`）；关闭确认开关保存在同目录的 `quit.json`。首页「诊断与窗口行为」中的诊断文本与「复制诊断」使用同一份文本：访问令牌、刷新令牌和登录凭据在窗口、日志文件和复制出的内容中都会替换为 `[已隐藏]`。

## 快速启动与后台刷新

打开首页时优先展示本地保存的选择：上次的实例会立即填好它记录的版本路径与 Java，首帧绘制后在后台做一次必要的本地检查（客户端、依赖库、资源索引与资源对象）。检查通过后「启动游戏」直接可用；检查期间页面的输入、按钮和实例切换保持可操作，玩家改选后旧检查的迟到结果会被丢弃，不会覆盖新的选择。上次的实例没有记录 Java 时沿用本机 Java；记录的游戏版本目录已不存在时，首页说明原因并要求重新选择，不会静默换用其他实例。当前实例确实缺少某项内容时仍照常逐项提示，不把缺件实例当成可启动。

版本清单在首次进入下载页时加载（`DownloadController::loadCatalog()`），结果写入应用数据目录的 `catalog` 缓存供预览与安装使用；它不阻塞窗口操作，也不参与已就绪实例的检查与启动。取数失败（例如断网）时下载页显示错误与「重试」，本地实例照常检查和启动。关闭启动器时，仍在等待的取数会被中止，不会拖慢退出。

## 界面方案实测与选择（工单 30）

> **历史说明（2026-12-26）**：本节记录 2026-12-25 工单 30 的实测与当时「保留 Widgets」的结论；该结论已被 2026-12-25 用户决定与 [ADR-0006](docs/adr/0006-qml-only-ui-and-hmcl-style-download.md) 推翻，本轮已全量 QML 重写并删除 Widgets 界面层。以下数据仅作为历史对照保留，最终低占用/首帧对照见 [docs/evidence/qml-rewrite-validation.md](docs/evidence/qml-rewrite-validation.md) §5。

在相同设备、实例、数据与缓存条件下，比较了维护中的 Qt Widgets 界面与一个调用同一应用接口的最小 Qt Quick 候选（源码与脚本在 [`bench/`](bench/README.md)）。**“同等功能”仅指参与比较的流程**：恢复选择、本地检查、启动、三种窗口行为、长列表滚动/预览、实例切换与安装进度；Quick 候选不实现微软登录、本地导入、模组加载器、OptiFine、实例级 Java 指定等产品功能，因此不是完整功能等价的替代品，也不是可发布界面；结论只用于首页与窗口行为对比及是否重写的取舍。实测在 Linux AMD64、Qt 6.12.1、发布构建、Xvfb + Mesa llvmpipe 上进行；测量期间工作区有其他并行任务，负载约 17–39（6 逻辑 CPU），候选按轮次交替配对，每轮负载都记录在原始结果里。数据支持**保留 Qt Widgets 作为维护中的界面，不做 Qt Quick 重写**：

- **启动到首页**：首帧中位数（冷启动 / 再次打开）Widgets 为 490 / 482 ms；Quick 软件后端 573 / 677 ms；Quick 默认 OpenGL 后端 1380 / 1234 ms。按同一 `round` 的首帧 `paint_ms` 配对（`docs/evidence/ticket-30-raw/startup-raw.jsonl`，Widgets − Quick，负值表示 Widgets 更快）：冷启动 5 轮中 Widgets 3 轮更快、Quick 软件后端 2 轮更快（Widgets 首轮 1769 ms 拉高均值；中位数仍是 Widgets 更低），Quick 默认 OpenGL 0/5；再次打开 6 轮中 Widgets 5 轮更快（Quick 软件仅第 3 轮更快），Quick 默认 OpenGL 0/6。Quick 没有一致更快的场景，默认 OpenGL 两项都明显更慢。
- **资源占用**：首页空闲 RSS 峰值 Widgets 45 MB、Quick 软件后端 78 MB；游戏运行且窗口保持时启动器平均 20 MB 对 20 MB、隐藏时 14 MB 对 22 MB，游戏 Java 进程两套界面走同一启动模块（约 0.85–1.2 GB）。Quick 默认 OpenGL 后端在安装负载下 RSS 峰值 283 MB（Widgets 89 MB），明显更重。
- **下载/校验期间交互**：两套界面在 2000 个资源对象、约 105 MB 的安装期间都能对真实滚轮、点击和实例切换给出可见反馈（Widgets 与 Quick 软件后端 0 超时；Quick 默认 OpenGL 6 次行点击中 1 次超时）。各有快慢：滚轮滚动中位 16 ms（Widgets）对 81 ms（Quick 软件），行点击 74 ms 对 19 ms，没有一致优势。
- **解压**：基准时原生库解压在启动器 GUI 线程同步进行（`GameLauncher::start` → `extractZip`）：直接计时 7 个真实 LWJGL 原生库（3.1 MB）为 21–81 ms，追加 26 MB 压缩包为 24–76 ms；点击后约 0.4–0.9 s 才出现可见反馈。随后已把启动准备移到后台线程（见下）：真实 1.20.1 上点击到首个可见界面变化为 25–213 ms，准备期间界面继续处理输入。
- **真实游戏与窗口行为**：真实 Minecraft 1.20.1 下三种窗口偏好（保持、隐藏后恢复、完全退出）在 Widgets 与 Quick 上都成立：保持模式启动器窗口全程映射；隐藏模式游戏运行采样期间启动器不可见、游戏正常关闭后恢复可见；完全退出模式启动器退出码 0、无残留进程与窗口，游戏窗口和进程继续存活。启动器空闲/运行时的 CPU 都低于单核 1%（12 s 采样），负载峰值来自游戏与并发任务。**证据边界**：该基准的“点击启动→游戏可交互”终点是点击启动后主菜单画面出现（隐藏/完全退出模式截图判别）与窗口关闭；本基准没有在游戏内点击菜单按钮或进入世界，游戏内交互点击证据来自工单 22/28（例如 Forge+OptiFine 点击 Options → Video Settings）与 33（点击 Singleplayer → Create New World）等其他工单，不代表本次基准重复了这些点击。

据此保留 Qt Widgets 界面，同时做了两处低风险调整：安装时版本列表保持可交互（只禁用安装按钮、保留进度显示），并保留首帧后的后台检查、延迟版本刷新与 KDE 通用主题回退。未测/待验证项包括 Windows/macOS/ARM64、真实 Wayland/X11 合成器、硬件 GPU、游戏内菜单交互、进入世界、Forge/NeoForge 安装器子进程负载，以及 Quick 未实现的完整产品功能；它们不改变“保留 Widgets”的结论，但不能据此声称已覆盖。完整表格、原始样本位置、取舍与未验证项见 [Qt 界面方案实测](docs/evidence/ticket-30-qt-ui.md)，复现方式见 [bench/README.md](bench/README.md)。

启动准备异步化（工单 30 的后续修复）：`prepareLaunch()` 把版本解析、运行架构核对、原生库原子解压与旧版资源准备做成值结果，可在后台线程运行；首页以取消令牌和代次丢弃重复、改选或迟到的请求，`GameLauncher` 仍在拥有 `QProcess` 的线程创建进程与接收信号，CLI 继续使用同步 `start()`。可控阻塞、失败/关闭保留原内容、真实 32 MiB 原生库解压与真实 1.20.1 复测见 [Qt 界面方案实测](docs/evidence/ticket-30-qt-ui.md) 与 `docs/spec-status.md`。

## 从官方源安装原版

下载页的「自动安装」与「手动安装」都通过同一个 `DownloadController` 产出预览与安装清单。选中版本后右侧显示预览；「安装此版本」先给出一份确认对话框，包含版本、下载源、安装位置、预计下载量与可复用内容、加载器/OptiFine 以及 Java 处理方式。确认后开始下载并校验，进度对话框和首页提示行都会显示进度与实际来源。取消确认不会写入任何文件。

安装确认框中的「游戏目录（安装位置）」与实际下载目标一致。启动器会取得客户端、适用的依赖和原生库、资源索引与资源对象及日志配置，并按清单校验文件。

- **可复用** 目标中已经校验通过的文件可直接复用。切换游戏目录后，旧位置的安装重试请求失效，请从更新后的清单启动安装。
- **续传**：下载写入 `<目标>.part`，并把已收到的字节数与来源的内容标识（ETag/Last-Modified）记在旁边；来源支持 HTTP Range 且内容未变时从断点继续（官方源用 `If-Range`，BMCLAPI 经签名跳转后也能用普通 Range 续传），内容变化或来源不执行 Range 时只重新取得该文件。校验失败的内容不会被发布成目标文件，并会重试。
- **中断恢复**：进程在替换目标文件的两次改名之间退出时，下次打开启动器会先恢复：已完整的 `.part` 校验通过就直接生效，目标缺失则从 `<目标>.old` 恢复上一次可用的文件，失效残留被清理；生效失败时原目标与已校验内容都保留，重试不再重新下载。
- **并发**：默认同时下载 6 个文件，可按文件重试；≥8 MB 且清单声明校验值的文件启用最多 3 路并发 Range 分块写入同一 `.part`（各分块偏移互不重叠，`.part.meta` 记录已完成区间；429、不支持 206 或短分块时降级单连接）；进度回调由控制线程周期触发。
- **失败与暂停**：任一文件最终失败时整次安装不会标成成功；已校验的文件保留，供重试复用。安装进度对话框与首页提示直接说明失败原因和恢复操作（重试只补未完成文件、已校验内容复用、原有实例与存档未受影响）。锁定来源缺项时该文件暂停、其他文件继续，对话框列出暂停项与「重试 / 本地补件 / 仅为该文件换源」三种恢复动作。

安装时仍可滚动列表和查看其他版本的预览。安装完成后，若首页空闲，启动器会选中实际安装的版本并检查文件。已有匹配实例时优先复用，新版本会创建独立实例。

## 安装 Forge

按目标游戏版本列出官方 Maven 中的 Forge 构建（`maven-metadata.xml`），用官方 `promotions_slim.json` 标出推荐与最新构建，并说明 Java 要求。与游戏版本不配对的构建号在写入任何文件前就会被拒绝。

确认后由启动器自动完成官方安装器流程，玩家不需要另行运行安装器：

- 准备匹配的原版版本（版本描述与客户端文件）和满足要求的 Java 运行时；
- 从官方 Maven 下载安装器，并按官方 `.sha1` 校验内容；
- 在游戏目录内的隔离暂存目录运行 `java -jar <installer> --installClient <暂存目录>`，参数逐个传递；官方安装器要求的启动器标记在暂存目录内建立；
- 核对安装器写出的版本描述（`inheritsFrom`、主类、启动参数）与全部依赖库，全部通过后才发布到 `versions/<配置>/` 与 `libraries/`。发布前逐文件按 SHA1 核对共享库：已存在且内容相同才复用，内容不同（包括大小相同）视为冲突并安全失败，不覆盖未知库；版本目录先移入备份，任一共享库发布/校验失败会撤销本次已发布的库、恢复旧版本目录并清理标记，旧 Forge/NeoForge 实例仍可启动。只有进程被强杀等硬中断才会留下 `.promoting` 标记，未完成的安装不会被当成可用版本；失败时原版与其他实例不受影响。

**已实测（2026-12-22，Linux x86_64）**：Minecraft 1.20.1 + Forge 47.4.32（官方推荐构建），官方安装器退出码 0，用时约 64 秒，29 个加载器依赖全部校验后发布；版本目录为 `1.20.1-forge-47.4.32`，基础版本 1.20.1。安装器本身需要 Java 17；在链接 zlib-ng 的系统上（例如 CachyOS）用系统/Mojang 运行时会因安装器的 jar 校验值不同而失败，改用自带经典 zlib 的 Temurin 17（Adoptium 官方构建）后成功——这是安装器对运行时库的要求，启动器不会绕过校验。游戏启动仍可使用启动器管理的 Mojang 运行时。

Forge 的构建列表、安装清单与安装入口由共享加载器接口（`src/loader.h`）暴露给界面与命令行；官方元数据与安装器处理在 `src/forgemeta.*`、`src/forgeinstall.*`，离线测试为 `tests/tst_forge.cpp`。下载页手动安装的「模组加载器」列出 Forge 构建，预览与确认清单说明 Forge 安装器、Java 17 与经典 zlib 要求；确认后 `installVersion` 会先选用检查通过的本机/已管理 Java 运行时（安装器与游戏可共用），再在原版文件就绪后运行官方安装器。2026-12-22 用合并后的 `launcher-cli --loader forge:47.4.32 --system-java <Temurin 17>` 重新实测：原版 3632 个文件全部复用，安装器在暂存目录运行 63.4 s、退出码 0，写入 `1.20.1-forge-47.4.32` 与 29 个依赖库，`--verify` 通过。


## 安装 NeoForge

下载页手动安装的「模组加载器」一行现在也列出 NeoForge 的可用构建（与 Fabric、Quilt、Forge 在同一个选择器里）。NeoForge 的发行版与版本配对只读取官方 Maven `https://maven.neoforged.net/releases/`：

- **Minecraft 1.20.1** 是早期 `net.neoforged:forge` 制品，Maven 版本形如 `1.20.1-47.1.106`，安装器写出的配置为 `1.20.1-forge-47.1.106`（仍带 `net.minecraftforge` 命名空间的 FML 层、`net.neoforged.fancymodloader` 库与 `--launchTarget forgeclient`）；
- **Minecraft 1.20.2 及以后**使用 `net.neoforged:neoforge`，版本号前两段对应游戏次版本与补丁版本（如 `21.1.209` 对应 1.21.1，`20.4.249` 对应 1.20.4）；26.x 按第三段是否为 0 区分次版本与补丁版本（`26.1.0.5-beta` 属于 26.1，`26.1.2.88` 属于 26.1.2）。

界面与命令行通过 `src/loader.h` 的同一个入口（`loadLoaderCatalog` / `buildLoaderPlan` / `installLoaderBuild`）列出构建、生成安装清单并安装；没有配对发行版、Forge 风格构建号（例如给 1.20.1 选 `47.4.32`）或安装器内配置与所选版本不符时，在写入或运行安装器之前拒绝，不会拿 Forge 的构建或安装器顶替。Java 要求以目标 Minecraft 版本描述为准（1.20.1 为 Java 17，1.20.5 起为 Java 21）；安装器类加载器会先准备满足要求的运行时，再运行官方安装器。

安装流程复用 Forge 安装器的隔离暂存、产物核对与发布机制，并额外处理 NeoForge 的两件事实：

- **官方校验值与镜像**：优先使用官方 Maven 的 `.sha1`；BMCLAPI 没有同步 NeoForge 的 `.sha1/.sha256`（2026-12-22 实测 404），此时改用官方 `.asc` 分离签名，用内置的 NeoForged 公钥（指纹 `3E1F 0228 58F8 1600 E826 8DCC B92D 967C B16C E1EF`）通过系统 GnuPG 核对安装器本身，校验通过才运行。没有可用校验值或签名时拒绝安装；不会绕过 TLS 校验、改用非官方镜像或运行来源不明的安装器。BMCLAPI 文档给出了 NeoForge Maven 映射（`maven.neoforged.net/releases/net/neoforged/{forge,neoforge}` → `bmclapi2.bangbang93.com/maven/net/neoforged/{forge,neoforge}`），安装器、`.asc` 与依赖库都按玩家选定的来源策略取得并遵守锁定；`.sha1` 只向官方源请求。
- **安装器声明的依赖库**：官方安装器会自行访问 `maven.neoforged.net` 下载数十个库，这既绕过启动器的来源选择，也在官方 Maven 不可达时必然失败。启动器在运行安装器前读取安装器内的 `install_profile.json` 与 `version.json`，核对 `minecraft`、`inheritsFrom`、版本标识与所选构建严格配对，再按选定来源预置全部声明库并通过 SHA1/大小校验，最后以 `--offline` 运行安装器；安装完成后同样核对版本描述与全部依赖库再发布到 `versions/<配置>/` 与 `libraries/`。锁定来源缺项时按工单 09 的规则暂停并说明，不会静默换源。

**已实测（2026-12-22，Linux x86_64 / CachyOS）**：Minecraft 1.20.1 + NeoForge 47.1.106（官方 `net.neoforged:forge` 的 `1.20.1-47.1.106`），经统一命令行入口 `--install 1.20.1 --loader neoforge:47.1.106 --source bmclapi`：官方 `maven.neoforged.net` 在本机被网络阻断（DNS 与直连均超时），元数据、安装器、`.asc` 与 74 个声明库经 BMCLAPI 官方映射取得；官方 `.sha1` 不可达，用 NeoForged 官方 PGP 签名核对安装器（安装器 SHA1 `0c00955fbd7aa6cc5f4c2ba005038be79b298605`，2024-05-29 签署的 47.1.106 安装器）；74 个库全部通过安装器内声明的 SHA1 校验后以 `--offline` 运行安装器，退出码 0；原版 3632 个文件全部复用，合计 3707 个文件 / 721.3 MB，用时 355.6 s，版本目录 `versions/1.20.1-forge-47.1.106/`。安装器运行使用工单 22 已证明的 Adoptium Temurin 17（本机 Java 里复用，未改写系统设置）；游戏启动复用启动器管理的 Mojang Java 17。

**真实启动**：产品启动模块在独立 Xvfb :91（1280×720，llvmpipe）上 84.4 s 报告运行信号，命令行含 `cpw.mods.bootstraplauncher.BootstrapLauncher`、`-DlibraryDirectory=…/libraries`、`--launchTarget forgeclient`、`--fml.fmlVersion 47.2.2`，classpath 不含原版客户端；用 XTEST 点掉首次启动引导后主菜单可交互，左下角显示 `NeoForge 47.1.106 · Minecraft 1.20.1`，菜单含 `Mods` 按钮（另有 `Minecraft Realms`）。

![NeoForge 1.20.1 主菜单](docs/evidence/neoforge-1-20-1-main-menu.png)

非致命项：离线身份下 Realms 授权失败、Narrator 不可用（缺 flite），与原版结论一致。

NeoForge 的元数据、配对与签名处理在 `src/neoforgemeta.*`，安装器专属的配置核对、声明库预置与签名校验在 `src/neoforgeinstall.*`；离线测试为 `tests/tst_neoforge.cpp`（元数据配对、不支持的版本、错配拒绝、官方地址信任、来源锁定/缓存、安装器失败/中断/重试与安全隔离、统一入口安装）。

## Java 运行时管理

安装前读取版本的 `javaVersion` 声明（组件与主版本），按「本机兼容 Java → 启动器已准备的运行时 → 下载官方运行时」的顺序选择：

- 本机 Java 满足要求（Java 8 游戏要求 Java 8，16 及以上接受更新的运行时）且架构与本机一致时优先复用，不修改系统默认 Java 或全局设置。
- 启动器管理的 Java 目录（Linux 上为 `~/.local/share/Local Launcher/java`）中已有匹配主版本与组件的运行时则复用，不重复下载。
- 缺少时读取 Mojang 的 `all.json`，按平台与架构选择运行时（`linux`、`linux-i386`、`mac-os`、`mac-os-arm64`、`windows-x64`、`windows-arm64`、`windows-x86`；官方未提供 Linux ARM64 原生运行时），下载运行时清单声明的原始文件并建立符号链接、恢复可执行位。运行时的 `release` 文件用于识别版本与架构。

安装清单在确认前说明将复用哪个本机 Java，或下载哪个 Java 主版本与组件。运行环境与游戏版本相互独立：同一运行时可供多个实例复用。锁定下载源时 Java 运行时清单与原始文件同样只从锁定来源取得；缺清单或文件时安装暂停并给出恢复动作，不会自动改用另一来源。

实例级指定与架构核对：`src/java.h/.cpp` 提供 `readJavaRequirement`（从版本描述读取 `javaVersion`，游戏运行架构默认本机，也接受显式架构，供 ARM64 整套转译选择使用）、`verifyJavaRuntime`（主版本沿用 Java 8 精确、16 及以上接受更新版本的规则；架构已识别时必须与游戏运行架构一致）与 `compatibleJavaRuntimes`（只列出通过同一核对的兼容项）；`InstanceStore::designateJava` 只记录通过核对的运行时，`clearJavaDesignation` 取消指定。架构优先取 release 的 `OS_ARCH`；Mojang 官方 Java 17 Linux 运行时没有该行，因此再从可执行文件的 ELF、PE 或 Mach-O 平台元数据识别。两处都无法识别时界面显示「架构未核验」，不按已核验处理；已知信息不冲突时仍可使用，转译路径则必须使用已核验架构的运行时（工单 19 约束）。

## 命令行工具（launcher-cli）

`tools/launcher-cli.cpp` 与界面共用同一套安装、Java、检查与启动模块，用于在无界面环境复现安装和启动：

```sh
mkdir -p build/cli
qmake6 -o build/cli/Makefile tools/cli.pro
make -C build/cli -j4

# 下载并准备 Java 17（java-runtime-gamma），记录文件数、大小与用时
./build/cli/launcher-cli --install-java java-runtime-gamma \
    --java-root build/real-test/java --cache build/real-test/cache

# 安装 Minecraft 1.20.1（客户端、依赖库、原生库、资源、日志配置）
./build/cli/launcher-cli --install 1.20.1 --game-root build/real-test/game \
    --cache build/real-test/cache --java-root build/real-test/java

# 用现有检查流程校验安装结果
./build/cli/launcher-cli --verify 1.20.1 --game-root build/real-test/game \
    --java build/real-test/java/java-runtime-gamma-linux/bin/java

# 用现有启动流程启动（离线身份），抓取启动日志
LIBGL_ALWAYS_SOFTWARE=1 ALSOFT_DRIVERS=null DISPLAY=:0 \
./build/cli/launcher-cli --launch 1.20.1 --game-root build/real-test/game \
    --java build/real-test/java/java-runtime-gamma-linux/bin/java \
    --player Steve --wait 90 --width 854 --height 480
```

`--source official|bmclapi` 选择下载源；加 `--lock-source` 锁定该来源、不再自动换源。锁定来源缺项时用 `--local-file <相对路径>=<文件>` 提供经校验的本地补件，或用 `--allow-file-source <相对路径>` 仅为该文件临时换源；`--allow-metadata-source-switch` 授权该次安装/预览所需的**整组元数据**（版本描述、资源索引、Java 运行时清单与加载器元数据）临时改用另一来源——一次授权会一起放开这组元数据，不是逐类单独授权；文件内容仍只对选定文件临时换源。`--reuse-root` 指定只读复用的现有游戏目录（相对路径会转换为绝对链接目标）；`--skip-java` 只安装游戏文件；`--loader <家族>[:构建]` 随原版一起安装模组加载器（当前为 `fabric`、`quilt`、`forge`、`neoforge`、`liteloader` 或 `legacyfabric`，例如 `--loader fabric:0.20.1`、`--loader quilt:0.24.0`、`--loader forge:47.4.32`、`--loader neoforge:47.1.106`、`--loader liteloader:1.12.2-SNAPSHOT`、`--loader legacyfabric:0.20.1`），省略构建时选上游稳定版；`--optifine <构建>` 可随 `--install` 独立安装或与 Forge 组合（组合会把补丁库放进实例 `mods/`，不把安装器 jar 放进去），`--mods-dir` 指定组合/模组共用的实例模组目录。安装、下载与运行产物只写入 `build/`（已由 `.gitignore` 忽略），仓库不包含任何 Mojang 文件、Java 运行时、加载器文件或压缩包。

### 六平台兼容方案检查（工单 31）

`--compat-check` 只读核对冻结官方清单的全部版本 × Windows/Linux/macOS × AMD64/ARM64 六目标方案，不下载、不安装、不写游戏目录；`--compat-record` 把已在目标环境进入可交互界面的精确组合结果回填到证据台账：

```sh
ROOT=/path/to/minecraft-launcher
qmake6 -o build/cli/Makefile tools/cli.pro && make -C build/cli -j2

# 只读检查：936 个官方版本 × 6 目标 = 5616 条记录；完整报告只写入被忽略的 build/
./build/cli/launcher-cli --compat-check \
    --catalog-cache "$ROOT/build/spec-evidence/full-catalog/cache" \
    --catalog-index "$ROOT/build/spec-evidence/full-catalog/catalog-index.json" \
    --catalog-snapshot "$ROOT/build/spec-evidence/full-catalog/catalog-snapshot.json" \
    --aux-dir "$ROOT/build/spec-evidence/full-catalog/aux-assets-java" \
    --workspace-root "$ROOT" \
    --evidence docs/evidence/31-compat-evidence.json \
    --report build/spec-evidence/ticket-31/report.json

# 记录/回填一个精确组合（JSON 形状同证据台账 records[]）；同一组合不同内容默认拒绝，
# 显式 --replace 才覆盖，且只改动该组合
./build/cli/launcher-cli --compat-record build/spec-evidence/ticket-31/result.json \
    --ledger docs/evidence/31-compat-evidence.json [--replace]
```

输入来自 task-46 的冻结版本清单与 936 个已校验版本描述缓存、task-47 的 58 个去重资源索引与 Java `all.json`（`url-to-local.json` / `asset-index-map.json` / `java-runtimes-summary.json`），以及 `docs/evidence/31-compat-evidence.json` 的 19 条 Linux AMD64 实机证据（含本轮补录的 33 的 1.17.1/1.21.11/26.4.1 与 28 的 Forge 47.2.18+I6）。检查器只读取这些离线输入；`--report` 与摘要只写入 `build/`。每行记录区分系统、目标架构、游戏运行架构、原生/兼容库/转译方式、Java 主版本与组件、组件版本与精确证据；资源对象、依赖库、客户端与 Java 运行时本体均未下载。以同一冻结输入重跑最终台账，结果为 5,616 条（集成根下报告 32,436,995 B，SHA1 `1dce8751…`；报告内含台账绝对路径，在审查修复工作树内为 32,437,022 B / `02248e1c…`，除该路径外逐字节一致，两次独立运行一致）：待验证 4,737、已知兼容限制 870（全部 Linux ARM64）、输入缺失 0、已实测 9（全部 Linux AMD64 原版）；`org.lwjgl:lwjgl-vulkan` 只在 macOS 声明 natives，不再算作 Linux/Windows 缺项，因此 Windows AMD64 与 Linux AMD64 的方案可生成数各为 936（原 881），`native-coverage-ambiguous` 待验证原因由 341 降为 121（剩余全在 macOS：`lwjgl-freetype:3.3.3` 的 `natives-macos-patch` 与 `text2speech`）；组件 54 条中 9 个已实测（Fabric/Quilt/Forge 47.4.32/NeoForge/LiteLoader ×2/Legacy Fabric/OptiFine 独立/Forge 47.2.18+OptiFine I6），清单外实验版 2 个（1 个已实测、1 个待验证），均按精确组合单独记录。完整结论、分类依据、证据强度（仅主菜单截图 vs 点击交互）、已知缺口与复现方式见 [`docs/evidence/31-version-compatibility.md`](docs/evidence/31-version-compatibility.md)。工单 31 的六个验收框按离线检查器、19 条精确台账、冻结输入与 `tst_compat` 覆盖的事实勾选；**不声称 Windows/macOS/ARM64 真机运行**（真机验收仍属工单 32–34），未验证组合保持待验证。

## Fabric Loader

下载页手动安装的「模组加载器」一行可选「原版（不添加加载器）」或 Fabric Loader。选定 Fabric 后，预览会通过官方 `meta.fabricmc.net` 读取该游戏版本可用的构建，列出将随原版一起安装的 Fabric Loader 版本与依赖库，并单独标出 **Fabric API**：Fabric Loader 是模组加载器，Fabric API 是许多 Fabric 模组需要的前置库，不随加载器安装，需要它的模组在依赖补齐时单独判断（工单 26）。上游没有适用构建时预览说明原因并禁用安装，不会退回只装原版再当成 Fabric 成功。

确认一次后，启动器复用已校验的原版文件与兼容 Java，下载 Fabric Loader 的依赖库（官方 Maven）、写入加载器版本描述，并保留原版版本目录不变。加载器版本目录为 `versions/fabric-loader-<加载器版本>-<游戏版本>/`，其中的版本描述通过 `inheritsFrom` 指向原版版本；就绪检查与启动会合并主类、依赖库、启动参数、资源索引与日志配置，客户端 jar 仍来自原版版本目录。加载器依赖库全部通过 SHA1 校验后才写入版本描述，失败时提示「原版游戏文件已安装，但 Fabric Loader 未就绪」，不会留下可被当成已安装的加载器层，也不会把原版启动误报为 Fabric 成功。原版与 Fabric 实例各自拥有存档、模组和配置，删除其中一套不影响另一套。

Fabric 文件来自官方 `meta.fabricmc.net` 与 `maven.fabricmc.net`，BMCLAPI 不改写这些地址。下载页也可选 Quilt Loader、Forge、LiteLoader 与 Legacy Fabric（见后续小节）。Fabric 的真实启动证据见 `docs/spec-status.md`，尚未覆盖其他平台或游戏版本。

## Quilt Loader

下载页手动安装的「模组加载器」一行同时列出 Fabric Loader 与 Quilt Loader 的可用构建。选定 Quilt 后，预览通过官方 `meta.quiltmc.org/v3/versions/loader/<游戏版本>` 读取发行版，按版本号从新到旧列出：`x.y.z` 标为稳定版并推荐最新稳定版（2026-12-22 的 1.20.1 为 0.30.2），带 `-beta`/`-pre` 的标为测试版；同时显示加载器声明的 Java 要求、Quilt Loader 依赖库、可复用内容与将写入的层描述。Quilt Meta 未收录所选游戏版本（HTTP 404）或上游没有构建时，界面保留当前游戏版本选择并说明「没有适用于 Minecraft … 的发行版」，不会退回只装原版再当成 Quilt 成功。

确认一次后，启动器在原版文件就绪后下载 Quilt Loader 的依赖库并写入 `versions/quilt-loader-<构建>-<游戏版本>/quilt-loader-<构建>-<游戏版本>.json`（`inheritsFrom` 指向原版，主类为 Quilt 的 `KnotClient`）。安装器核对安装配置的 `inheritsFrom`、主类、`org.quiltmc:quilt-loader:<构建>` 与 `org.quiltmc:hashed:<游戏版本>` 坐标；只接受 Quilt 官方 Maven（`maven.quiltmc.org`）与 Fabric 官方 Maven（`maven.fabricmc.net`）。`quilt-loader` 与 `hashed` 的 SHA1 和大小取自 Quilt 官方构建信息，其余依赖取对应 Maven 的 `.sha1` 文件；缺少或无效校验值时在写入任何加载器文件前失败。依赖库全部通过 SHA1 校验后才写入层描述，失败时提示「原版游戏文件已安装，但 Quilt Loader 未就绪」，不会留下可被当成已安装的 Quilt 层；重试只补缺失项，并继续使用玩家选定的 Quilt 构建。

Quilt 标准库（QSL）与 Fabric API 都是模组前置库，不随 Quilt Loader 安装，需要它们的模组在依赖补齐时单独判断（工单 26）。Quilt 资源只有发布方的官方来源提供：2026-12-22 实测 BMCLAPI 的 `quilt-meta` 与 `maven/org/quiltmc`、`maven/net/fabricmc` 路径均返回 404；自动模式下 Quilt 依赖库只解析到官方 Maven，实际来源汇总会列出官方源下载数（如「官方源 14 个，复用 3632 个」），本地写入的层描述单独说明。锁定来源（工单 09）的缺项暂停、本地补件与临时换源会按同一类别规则处理。原版与 Quilt 实例各自拥有存档、模组和配置，删除其中一套不影响另一套。真实启动证据（Linux AMD64、1.20.1、Quilt Loader 0.24.0）见 [`docs/evidence/21-quilt.md`](docs/evidence/21-quilt.md)。

## LiteLoader（历史版本）

下载页手动安装的「模组加载器」一行同时列出 Fabric Loader、Quilt Loader 与 LiteLoader 的可用构建。LiteLoader 只支持到 Minecraft 1.12.2（以及更早的 1.5.2–1.12.1），没有 1.13 及以后版本的发行版；选择这些版本时界面保留当前选择并说明「没有适用于 Minecraft … 的发行版」，原版仍可安装。发布方官网 2026-12-22 列出的代表组合是 **1.12.2 快照（SNAPSHOT）** 与 **1.10.2 稳定版（RELEASE）**；1.7.10 等更早版本保留 5 个历史 release 构建。

发行清单取自发布方 `versions.json`（`https://dl.liteloader.com/versions/versions.json`）。2026-12-22 实测官方主机在 HTTP 与 HTTPS 下均返回 500；启动器先请求官方 HTTPS 地址一次，失败后改用 BMCLAPI 文档列出的镜像 `https://bmclapi2.bangbang93.com/maven/com/mumfrey/liteloader/versions.json`（返回同一份 22495 字节清单），并在预览、安装结果与说明里注明来源与失败原因。两者都不可用时回落到上次缓存的清单（`cache/liteloader/versions.json`）；仍不可用则说明原因，不悄悄改成别的游戏版本或加载器。

选定 LiteLoader 后，预览读取原版版本描述、发布方清单与依赖库 `.sha1`，列出将写入的 launchwrapper 层描述、LiteLoader 依赖库（如 `net.minecraft:launchwrapper:1.12`、`org.ow2.asm:asm-all:5.2`）与加载器 jar，并说明：

- LiteLoader 通过 launchwrapper 启动：主类为 `net.minecraft.launchwrapper.Launch`，在原版 `minecraftArguments` 之后追加 `--tweakClass com.mumfrey.liteloader.launch.LiteLoaderTweaker`；原版只支持旧格式启动参数，现代 `arguments` 格式会被拒绝。
- 需要 Java 8（1.12.2 的 LiteLoader 产物含 Java 8 字节码；对应原版版本也要求 `jre-legacy` 8）。本机兼容 Java 8 优先复用，缺少时按工单 06 准备。
- 依赖库来自 `libraries.minecraft.net`（launchwrapper 等）与 Maven Central（`asm-all`），SHA1 取自官方仓库的 `.sha1`；LiteLoader jar 的内容标识使用发布方清单声明的 MD5（2026-12-22 实测 1.12.2 的 `1420785e…` 与发布方 Jenkins 的 `liteloader-1.12.2-SNAPSHOT-release.jar` 逐字节一致；1.10.2 的 `8a7c21f3…`、1.9.4、1.8、1.7.10 的镜像产物 MD5 也与清单一致）。
- 官方发布主机 `dl.liteloader.com` 当前不可用，最新构建 jar 由 BMCLAPI 镜像的 `/maven/com/mumfrey/liteloader/<目录>/<文件>` 保存。自动模式下官方源失败后只为该文件换到 BMCLAPI（需要 MD5 作为可验证标识），实际来源与换源文件照常显示；锁定来源时按同一来源规则处理。镜像只保存每个游戏版本的最新构建：更早的历史构建仍会列出，但发布文件无法从当前官方主机或镜像取得，安装会在下载阶段报告缺项并保留已校验的原版文件。

确认一次后，启动器先安装原版（复用已校验文件与兼容 Java），再下载依赖库与加载器 jar、校验后写入 `versions/liteloader-<构建>/` 的层描述；版本描述通过 `inheritsFrom` 指向原版，原版版本目录保持不变。失败时提示「原版游戏文件已安装，但 LiteLoader 未就绪」，不会留下可被当成已安装的层；重试只补缺失项并沿用玩家选定的构建。`launcher-cli --verify` 与就绪检查会报告「安装包含 LiteLoader <构建>（配置 …）」；启动命令行使用 launchwrapper 主类、LiteLoader 依赖库与原版 jar，并带 `--tweakClass`。模组（`.litemod`）不随加载器安装，需要时由玩家放入实例的 `mods/` 目录。真实启动证据（Linux AMD64、1.12.2 快照版）见 [`docs/evidence/24-liteloader.md`](docs/evidence/24-liteloader.md)。

## Legacy Fabric

下载页手动安装的「模组加载器」一行同时读取 Fabric Loader、Quilt Loader 与 Legacy Fabric 的可用构建。Legacy Fabric 只使用发布方官方 Meta `https://meta.legacyfabric.net/v2/versions/loader/<游戏版本>`：2026-12-22 对 1.12.2 返回 76 个条目（只有 0.20.1 标为稳定版），对不受支持的 1.20.1 返回 HTTP 400 与空数组 `[]`。未收录的游戏版本会说明「Legacy Fabric 没有适用于 Minecraft … 的发行版（Legacy Fabric Meta 未收录该游戏版本）」，保留当前游戏版本选择与原版安装能力，**不会回落到现代 Fabric Meta**。列出的构建标明所选历史游戏版本、加载器家族与构建号；缺少稳定版时如实说明而不替玩家改选。

确认一次后，启动器在原版文件就绪后下载 Legacy Fabric 依赖并写入 `versions/fabric-loader-<构建>-<游戏版本>/fabric-loader-<构建>-<游戏版本>.json`（保持官方 `profile/json` 原文，`inheritsFrom` 指向原版，主类为 Fabric 的 `KnotClient`）。官方 profile 的加载器工件仍是 `net.fabricmc:fabric-loader:<构建>`（Legacy Fabric 官方发行如此），但映射必须是 `net.legacyfabric:intermediary:<游戏版本>`：构建信息、profile 或依赖里出现现代 Fabric 的 `net.fabricmc:intermediary`、缺少 Legacy 映射、`inheritsFrom`/主类不符、依赖地址不在 `maven.fabricmc.net` / `maven.legacyfabric.net` 内、或缺少有效 SHA1 时，在写入任何加载器文件前失败。`fabric-loader`、Legacy 映射与 LWJGL 2 兼容库的 SHA1 取自对应官方 Maven 的 `.sha1` 文件（`maven.legacyfabric.net` 由官方 302 跳转到 `repo.legacyfabric.net`）；ASM 与 sponge-mixin 的 SHA1/大小内联在 profile 中。加载器层依赖全部通过 SHA1 校验后才写入层描述，失败时提示「原版游戏文件已安装，但 Legacy Fabric 未就绪」，不会留下可被当成已安装的层；重试只补缺失项并继续使用玩家选定的构建。

Legacy Fabric 的 profile 用 `natives` 映射 + 仓库地址声明 LWJGL 2 兼容原生库（没有 `downloads`）：安装器按目标平台 classifier 取得 `…-natives-linux.jar` / `…-natives-windows.jar` / `…-natives-osx.jar`，启动时只解压到实例 `.launcher/natives/<版本>-<架构>/` 而不放进 classpath。合并 `inheritsFrom` 时加载器层依赖排在前，同族（`group:artifact`）条目替换原版旧条目：1.12.2 原版的 LWJGL 2 `2.9.4-nightly-20150209` 被 Legacy Fabric 的 `2.9.4+legacyfabric.18` 替换，游戏实际加载 Legacy Fabric 的 LWJGL 兼容构建。1.12.2 继续使用旧版启动参数、`minecraftArguments`、旧资源布局与 Java 8（`jre-legacy`），沿用原有旧版启动路径；下载页与命令行都复用同一套加载器安装/预览/启动模块。

Legacy Fabric API 是许多 Legacy Fabric 模组需要的前置库，不随 Legacy Fabric 安装，需要它的模组在依赖补齐时单独判断（工单 26）。Legacy Fabric 资源只有发布方官方来源提供：2026-12-22 实测 BMCLAPI 的 `/maven/net/legacyfabric/...` 与 `/maven/org/lwjgl/lwjgl/...` 均返回 404；自动模式下 Legacy Fabric 依赖只解析到官方 Maven，实际来源汇总列出官方源下载数（如「官方源 11 个，复用 1329 个」），本地写入的层描述单独说明。锁定来源（工单 09）时这些类别按缺项暂停处理，不改用其他来源；Meta/Maven 元数据经 `policyLoaderFetch` / `downloadMetadata` 取数，锁定 BMCLAPI 时列表、构建信息、profile 与 `.sha1` 在请求官方源前被拦下，只有玩家授权仅为元数据临时换源（`--allow-metadata-source-switch` 或预览里的授权入口）才请求官方；加载器依赖经共享 `LoaderInstallContext` 的 `DownloadSourcePolicy` 与 `DownloadOptions` 下载，锁定时暂停并保留已校验文件，可用本地补件或仅为单个文件临时换源恢复。原版与 Legacy Fabric 实例各自拥有存档、模组和配置，删除其中一套不影响另一套。真实启动证据（Linux AMD64、1.12.2、Fabric Loader 0.20.1 / Legacy 映射 1.12.2）见 [`docs/evidence/25-legacy-fabric.md`](docs/evidence/25-legacy-fabric.md)。

## OptiFine 独立安装（工单 27）

OptiFine 作为独立组件装到已准备好的原版游戏上，不需要另选模组加载器。下载列表来自官方下载页 `https://optifine.net/downloads`（解析全部版本行并本地缓存）；清单列出对应的游戏版本、OptiFine 版本、Java 要求与待下载量。

```sh
# 先准备原版 1.20.1；再把玩家从 OptiFine 官网取得的安装包交给同一入口
./build/cli/launcher-cli --install-optifine 1.20.1:HD_U_I6 \
    --game-root build/real-test/game \
    --java build/real-test/java/java-runtime-gamma-linux/bin/java \
    --optifine-package /path/to/OptiFine_1.20.1_HD_U_I6.jar
```

- **取得方式**：默认不登记自动来源，因为 OptiFine 官方下载需要经过发布方的下载页，版权说明又限制未经许可的再分发；启动器给出精确官网地址并保留已确认的游戏、OptiFine 版本、Java 与目标目录，玩家选择本地包后接续。只有调用方登记了发布方许可的 HTTPS 直链、官方文件名、SHA1、大小与许可说明（`OptiFineAutoSource`）时才自动获取，广告跳转页与 `adloadx` 地址不会被接受，也不会被绕过。启动器不打包或转载安装包。
- **安装包检查**：运行前只读 JAR 内的清单与条目：`Main-Class: optifine.InstallerFrame`、`optifine/Installer.class`、`Patcher`、`OptiFineTweaker`、内嵌版本标记（如 `notch/net/optifine/Config.class` 内的 `OptiFine_1.20.1_HD_U_I6`）、`launchwrapper-of.txt`/其 JAR 与 `patch/` 补丁。损坏、非 OptiFine、选错游戏版本或构建的文件在运行安装器前拒绝；重新选择即可，原实例不变。
- **隔离安装与发布**：把原始安装包复制到 `game/.launcher/optifine-staging/<版本标识>/` 的隔离 `.minecraft`（含原版副本与 `launcher_profiles.json` 标记），以官方包自带的 `optifine.Installer` 无界面运行（`-Duser.home` 指向隔离目录；Windows 同时设 `APPDATA`）。核对版本描述、复制的客户端、OptiFine 库内嵌版本与补丁类、launchwrapper 后，只发布任务管理的版本目录与两个 OptiFine 库；共享库内容不同时写入前停止，发布失败恢复旧版本目录，`.promoting` 标记防止半成品被当成可用。原版、其他版本与实例存档/配置/模组不改动。
- **验证**：`tests/tst_optifine.cpp` 通过 `buildOptiFineInstallPlan` / `installOptiFine` 等公开入口覆盖自动获取、手动接续、错误文件、安装器失败与回滚；真实 1.20.1 的安装、校验与进入游戏（`OptiFine HD I6 Ultra` 视频设置）见 `docs/evidence/27-optifine.md`。旧版启动参数格式（1.12.2 及更早）目前明确拒绝；组合安装与界面接入见下一节。

## OptiFine 组合与冲突拦截（工单 28）

下载页手动安装的「模组加载器」一行现在同时列出 Fabric、Quilt 与 Forge 构建；选好游戏版本与加载器后，「OptiFine」一行列出官方下载页为这个游戏版本收录的发行版，并在每一项后面标出当前加载器下的结论：`（兼容）`、`（已知冲突）` 或 `（依据不足）`。结论、原因、发布方原文与可操作的替代组合同时显示在预览详情与确认清单里；`src/optifinecompat.*` 是界面与安装共用的唯一判定入口。

**兼容依据只取发布方公开的信息**，不靠猜测或社区经验：

- OptiFine 官方下载页 <https://optifine.net/downloads> 为每个发行版标注一个 Forge 配套版本（1.20.1 的 `HD U I6` → Forge `47.2.18`，`HD U I5` → Forge `47.0.35`）。只有加载器构建与这个标注**精确相等**时才放行（`1.20.1-47.2.18` 这样的 Maven 写法也按同一构建核对）。官方推荐的 Forge `47.4.32` 没有被 OptiFine 发布方标注为配套，因此 `Forge 47.4.32 + OptiFine HD U I6` 显示「依据不足」，不改写为兼容。
- OptiFine 官方更新日志 <https://optifine.net/changelog> 写明的冲突会拦截：`1.20.2_HD_U_I7_pre1` 与 `1.20_HD_U_I5_pre3` 的日志写明 `not compatible with Forge`；同一页面还可核实的 `1.17.1_HD_U_G9`、`1.17_HD_U_G9_pre26`、`1.14.4_HD_U_F2`、`1.14.3_HD_U_F1` 也按官方原文列入已知冲突（`1.20` 的 I5_pre3 记录在 1.20.1 I5 更新日志页历史中；不把未核实的版本编入）。`HD U I5`（1.20.1）的日志只标注兼容 Forge `47.0.35`，所以 `Forge 47.2.18/47.4.32 + HD U I5` 按「依据不足」拦截（不是已知冲突），替代项同时给出 `Forge 47.2.18 + OptiFine HD U I6` 与 `Forge 47.0.35 + OptiFine HD U I5`。
- `antialiasing disabled with Forge above 47.0.3 (conflict with ELS)` 是发布方写明的**功能限制**，不是组合不可用的判据：真实日志里官方标注的 `Forge 47.2.18 + OptiFine HD U I6` 同样打印 `Forge version above 47.0.3, antialiasing disabled`。所有 Forge 高于 47.0.3 的 OptiFine 组合都会显示这条提示；官方配套组合仍放行。
- 其他加载器没有发布方兼容依据：Fabric、Quilt、LiteLoader、Legacy Fabric 一律「依据不足」，并给出「独立安装 OptiFine」与官方记载的 Forge 组合作为替代。I6 更新日志另有 `compatible with NeoForge 47.1.56` 的记载：`NeoForge 47.1.56 + OptiFine I6` 按发布方记载判为**兼容**，并接入组合安装路径（NeoForge 1.20.1 使用 Forge 兼容模组入口，官方 OptiFine 安装器产出的库放入实例 `mods/`；失败保留旧实例）；其它 NeoForge 构建判为「依据不足」并给出 47.1.56 配套。该 NeoForge 组合**尚未实机验证**，界面原因、工单与文档均如实注明，不写成已实测。
- 独立安装（不选加载器）只要求游戏版本匹配，仍走官方安装器写入独立版本目录。

**写入前的拦截**：兼容结论、已选本地安装包（或任务管理缓存中已核对的副本）与 Forge 组合所需的模组入口都在写入任何文件前核对；已知冲突、依据不足、选错构建、损坏文件、缺少安装包与已有冲突模组都会在修改原实例之前停止并说明原因与替代选择。玩家改选加载器构建或 OptiFine 发行版后，预览、选项标签、按钮状态与确认清单同步更新。

**手动接续**：默认不登记任何自动获取来源。选定 OptiFine 发行版后，界面显示官方下载页与期望文件名；点击「选择本地安装包…」选择从官网取得的 `.jar`（也可直接填路径），核对通过后按钮才可用。尚未选择安装包时点击安装只显示官网指引，不开始下载、不写文件，已选的游戏、加载器、OptiFine 版本与目标目录保持不变。

**Forge 组合怎么装**：先按工单 22 的流程确保 Forge 已安装（已通过核对的 Forge 版本直接复用）；再用**同一个官方 OptiFine 安装器**（隔离目录，`optifine.Installer`）生成独立 OptiFine 版本与已打补丁的 OptiFine 库 `libraries/optifine/OptiFine/<游戏>_<构建>/OptiFine-<游戏>_<构建>.jar`，然后把这个库以 `OptiFine-<游戏>_<构建>.jar` 放进**该实例**的 `mods/`，由 Forge 加载；不把下载到的安装器包直接放进 `mods/`，不写共享游戏目录的 `mods/`，不复制或转载安装包。原因已实测：带 `ITransformationService` 的 jar 放在 `mods/` 会被 Forge 的 `ModDirTransformerDiscoverer` 收进 transformer 层、同时被 `ModsFolderLocator` 按 `allExcluded()` 排除出模组扫描；直接放安装器包时 OptiFine 转换器缺少已补丁类（`Base resource not found` 295 次，界面仍是原版 Video Settings）。放官方安装器产出的库后 `OptiFine ZIP file` 指向实例 `mods/` 里的库、补丁失败为 0，Video Settings 显示 `OptiFine HD I6 Ultra` 与 OptiFine 选项。界面在安装完成后的检查通过、实例建立或选中后放置模组；命令行用 `--mods-dir`（或 `--instance`）指定同一目标。放置只新增/复用这一个文件：同名不同内容、已有另一个 `OptiFine*.jar` 或缺少 Forge 入口时在运行安装器/写入前停止，原子落地并复核 SHA1，原实例的存档、配置与其他模组保持原样。

**统一入口与测试**：`installVersion`、命令行 `--install --loader forge:47.2.18 --optifine HD_U_I6 --optifine-package ...` 与界面使用同一个判定和安装路径。`tests/tst_optifinecombo.cpp`（10 项）覆盖：文档记载的精确组合、I5+47.2.18 的依据不足与替代、I6/I5 的抗锯齿提示、47.0.4 边界、其他加载器的依据不足、NeoForge 47.1.56 兼容判定与 Maven 写法、其它 NeoForge 构建的依据不足、1.20 I5_pre3 等官方 `not compatible with Forge` 已知冲突；下载页目录评估与 1.20.2 预览版不兼容 Forge；带 Forge 入口的合成安装包检查；`installOptiFineForForge`（假官方安装器生成库、放置、错误包/缺少包/已有 OptiFine 模组均在运行安装器与写文件前拦截）；统一入口在依据不足、已知冲突（1.20.2 预览版）、缺少安装包、选错文件与 Fabric 下的写入前拦截；Forge 47.2.18 + OptiFine I6 一次安装成功、清单分类、库与模组位置、重放与实例数据保护；以及 NeoForge 47.1.56 + I6 组合安装成功与安装器失败时保留 NeoForge 和原实例数据。`tst_home` 另加 2 项真实窗口流程：独立 OptiFine 的官网指引、本地包选择/错误/确认取消与不写文件；Forge 下 I5 依据不足拦截、改选 I6 后预览更新、47.4.32 依据不足与改回原版变为独立安装。真实安装与进入游戏证据见 [`docs/evidence/28-optifine-combinations.md`](docs/evidence/28-optifine-combinations.md)；NeoForge 组合未实机验证。

## 下载源

默认官方源。设置环境变量 `LAUNCHER_SOURCE=bmclapi` 或命令行 `--source bmclapi` 后，清单、版本描述、客户端、依赖库、资源对象与 Java 运行时改为从 BMCLAPI 取得（`https://bmclapi2.bangbang93.com`；资源为 `/assets/<两位>/<hash>`，依赖库为 `/maven/<path>`，其余路径与官方源一致）。BMCLAPI 使用说明要求在可见位置标明来源，安装界面与命令行输出都会显示实际来源。

逐文件自动换源（工单 08）的规则：

- 每个文件先向首选来源请求；超时、缺包（404）、内容校验失败或 `429` 时只为该文件改用另一提供者，其他下载继续。`429` 先在同一来源按退避重试，仍失败才换源。已通过校验的文件不会被重新下载。
- 只向提供对应内容的来源发请求。BMCLAPI 未镜像日志配置（实测 `client-1.12.xml` 返回 404，官方源为 200），安装清单会说明这一点并直接从官方源取得，不会先发一个注定失败的镜像请求。官方源与 BMCLAPI 对未镜像的发布方会解析成同一地址时只请求一次，按实际发布方标记来源，不统计成换源。
- 换源前要求清单已声明可验证的内容标识（SHA1，或 LiteLoader 发布方清单声明的 MD5）；没有声明校验值的文件无法确认另一来源内容一致，因此只在首选来源重试，不自动换源。
- 校验失败的内容不会发布成目标文件。已有目标文件会保留到通过校验的新内容替换成功为止，下载或校验失败时原文件保持原样。
- 安装进度对话框与命令行显示首选来源、实际来源（官方源与 BMCLAPI 各取得多少个文件）和换源文件。所有可用来源都失败时列出出错文件，并说明已通过校验的文件保留、重新安装只重试失败项。
- 下载请求只带 `User-Agent` 与断点续传需要的 `Range`，不携带访问令牌、Cookie 等身份凭据；地址里带用户名或凭据参数时直接拒绝，不发出请求。

锁定来源（工单 09）的规则：

- 设置页「下载源」可选自动换源、仅官方源或仅 BMCLAPI。选择保存在应用数据目录的 `source.json`（Linux 上为 `~/.local/share/Local Launcher/source.json`），重启后沿用。锁定后版本清单、版本描述、资源索引、Java 运行时清单与每个文件请求都只发往锁定来源；没有玩家授权时不会向另一来源发出请求。
- 锁定来源缺少某个文件时，该文件暂停，安装进度对话框列出暂停项、失败原因与恢复动作，其他独立文件继续下载。已通过校验的文件保留，重试只处理失败项。
- 恢复方式有三种，并且只作用于玩家选定的文件：重试原锁定来源；提供与清单 SHA1（及声明大小）一致的本地补件；仅为该文件临时改用另一来源。错误的本地文件会被拒绝且不写入目标，可重新选择。临时换源不改变其他文件与之后安装的锁定设置，安装结果逐文件记录实际来源。
- BMCLAPI 未镜像的内容（例如日志配置）在锁定 BMCLAPI 时不会发出注定失败的请求：该项直接暂停，并说明可以仅为它改用官方源或提供本地补件。
- 模组前置库使用同一选择：Fabric API 来自 Modrinth 官方 CDN，BMCLAPI 不镜像；锁定「仅 BMCLAPI」时缺少的 Fabric API 直接列为「受下载源限制」，不会静默改用 Modrinth，但实例 mods 目录里已验证的 JAR 可作为本地补件复用。
- 版本描述、资源索引、Java 运行时清单或加载器元数据本身无法从锁定来源取得时，安装/预览停在元数据阶段：不猜测文件清单、不写入游戏文件，说明锁定来源与失败原因，并提示重试或经玩家显式授权仅为这些元数据临时改用另一来源；**一次授权会同时放开该次所需的整组元数据**（版本描述、资源索引、Java 清单与加载器元数据），文件内容仍只对选定文件临时换源，文件下载始终遵守锁定。
- 下载暂停时命令行会列出暂停文件、失败性质与可用的恢复参数（`--local-file`、`--allow-file-source`、`--allow-metadata-source-switch`），命令行与界面都显示本地补件和各文件的实际来源。

进程崩溃遗留在 `<目标>.old` 的恢复、断点续传的标识校验与安装失败后的恢复说明见上一节；正常失败路径与崩溃恢复都不会删除唯一可用的目标文件。


## 验证

全量自动化（推荐）：

```sh
# 构建应用与 CLI，并运行 scripts/check.sh 中的全部 61 个套件
JOBS=2 ./scripts/check.sh
```

逐套件构建（与 `scripts/check.sh` 相同的命令行；适用于受单次命令时长限制、或只想跑部分套件时）：

```sh
mkdir -p build/readiness
qmake6 -o build/readiness/Makefile tests/readiness.pro
make -C build/readiness -j4
QT_QPA_PLATFORM=offscreen ./build/readiness/tst_readiness -silent
# 其余套件名、工程文件与 offscreen 环境见 scripts/check.sh（61 个 run_suite）
```

界面测量（真实 KDE Wayland 会话；脚本用临时 HOME，不改真实配置；口径见 [docs/evidence/qml-rewrite-validation.md](docs/evidence/qml-rewrite-validation.md) §5.2）：

```sh
python3 scripts/measure-ui-rewrite.py attach  --bin build/app/laoqijun-minecraft-launcher --runs 7
python3 scripts/measure-ui-rewrite.py startup --bin build/app/laoqijun-minecraft-launcher --runs 7
python3 scripts/measure-ui-rewrite.py idle    --bin build/app/laoqijun-minecraft-launcher --runs 3
python3 scripts/measure-ui-rewrite.py idle    --bin build/app/laoqijun-minecraft-launcher --render software --runs 3
# 可选：下载页空闲 RSS
python3 scripts/measure-ui-rewrite.py idle    --bin build/app/laoqijun-minecraft-launcher --page download --render hardware --runs 2
# 说明：上面的最终数据取自 build-clean/app（与 build/app 同一 HEAD 构建）；把 --bin 换成实际构建产物即可复测。
```

真实会话验证入口（仅验证用，正常启动不读取；完整用法见 `src/main.cpp` 注释与 `docs/evidence/qml-rewrite-validation.md` §5.2/§5.4）：

```sh
./build/app/laoqijun-minecraft-launcher --measure-startup     # QML 首帧（frameSwapped）后打印并退出
./build/app/laoqijun-minecraft-launcher --quit-after 1000     # 到点走确认退出并打印耗时
./build/app/laoqijun-minecraft-launcher --start-page download # 启动后直接进入指定页（home/download/instances/mods/accounts/settings）
./build/app/laoqijun-minecraft-launcher --screenshot /tmp/launcher-home.png --start-page home
./build/app/laoqijun-minecraft-launcher --verify-download 3000 --verify-download-version 1.20.1
./build/app/laoqijun-minecraft-launcher --verify-install 5000 --verify-download-version 1.20.1
```

`LAUNCHER_VERIFY_SIGNIN=1`（可配 `LAUNCHER_VERIFY_AUTH_NO_BROWSER=1`）可在启动时发起一次引导登录，配合 `--quit-after` 验证登录等待中的取消/退出。`--screenshot` 约 3.5 s 后抓取主窗口 1040×720 PNG 并走确认退出；`--verify-install <ms>` 在预览就绪后开始真实安装、到点取消并打印进度/断点/状态。


**2027-01-01 最新候选验证（61 个套件）**：详见本文件“本地验证状态”及 [ADR-0010](docs/adr/0010-launcher-language.md)。61 个唯一套件均以独立批次运行：**1151 passed / 0 failed / 2 skipped**；`importzip` 真实实验包与 `compat` 官方目录缓存因对应材料缺失按设计跳过。全量应用/CLI 重建、静态 i18n 检查通过。由于一次运行超过执行时限，未声称以单个 `./scripts/check.sh` 进程完成；测试迁移历史仍见 [docs/evidence/widgets-removal-test-migration.md](docs/evidence/widgets-removal-test-migration.md)。

自动化测试通过控制器、模型与 QML 测试驱动，不依赖真实游戏、账号或外网（仅 `tst_download` 的流式错误正文用例与 `tst_downloadengine` 的连接复用用例使用本机回环 HTTP 服务）。真实 KDE Wayland 会话的 6 页启动/截图、下载页 936 版本、1.20.1 预览与安装 5 s 取消/断点保留、空闲退出无残留，以及低占用/首帧/包体对照，见 [docs/evidence/qml-rewrite-validation.md](docs/evidence/qml-rewrite-validation.md) §5；下载基准见 [docs/evidence/download-engine-benchmark.md](docs/evidence/download-engine-benchmark.md)；关闭与退出验证见 [docs/evidence/quit-validation.md](docs/evidence/quit-validation.md)；界面方案历史实测（工单 30）见 [docs/evidence/ticket-30-qt-ui.md](docs/evidence/ticket-30-qt-ui.md)。Linux KDE 桌面不再强制 `QT_QPA_PLATFORMTHEME=generic` 回退，而是跟随桌面平台主题（Breeze 配色、图标与字体）；显式设置的 `QT_QPA_PLATFORMTHEME` 优先；未显式设置 `QT_QUICK_CONTROLS_STYLE` 且系统安装 `org.kde.desktop` 时采用 KDE 桌面风格。窗口隐藏、恢复与退出后的进程存续见 `quit-validation.md` 与 `tst_quit`。

## 已知限制与未达标项（2026-12-26；2026-12-29 补充版本组件与界面语言）

- **低占用**：低占用模式（软件渲染）空闲 RSS 108,940 KiB，达成 ≤179,157 KiB 目标线（较基线证据页 223,946 KiB −51.4%；较同口径重测基线 208,548 KiB −47.8%）；硬件默认渲染 230,384 KiB，较同口径重测基线 208,548 KiB **+10.5%**，**未达**「硬件不劣于基线」；空闲 10 s CPU 0.00%；线程数硬件 25 / 低占用 15（基线 22–23）。
- **包体**：二进制 4,088,616 → 4,724,816 B（**+15.6%**，均 not stripped），**未达**「包体不增加」；当时未用相同配方重打基线包。后续[本机打包结果](#arch--cachyos-本机打包x86_64)不能代替该基线对照。依赖：`ldd` 无 `libQt6Widgets`，Qt6 库 12 个（另加 keychain）；`depends` 新增建议项 `qqc2-desktop-style`（缺失时回退 Qt 默认，不阻断）。
- **真实会话**：6 页启动/截图、下载页 936 版本、1.20.1 预览与安装 5 s 取消/断点保留、空闲退出无残留已验证；**未做** 1.20.1 真实 UI 全量安装到完成 → 启动进入主菜单、游戏运行中关闭的真实会话复测、首次引导 → 实例 → 导入 → 账号 → 模组 → 设置 → 诊断的全流程点击。
- **下载**：1.12.2 全新安装基准约 2.5×（187.5 → 75.1 s）；**无 HMCL 同机对比**（环境中未安装）；1.20.1 未作基准；1.20.1 真实 UI 只验证启动安装 + 5 s 取消 + 断点保留。
- **交叉编译**：本轮环境无 llvm-mingw / Qt 目标包，**未执行** Windows/macOS 交叉编译；沿用 2026-12-22 约定（非本机只编译验证、不运行）；`scripts/cross-build-windows.sh --fetch` 可在具备工具链时执行。2026-12-22 的交叉编译记录属于 Widgets 时代树，不替代 QML-only 树的新验证。
- **登录/凭据**：真实微软登录、设备码与 KWallet 路径未联测（由可控响应测试覆盖）；账号页「登录失败可复制诊断」未提供（登录失败显示原因与恢复建议；启动/就绪失败的脱敏诊断可复制）。
- **功能范围**。整合包支持本机文件、目录与 HTTPS 直链。暂无在线整合包市场。模组页用于补齐 Fabric API 等前置库。
- **版本组件与树形导出（2026-12-29 本轮）**：核心补丁与替换只在原版客户端 JAR 进入启动类路径时生效；Forge 1.13 及以上与 NeoForge 的 `BootstrapLauncher` 不适用，启动前会拒绝并说明。LWJGL 候选只按本机文件、同代元数据与组件集合完整性核对，不保证游戏或模组运行正常。核心补丁/替换合成后不再带原签名。本轮**未在真实游戏中实机验证**核心补丁/替换合成后的启动、LWJGL 切换后的游戏行为，也未实测真实 OptiFine 安装器与 Forge/NeoForge 组合在组件管理下的完整流程；2026-12-22/2026-12-26 的实机记录不覆盖本轮新组件。未提供探针、添加空项、导入组件、手工编写/编辑组件 JSON、恢复默认。本轮新增 `componentjars`、`lwjglcomponents`、`componentmanager`、`versionpane`、`exporttree` 套件并已登记到 `scripts/check.sh`；最终运行结果以留档为准。
- **界面语言**：内置 `zh_CN` / `en_US` 共 4915 个稳定键，支持逐条回退的外置 `.lang`；当前测试覆盖回退、占位符、CLI 与桌面入口、真实 QML 切换以及作者描述/玩家原始数据保护。实例面板、首次运行引导、关闭确认、文件与版本组件状态均通过键化消息快照在语言切换后重绘。本地 61 套件已全覆盖验证；本轮**未归档真实 KDE 会话下的语言/外置文件图形渲染实机记录**。整合包作者描述、备注、实例名称、文件路径与系统诊断均保留为原始内容。
- **验证口径**：完整 `scripts/check.sh` 有 61 个套件；当前候选已逐套件以 `JOBS=2` 分批运行，累计 **1151 passed / 0 failed / 2 skipped**，未在单个进程内贯穿全脚本。旧 `--measure-startup` 的 144.20 ms 是 Widgets Home 首个 Paint，不可和新 QML 首帧比较；真实会话截图以 `*-final.png` 为准，`settings-light-final.png` 记录外观覆盖限制。
- **外观覆盖**：设置页/引导里的「浅色/深色」覆盖只作用于 Qt 调色板与 `styleHints`；KDE 会话下 QML/Kirigami 配色仍跟随系统配色（`settings-light-final.png` 实测仍为暗色）。默认「跟随系统」正常；如需强制浅色/深色，需后续在 QML 层覆盖 `Kirigami.Theme` 语义色或改用 KDE 系统设置。

## 开发记录与证据

- [0.1.0-10 内存和文件夹可读性验证](docs/evidence/launcher-memory-0.1.0-10.md) 记录 Prism 同机对照、RSS 与 PSS 的区别和本机复测方法。

- [docs/spec-status.md](docs/spec-status.md)：历史 35 张工单与 QML 重写 01–09 的实施状态、真实验证范围与未完成项。
- [docs/requirements.md](docs/requirements.md)、[GLOSSARY.md](GLOSSARY.md)、[docs/adr/](docs/adr/)：需求、领域术语与架构决策；版本组件与 LQJ 扩展的决策见 [ADR-0009](docs/adr/0009-per-instance-components.md)，格式与导出树见 [LQJ 整合包格式](docs/lqj.md)，界面语言见 [ADR-0010](docs/adr/0010-launcher-language.md)。
- [docs/guides/microsoft-login-setup.md](docs/guides/microsoft-login-setup.md)：微软应用注册与 Mojang 白名单申请教程。
- [docs/evidence/](docs/evidence/) 与 [.scratch/qt-minecraft-launcher/](.scratch/qt-minecraft-launcher/)：实机测试记录、原始数据与开发工单/规格。
- [docs/evidence/qml-rewrite-validation.md](docs/evidence/qml-rewrite-validation.md)：QML 重写最终测量（首帧、RSS、依赖/包体、真实会话、测试与未达标项）；[.scratch/qml-rewrite/](.scratch/qml-rewrite/) 与 [docs/adr/0006-qml-only-ui-and-hmcl-style-download.md](docs/adr/0006-qml-only-ui-and-hmcl-style-download.md) 为本轮规格、架构、工单 01–09 与决策记录。
- [docs/evidence/widgets-removal.md](docs/evidence/widgets-removal.md)、[docs/evidence/widgets-removal-test-migration.md](docs/evidence/widgets-removal-test-migration.md)、[docs/evidence/download-engine-benchmark.md](docs/evidence/download-engine-benchmark.md)、[docs/evidence/quit-validation.md](docs/evidence/quit-validation.md)：Widgets 删除、测试迁移、下载基准与关闭/退出验证。

> 历史说明：这些证据与工单记录了原开发过程，其中提到的提交 SHA、临时工作树（`build/worktrees/...`）与被忽略的 `build/` 路径属于当时的本地环境；公开仓库以单个初始提交发布，这些历史 SHA 与临时路径不对应本仓库中的提交。启动器截图中显示的本机路径已隐藏。`docs/evidence` 中部分截图含 Minecraft 游戏画面，仅作为本项目测试证据，相关商标与内容归 Mojang/Microsoft 所有。

## 许可证

本项目以 **GNU General Public License v3.0** 发布，版权归 劳琦峻（2026）所有；完整条款见 [LICENSE](LICENSE)。

本项目是独立的非官方工具，未经 Mojang 或 Microsoft 批准，与二者无关联。请使用自己合法取得的游戏文件。
