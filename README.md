# A3 私有无线视频监控

COM17 的 OV2640 连续拍摄 320×240 JPEG。摄像头端通过 E28 发送，COM18 的 E28 接收，ESP32-S3 将完整 JPEG 解码为 RGB565 后画到 ILI9341。USB 用于烧录、供电和串口日志，拔掉电脑后，两端可由各自已接妥的电源启动。视频数据只走两块 E28。

从 `main` 升级或现场复测，先看[与 main 的差异及操作速查](QUICKSTART.md)。

中期已经通过。决赛主线见 [A4 全量重做与验收计划](docs/A4_REBUILD.md)，包含双射频预算、VGA 选型、存储恢复与三人排期。A3 的接线、复测和回退见 [A3 装机与逐项验收](docs/FINAL_PRODUCT.md)。下文所述双板图传仍是 A3。

另有[双 E28 独立台架](docs/A4_BENCH.md)，仅用于两块专用 S3 测试板。原 A3、台架和未来 A4 的复位接线不同。

**已有摄端，准备选 VGA 画质**时，下载 VGA-SWEEP 单摄端诊断包。它会先做一次 v2 板内丢片恢复，再自动测 Q22、26、30、34 四档。详见 [采集命令、选档规则和抗突发实验](docs/A4_VALIDATION.md)。

## 在这两块板上使用

1. 装好两个 E28 天线。调试时 J5 断开、JP1 跳帽取下，用各自开发板的 USB 供电。使用摄像头端和带屏端原先测试通过的接线，暂时取出 TF 卡。
2. 用 VS Code 的「文件 → 打开文件夹」打开 `D:\bvideo\a3_video`（解压版打开含本 README 和顶层 CMakeLists.txt 的目录）。保留原来的 `e28_link_test` 方便以后单独测无线。
3. 需要重新烧录时，先在占用 COM17、COM18 的旧监视器里分别按 **Ctrl+]** 退出。选择「终端 → 运行任务 → A3 烧录两块板」。会先烧 COM18，再烧 COM17。ESP-IDF 版本为 5.5.5。
4. 两端上电即开始工作，无需按 R、T 或 BOOT。用「终端 → 运行任务 → A3 同时监视两端」打开独立日志。USB 端口号变动时，修改 `.vscode/tasks.json` 中对应的串口号。设备地址决定固件角色。

| 设备 | ESP32-S3 出厂地址 | 职责 |
| --- | --- | --- |
| COM17 摄像头板 | 28:84:85:88:aa:b4 | 采集 JPEG，分包并无线发射 |
| COM18 屏幕板 | 28:84:85:8f:26:fc | 无线接收，组帧、校验、解码并刷新屏幕 |

如果换新开发板，先在烧录日志查看新 MAC，在 `main/app.c` 登记对应角色再编译。未登记的板子会输出 `Unassigned board` 并停在启动阶段。

**从源码编译烧录。** 在已配置 ESP-IDF 5.5.5 的终端，进入含顶层 `CMakeLists.txt` 的目录，依次运行以下命令。macOS 或 Linux 将 COM18、COM17 换成各自屏幕板、摄像头板的实际串口路径。使用项目原 Windows 环境时也可直接运行上面的 VS Code 任务。

```sh
idf.py build
idf.py -p COM18 flash
idf.py -p COM17 flash
```

**烧录两块板.cmd** 用于还原 11 月 28 日双板实测的基线版本。它核对两块板的 MAC 后将 `firmware/` 下的归档镜像写入。该版本的测试条件、数据和原始日志见[双板实测记录](evidence/实测记录.md)。

新版本也可以从[分支构建记录](https://github.com/thth1199/panoptes/actions?query=branch%3Acodex%2Fa3-link-validation)中下载。选择 `panoptes-FHSS-<提交号>`（跳频）或 `panoptes-FIX-2475-<提交号>`（固定 2475 MHz），解压到新目录。核对 `BUILD.txt` 的提交号与模式。在解压目录执行 `python tools/flash_pair.py --check-only` 可离线检查镜像。烧录时脚本也会先按 `SHA256SUMS` 核验元数据、参数和全部待写文件，并将 ELF 指纹与应用镜像对照，再探测两板 MAC。历史固件包使用随包自带的脚本。本版两端的启动行都打印 `mode` 与 64 位十六进制 `elf_sha256`。与包内 `BUILD.txt` 核对可以识别错烧的版本或模式。

## 屏幕与串口

- 上电时若屏上出现 `RF INIT` 和 `LOCAL E28`，表示收端自身的无线模块仍在启动，串口频率显示 `MHz=--`。E28 初始化失败会记录停在哪一步，间隔 1 秒后从芯片复位重新尝试。看到频点和 `WAITING FOR VIDEO` 时，收端已开始监听。摄端若尚未探测到支持 JPEG 的传感器，每隔 5 秒重新探测，串口出现 `QVGA JPEG sensor ready` 后开始采集。
- `LIVE` 表示屏幕正在更新。遮住镜头再移开，或者拍摄持续变化的秒表，可以直接观察实时画面。失去新画面约 350 ms 后会清屏并显示 `WAIT`。重新收到完整帧会自动恢复。
- 上行显示模式、频点、图像分辨率和最近约 1 秒的实测显示帧率。下行的 `CAM` 是摄像头电量，`LCD` 是接收端电量。接收端在接纳一帧的第一个有效分片后读取一次芯片的最近包 RSSI（dBm），随该帧送到屏幕。跳频时，画面角标给出该画面接收频点，串口 `MHz` 给出接收器当前监听频点。
- 下行 `N` 是本次屏端开机以来的实显序号。首幅新图为 1，进入 WAIT 时保持，屏端重启后归零。两端用电池独立运行时，可在同一录像窗的两个边界读取 N。完成整窗审片后，用 `tools/field_report.py` 和 `tools/field_record.example.json` 分别复算实显帧率、连续显示率与同屏秒表延迟。
- 摄像头的 `TX frame` 和 `jpeg` 对应最近一次完整发出的帧号和 JPEG 字节数。首次成功发送前两者为 -1 和 0。`next` 是下一张可发图像的序号。暂停发射时仍继续采集，两种序号因此可以不同。`interval_ms`、`sent_delta` 和 `jpeg_bytes` 分别给出本次统计的时长、完整发出帧数和这些帧的 JPEG 总字节数。
- 屏幕端的 `LCD frames` 只在整帧 CRC32 通过、解码为 320×240 且 LCD 像素传输完成后才加一。`last` 是刚显示的摄像头帧序号，丢帧时可以跳号。`errors` 统计交给解码任务后校验或解码失败的帧。进入 `WAIT` 后串口显示 `RSSI=--`，远端电量采样记为 0。
- 从开机首次画出 `WAIT` 起，屏幕端每约 60 秒输出一个 `WINDOW`。用 `displayed × 1000 / ms` 计算平均显示 fps，用 `8 × jpeg_bytes / ms` 计算实际显示的 JPEG 净荷率（kbit/s）。有显示帧时，`jpeg_bytes / displayed` 是平均每张显示图像的压缩大小。计数只含已显示图像的 JPEG 数据。跨窗口的断流按落入各窗口的时长分别计入 `max_gap_ms`，整窗无图也会输出记录。

每个新 `WINDOW` 也会输出接收端四个计数。

| 字段 | 统计的事件 |
| --- | --- |
| `assembled` | 收齐或补齐的完整 JPEG 候选帧，后面还要通过 CRC 和解码。 |
| `xor_repaired` | 上项中用 XOR 补回一个缺片的帧。 |
| `partial_abandoned` | 已收到部分分片，但被新的有效帧或新会话取代的残帧。完全未收到的帧和仍在等后续分片的帧不在此数。 |
| `queue_dropped` | 已组好但在显示前被新帧替换，或因无可用缓冲而未进入显示队列的帧。 |

`summarize.py` 分窗及汇总给出这些值。旧日志显示无覆盖，解码和刷屏可能跨越窗口边界。

**画面卡顿时怎样读耗时。** 在同一份双串口记录上运行 `python tools/summarize.py bench.log`，读取下面六个毫秒均值。TX 按实际调用或尝试次数加权，RX 按完成刷屏的帧数加权。汇总同时列出有耗时记录的窗口或区间数。两块板各自计时，两段无线工作时间本身也有重叠；端到端延迟用同屏秒表测量。

| 汇总行 | 毫秒字段 | 计时范围 |
| --- | --- | --- |
| `TX timing` | `mean_capture_wait_ms`、`mean_tx_work_ms` | 一次取帧调用等待返回的时间（含失败、射频暂停期）；一次实际发送尝试的调谐、分包及各包发送耗时（含失败）。 |
| `RX timing` | `mean_assembly_ms`、`mean_queue_ms` | 从轮询取到本帧首个有效分片到收齐或 XOR 补齐；从组好帧到显示任务取到该帧。 |
| `RX timing` | `mean_decode_ms`、`mean_paint_ms` | 从出队到完成 CRC、JPEG 解码并归还压缩缓冲；从开始绘制状态文字到最后一次 LCD 像素 DMA 完成。 |

## 无线与图像实现

- SX1281 工作在专用 GFSK 模式，原始空口速率 2 Mbit/s、标称接收带宽 2.4 MHz、发射功率设置 0 dBm。这是视频固件的调制方式。之前的 1 包/秒 LoRa 固件用于验证焊接和小包传输。[Semtech SX1281 器件资料](https://www.semtech.com/products/wireless-rf/lora-connect/sx1281)
- 跳频模式 `FHSS` 每帧换一次频点，使用 2405～2480 MHz 间隔 5 MHz 的 16 个频点，以打乱顺序遍历。接收器用当前频点上实际推进组帧的分片计算下一频点。重复分片和已过期的帧尾会被忽略，失步后转到会合点监听，冷启动首选 2405 MHz。连续约 2 秒仍无有效分片会轮换候选频点，下次失锁优先沿用已奏效的会合点。对于曾监听超时的位置，接收端仍先留出监听时间。如果再次静默，按此前接收的帧间隔尝试后继位置，最多连续跨过两个。在连续三个帧间隔稳定且首片按时到达后，首次失收也会尝试提前跟踪下一跳。有效分片会清除对应标记，摄端换会话后重新学习。串口 `channels=0xffff` 表示本次开机以来在全部 16 个频点收到过有效包。
- 如需定频，在「ESP-IDF: SDK Configuration Editor → A3 video link」关闭跳频，设置中心频率 2405～2480 MHz、步进 1 MHz，保存后重新烧录两块板。固定模式屏幕标注 `FIX`，默认 2475 MHz。两种模式的显示分辨率均为 1 MHz。天线、射频检测接口及频谱仪测量需要整机验证。
- 每个无线包 248 字节，其中 228 字节承载 JPEG 数据。包中含协议版本、启动会话、帧号、帧长、分片序号和整帧 CRC32。无线芯片检查包 CRC。同一份异或校验分片在定频发一次，在 FHSS 发两次，最多恢复一个丢失的数据分片。更严重的损失会跳过该帧，接收端继续等待下一张新画面。
- 接收和显示使用独立任务及有界缓冲区。显示繁忙时取最新完整帧。屏端启动输出当前 DMA 路径。`full frame` 使用片内整帧缓冲；`two strips` 使用 PSRAM 画布与两块 10 KiB 片内缓冲，在传送上一条时准备下一条；片内空间不足时用 `one strip` 分条传送。
- 摄像头申请两个各 64 KiB 的 PSRAM 采集缓冲，发送上限 32 KiB。八张成功发送帧的平均大小或平均发送工作耗时超出阈值时加强压缩；提高画质还要求整次采集与发送有时间余量。可读到的超限 JPEG 立即请求更强压缩。P95 统计驱动实际交付的帧。未完整进入采集缓冲的图像无法量出原始帧长。[锁定的相机驱动实现](https://github.com/espressif/esp32-camera/blob/b3f7fe802f41f17fd7a104d517c53f1f62c8414d/driver/cam_hal.c#L613-L628)

- 运行中的 E28 指令失败、发射超时、异常全高 IRQ，或接收静默后检查到芯片退出 RX 时，先归还缓冲、放弃残帧，再重配本机 E28。正常无信号、普通 CRC 丢包不触发芯片复位。首次注册 SPI 总线失败仍是启动错误。LIVE 文字仅绘制白字和黑色描边，保留字间背景，断流首次清屏。

## 两端电量

两端各使用一个 INA219，默认地址 `0x40`。J4 的 3V3、GND、SDA（GPIO21）、SCL（GPIO47）分别接模块同名引脚。电量取自电芯侧的实际电压，按单节锂离子电池电压曲线估算；并联单节架构使用同一电压曲线。装机后用万用表对数，并按带载放电结果校准 `main/battery.c`。

独立任务每秒采样，摄像和屏幕只读取缓存。样本达到 2 s 未更新、未探测到模块、读取失败或电压超出单节电芯范围时屏幕显示 `--`，串口读数记为 0。J4 总线初始化成功后，模块首次未响应或运行中掉线，都会在后续采样时重新探测。仅用 USB 运行时视频照常工作。电源与保护接线按 A3 随板资料《05_两端电源采购与接线》核对。

## 按赛题进行验收

| 项目 | 如何验收 |
| --- | --- |
| 1.1 结构与独立供电 | 在摄像头端检查 DVP、E28、射频检测接口和充电保护。两端切换到各自机内电池。含电池、天线和凸起量摄像头整机长宽高，各不超过 200 mm。 |
| 1.2、2.2 频率 | 屏幕查看工作频点。用频谱仪瀑布图在实时传输中验证 16 个不同频点和时间跳变，并实测频谱与杂散。 |
| 1.3、1.4、1.7 距离与流畅度 | 两端独立供电、无遮挡相距至少 10 m，拍摄一直走动的秒表。连续录制接收屏 60 s。平均显示至少 10 fps，剔除黑屏、明显花屏和冻结后有效时间至少 54 s。 |
| 1.5 状态 | 带两端真实电池和采样模块检查帧率、320×240、两端电量、模式、信道和 RSSI。 |
| 1.6 光学延迟 | 把动态秒表和接收屏拍进同一段慢动作视频。同一视频帧内，两处秒表读数之差为端到端延迟；在多个时刻取样并保留记录。基本要求 ≤500 ms，进阶 ≤250 ms。 |
| 2.5 遮挡恢复 | 10 m 条件下，将保持通电的摄像头端及天线放进主办方金属屏蔽盒，确认断链后保持 10 s，开盖并计时。5 s 内自行恢复；之后观察 60 s，重复 3 次。 |

桌面复测时，先关闭串口监视器，在 ESP-IDF 终端运行 `python tools/observe.py --recovery --out recovery.log`。默认摄像头为 COM17、屏幕为 COM18，可用 `--camera-port` 和 `--screen-port` 指定实际端口。只采集日志可运行 `python tools/observe.py --seconds 70 --out bench.log`。

每轮脚本发送一次小写 `p`，用摄像头日志核对暂停发射至少 10 秒，并检查本轮的 `WAIT` 和复显。恢复耗时取同一台电脑读到摄像头恢复和 LCD 首次复显消息的时间差。其后用屏幕板自身的计时和刷屏计数计算至少 60 秒的平均帧率。固件约每秒报告一次状态，从复显起若 LCD 状态样本间隔超过 1.5 秒，脚本会报告 `INCOMPLETE`。实际 10 m 距离、屏蔽盒效果、可用画面时长及光学延迟需用前表所列方法取证。

要离线复核随包的三轮历史记录，可运行以下命令。回放仅读取两板的原始消息，使用 Python 标准库，无需连接串口。

```sh
python tools/observe.py --replay evidence/fhss-recovery.log
```

**正式三轮实体屏蔽盒。** 复制填写 `tools/field_recovery.example.json`，运行 `python tools/field_report.py --recovery box.json --out box.txt`。每轮按本轮首幅新实时画面开始算随后 60 秒；同一份长录像需使用不同的时间段。

### 测量不同场景的 JPEG 大小

以下针对 **A3 QVGA 实时固件**。要测原生 VGA，按[操作速查](QUICKSTART.md)用 VGA-PROBE（单档）或 VGA-SWEEP（四档）单独烧摄端。该诊断模式禁用射频，只采样。用 `python tools/link_budget.py --scene-log 日志路径` 可逐窗比较帧长对链路预算的影响。

将镜头对准要测的场景，在两端串口空闲时运行以下命令。相机确认后采集约 60 秒。静态画面、有人走动、纹理丰富或快速变化的画面各做一次，用不同文件名保存，便于对照。

```sh
python tools/observe.py --scene --out scene-static.log
python tools/summarize.py scene-static.log
```

相机的 `SCENE` 统计采集到的有效 QVGA JPEG，包含超出单帧发送上限的图像和后续发送失败的图像。`samples` 是样本数，`invalid` 是未取得有效图像的次数，`oversized` 是超过 32768 字节的有效图像数。`p95_bytes` 取大小从小到大排序后第 ⌈0.95 × samples⌉ 个值。无样本或超过 1024 个样本时，P95 显示为 `n/a`；总字节数和最大值仍可用。

普通双串口日志也可用 `python tools/summarize.py evidence/fixed-2475MHz.log` 汇总。接收端按各个完整 `WINDOW` 的实际时长加权计算平均帧率，发送端按自己的上报区间单独累计。旧固件没有记录的 JPEG 字节数显示为 `n/a`。若日志拼接使同一条测量报告重复出现，工具会指出两处行号，须用原始日志复算。指定串口采集时，汇总命令也须传入相同的 `--camera-port` 和 `--screen-port`。

## 当前硬件的扩展范围

现有 ILI9341 显示 320×240，每端安装一片 E28。640×480 实际显示需要更高分辨率的屏幕；多射频并行或分集需要每端至少两片独立收发器。四节可拆卸并联、充电保护和续航由电源硬件及实测决定。本工程提供实时预览；TF 录制、远端回放和进度控制尚未实现，板载 TF 和 E28 的引脚复用仍需先核实。

## 源码与依赖

`main/camera_tx.c` 负责 DVP 采集与发射，`main/radio.c`、`main/a3_radio_hal.c` 与 `main/semtech/` 驱动 E28，`main/wire.c` 处理分片，`main/receiver.c` 和 `main/display.c` 负责组帧与显示。组件版本由 `dependencies.lock` 固定；第三方代码保留原许可证。分片边界、重复、乱序、单片恢复、两片丢失、发送端重启和序号回绕由 `tests/wire_test.c` 覆盖。

在带 C11 编译器和 Python 3 的 macOS/Linux 主机上，可在项目根目录运行以下回归测试。

```sh
cc -std=c11 -Wall -Wextra -Werror main/wire.c tests/wire_test.c -o /tmp/a3-wire && /tmp/a3-wire
cc -std=c11 -Wall -Wextra -Werror -Imain/semtech main/radio_startup.c main/semtech/sx128x.c tests/radio_startup_test.c -o /tmp/a3-radio && /tmp/a3-radio
cc -std=c11 -Wall -Wextra -Werror tests/display_window_test.c -o /tmp/a3-window && /tmp/a3-window
cc -std=c11 -Wall -Wextra -Werror tests/display_strips_test.c -o /tmp/a3-strips && /tmp/a3-strips
cc -std=c11 -Wall -Wextra -Werror tests/camera_scene_test.c -o /tmp/a3-scene && /tmp/a3-scene
cc -std=c11 -Wall -Wextra -Werror tests/battery_sample_test.c -o /tmp/a3-battery && /tmp/a3-battery
cc -std=c11 -Wall -Wextra -Werror tests/display_glyph_test.c -o /tmp/a3-glyph && /tmp/a3-glyph
cc -std=c11 -Wall -Wextra -Werror tests/vga_jpeg_test.c -o /tmp/a3-vga-jpeg && /tmp/a3-vga-jpeg
cc -std=c11 -Wall -Wextra -Werror tests/a4_fec_test.c prototype/a4_fec.c -o /tmp/a4-fec && /tmp/a4-fec
cc -std=c11 -Wall -Wextra -Werror tests/probe_sweep_test.c -o /tmp/a3-sweep && /tmp/a3-sweep
cc -std=c11 -O2 -Wall -Wextra -Werror tests/a4_wire_test.c prototype/a4_wire.c prototype/a4_fec.c -o /tmp/a4-wire && /tmp/a4-wire
cc -std=c11 -O2 -Wall -Wextra -Werror tools/a4_burst.c prototype/a4_wire.c prototype/a4_fec.c -o /tmp/a4-burst && /tmp/a4-burst
python3 -m unittest discover -s tests -p 'test_*.py'
```
