# CheCore 原生架构与维护指南

CheCore 是一个 C++20 单文件 Windows 程序。默认入口运行托盘，用户打开界面时启动同一文件的 `--panel` 进程。鼠标、键盘、温度、灯光均可独立缺失。真实面板不会使用示例数值填补缺失的读数。

## 进程与状态

| 入口 | 生命周期与职责 |
| --- | --- |
| 默认启动、`--startup` | `TrayDaemon` 维护通知区图标、右键菜单、电量提醒和单实例事件。`--startup` 根据配置启动一次性应用助手。 |
| `--panel` | 读取配置和共享快照，先显示首帧，再启动两条硬件队列。关闭时先撤下窗口，再排空已接受的写入、保存配置并释放资源。 |
| `--apply-saved`、`--refresh-mb`、`--restore-safe` | 处理启动恢复、主板强制刷新、退出时恢复硬件自主温控。 |
| `--render-preview`、`--bench-ui` | 使用内存样例及真实绘图管线。跳过用户配置、共享内存和硬件访问。 |
| `--probe`、`--bench-backend` | 访问实机。权限不足、设备休眠和无线信号均会影响结果。`--diag-ram` 另含写入操作，不属于只读探测。 |

### 常驻路径

`src/tray/daemon.cpp` 使用 `MsgWaitForMultipleObjects` 同时等待 Win32 消息和 `Local\CheCore_ShowFlyout_Event`。鼠标工作线程的栈预留为 64 KiB，默认 45 秒轮询一次。面板打开时让出周期鼠标查询。`TaskbarCreated`、任务栏主题变化和显示器设置变化会更新图标。位于 `src/tray/icon.cpp` 的光栅化器以四倍横向、四倍纵向采样生成预乘 BGRA 像素。正常、低电量、充电、离线与无电量信息分别处理。

托盘不静态链接 Direct2D、DirectWrite、DWM、WIC 或 WMI。面板和硬件助手按需解析系统函数。`scripts/check.ps1` 检查 PE 导入表，部署脚本另查实际进程模块。系统注入或第三方软件加载的 DLL 可能随机器变化。

### 共享快照与配置

- `src/core/types.hpp` 定义固定大小的 `SharedSnapshotShm`，映射名为 `Local\CheCore_Snapshot_Shm`。当前 Magic 为 `0x43484331`、版本为 2（624 字节，尾部追加键盘快照字段）。变更结构布局时递增版本号以隔离旧版本实例。
- `src/core/snapshot.cpp` 用命名互斥锁串行化写者，写前后更新 `seq`。读者先尝试复制偶数且前后一致的快照，竞争时短暂等待写锁。禁止在写锁内访问硬件或磁盘。鼠标设置成功后可只更新已确认的 DPI 或回报率。
- `config.json` 由 `AppConfig` 加载和归一化。保存使用配置锁、同目录临时文件、完整长度检查与原子替换。损坏内容会留副本。`bios_baseline.json` 是本次启动的寄存器基线，不能把另一台机器或另一次启动的文件作为当前基线。
- 配置变化和单纯的遥测变化使用不同的托盘通知。只有配置变化需要重新读取 JSON。保留磁盘原子性并不能解决多个独立配置编辑器的逻辑冲突，避免同时从多个入口调整设置。

## 灯色与界面

`src/core/theme.cpp` 是面板和托盘共用的纯 C++ 配色逻辑。输入为本机设置中的灯色、总开关、模式、有效亮度和内存同步状态。主题不以瞬时的 USB 或 SMBus 连接状态为依据，因而打开面板、切页和设备短暂离线不会让界面变色。设备插图仍按实际连接情况显示灯带。

- `Lights` 以零表示熄灭，以不透明的 ARGB 表示选色。纯黑与关灯是两个不同状态。主板优先，只有独立内存灯单独点亮时才使用其颜色作为全局主色。
- `MakePalette` 按相对亮度为文字和图形选择不同的明暗范围，保留输入框预览点、色块及静态灯带的原色。循环与波浪用一组固定渐变标记。整套机制不增加硬件轮询或动画计时器。
- `LayoutAndPaint` 在配色变化时将首次局部刷新扩展为整帧，清空滚动像素并按需重建与主题相关的画刷。色号输入草稿只影响编辑框。托盘 `BatteryIconKey` 包含主色和多色模式标记，电量未变也能立即更新图标。
- 面板保存成功后复用原有配置通知。`--rgb` 和灯光总开关保存成功后通知托盘和已打开的面板。面板通过主板工作线程读取同目录配置，只接收灯光字段，丢弃晚于本地新编辑返回的旧结果。

## 设备识别与外观

- `src/hardware/platform_info.cpp` 仅在面板初始化和显式探测时通过 [GetSystemFirmwareTable](https://learn.microsoft.com/windows/win32/api/sysinfoapi/nf-sysinfoapi-getsystemfirmwaretable) 读取 SMBIOS。按 [DMTF SMBIOS 规范](https://www.dmtf.org/sites/default/files/standards/documents/DSP0134_3.8.0.pdf) 解析类型 2、4、17。只保留用于显示的主板标识、CPU 简称、内存条数、容量和厂商信息。混插或容量未知时省略不确定的字段。
- `src/hardware/hidpp_mouse.cpp` 仅在候选接口上查询 [HID++ 0x0003 设备信息](https://openlogi.org/hidpp/features/x0003-device-information)。首次连接或重探时检查无线 `4093` 与有线 `C094`，版本 2 起读取扩展编号。初代 GPX 的 0、1、2、3 分别映射黑、白、洋红、红，其他编号回退到轮廓。`C547` 只代表接收器。映射结果随连接缓存，断开时失效。单机 ID 和序列号不进入日志、配置或共享快照。
- `src/hardware/by_keyboard.cpp` 通过 `0x05` 只读身份查询确认 `3554:FA09` 后端为 `03-00-00-00-01-54`（`ilovbee B87`），未通过校验或休眠未知时退回轮廓且禁止写入。
- `src/core/snapshot.cpp` 在共享内存中传递鼠标系列、扩展编号与键盘状态。旧版本映射因版本号不同自动隔离，不互相踩写。读取外观信息不决定硬件访问权限或总线参数。
- 灯光页的插槽布局为示意。主板灯和内存灯分别计算开关、同步与独立色值，循环和波浪效果使用渐变示意。温度和 RPM 来自硬件快照，真实面板不会回填示例值。

## 源码导航

| 文件 | 调整位置 |
| --- | --- |
| `src/main.cpp` | 进程角色选择、命令行与诊断入口 |
| `src/core/config.cpp`、`src/core/json.cpp`、`src/core/util.cpp` | 配置约束、JSON 解析与文件、系统工具 |
| `src/core/theme.hpp`、`src/core/theme.cpp` | 灯色选择、对比度与灯效渐变 |
| `src/core/autostart.cpp`、`src/core/snapshot.cpp` | 计划任务与 ACL、进程间状态同步 |
| `src/hardware/`、`src/tray/` | 各硬件接口、托盘消息循环和图标绘制 |
| `src/panel/app.hpp`、`src/panel/app.cpp` | 面板状态、几何测量、动画、分块绘制、局部更新、滚动和窗口呈现 |
| `src/panel/layout.hpp` | 布局尺寸、深浅调色板、预设、计时器和页面标识 |
| `src/panel/pages.cpp` | 固定标题和底栏、鼠标页、风扇通道、曲线抽屉、灯光与确认框 |
| `src/panel/painter.hpp`、`src/panel/widgets.cpp` | 绘图上下文、文本、分段选择、开关、输入框、滑块和色块 |
| `src/panel/icons.hpp`、`src/panel/art.cpp` | 24 单位图标与 100 单位设备插图，几何资源在工厂生命周期内复用 |
| `src/panel/graphics.cpp` | 图形库动态加载、DWM 背景、DIB、字形与文本缓存、光标、WIC 导出 |
| `src/panel/input.cpp`、`src/panel/window.cpp` | 点击和键盘分发、拖动撤销、视口跟随、窗口消息、DPI 和进程退出 |
| `src/panel/workers.cpp`、`src/panel/state.hpp` | 设备队列、结果回传、代次校验、可见状态比较和配置保存 |
| `src/panel/diagnostics.cpp`、`tests/native_tests.cpp` | 离线样例、微基准、像素检查、隐藏窗口与共享内存并发测试 |

### 绘制和休眠

1. Win11 优先使用 DWM 临时窗口背景，不支持时回退到分层窗口。内容使用 DIP 布局，点击区域、光标、键盘焦点和滚动共用 `Layout`。小屏幕保持顶部导航和底栏固定。
2. 软件 `ID2D1DCRenderTarget` 常驻绑定到一张最高 112 像素的分块 DIB。只将请求矩形的像素复制到完整后备 DIB。首块登记整页的点击区域，后续块仅绘图。文字绘制保持固定横向原点，禁用逐块基线取整。
3. 文本布局使用 256 槽哈希索引和最多 160 个布局。图标几何和数字字形按需创建。数字缓存覆盖四种字号，每种最多 16 个字符。光标绘制在完整后备 DIB 上，闪烁只复用和还原光标下方的像素。
4. DWM 下滚动先搬移视口内的像素，再绘制露出的条带。短窗口首次离开顶部时可缓存最多 512 KiB 的设备插图区域。内容改变或重新布局时失效。页面无需滚动或释放图形资源时归还缓存占用的内存。动画和浮层期间使用常规重绘。
5. 默认约 1.5 秒无交互后释放绘图目标并裁剪工作集，约 30 秒后释放工厂及图形库。输入焦点、硬件更新和动画可能延后休眠。软休眠、深度休眠和关闭进程是三个不同状态。

### 操作与反馈

进入散热页时立即读取主板，随后按 `PollIntervalSeconds` 轮询。灯光页以 15 秒间隔检查主板，鼠标页停止周期主板查询。面板中的鼠标刷新周期为 15 秒。手动刷新会强制重新检测两组设备。

主板与鼠标分别通过事件唤醒独立工作线程，空闲时不做定时空转。连续 DPI 请求只合并相邻操作，普通灯效预览也可合并。显式写入闪存的请求保留确认时的内容。风扇改动和面板回报率先提供即时反馈，硬件确认成功后再保存。早期轮询结果不能覆盖较新的编辑。主板线程结束前必须在原线程调用 `ShutdownWmi()`。

## 硬件边界

- **鼠标**　`src/hardware/native_hid.cpp` 负责设备枚举和可取消的重叠 I/O。`src/hardware/hidpp_mouse.cpp` 使用 `Local\CheCore_Mouse_Hid_Mutex` 保护整个事务，超时即返回。已验证的 `046D:C547` 无线接收器可以连续请求电量、DPI、回报率和板载模式。按设备、功能与请求标识匹配响应，缺失或异常时回退到逐项读取。冷探测时主槽位复查与其他槽位的 Ping 共用 880 ms 预算，完整枚举与系统调度另计。写命令始终串行。板载 S1 仅支持格式 `0x04` 和 255/256 字节扇区，校验原始 CRC16-CCITT，写后逐字节回读。
- **键盘**　`src/hardware/by_keyboard.cpp` 使用 `Local\CheCore_Keyboard_Hid_Mutex` 串行保护整次事务。2.4G 模式访问 `3554:FA09` 的 `FF02:0002`（20 字节 Report `0x13`，校验前 19 字节累加和，调色板 490 字节），有线模式访问 `258A:0199` 的 `FF00:0001` 520 字节 Feature Report `0x06`（`0x82` 校验型号指纹与固件版本，调色板完整 512 字节 `0x8A`/`0x0A` 且保留 483–511 元数据）。严禁跨传输写入配置块、严禁写入固件屏蔽灯效（`LedMask 0x22120`：6/9/14/18，`Wave` 映射 `11` 随波逐流，`Flash` 映射 `8` 繁星点点）：每次写 `0x04`/`0x09`/`0x0A` 均强制先回读实时块，校验末尾 `5A A5` 签名、型号指纹与第 14 字节链路标志（无线 `0x01` / 有线 `0x00`），仅修改目标字段，无线逐包校验 ACK、有线写后回读核对，内容一致自动跳过免伤闪存。已验证在线的键盘（无论有线或 2.4G）在常规轮询时**只做系统句柄在位检测，不发任何 USB Feature 或 2.4G RF 读包**（避免有线闪灯与 2.4G 半双工按键碰撞丢弹起包）；主动 2.4G 收发前等待全键盘按键释放，总线忙时不覆盖离线状态。
- **主板灯**　`src/hardware/it5702_rgb.cpp` 使用 64 字节 HID Feature Report，先验证固件签名，分区写入后再应用。显式保存才会发出 `0x5E`。`src/hardware/hardware_hub.cpp` 按需定向路由主板、内存与键盘三条总线并允许并行执行，创建的线程必须先结束才能回收任务对象。
- **主板接口**　`src/hardware/acpi_wmi.cpp` 动态加载 COM/WMI 并访问 `root\wmi` 下的 `GSA1_ACPIMethod`。ISA 和 SMBus 锁获取失败时停止操作。启动标识每次都查询内核，仅在启动时间和时区偏移一致时复用格式化结果。
- **风扇**　`src/hardware/fan_controller.cpp` 管理 IT8689E。保留 Bank 2 的硬件平滑设置，清除 `sg+4` 的 bit 7 并回读。CPU、CPU OPT 和 Pump 不允许定速，曲线下限 25%，满速温度上限 80°C。没有可信基线时禁用 BIOS 恢复。存在定速通道时，正常退出会尝试恢复硬件温控。强制杀进程或断电不能保证执行该流程。
- **内存灯**　`src/hardware/ram_rgb.cpp` 识别 ENE 6K5830，仅写允许的寄存器。禁止写入 SPD 地址 `0x50–0x57` 与 PMIC 地址 `0x48–0x4F`。SMBWrite 返回 1 才表示成功。

## 验证与发布

```powershell
.\scripts\generate-icon.ps1          # 生成 512 px PNG 和九档 ICO
.\scripts\check.ps1 -UpdatePreviews  # 构建并检查，刷新仓库中的九张示例图
.\scripts\check.ps1 -SkipBuild       # 对已有 EXE 和测试程序重新检查
.\scripts\benchmark.ps1 -Baseline 'D:\path\to\previous\CheCore.exe' -Rounds 9
```

构建脚本递归收集源文件。目标文件、测试程序、检查图和链接备份均位于 `.build_obj`，`dist` 只接收最终的 `CheCore.exe`。`check.ps1` 使用独立的测试入口，覆盖 96、120、144、168、192、240 DPI，深浅主题、四个页面和四组状态，共 192 组布局。对照整帧、移动分块边界和往返滚动，另检查输入、权限、关键通道、鼠标操作顺序、BY 键盘帧与跨传输写保护、共享快照、托盘像素与真实隐藏窗口的动画和休眠。另用合成记录检查 SMBIOS 边界、HID++ 型号、配色回退和重连后的快照传递。灯色测试覆盖深浅模式的 2,662 组 RGB 取样、局部重绘与整帧一致性、低电量、独立内存、独立键盘和 CLI 刷新。不会执行实际刷写。

基准脚本把两个 EXE 放入独立目录，每轮交换顺序。`-Backend` 另外访问实机。鼠标未连接时保留原始日志，不将读数缺失当作较低延迟。基准不比较旧版本被编译器消除的状态比较循环。不要将 `dist`、`runtime`、本地日志、探测记录、配置或基线提交到 Git。

管理员部署只针对已有、受保护的 `runtime`。用 `.\scripts\deploy-runtime.ps1 -CheckOnly` 查看计划，确认可短暂重启后运行升级脚本。按时间戳备份，校验文件哈希、权限和进程，必要时回滚二进制。计划任务的路径、权限或所有者异常时，先核实安装来源。
