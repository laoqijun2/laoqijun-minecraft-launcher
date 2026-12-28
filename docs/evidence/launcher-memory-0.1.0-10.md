# 启动器内存与文件夹可读性验证（0.1.0-10）

## 复测方式

在 CachyOS x86_64、Qt 6.12.1 和 KDE 的虚拟 Wayland 会话中，对比同机的本地发布包与 Prism Launcher 12.0.0。各应用依次运行，使用独立临时数据和空实例列表，关闭外网。Prism 取自发行版仓库，校验后解包使用。在无障碍树中确认已进入带有「添加实例」按钮的主窗口，并核对主窗口日志，排除首次向导的采样。

桌面大小为 1440 × 900。各程序使用自身默认窗口尺寸。隔离环境无物理 GPU，使用 Mesa 软件驱动，旧版默认图形管线会加载 LLVM。这里的结果只适合比较该环境下的启动器进程，显卡和驱动会改变差值。Prism 使用 Qt Widgets，本启动器使用 Qt Quick 和 Kirigami。

每次进入测试页面后等待 6 秒，每 0.5 秒读取一次 `/proc/<pid>/smaps_rollup`，共 20 次。每轮取中位数，运行 3 轮，第二轮反序，表中取三轮的中位数。RSS 包含常驻的共享页，PSS 按共享比例分摊。CPU 取同一 10 秒窗口的进程时间增量。下载页禁网，没有实际下载任务。

在本机 Wayland 桌面用仓库脚本复查单个程序时，可以在项目根目录运行下面的命令。它使用临时配置，等待 8 秒后观察 10 秒，在末尾记录一次内存值。该脚本的采样时点与上面的连续采样略有不同。

```sh
python3 scripts/measure-ui-rewrite.py idle --bin /usr/bin/laoqijun-minecraft-launcher --page home --render default --runs 3
python3 scripts/measure-ui-rewrite.py idle --bin /usr/bin/laoqijun-minecraft-launcher --page download --render software --runs 3
```

`default` 不生成渲染配置，`software` 和 `hardware` 分别明确开启或关闭低占用模式。应用内的「低占用模式」与下载并发档位相互独立，不会改变游戏的 Java 内存。
