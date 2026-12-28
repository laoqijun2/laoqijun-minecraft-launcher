# 下载引擎重写与吞吐验证（工单 02）

日期：2026-12-25 20:20–20:45 CST。环境：Linux 7.4.0-2-cachyos x86_64，6 逻辑核；同一台机器、同一网络、同一时间段内交替测量。

## 结论

- 同一版本 1.12.2 全新安装（含 Java 8 运行时）：改造前 3 次中位 **187.5 s**，改造后 3 次中位 **75.1 s**，约 **2.5 倍**加速；改造后最慢一次 123.2 s 也快于改造前最快一次 181.2 s。
- 改造后 3 次全部成功、0 失败；改造前 3 次 0 失败。改造后部分文件按慢源/失败回退换到 BMCLAPI（6–15 个/次）。
- 未安装 HMCL（`command -v hmcl` 与 `~` 下按名搜索均无结果），因此**无法做同机 HMCL 对比**。
- 1.20.1 未作为基准版本：改造前 CLI 在 240 s 内只完成 2123/3632 个文件（247 MB），全量安装预计 7 分钟以上；按工单「1.20.1 或更小版本，视耗时」改用 1.12.2（1329 个文件、172.4 MB，含 Java 运行时）。

## 被测二进制与命令

改造前（在任何源码修改之前构建，二进制时间 18:37）：

```sh
mkdir -p build-dl/before/cli
qmake6 -o build-dl/before/cli/Makefile tools/cli.pro
make -s -C build-dl/before/cli -j2
# 产物：build-dl/before/cli/launcher-cli
```

改造后（全部改动完成后重新构建，二进制时间 20:33；应用 `build-dl/app` 于 20:44 重新构建成功）：

```sh
mkdir -p build-dl/cli
qmake6 -o build-dl/cli/Makefile tools/cli.pro
make -C build-dl/cli -j2
# 产物：build-dl/cli/launcher-cli
```

每次安装都使用全新的游戏目录、Java 目录、版本清单/描述缓存与 `XDG_DATA_HOME`（隔离测速缓存与 source.json，保持自动来源模式），命令形如：

```sh
start=$(date +%s.%N)
XDG_DATA_HOME=$PWD/build-dl/bench/<run>/data \
  timeout 300 <cli> --install 1.12.2 \
  --game-root $PWD/build-dl/bench/<run>/game \
  --java-root $PWD/build-dl/bench/<run>/java \
  --cache $PWD/build-dl/bench/<run>/cache \
  --catalog-cache $PWD/build-dl/bench/<run>/catalog \
  >build-dl/bench/<run>/run.log 2>&1
end=$(date +%s.%N)
```

日志保留在 `build-dl/bench/{b12_1,before2,before3,after1,after2,after3}/run.log`（其中 `b12_1` 即表中 before1；游戏文件、Java、缓存等大目录已清理）。

## 测量数据（1.12.2 全新安装，自动来源）

| 运行 | CLI 报告安装用时 | 版本/文件 | 下载字节 | 来源统计 | 失败/重试 |
| --- | --- | --- | --- | --- | --- |
| before1 | 181.2 s（墙钟 182.06 s） | 1.12.2 · 1329 个文件（下载 1327、复用 2） | 172.2 MB | 官方源 1327，BMCLAPI 0，换源 0 | 0 失败 |
| before2 | 191.2 s | 同上 | 172.2 MB | 官方源 1327，BMCLAPI 0，换源 0 | 0 失败 |
| before3 | 187.5 s | 同上 | 172.2 MB | 官方源 1327，BMCLAPI 0，换源 0 | 0 失败 |
| after1 | 69.6 s | 同上 | 172.2 MB | 官方源 1316，BMCLAPI 11，复用 2，换源 11 | 0 失败 |
| after2 | 123.2 s | 同上 | 172.2 MB | 官方源 1321，BMCLAPI 6，复用 2，换源 6 | 0 失败 |
| after3 | 75.1 s | 同上 | 172.2 MB | 官方源 1312，BMCLAPI 15，复用 2，换源 15 | 0 失败 |

- 中位数：改造前 187.5 s，改造后 75.1 s，约 2.50×。按最快样本 181.2 → 69.6 s 约 2.60×；最慢样本 123.2 s 仍比改造前最快 181.2 s 快约 1.47×。
- 新建目录后首次运行也包含 Java 8（jre-legacy）运行时的下载与校验；两侧均包含。
- 失败/重试：CLI 只输出最终失败与换源的汇总统计，不输出引擎内部每次重试次数；6 次运行最终失败均为 0。改造后 3 次的所有成功样本中，换源数 6–15 个/次（慢源中止或失败回退；日志未细分来源）。
- 样本量：每侧 3 次（工单要求至少 2 次）；未做统计显著性检验。

### 一次被修复的失败样本（不计入上表）

在慢源阈值收紧前的一次改造后运行中：1328/1329 文件在约 76 s 内完成，1 个约 10 KB 的 `assets/objects/58/5887d10…` 因被慢源判定中止后换到 BMCLAPI，而该请求在 BMCLAPI 上 `Operation timed out`（官方源与 BMCLAPI 各有 4 次重试机会，最终失败）。修复：① 小于「观测窗口 × 阈值」（默认 1.5 s × 160 KB/s ≈ 240 KB）的文件/分块不做慢源中止，避免小文件因首字节延迟被误判；② 慢源中止后若另一来源也失败，再给慢源一次不被中止的重试机会。修复后 3 次基准均无失败，且小文件不再被误换源。

## 测试与构建验证

全部在独立构建目录 `build-dl/<suite>` 中运行（未运行 `scripts/check.sh`，未使用共享 `build/`）：

| 套件 | 结果 |
| --- | --- |
| `tst_download` | 48 passed, 0 failed |
| `tst_downloadengine`（新增） | 18 passed, 0 failed |
| `tst_chunked` | 7 passed, 0 failed |
| `tst_metaprefetch` | 7 passed, 0 failed |
| `tst_install` | 46 passed, 0 failed（含 4 个新增：元数据并行、Java/游戏下载重叠、下载取消可续传、元数据取消） |
| `tst_downloadsupport` | 17 passed, 0 failed |
| `tst_java` | 22 passed, 0 failed |
| `tst_downloadcontroller`（工单 03 并行代理的套件，链接本引擎新接口） | 20 passed, 0 failed |
| 其他受影响套件：catalog 16 / compat 12(+1 skipped) / diagnostics 3 / fabric 23 / forge 26 / homecontroller 6 / import 13 / importzip 17(+1 skipped) / isolation 5 / legacyfabric 23 / liteloader 19 / mirror_auth 5 / moddeps 25 / neoforge 16 / optifine 22 / optifinecombo 10 / qmlshell 10 / quilt 22 / ui 79 | 全部 0 failed |

构建：

- CLI：`qmake6 -o build-dl/cli/Makefile tools/cli.pro && make -C build-dl/cli -j2` 成功。
- 应用：`mkdir -p build-dl/app && qmake6 -o build-dl/app/Makefile launcher.pro CONFIG+=release && make -s -C build-dl/app -j2` 成功（20:44，二进制 `build-dl/app/laoqijun-minecraft-launcher`）；现有 UI 仍链接这些代码。

新增测试覆盖点（`tests/tst_downloadengine.cpp`、`tests/tst_install.cpp`）：档位默认值与设置文件落盘/损坏回退、档位对实际并发的影响、全局在途连接预算 32、限速透传与 100 ms 进度节流/在途字节/当前文件、慢源换源与后续文件优先健康源、锁定源与无校验值不换源、分块局部重试不清空已完成区间、分块慢源换源、取消保留 `.part` 并续传（单连接与分块）、取消预置、取消后无残余在途请求与后台线程、元数据批次/单项取消不误报缺项、探测全失败 60 s 短 TTL、回环 keep-alive 连接复用与重定向连接复用、在途 `QNetworkReply` 取消、版本描述 + Java 清单同批并行、Java 运行时与游戏文件下载重叠、安装下载中/元数据中取消。

## 局限

- 未安装 HMCL，无法给出同机 HMCL 1.12.2/1.20.1 对照；本次只比较改造前后。
- 基准版本为 1.12.2 而非 1.20.1（原因见上）；1.20.1 的文件数约 2.7 倍，元数据/小文件占比更高，预期收益方向一致但倍数可能不同。
- 网络波动明显（改造后三次 69.6 / 123.2 / 75.1 s；改造前 181.2 / 191.2 / 187.5 s），未控制中间网络变化；未测不同时段/不同网络。
- 引擎内部重试次数未单独上报；「失败/重试」列只反映最终失败数与换源数。
- 慢源健康度在并发下载时会被同一来源的其他成功请求清除冷却（避免个别慢启动长期压制整体更快的来源）；只有单并发/持续慢时才会让后续文件长期优先另一来源（单元测试验证了该顺序）。
- 回环复用测试只验证同一工作线程内 keep-alive/重定向复用；跨线程连接池未共享（线程局部 QNAM 设计，符合「共享/线程局部 QNAM 池」）。
- 未执行 `scripts/check.sh`（按任务约束）；各套件是分别在 `build-dl/<suite>` 构建并单独运行的。
