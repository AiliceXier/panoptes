# A3 图传分支差异与操作速查

对比基线为上游 `AiliceXier/panoptes` 的 `main@90b58eb`，开发分支为 `codex/a3-link-validation`。原有两块 ESP32-S3 继续通过 E28 传输 320×240 JPEG，沿用原接线和按 MAC 分配的角色。[上游 PR 与完整代码差异](https://github.com/AiliceXier/panoptes/pull/1/files)

成品如何装机、13 项指标如何测、哪些扩展需要换硬件，见[最终成品与验收方案](docs/FINAL_PRODUCT.md)。

中期后 A3 保留为独立基线。要做新板，先读 [A4 重做路线与目标](docs/A4_REBUILD.md)。两个实时包保留 v1 协议。VGA-PROBE 和 VGA-SWEEP 是两种单摄端诊断包。

**双射频测试**请用[独立台架工程](docs/A4_BENCH.md)。两块新 S3、每端两片 E28，无摄像头和显示，不能烧到现有双板。

## 与 main 相比，现场会看到什么

| 项目 | main 的行为 | 本分支的变化 |
| --- | --- | --- |
| 上电 | 本机 E28 或摄像头探测失败会中止启动。接收屏要等本机 E28 初始化完成后才点亮。 | 接收屏能先显示 `RF INIT / LOCAL E28`。E28 启动失败后间隔 1 s 重试；监听成功转为等视频。运行中本机 SPI/BUSY 异常或发射超时会丢弃残帧并重配射频，普通丢包继续监听。摄端暂时探测不到支持 JPEG 的相机时每 5 s 重试。 |
| 跳频与复显 | 已有 16 频点跳频和单片丢失恢复。旧帧尾仍可能触发提前换频。 | 只有推进组帧的分片才驱动换频。接收端记住曾经等不到包的跳频位置，再次遇到时先留出收听时间，最多连续跨过两个。连续三个帧间隔稳定后，首次缺帧也会尝试跟踪后继频点。如果持续失锁就轮换会合频点。 |
| 复杂场景 | QVGA 使用驱动默认的约 15 KiB JPEG 缓冲；每八张只取最后一张作画质判断。 | 每个采集缓冲申请 64 KiB，32 KiB 以内按原协议发。连续八张成功发出的平均帧长偏大或发送工作偏慢时加强压缩，单张超限立即调整。仅取帧变慢时保留画质。 |
| 摄像头日志 | `TX frame` 打印递增后的序号。暂停发射时，较短的工作耗时也可能触发画质调整。 | `TX frame` 和 `jpeg` 对应最近完整发出的图像，`next` 单列下一帧号。每个上报区间统计发送帧数和 JPEG 字节，暂停期间不再用空闲耗时判断链路余量。 |
| 屏幕与电量 | 已有约 350 ms 的 `WAIT` 提示。断流后串口仍可能显示旧的远端电压和 RSSI。INA219 开机缺席时无法恢复读数。 | LIVE 采用透明底描边字，顶部不再整块涂黑。首次进入 `WAIT` 清屏，持续等待只刷新顶部 24 行。串口显示 `RSSI=--`、摄像头电压 0。电量改为每秒后台采样，缓存满 2 s 即失效。总线和设备句柄建立后，掉线会自动重探。 |
| 显示统计 | 首帧显示后才开始约 60 秒的 `WINDOW`，长断流可跨窗重复计入最大间隔。 | 从开机画出 `WAIT` 起计时，整窗无图也报 0 帧。`jpeg_bytes` 只累计真正刷上 LCD 的帧，`max_gap_ms` 只计断流落在该窗内的时长。同窗区分完整组帧、XOR 补齐、放弃残帧、显示队列丢弃。 |
| 接收与刷屏 | 每个有效分片都读一次 RSSI；分条刷屏时逐条拷贝、传送、等待。 | 每帧接纳首个分片时采一次 RSSI。收端启动日志可见 `LCD DMA: full frame / two strips / one strip` 三种路径之一。双条模式在传送上一条时准备下一条，内存紧时自动使用单条。 |
| 场景与恢复测试 | 已有串口采集和三轮 10 秒暂停测试。只能从发送日志零星看到单张 JPEG 大小。 | 新增 `--scene`、`summarize.py` 和离线 `--replay`。恢复测试逐轮核对暂停确认、`WAIT`、复显及随后 60 秒状态。观察期缺少连续采样会报告 `INCOMPLETE`。 |
| 烧录交付 | 仓库自带脚本写入 11 月 28 日基线镜像，双板脚本固定使用 COM18 和 COM17。 | 跳频和定频分别打包。烧录前自动校验 BUILD.txt、烧录参数及所有待写镜像，再核对两个 MAC。可指定串口，也可先离线验包。 |
| 脱机现场验收 | 实显累计帧数只能从屏端串口读，台架恢复测试可能漏掉屏端重启。 | 屏上新增累计刷帧数 N，WAIT 时保持，可从录像两端抄数。台架拒绝跨重启或过期的暂停确认。固件包内可用现场记录工具复核视频标注、同窗帧率和光学延迟。 |

## 用新版跑一次

1. **选包并核验。** 登录 GitHub，在最近一次成功构建的 **Artifacts** 里下载 `panoptes-FHSS-…`。定频对照用 `panoptes-FIX-2475-…`。单独解压，核对 `BUILD.txt` 的模式与提交号；在解压目录运行 `python tools/flash_pair.py --check-only`，看到 `Verified firmware package` 即通过，无需连板。若看到 `Verified archived firmware`，当前目录是 11 月 28 日的基线镜像。[分支构建记录](https://github.com/thth1199/panoptes/actions?query=branch%3Acodex%2Fa3-link-validation)
2. **烧两板。** 装好天线，关闭占用串口的监视器。在 ESP-IDF 5.5.5 终端进入**固件包解压目录**，运行 `python tools/flash_pair.py`。默认屏幕 COM18、摄像头 COM17，两个 MAC 均核对成功后依次烧录。换端口或用 Mac 时，先用 `python -m serial.tools.list_ports -v` 找端口，再给命令追加 `--screen-port 屏幕串口 --camera-port 摄像头串口`。烧录后可将两端启动日志的模式和完整 `elf_sha256` 与包内 `BUILD.txt` 对照。下列双串口采集和汇总使用同一对端口。
3. **看画面、留日志。** 对准走动的秒表。屏幕一直停在 `RF INIT / LOCAL E28` 时，先查屏端 E28 的启动日志；出现 `WAITING FOR VIDEO` 说明本机已进入监听，再查摄端 E28、OV2640 和两端模式。`LIVE` 且 N 增长时开始录像。在同一目录按目的选命令。实时采集需要 pySerial，已有日志的回放和汇总只需 Python 3。

| 想测什么 | 命令 | 看什么结果 |
| --- | --- | --- |
| 实际显示帧率与卡顿定位 | `python tools/observe.py --seconds 70 --out bench-run.log`<br>`python tools/summarize.py bench-run.log` | 确认 `RX total windows` ≥1，再读 `mean_fps`、`max_gap_ms`。`TX timing` 给出取帧等待和每次尝试发送的均值，`RX timing` 给出每张实显帧的组帧、排队、校验解码、刷屏均值（ms）。缺少对应采样显示 `n/a`。 |
| 场景 JPEG 大小 | `python tools/observe.py --scene --out scene-static.log`<br>`python tools/summarize.py scene-static.log` | 静态、有人走动、复杂纹理各录一份。看 `samples`、`p95_bytes` 和 `oversized`。P95 统计采集帧，含超限或发送失败的帧。有效样本为 0 或超过 1024 时显示 `n/a`。 |
| 三轮断流恢复 | `python tools/observe.py --recovery --out recovery-run.log`<br>`python tools/observe.py --replay recovery-run.log` | 每轮停发至少 10 秒。复显 ≤5 秒，其后至少 60 秒保持 LIVE、平均 ≥10 fps、无新增校验或解码错误，三轮通过才报 `BENCH PASS`。复显时间按串口日志估算。回放时沿用采集端口名。 |
| 10 m 独立供电下的实显与延迟 | 将 `tools/field_record.example.json` 另存为 `run-01.json`，填写后运行 `python tools/field_report.py run-01.json --out run-01.txt` | 在预定的 60 s 录像窗两端抄 N，标出黑屏、冻结、花屏区间，再填写同屏秒表读数。报告分别给出实显 fps、有效画面比例和各样本延迟。缺测显示 `INCOMPLETE`。 |
| 实体屏蔽盒三轮恢复 | 填写 `tools/field_recovery.example.json` 的副本，运行 `python tools/field_report.py --recovery box.json --out box.txt` | 每轮填实际断链、开盖、首幅新图及随后 60 秒标注和 N。三轮逐一判读。台架记录继续使用 `observe.py --recovery`。 |

**验证进度。** 以本次提交对应的 ESP-IDF 5.5.5 构建和主机回归结果为准。仓库 11 月 28 日的双板桌面日志属于 `main` 基线。新版在 10 m 下的实显帧率、60 秒内有效画面时长、屏蔽盒三轮恢复与光学延迟仍需现场测量。

**两处容易误读的结果。** 台架采集看到双方启动横幅时会核对角色、模式和固件指纹。若显示 `FIRMWARE UNVERIFIED`，通常是打开串口时板子已经启动，或用了没有完整指纹的老固件。现场记录要填原片文件名。用一段长录像记录三轮开盒时，三轮使用同一文件名，分别填写互不重叠的时间段。

## 重做前，优先用原摄端一次测四档

分别解压同版本的 VGA-SWEEP 和 FHSS 包。关闭其他串口程序，在 **VGA-SWEEP** 目录执行以下命令。默认摄端 COM17，电脑需有 esptool 与 pySerial。每条 capture 命令前布置对应场景，保持到终端显示 step=4/4，再换场景。新日志不会覆盖已有文件。

```sh
python tools/flash_pair.py --check-only
python tools/flash_pair.py --probe --camera-port COM17
python tools/vga_sweep.py capture --camera-port COM17 --out static.log
python tools/vga_sweep.py capture --camera-port COM17 --out walk.log
python tools/vga_sweep.py capture --camera-port COM17 --out texture.log
python tools/vga_sweep.py report static.log walk.log texture.log
```

启动时先做一次板内回环，故意每组丢两个符号。然后 Q22、26、30、34 各采约 60 s，连续循环。工具等下一次 Q22 开始。单场景约 4～8 分钟。报告给出静态、走动、快速纹理三轮都达标的最小 Q 候选，或说明无候选。测完回到 FHSS 包重新烧两端。回环未启用无线，画质和实显需另测。[查看完整规则及丢包实验](docs/A4_VALIDATION.md)。

## 只看 Q26 时使用单档 VGA-PROBE

1. 先保留同一提交的 FHSS 完整包，用于恢复实时图传。另在单独目录解压 **panoptes-VGA-PROBE-…**。摄端保持原接线。此包只采集，不发射，屏端等待属于预期。
2. 关闭串口监视器，在诊断包目录运行下列命令。烧录器检查包和摄端 MAC，仅写摄端。电脑需有 esptool 与 pySerial。更换串口时把两处 COM17 改成实际摄端端口。
3. 场景先固定，再启动采集。每个文件保存一个完成的窗口，自动连续测量，切场景后先舍弃跨场景的第一窗。用新文件名重复，原始日志不会被覆盖。

```sh
python tools/flash_pair.py --check-only
python tools/flash_pair.py --probe --camera-port COM17
python tools/link_budget.py --probe-port COM17 --save-log vga-static.log
python tools/link_budget.py --scene-log vga-static.log --fps 15 --loss 0.02 --correlation 0.5
```

默认 Q26、目标每秒 15 次、每窗约 60 s。先看日志 `width=640 height=480 quality=26`、有效样本、无效和超限数。工具按 P95 和最大值分别算表。负的 `slack_ms` 表示该帧超出发送时间预算。采集缓冲为每帧 128 KiB，`oversized` 按 A3 的 32 KiB 上限计。驱动丢失的大帧可能测不到长度。Q20～42 需在源码工程的 A3 video link 菜单启用探针并重新构建。

**恢复双板**时退出诊断目录，在保存好的 FHSS 包中按上方第 2 步重新核验并烧两端，确认模式、LIVE 与 N 递增。旧的 QVGA 日志也能离线算表，不能当作 VGA 的测量。
