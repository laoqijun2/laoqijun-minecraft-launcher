# 03: 管理多个离线账号

**What to build:** 玩家保存多个自定义离线账号，在首页明确选择这次使用的身份，并在重启和断网后继续使用同一角色。

**Blocked by:** 02

**Status:** ready-for-agent

**规格关联** 用户故事 43、44、45、46 · C02

- [x] 保存两个不同的离线账号，逐个选中并启动文件齐备、已合法取得的本地游戏，游戏使用当前选择的身份。
- [x] 重启启动器后恢复上次的有效选择。来回切换账号，两名玩家的身份互相独立且保持稳定。
- [x] 账号与启动路径不链接、不调用 Qt Network（`tests/accounts.pro` 以 `#error` 固化），因此选择已有离线账号并启动不依赖网络；离线身份只用于本地游戏和允许离线身份的环境。真实断网设备上的实机启动仍未验证。
- [x] 通过统一应用接口以隔离数据重放创建、切换、重启、断网和再次启动，核对启动使用的玩家身份。

## Comments

2026 年 12 月 21 日在 Linux AMD64、Qt 6.12.1 上实现并验证。

新增 `src/accounts.h` / `src/accounts.cpp` 作为离线账号的应用接口，界面与自动化测试共用同一套账号逻辑。`AccountStore` 保存账号列表和上次选择，位置为 `QStandardPaths::AppDataLocation` 下的 `accounts.json`（Linux 上即 `~/.local/share/<应用名>/accounts.json`），用 `QSaveFile` 原子写入。身份由玩家名推导：`uuid = offlineUuid(name)`，与启动时写入游戏的 `--uuid` 同源；同名账号复用同一身份，不同账号（包括仅大小写不同）互不混淆。读取时丢弃玩家名与 uuid 不一致的条目，过期或未知的选择不会恢复成别的身份；非法玩家名、未知账号等失败操作都不改变当前选择。

首页只做最小接入：「离线玩家名」一行新增已保存账号下拉框与「保存账号」按钮，切换账号即持久化选择；启动时使用当前身份，并记住这次使用的身份供重启后恢复。`launch.cpp` 的启动语义与 `instancePath()` 的实例目录规则未改动。新增 `assets/chevron.svg` 仅用于下拉框箭头，沿用现有描边图标风格。

自动化测试全部通过：`tst_accounts` 8 项（6 个用例，含 Qt Test 的 init/cleanup 计数），覆盖身份稳定与独立、同名复用、重启恢复、损坏与过期数据、失败操作不改选择、账号文件位于隔离的应用数据目录；原 `tst_readiness` 30 项、`tst_launch` 6 项不变；`tst_home` 8 项，其中新增 2 个用例：两个离线账号切换后启动时从假 Java 捕获的 `--username` / `--uuid`，以及重启后恢复上次选择。命令：

```sh
qmake6 -o build/accounts/Makefile tests/accounts.pro && make -s -C build/accounts -j4 && build/accounts/tst_accounts -silent
qmake6 -o build/ui/Makefile tests/ui.pro && make -s -C build/ui -j4 && QT_QPA_PLATFORM=offscreen build/ui/tst_home -silent
qmake6 -o build/tests/Makefile tests/readiness.pro && make -s -C build/tests -j4 && build/tests/tst_readiness -silent
qmake6 -o build/launch/Makefile tests/launch.pro && make -s -C build/launch -j4 && build/launch/tst_launch -silent
```

**修复说明**：第 3 条改为只声明已有证据（不链接 Qt Network）的部分，并注明真实断网实机启动未验证。

断网：账号与启动路径只做本地文件读写，`tests/accounts.pro` 不链接 Qt Network，测试中用 `#ifdef QT_NETWORK_LIB #error` 固化这条约束；`tst_home` 用假 Java 重放「切换账号后启动」。真实断网环境下的实机启动未测试。微软登录未实现，因此「登录失败不自动切到离线」只作为规则写入 `src/accounts.h` 的接口注释与 README：在线登录接入后沿用此规则，由玩家决定重试还是改选身份，不会自动改用离线身份。

**未完成**：真实游戏实机启动（本机没有合法游戏文件，与工单 02 相同，仍为待验证）；微软登录与登录失败路径（工单 16 未实现）；跨平台实机验证（仅 Linux AMD64，界面测试使用 offscreen 平台）。
