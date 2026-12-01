# A3 图传分支差异与操作速查

对比基线为上游 `AiliceXier/panoptes` 的 `main@90b58eb`，开发分支为 `codex/a3-link-validation`。原有两块 ESP32-S3 继续通过 E28 传输 320×240 JPEG，沿用原接线和按 MAC 分配的角色。[上游 PR 与完整代码差异](https://github.com/AiliceXier/panoptes/pull/1/files)

成品如何装机、13 项指标如何测、哪些扩展需要换硬件，见[最终成品与验收方案](docs/FINAL_PRODUCT.md)。

## 与 main 相比，现场会看到什么

| 项目 | main 的行为 | 本分支的变化 |
| --- | --- | --- |
| 跳频与复显 | 已有 16 频点跳频和单片丢失恢复。旧帧尾仍可能触发提前换频。 | 只有推进当前组帧的分片才驱动换频。摄像头重启后忽略上一会话。会合起点 2405 MHz 长期收不到包时轮换到其他频点。 |
| 复杂场景 | QVGA 使用驱动默认的约 15 KiB JPEG 缓冲；每八张只取最后一张作画质判断。 | 每个采集缓冲申请 64 KiB，32 KiB 以内仍按原协议发。用八张成功发出的平均大小和耗时调画质，超限帧直接触发加强压缩。 |
| 摄像头日志 | `TX frame` 打印递增后的序号。暂停发射时，较短的工作耗时也可能触发画质调整。 | `TX frame` 和 `jpeg` 对应最近完整发出的图像，`next` 单列下一帧号。每个上报区间统计发送帧数和 JPEG 字节，暂停期间不再用空闲耗时判断链路余量。 |
| 屏幕与电量 | 已有约 350 ms 的 `WAIT` 提示。断流后串口仍可能显示旧的远端电压和 RSSI。INA219 开机缺席时无法恢复读数。 | 首次进入 `WAIT` 清屏，持续等待只刷新顶部 24 行。串口显示 `RSSI=--`、摄像头电压 0。电量计总线和设备句柄建立后，模块掉线会在后续采样时重新探测。 |
| 显示统计 | 首帧显示后才开始约 60 秒的 `WINDOW`，长断流可跨窗重复计入最大间隔。 | 从开机画出 `WAIT` 起计时，整窗无图也报 0 帧。`jpeg_bytes` 只累计真正刷上 LCD 的帧，`max_gap_ms` 只计断流落在该窗内的时长。同窗区分完整组帧、XOR 补齐、放弃残帧、显示队列丢弃。 |
| 场景与恢复测试 | 已有串口采集和三轮 10 秒暂停测试。只能从发送日志零星看到单张 JPEG 大小。 | 新增 `--scene`、`summarize.py` 和离线 `--replay`。恢复测试逐轮核对暂停确认、`WAIT`、复显及随后 60 秒状态。观察期缺少连续采样会报告 `INCOMPLETE`。 |
| 烧录交付 | 仓库自带脚本写入 11 月 28 日基线镜像，双板脚本固定使用 COM18 和 COM17。 | 云端分别构建跳频和固定 2475 MHz 包。带本速查的 ZIP 随附烧录、采集和汇总脚本，均可指定两板端口。 |
| 脱机现场验收 | 实显累计帧数只能从屏端串口读，台架恢复测试可能漏掉屏端重启。 | 屏上新增累计刷帧数 N，WAIT 时保持，可从录像两端抄数。台架拒绝跨重启或过期的暂停确认。固件包内可用现场记录工具复核视频标注、同窗帧率和光学延迟。 |

## 用新版跑一次

1. **选包。** 登录 GitHub，在最近一次成功构建的 **Artifacts** 里下载 `panoptes-FHSS-…`。定频对照用 `panoptes-FIX-2475-…`。单独解压，核对 `BUILD.txt` 中的模式与提交号。源码目录里的 `烧录两块板.cmd` 用于还原旧镜像。[分支构建记录](https://github.com/thth1199/panoptes/actions?query=branch%3Acodex%2Fa3-link-validation)
2. **烧两板。** 装好天线，关闭占用串口的监视器。在 ESP-IDF 5.5.5 终端进入**固件包解压目录**，运行 `python tools/flash_pair.py`。默认屏幕 COM18、摄像头 COM17，两个 MAC 均核对成功后依次烧录。换端口或用 Mac 时，先用 `python -m serial.tools.list_ports -v` 找端口，再给命令追加 `--screen-port 屏幕串口 --camera-port 摄像头串口`。烧录后可将两端启动日志的模式和完整 `elf_sha256` 与包内 `BUILD.txt` 对照。下列双串口采集和汇总使用同一对端口。
3. **看画面、留日志。** 上电后对准走动的秒表，等屏幕显示 `LIVE`。在同一目录按目的选一组命令。实时采集需要 pySerial，已有日志的回放和汇总只需 Python 3。

| 想测什么 | 命令 | 看什么结果 |
| --- | --- | --- |
| 实际显示帧率 | `python tools/observe.py --seconds 70 --out bench-run.log`<br>`python tools/summarize.py bench-run.log` | 采集未收到指定端的 TX 或 LCD 状态会报 `INCOMPLETE`。找到 `RX total windows` 至少为 1，再读 `displayed`、`mean_fps` 和 `max_gap_ms`。 |
| 场景 JPEG 大小 | `python tools/observe.py --scene --out scene-static.log`<br>`python tools/summarize.py scene-static.log` | 静态、有人走动、复杂纹理各录一份。看 `samples`、`p95_bytes` 和 `oversized`。P95 统计采集帧，含超限或发送失败的帧。有效样本为 0 或超过 1024 时显示 `n/a`。 |
| 三轮断流恢复 | `python tools/observe.py --recovery --out recovery-run.log`<br>`python tools/observe.py --replay recovery-run.log` | 每轮停发至少 10 秒。复显 ≤5 秒，其后至少 60 秒保持 LIVE、平均 ≥10 fps、无新增校验或解码错误，三轮通过才报 `BENCH PASS`。复显时间按串口日志估算。回放时沿用采集端口名。 |
| 10 m 独立供电下的实显与延迟 | 将 `tools/field_record.example.json` 另存为 `run-01.json`，填写后运行 `python tools/field_report.py run-01.json --out run-01.txt` | 在预定的 60 s 录像窗两端抄 N，标出黑屏、冻结、花屏区间，再填写同屏秒表读数。报告分别给出实显 fps、有效画面比例和各样本延迟。缺测显示 `INCOMPLETE`。 |
| 实体屏蔽盒三轮恢复 | 填写 `tools/field_recovery.example.json` 的副本，运行 `python tools/field_report.py --recovery box.json --out box.txt` | 每轮填实际断链、开盖、首幅新图及随后 60 秒标注和 N。三轮逐一判读。台架记录继续使用 `observe.py --recovery`。 |

**验证进度。** 两种模式均已通过 ESP-IDF 5.5.5 云端编译及主机回归。仓库 11 月 28 日的双板桌面日志属于 `main` 基线。新版在 10 m 下的实显帧率、60 秒内有效画面时长、屏蔽盒三轮恢复与光学延迟仍需现场测量。
