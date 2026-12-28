# QML 界面设计约定（批 1–3 共用）

目标：Kirigami 原生跟随 KDE 主题（配色/图标/字体/明暗），低占用（按需加载、虚拟化、无持续动画），视觉统一、信息层级清晰（参考 HMCL 的「自动安装 / 手动安装 / 安装清单」结构，不复制其素材与代码）。

## 窗口与导航

- `Kirigami.ApplicationWindow`：标题「laoqijun-minecraft-launcher」，默认 1040×720，最小 760×560；跟随系统字体；不写死颜色。
- 左侧常驻窄导航（宽约 196）：顶部应用图标 + 名称；四个目的地：
  - 首页 `home`：图标 `go-home`（Breeze 名称，下同）
  - 下载 `download`：图标 `download`
  - 账号 `accounts`：图标 `user-identity` 或 `system-users`
  - 设置 `settings`：图标 `configure`
  - 选中项用 `Kirigami.Theme.highlightColor` 做圆角指示背景 + `highlightedTextColor` 文本/图标；悬停用 `alternateBackgroundColor`；键盘可聚焦（`activeFocusOnTab`，Enter/Space 激活）。
- 内容区：`StackLayout` 或 `Loader` 按导航项实例化页面（首次访问才加载；离开重页面可释放——由 Main 控制 `active`/`sourceComponent`）。页面统一根为 `Kirigami.ScrollablePage`（全高滚动）或 `Item`（两栏布局的下载页），标题通过 `Kirigami.Page` 的 `title` 或页面内 `Kirigami.Heading` 呈现；内容左右留白 `Kirigami.Units.largeSpacing`，块间距 `largeSpacing`，行内 `smallSpacing`。
- 首次运行引导：`OnboardingWizard.qml` 独立呈现（在 Main 中作为全窗口内容替换导航壳），沿用现有 5 步条件式与 `launcher`（OnboardingController）绑定；页面文件移到 `qml/onboarding/`（JavaPage/AppearancePage/DownloadPage/LoginPage/FinishPage），OnboardingWizard 内部路径同步更新。主界面的下载页是 `qml/pages/DownloadPage.qml`（不要再与引导页混用）。
- 关闭确认：复用 `qml/QuitConfirmDialog.qml`（quit-fix 产出），Main 中绑定 `app.quitDialogVisible` 与 `app.requestClose()/cancelClose()/confirmClose()`；`onClosing` 拦截。

## 视觉与组件

- 只使用 `Kirigami.Theme` 语义色：`textColor`、`neutralTextColor`、`disabledTextColor`、`highlightColor`、`highlightedTextColor`、`backgroundColor`、`alternateBackgroundColor`、`positiveTextColor`、`negativeTextColor`、`negativeBackgroundColor`、`activeTextColor` 等；卡片背景用 `Kirigami.Theme.backgroundColor`（与窗口背景区分时用 `alternateBackgroundColor` 或 `Kirigami.AbstractCard` 自带背景）。
- 卡片：优先 `Kirigami.AbstractCard { contentItem: ColumnLayout { ... } }`（现有 HomePage 用法）或 `Kirigami.ShadowedRectangle`（若可用）——统一圆角 `Kirigami.Units.smallSpacing`、内边距 `Kirigami.Units.largeSpacing`、描边用 `Kirigami.Theme.disabledTextColor` 低透明度或省略。
- 按钮：主操作用 `QQC2.Button { highlighted: true }`；次操作普通 Button；危险操作（删除/退出）用自定义 destructive 样式（参考 QuitConfirmDialog：`negativeTextColor` 边框/文本）；图标按钮用 `Kirigami.Icon` 或按钮 `icon.name`；不要只靠颜色传达状态（配文字）。
- 标签/徽标：状态徽标（就绪/需处理/进行中/已安装/类型标签）用小型圆角 Rectangle + `Kirigami.Theme.highlightColor`/`positiveTextColor`/`negativeTextColor` + `smallSpacing` 内边距，文字 `Kirigami.Theme.highlightedTextColor` 或对应色；字号使用 `Kirigami.Theme.smallFont`（若有）或默认 `font.pointSize - 1`。
- 标题层级：页面标题 `Kirigami.Heading { level: 1 }`（或 Page.title）；区块标题 level 2/3；正文默认 Label；说明文字 `neutralTextColor`；错误文字 `negativeTextColor`；成功/就绪 `positiveTextColor`。
- 空态：居中的图标 + 一句话说明 + 主操作按钮（如「还没有游戏实例 · 去下载版本」）；错误态：原因 + 重试按钮 + 可展开详情；加载态：`QQC2.BusyIndicator`（小尺寸）+ 文案，避免骨架屏闪烁。
- 列表：`QQC2.ListView`（虚拟化）；分区头用 `ItemDelegate` 或自定义 Rectangle（可点击折叠，带展开箭头图标 `arrow-right`/`arrow-down`，数量徽标）；行高紧凑（约 44–52）；选中行用 highlight 背景或左侧指示条；键盘上下可选、Enter 激活；滚动条用 `QQC2.ScrollBar.vertical`。
- 表单：`QQC2.TextField` / `ComboBox` / `CheckBox` / `RadioButton` / `SpinBox`；每项有 Label 说明；凭据类输入 `echoMode: TextInput.Password`，不回显；宽度用 `Kirigami.Units.gridUnit * N`。
- 对话框：`Kirigami.PromptDialog` 或 `QQC2.Dialog` + `QQC2.DialogButtonBox`，`modal: true`、`parent: Overlay.overlay` 或直接 window；标题、正文、按钮顺序（取消在左/次要，确认在右/主）；关闭/Esc 行为明确。
- 进度：`QQC2.ProgressBar`（`from: 0; to: total>0?total:1; value: received`）+ 文本「已下载 12.3 MB / 45.6 MB · 32/118 个文件」+ 当前文件（elide middle）+ 来源统计；取消按钮始终可点；无轮询（绑控制器信号）。
- 图标：全部用 Breeze 主题名（`Kirigami.Icon { source: "download" }` 或 Button `icon.name`），不要内嵌位图；若某图标名缺失，回退到通用名（如 `application-x-executable`）。
- 动效：不使用持续/装饰动画；`Behavior` 仅允许极短（≤100 ms）或不加；页面切换不做花哨过渡。
- 可访问性/测试：主要控件加 `objectName`（见 `.scratch/qml-rewrite/architecture.md`），按钮文案清晰中文；`Accessible.name` 可选；`qmllint` 必须通过（无未限定访问、无缺失 import、无绑定循环）。

## 下载页布局（04 专用，HMCL 式）

- 顶部（横向）：`Kirigami.Heading`「下载」+ 搜索框（占位「搜索版本号」；清空按钮）+ 右侧下载源状态胶囊（如「自动 · 当前首选 BMCLAPI」或「仅官方源」）。
- 自动安装卡片：「自动安装」标题 + 说明「一键安装推荐版本」；一行：版本选择（最新正式版 / 最新快照 ComboBox，显示版本号）+ 加载器选择（原版 + 各族构建）+ 「安装」主按钮。选择后右侧/下方显示该版本与加载器的安装清单摘要（预计下载/可复用/加载器状态），点「安装」打开安装清单确认对话框。
- 手动安装区：两栏 `RowLayout`：
  - 左栏（宽约 300–330）：版本列表（分区头 + 版本行，`ListView`，`clip: true`，高度随窗口填充；分区头显示「正式版 (105)」等、折叠箭头；版本行：版本号（加粗/主色）、类型标签、发布日期；最新正式版/快照小徽标；选中高亮；空搜索态提示）。
  - 右栏（fill）：未选版本时显示引导文案；选中后显示详情：版本标题 + 类型/日期/Java 要求 + 加载器选择（族 + 构建，推荐/测试版标签）+ OptiFine 选择（下拉/本地包）+ 安装清单分组预览（见下）+ 底部「安装」主按钮与「刷新」。
- 安装清单分组预览与确认对话框内容一致：五个分组卡片/行：必需项·游戏本体（客户端、依赖库）、必需项·游戏资源（资源索引、资源对象）、必需项·运行环境（Java 运行时、日志配置）、附加组件（可选：加载器/依赖库、OptiFine 安装包）、已可复用；每行显示名称 + 说明 + 条目数/大小/可复用；顶部汇总「预计下载 X · 已可复用 Y」；未知项单独提示；gated/缺项显示恢复入口。
- 安装前确认对话框：标题「确认安装」；正文按上列分组摘要 + 来源策略/安装位置/加载器/OptiFine/Java；按钮「取消」「开始安装」。
- 进度对话框/面板：标题「正在安装 <版本>」；阶段文案；进度条 + 字节/文件计数 + 当前文件 + 来源统计；「取消安装」按钮；取消后显示「已取消，已下载内容已保留，下次可续传」+「关闭」「继续安装」；失败显示原因 + 恢复操作（重试/缺项恢复/换源）+「关闭」；完成显示「安装完成」+ 摘要 +「启动游戏」「返回」。
- 其他下载：底部四个占位卡片（模组 / 整合包 / 资源包 / 光影包），图标 + 名称 +「即将提供」，禁用或点击无操作。
- 状态：搜索无结果显示「没有匹配的版本」；清单加载失败「无法读取版本清单：原因」+ 重试；详情加载中显示 BusyIndicator。

## 状态与文案

- 属性和模型由控制器提供，QML 不自行推断业务（如是否可安装、缺项、来源策略文案由控制器给出）；简单展示格式（字节 → MB、日期格式化）可在 QML 做或控制器提供，二选一保持一致。
- 中文文案面向玩家，避免「Category/Preview/Partition」等内部词；技术细节放可展开区或诊断页。
- 不使用 `console.log` 输出敏感信息；不显示令牌、凭据、完整用户目录路径（诊断页用脱敏文本）。
