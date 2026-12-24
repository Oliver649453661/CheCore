<p align="center"><img src="assets/CheCore.png" width="88" height="88" alt="CheCore"></p>

<h1 align="center">CheCore 3.3</h1>

<p align="center">一个 Windows 托盘程序，管理鼠标、键盘、散热和灯光。<br>
C++20 · Win32 · Direct2D · 单个 EXE · 无需安装第三方内核驱动</p>

| 鼠标 | 键盘 | 散热 | 灯光 |
| :--: | :--: | :--: | :--: |
| [![红色 PRO X SUPERLIGHT 与板载配置](assets/preview-light.png)](assets/preview-light.png) | [![ilovbee B87 蜂林侧刻与无线灯控](assets/preview-keyboard-light.png)](assets/preview-keyboard-light.png) | [![处理器温度与风扇通道](assets/preview-cooling-light.png)](assets/preview-cooling-light.png) | [![AORUS ICE 主板、内存与键盘灯效](assets/preview-lighting-light.png)](assets/preview-lighting-light.png) |

[深色鼠标页](assets/preview-dark.png) · [深色键盘页](assets/preview-keyboard.png) · [深色散热页](assets/preview-cooling.png) · [深色灯光页](assets/preview-lighting.png) · [DPI 精调](assets/preview-dark-expanded.png) · [曲线预览](assets/preview-curve.png) · [独立内存灯](assets/preview-memory.png)

四张图分别演示紫色、翡翠绿和冰蓝灯光。实际使用时，四个页面会同步换色。截图由原生面板用示例数据绘制，实时读数取决于设备和权限。

## 让界面跟随灯色

打开「灯光」页，点击色块，或输入 `#RRGGBB` 后按回车或点勾。色号框内的小圆点预览原色。确认后，面板标志、导航、设备卡片、开关、滑块、风扇曲线和托盘电量图标一起换色。浅色和深色模式会分别调整对比度。灯光亮度不会调暗界面。

- **同步与独立分区**　内存和键盘默认跟随主板。独立调色时，内存灯条和键盘控件各自使用所选灯色。若主板亮度为零，主色依次回退到开启中的独立内存或键盘灯色。
- **关灯与动态效果**　总开关关闭后使用中性色，重新打开时恢复选色。循环和波浪用静态彩色渐变标记，文字沿用所选基色。CheCore 不追踪灯带每一刻的颜色。
- **状态提示**　低电量会将托盘电池外框一并标红。高温、错误和设备外壳保留独立颜色。资源管理器中的 EXE 文件图标使用固定图案。

## 设备外观

- **PRO X SUPERLIGHT**　读取鼠标本体的型号和扩展编号，识别已知配色。离线、型号未知或无法确认颜色时显示轮廓。更换过外壳的鼠标仍会报告出厂型号。
- **ilovbee B87**　通过 2.4G 接收器 `3554:FA09`（`0x05`）或 USB 有线 `258A:0199`（`0x82`）核验设备指纹 `03-00-00-00-01-54` 后，显示实拍还原的全白外壳、蜂林侧刻 87 键、下灯位键帽底缘泛光、方向键上方状态指示条与银边 CNC 旋钮示意。离线或未验证型号时显示轮廓。
- **B650M AORUS ELITE AX ICE**　识别到对应主板时显示白色主板图。内存条数取自系统固件，灯带颜色取自当前设置。其他主板使用通用图标。
- **散热**　显示可识别的处理器名称与有转速的风扇数量。扇叶用线稿示意，接口无法判定风扇外壳颜色。

外观识别不写入硬件设置。用 `--probe` 可查看 `platform` 字段和可用的 `mouse.extendedModelId`、`mouse.shellColor`。

## 从托盘开始

左键点击电量图标打开面板，右键打开快捷菜单。再次启动 CheCore 会唤起已有实例。切走焦点可关闭面板，托盘继续运行。右上角的电源按钮会退出整个程序。

- **鼠标**　查看连接方式、电量与充电状态。拖动滑块调整 400–6400 DPI，精调支持 100–25600、步进 50。可更改五个预设、选择设备支持的回报率，并在主机与板载模式之间切换。写入 S1 前会列出默认档、五档数值和回报率。
- **键盘**　B87 支持 2.4G 和 USB 有线灯控，可独立选色或跟随主板。键盘页还可设置四档亮度、速度、休眠、旋钮、Win 键锁和按键防抖。鼠标低电量时数字排会闪红提醒。2.4G 下按 `Fn+Enter` 查看键盘电量，蓝牙模式仅读取系统上报的电量。
- **散热**　查看 CPU、主板、VRM 和 PCH 温度。点击风扇通道调整曲线，拖动时预览温度与占空比的关系，松开后写入。自动模式下带 `~` 的百分比是估算占空比，RPM 为测速读数。CPU、CPU OPT 和水泵仅允许硬件温控。
- **灯光**　主板、内存和键盘共用总开关。选择灯效、色块或输入 `#RRGGBB`，动态效果可调速度。取消同步后可分别独立设置 DDR5 内存灯和键盘背光。选中波浪或循环时，点色块或应用 HEX 会切回常亮。主板的「写入闪存」与键盘保存各自独立。

| 按键 | 操作 |
| --- | --- |
| `Ctrl+1 / 2 / 3 / 4` | 直达鼠标、键盘、散热、灯光 |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 前后切页 |
| `Tab` / `Shift+Tab` | 在可用控件间移动 |
| 方向键、`Enter`、空格 | 调整滑块、选择或激活控件 |
| `Ctrl+A` / `Ctrl+V` | 选中或粘贴 DPI、色值 |
| `PageUp` / `PageDown`、`Home` / `End` | 在较小屏幕上滚动 |
| `F5` | 重新检测设备并读取已保存的灯光设置 |
| `Esc` | 依次取消拖动、编辑、确认或精调，最后关闭面板 |

## B87 实时灯效与板载保存

打开「键盘」（`Ctrl+2`），连续试色或在常亮、波浪、繁星间切换。CheCore 从上一帧过渡到新效果，把选择记在本机。停手或关闭面板后由托盘维持，不自动写入键盘。同步主板的呼吸、循环和闪烁也走实时控制。

- **要脱离电脑使用**，点「键盘 → 写入键盘」。保存期间灯会暂时熄灭。写入完成后由键盘自己播放，动态效果的节奏和图案可能与实时效果略有差异。涟漪、单点需要键盘响应按键，选用或修改这两种效果时会自动写入对应设置。修改休眠、防抖等硬件设置也可能熄灯。
- **要减少无线通信**，把常用效果写入键盘。选中效果与板载状态一致时，托盘停止续发。实时波浪和繁星比常亮更耗电。检测到按键按下、前台全屏、熄屏或即将进入设定的无线休眠时，CheCore 暂停实时帧。暂停较久或退出托盘后，键盘可能回到板载效果。
- **排查颜色不一致**，先确认是否同步了主板。`--probe` 显示键盘的板载配置，面板显示 CheCore 的当前选择。单独启动 `--panel` 且没有托盘时，临时效果只维持到键盘接管。

## 设备与权限

已验证平台为 Windows 11 x64、Ryzen 7 7700、Gigabyte B650M AORUS ELITE AX ICE（BIOS F41）、Logitech PRO X SUPERLIGHT、ilovbee B87（蜂林侧刻）和两条 Asgard 女武神 DDR5。其他硬件需有相同协议支持。仅凭芯片型号不能确认主板寄存器布局兼容。

| 功能 | 接口 | 权限 |
| --- | --- | --- |
| 罗技鼠标 | HID++ 2.0，已验证接收器 `046D:C547` | 普通用户 |
| ilovbee B87 键盘 | BY/CompX 2.4G HID `3554:FA09`（Report `0x13`）与有线 `258A:0199` | 普通用户 |
| 主板灯光 | IT5701 / IT5702 USB HID | 普通用户 |
| 主板温度与风扇 | IT8689E，经主板 BIOS 的 `GSA1_ACPIMethod` | 管理员 |
| 内存灯 | ENE 6K5830，经 BIOS SMBus | 管理员 |
| 受保护的开机自启 | `CheCore_AutoStart` 计划任务 | 管理员 |

首次运行可选择是否提权。拒绝 UAC 后仍可使用普通权限功能。请避免同时运行其他会改写相同风扇、灯光或鼠标设置的软件。

## 编译、检查和升级

在 Windows x64 安装支持 C++20 的 MinGW-w64 GCC 和 binutils。脚本会查找 Rtools45、MSYS2 或 `PATH` 上的工具。以下命令在仓库根目录执行。源文件位于 `src/core`、`src/hardware`、`src/panel` 和 `src/tray`，测试入口在 `tests`。

```powershell
.\build.ps1                          # 增量构建 dist\CheCore.exe
.\build.ps1 -Rebuild -Jobs 4         # 可选，全量构建并限制并行度
.\scripts\check.ps1                  # 离线测试、图标、预览与图形库检查
.\dist\CheCore.exe                   # 启动或唤起托盘
```

开启「开机自启」时，CheCore 将程序部署到管理员保护的 `runtime` 目录。日常配置保存在运行程序旁的 `config.json`，本次系统启动的风扇基线为 `bios_baseline.json`。保留这两个文件。已有常驻实例时，重新编译不会切换正在运行的程序。

```powershell
.\scripts\deploy-runtime.ps1 -CheckOnly       # 只检查已安装的 runtime 和计划任务
.\scripts\deploy-runtime.ps1                  # UAC、正常退出、备份、替换、启动和校验
.\scripts\deploy-runtime.ps1 -VerifyHardware  # 升级时额外对前后版本做硬件探测
```

升级脚本适用于已有受保护部署。每次升级在 `runtime\backups\<时间戳>` 保留程序、已有配置与基线以及日志。旧进程未能正常退出时不强杀。替换后启动或校验失败会尝试回滚程序。计划任务以 `--startup` 启动时按 `ApplyOnStartup` 恢复已保存的灯光与风扇设置。

## 性能

在同一台 Windows 11 x64 电脑上，使用相同编译链和 144 DPI，交替运行 3.2（`e0e770d`）和 3.3 的 `--bench-ui` 各 15 轮。下表列出中位数。首帧从图形初始化开始计时，DWM 布局在内存中绘制。计时不含进程启动、窗口呈现和硬件通信。

| 项目 | 3.2 | 3.3 |
| --- | ---: | ---: |
| EXE 大小 | 825.0 KiB | 903.0 KiB |
| 图形初始化及离屏首帧 | 34.69 ms | 35.41 ms |
| DWM 布局整页重绘 | 2.9206 ms | 3.1751 ms |
| 离屏整页重绘 | 4.1553 ms | 4.2801 ms |
| DPI 拖动 | 283.8 µs | 286.8 µs |
| 亮度拖动 | 165.3 µs | 166.3 µs |
| 回报率分段选择 | 247.2 µs | 247.9 µs |
| 色值输入 | 166.2 µs | 168.2 µs |
| 受限视口往返滚动 | 141.2 µs | 143.1 µs |
| 活跃面板私有内存 | 16.81 MiB | 18.24 MiB |
| 活跃面板工作集 | 27.59 MiB | 28.02 MiB |
| 深度休眠面板私有内存 | 10.03 MiB | 10.00 MiB |
| 深度休眠面板工作集 | 128 KiB | 128 KiB |

3.3 新增键盘 HID 协议栈、87 键矢量插图和第四个导航页，单页局部拖动与滚动中位数变化均在 3 µs 以内，实机三设备并行暖轮询（鼠标 + 键盘 + 主板灯）耗时 48.5 ms。系统负载会影响耗时和内存读数。

工作集与私有内存是两项不同的指标。后台托盘与面板也属于不同进程。面板关闭后退出，托盘继续工作。复测脚本会将原始输出、样本和中位数写到 `dist\bench`。

```powershell
.\scripts\benchmark.ps1 -Baseline 'D:\path\to\previous\CheCore.exe' -Rounds 21
.\dist\CheCore.exe --bench-backend | Out-String    # 实机探测，结果受权限和无线休眠影响
.\dist\CheCore.exe --probe --out probe_result.json
.\dist\CheCore.exe --render-preview example.png dark --page cooling --expanded --dpi 144 --color "#38BDF8"
```

离屏预览可用 `--color off` 检查关灯状态。预览不访问硬件、不改配置。

## 命令行控制

要让常驻托盘同步收到改色通知，请使用同一安装目录的程序。已启用开机自启时，使用 `runtime` 下的程序，并在具备该目录写入权限的终端中运行。色号无效会在保存和写入前退出。

以下命令会改变硬件状态。`--rgb` 的亮度范围为 0–100，速度为 1–6，追加 `--save` 才写主板闪存。诊断选项 `--diag-ram` 包含实际写入和回读。

```powershell
$checore = if (Test-Path -LiteralPath .\runtime\CheCore.exe) { '.\runtime\CheCore.exe' } else { '.\dist\CheCore.exe' }
& $checore --set-dpi 4800
& $checore --set-rate 1000
& $checore --lights-off
& $checore --lights-on
& $checore --rgb Static "#DCEEFF" 85
& $checore --kb-rgb Reactive "#00FFFF" 100 5
& $checore --fan-profile Standard
```

更多实现细节见 [架构、测试与硬件保护](CheCore_Architecture_Guide.md)。项目采用 [MIT License](LICENSE)。
