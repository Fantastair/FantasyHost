# <img src="icons/FantasyHost.png" width="40" alt=""> FantasyHost

FantasyHost 是用 C++ 和 Qt 6 Widgets 开发的桌面数据流工具。把设备输入、数据处理和结果展示模块放到画布上，再通过端口连成一条可运行的数据流。

## 操作

1. 点击模块库条目右侧的 **＋** 添加模块，也可双击条目、选中条目按回车，或在画布空白处右键添加。左键拖动模块，中键或 `空格` 加左键平移画布。拖动时按下另一个鼠标键不会切换操作，松开后重新按下即可开始新的拖动。滚轮缩放，`Home` 适配画布。
2. 从端口拖向另一端，吸附后松开鼠标接线，按 `Esc` 取消。一个输出可连多路，每个输入接一路。拖入新的兼容连接会替换旧连接。选中连线或模块后按 `Delete` 删除，Mac 键盘也可按 `⌫`。
3. 选中模块后按 `Ctrl+C` 复制、`Ctrl+V` 粘贴（macOS 为 `⌘C` 和 `⌘V`）。粘贴会保留选中模块之间的连线，并放在鼠标位置。也可以在右键菜单中复制、粘贴或删除。
4. 选中串口模块，展开列表刷新可用串口，也可手动输入端口名。配置完成后点击 **打开串口**。示波器收到输入即显示波形，可在参数面板暂停或恢复。修改串口硬件配置前先关闭串口。
5. 拖动图像查看器、文本显示、示波器、波形记录器或频谱分析仪卡片的右下角调整大小。用 `Ctrl+S`（macOS 为 `⌘S`）保存 `.fhgraph` 工程，记录卡片位置、尺寸、参数和连线。**工程 → 导入工程…** 把另一个工程的模块和连线加入当前画布，不会替换当前工程。
6. 在 **视图 → 外观** 选择跟随系统、浅色或深色。支持 OpenGL 的版本启动时默认开启 OpenGL 画布，可在 **视图 → 画布使用 OpenGL** 切回软件绘制。OpenGL 初始化失败时自动切回软件绘制。
7. 关闭时会记住窗口位置、大小、最大化状态、面板布局和上次打开的工程。下次启动会自动打开该工程；命令行指定工程时以命令行为准。Windows 上的菜单和工具栏嵌入标题栏，最小化、最大化和关闭按钮由系统提供。支持布局调整的 Windows App Runtime 将标题栏对齐到 40 DIP，在 150% 显示缩放下为 60 px。[Windows App Runtime 下载](https://learn.microsoft.com/windows/apps/windows-app-sdk/downloads)

右键单个或多选的模块，选择 **固定位置** 或 **解除固定**。固定后卡片右上角显示小锁，拖动其他选中模块时它会留在原位。仍可接线、修改参数和调整大小。保存工程、复制粘贴和导入时都会保留固定状态。

在 **编辑** 菜单或工具栏中选择 **撤销**（`Ctrl+Z`）和 **重做**（`Ctrl+Shift+Z`，Windows 也可按 `Ctrl+Y`）。macOS 对应 `⌘Z` 和 `⇧⌘Z`。工程保留最近 100 步编辑，包括模块增删、移动、固定位置、调整大小、接线、参数修改、粘贴和导入。一次拖动或批量操作算一步。保存后仍可撤销，撤销后做新编辑会清除后续的重做记录。新建、打开或关闭工程会清空历史。

撤销只恢复工程内容。被删除的设备模块恢复后需重新连接，采集数据和已写入的外部文件不会回滚。

## 模块

**启停控制台**默认显示一个小开关。点击滑块发送启动或停止命令，拖动右侧状态文字移动开关，从右侧圆点接线。需要暂停功能时，在参数面板选择「启动 / 暂停 / 继续 / 停止」。两个按钮分别控制启停和暂停或继续。控制台显示已发送的命令状态，设备是否执行请查看设备反馈。扩展模块可定义 `DataType::Control` 输入，并在收到 `ControlCommand` 时处理命令。

**颜色选择器**可直接在画布上用二维色板和色相带调色。切换卡片下方的 **RGB / HSV / HSL**，分别拖动三个分量滑块。点击卡片左上方的**吸管图标**可进入屏幕取色，放大查看光标周围的像素，左键选色，Esc 或右键取消。参数面板可继续用 HEX、RGB、HSV、HSL 或打包 RGB 输入精确值。**颜色** 端口输出 `QColor`，可直连 OpenMV 的 **RGB 颜色** 输入。**格式化文本** 端口按 **文本输出格式** 将当前颜色转换成 UTF-8 字节，可接文本显示或串口。卡片的色块旁显示当前输出文本，切换输出格式时会立即发送新格式。保存工程时会保存颜色和两项格式设置。

**串口收发**有一个发送输入和一个接收输出。macOS 上同一设备同时提供 `cu.*` 和 `tty.*` 时，列表和 OpenMV 自动检测优先使用 `cu.*`，仍可手动指定端口。可设置串口、波特率、数据位、校验、停止位和流控。打开此模块的串口后，可输入 UTF-8 文本或 `01 A0 FF` 格式的 HEX 手动发送，并按需追加 LF、CRLF 或 CR。接收预览可在文本与 HEX 之间切换。连线始终传递原始字节，发送追加选项仅作用于手动发送。

**文件** 向相连模块提供绑定路径。把本地文件拖到空白画布可原地创建卡片，拖到已有文件卡片可更换绑定。卡片显示文件名和绑定状态，悬停可看完整路径。Windows 上有系统缓存时会显示缩略图，其他情况显示文件图标。双击卡片可选择文件，右键可解除绑定，也可在参数面板手动输入尚未创建的目标路径。

- **读出** 输出向连接的读取模块提供路径，**写入** 输入向连接的写入模块提供目标路径。接线或换绑时自动传递路径，断开连线时清除对应模块收到的路径。
- 文件卡片只管理路径绑定。实际读写由具有相应文件端口的模块实现。旧工程会保留路径和兼容的文件连线，旧的文件字节连线会移除。

**OpenMV4 Cam H7 Plus** 通过 USB 串口控制相机并输出数据，使用 OpenMV 4.x 固件的 USBDBG 协议。相机参数中的 **USB 串口** 留空时自动检测单台设备，有多台时可手动选择。点击 **连接相机** 开始获取数据。若串口被 OpenMV IDE 占用，先在 IDE 中断开连接。将 **图像** 输出连到 **图像查看器** 即可查看画面，也可在两者之间接入图像处理模块。

- **连接与输出** 可在连接后立即采集或等待 **启停控制台** 发出启动信号。选择 **内置采集脚本** 时，开始采集会停止正在运行的板载程序，再把采集脚本发到相机内存中执行。相机上的 `main.py` 保留，重新上电后照常运行。选择 **板载脚本** 时，直接读取正在运行的程序输出。USB 轮询间隔、图像输出和脚本输出可在连接时直接调整。**图像** 输出解码后的图像帧，**JPEG 帧** 输出相机传回的完整 JPEG 字节，**脚本输出** 传输 `print()` 等产生的字节，可连接到 **文本显示**。
- **预览速度** 新增模块的 USB 轮询间隔默认为 5 ms，已有工程沿用保存的值。图像查询从上次发起时开始计时，USB 传输和解码已经用掉的时间会从等待时间中扣除。旧工程可在连接时把 33 ms 调到 5 ms 试用，无需重启采集脚本。缩短间隔会增加空闲时的查询次数。
- **图像与采集** 默认以 320 × 240、RGB565 采集。可选灰度、Bayer、YUV422 或传感器 JPEG，分辨率最高 2592 × 1944。传感器 JPEG 模式可设编码质量，其他格式可选自动或固定的输出 JPEG 质量。可设置帧率上限、帧间等待、启动稳定时间、镜像、翻转、宽高交换和图像裁剪。帧率上限设为 0 时使用传感器默认速度。帧间等待设为 0 时，每帧仍留 1 ms 给 USB 处理。实际输出速度还取决于分辨率、曝光和 USB 轮询。
- **曝光与色彩** 可设置亮度、对比度、饱和度、自动或手动曝光、增益及其自动上限、RGB 白平衡、夜间曝光、负片和测试彩条。
- **高级传感器** 可设置 OV5640 的镜头阴影校正、启动时单次自动对焦、传感器读出窗口、帧缓冲模式、黑电平校正和配置延时。读出窗口的坐标相对传感器中心。图像裁剪的坐标相对所选分辨率的左上角。手动黑电平可设置 8 个寄存器值。
- **板载灯** 在内置采集模式下使用一个 **RGB 颜色** 选择器来控制整颗灯。`#000000` 表示熄灭，三色各有 256 档，通过 250 Hz 软件 PWM 混色，选色后直接生效。**RGB 颜色** 输入接受 `QColor`、打包数值 `0xRRGGBB`，或颜色选择器支持的 HEX、RGB、HSV、HSL、打包 RGB 文本。**红外补光** 输入接受数值（0 关，非零开）或字节包（`0` / `1`、`off` / `on`、单字节 `00` / `01`），两颗 850 nm 补光灯一起开关。两路都可接 **启停控制台**。启动或继续使用手动选定的 RGB 颜色或打开红外，停止或暂停熄灯。输入优先，断开连线后恢复手动设置。灯控可在画面暂停时使用。旧工程保存的三个开关会合并成一个颜色，已有的逐色接线继续可用。
- 传感器参数在 **内置采集脚本** 模式下配置。连接后可改好几项，再点击 **应用相机设置**。应用时 USB 保持连接，预览短暂停顿，内置采集脚本在相机内存中重启。新设置启动失败时尝试恢复相机上的原设置，面板保留编辑以便修正。USB 串口、采集来源和启动方式在连接前配置。**板载脚本** 模式可以读取现有程序生成的 USB 预览帧和打印内容。如果脚本只闪灯、只处理其他任务，或连上 USB 后已经退出，要看实时图像可以断开并改用 **内置采集脚本**。
- **控制** 输入可接 **启停控制台**。暂停保留最后一帧，停止或关闭图像输出会清空直连查看器。继续或启动后恢复。断开相机可释放串口。

**图像查看器** 的同一个输入可接收实时图像、完整的图片数据或文件模块传来的路径。接上文件模块时自动加载图片。换线会替换原来源，卡片只展示画面，参数面板可查看尺寸。

图像处理模块可使用 `DataType::Image` 作为端口类型，以 `QImage` 接收和发布 `Packet`。处理模块可在输入断开或清空时用 `io.clearOutput` 清空下游查看器。

**示波器**支持 1–8 个通道。单路采集时，把串口的接收端连到示波器的 CH1。设备每次发送一组多路样本时，选择 **单线多通道帧**，并将接收端连到 **多通道帧** 端口。若通道由不同来源提供，则选 **逐通道接线**，分别连接对应端口。缩减通道、或将逐通道切为单线时，系统会移除消失端口上的连线。

- **文本样本**以 LF 或 CRLF 结束一行，小数点使用 `.`。逐通道时每行一个数值。单线多通道时每行依次发送各路的值，例如两路可以发送 `1.25,-0.8\r\n`。数值可用逗号、分号或空白分隔。
- **二进制样本**可选 UInt8、Int16 LE、UInt16 LE 或 Float32 LE。单线多通道模式按 CH1 到 CHn 交错接收，字节流从完整帧的开头开始。
- **显示与触发**可设置采样率、时基、垂直刻度、垂直偏移，以及触发模式、通道、边沿和电平，并支持暂停与重新触发。采样率应与设备的每通道采样率一致。每通道缓存最多 16,384 个样本，波形下方显示有效时基。

**格式化文本**支持多行模板。双击画布卡片打开编辑器，点击 **应用** 或按 `Ctrl+Enter`（macOS 为 `⌘Return`）更新端口。切换模块会保留草稿。保存工程只写入已应用的模板，关闭或替换工程时如有草稿，默认返回编辑。

- `温度 {temperature} °C` 创建一个 `temperature` 输入端口，可接数值、UTF-8 字节流或颜色。未接收到数据时显示原占位符。
- `{value=42}` 在卡片上显示 `42`，并创建名为 `value` 的常量输出端口，发送 UTF-8 文本 `42`。可用 **插入常量** 快速填入示例，也可在同一模板中定义多个常量。模板内的同名 `{value}` 引用该常量，重复定义时取最后一个值。
- 新接线时会向接收端发送当前值，常量更新时自动输出。点击 **重新输出** 可再次发送当前常量。修改常量值会保留原端口和连线，删除或改名会移除对应连线。用 `{{` 和 `}}` 显示字面大括号。

**文本显示** 的同一个输入可接收实时 UTF-8 文本或文件模块传来的路径。换线会替换原来源。卡片按内容调整高度，保留换行并自动折行。内容超出时可在卡片内滚动，按住 `Ctrl` 滚轮可缩放画布。双击打开可复制的文本。纯文本文件支持 UTF-8 和带 BOM 的 Unicode 编码，预览最多读取前 256 KiB。

**波形记录器**使用与示波器相同的输入格式和通道配置，将收到的所有有效样本追加到磁盘暂存。实时样本按参数面板中的采样率生成时间轴，从 CSV 载入的样本保留原时间戳。

- 将文件模块的 **读出** 接到记录器输入，就会载入 `time_s,channel,value` 格式的 CSV。实时采样和 CSV 共用输入，新接入的来源会替换与它冲突的连线。载入成功后替换当前记录，载入失败保留当前记录。
- 侧栏的 **保存 CSV** 使用相连文件模块的路径，也可使用已有的关联文件。首次保存时会提示选择路径。**更多文件操作** 菜单内提供 **另存为 CSV…** 和 **导出视图为 PNG…**。旧工程中保存的关联 CSV 也可以继续恢复。

旧工程的独立文件输入会自动迁移到共用输入。若同一模块原来同时接了文件和实时数据，迁移后保留文件来源。

| 鼠标在记录器上的位置 | 操作 |
| --- | --- |
| 时间轴、纵轴 | 滚轮缩放所在轴，`Shift` + 滚轮或左键拖动平移所在轴 |
| 波形绘图区 | 悬停在附近波形上显示十字线、通道、时间和值 |
| 轴区之外 | 滚轮缩放画布 |

记录器默认打开 **跟随最新**，用 1 秒时间窗随新采样滚动。在时间轴上缩放可调整窗口跨度，平移时间轴或点击 **显示全部** 会暂停跟随，便于查看历史。重新打开 **跟随最新** 即可按所选跨度回到最新采样。

两个轴均可缩小到显示全部数据。分离显示时，各通道继续共享两轴范围。**保存 CSV** 保存当前全部样本，按通道列出 `time_s,channel,value`。**导出视图为 PNG…** 保存当前时间和纵轴范围的 300 DPI PNG。

在记录器参数面板选择 **视口输出**。选 **合并多通道** 时，**视口波形** 端口一次传输全部通道。选 **逐通道输出** 时，每个 CH 端口只传对应通道。**合并与逐通道** 同时提供两种接线。数据包含当前时间窗内的原始采样和两轴范围。

**频谱分析仪**的 **输入布局** 可选 **合并多通道** 或 **逐通道接线**。合并模式接到 **波形** 输入，逐通道模式可配置 1–8 个独立输入，并允许从不同记录器接线。**显示通道** 设为 0 时叠加所有可用频谱，设为通道号时只显示指定通道。图例显示各通道的峰值频率。

分析参数包括 FFT 点数、窗函数、线性或 dB 幅值、去除直流和频率上限。频率上限设为 0 时，每路分析到自身采样率的一半。各路使用时间窗内最新的等间隔采样。固定 FFT 点数时，样本不足会补零，超过点数时取最新样本。dB 幅值的参考值为 1。

**滤波器**有两种处理对象。**视口波形** 模式接在波形记录器和频谱分析仪之间，也可串联多个滤波器。波形记录器的 **视口输出** 默认开启，新加的记录器直接带一个 **视口波形** 端口；已有工程若把视口输出设为关闭，需要先打开才能接滤波器。**流式采样** 模式接在串口或采集卡与波形记录器之间：按 **样本格式** 解码每一路字节，逐样本做因果 FIR，输出固定为 Float32 LE，下游记录器或示波器把样本格式设为 Float32 LE 即可。因果滤波的延迟是（抽头数 − 1）÷ 2 个采样，启动时有同样长度的过渡。两种模式都支持合并多通道和 1–8 路逐通道接线，以及低通、高通、带通、带阻和旁路。截止频率以 Hz 设置，各路按实际采样率独立计算，截止频率需低于该路采样率的一半。FIR 使用 Hamming 窗，抽头数越多，频带边缘通常越陡，延迟也越大。视口模式输出保留时间戳；流式模式只处理采样值。**陷波 (IIR)** 是另一个滤波类型：二阶双二阶结构，只设中心频率和品质因数 Q，同样频率下 Q 越大陷波越窄，延迟只有几个采样，适合实时去工频；代价是相位非线性，且 Q 高时过渡很窄、对电网频率漂移更敏感。FIR 带阻在 1 kSPS 下要 255 抽头以上才能做出 10 Hz 宽的阻带，IIR 陷波几个采样就能达到同样的抑制。

## 本机 Web API

从模块库添加一个 **Web API** 模块。在 **配置接口** 中填写路径名称、方向、数据格式和用途。HTTP 输入会生成画布输出端口，HTTP 输出会生成画布输入端口。每个工程可放置一个 Web API 模块，并在其中配置多条接口。重命名接口会保留原来的连线。

点击 **启动本地服务**，从参数面板复制目录地址和 Bearer 令牌。服务监听 `127.0.0.1`，默认端口为 8765，可设为自动分配。每次启动生成新的令牌，工程保存接口、连线及端口设置。

下面的例子假设已配置名为 `camera` 的 JPEG 输出和名为 `message` 的 UTF-8 文本输入。Windows PowerShell 中使用 `curl.exe`。

```sh
curl -H "Authorization: Bearer TOKEN" http://127.0.0.1:8765/api/v1/list
curl -H "Authorization: Bearer TOKEN" http://127.0.0.1:8765/api/v1/out/camera -o frame.jpg
curl -H "Authorization: Bearer TOKEN" -H "Content-Type: text/plain" --data-binary "hello" http://127.0.0.1:8765/api/v1/in/message
```

- **输入** 使用 `POST /api/v1/in/<路径>` 并按目录给出的媒体类型提交正文。数值、颜色和控制命令分别使用 JSON 数字、`"#RRGGBB"` 和 `"start"` 等 JSON 字符串。成功返回 `202`，表示请求已进入数据流投递队列。
- **输出** 使用 `GET /api/v1/out/<路径>` 读取最近一次收到的数据。响应的 `X-FantasyHost-Updated-At` 标出快照更新时间。尚未收到数据或断开接线后返回 `409`。串口等连续字节输出在这里表现为最近一个数据块。
- 图像支持 JPEG 和 PNG。波形使用 `{"channels":[{"samples":[[0,1.2],[0.001,1.8]]}]}`，每个样本是 `[时间秒, 值]`。波形输出可用 `?max_points=1024` 限制每通道返回的最新样本数。

## 构建

需要 CMake 3.21 或更高版本、C++17 编译器和与编译器匹配的 Qt 6.5 或更高版本。安装 Qt Widgets、Qt Serial Port 和 Qt Concurrent。以下命令使用 Ninja。Windows 上用 MinGW 时，将 Qt 配套的 MinGW `bin` 目录加入当前构建终端的 `PATH`。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="<Qt 套件目录>"
cmake --build build --config Release
cmake --install build --config Release --prefix "<项目绝对路径>/out"
```

Windows 安装输出的入口为 `out/bin/FantasyHost.exe`，带 Qt 运行依赖。MSVC 独立构建使用 Qt 6.8 及以上版本时，优先随程序分发运行库 DLL。发布请使用空的安装目录，避免混入旧版依赖。macOS 安装输出为 `out/FantasyHost.app`。Linux 端由发行版或打包工具提供对应的 Qt 运行依赖。

启用 `-DBUILD_TESTING=ON` 需要 Qt Test，`ctest` 会运行核心逻辑、画布和窗口三组测试。

安装 Qt OpenGL Widgets 后可构建 OpenGL 画布选项。用 `-DFANTASYHOST_OPENGL=OFF` 可构建只含软件绘制的版本。

### Windows 构建与验证

使用 MSVC 时，在 **x64 Native Tools Command Prompt for VS 2022** 中运行 `powershell`，再切到项目根目录。将下方路径替换为本机 Qt 套件目录。使用 MinGW 时选择对应的 Qt 套件，并将配套编译器的 `bin` 目录加入 `PATH`。切换编译器时请使用不同的构建目录。

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="C:/Qt/6.8.3/msvc2022_64" -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/out"
```

CMake 3.22 及以上会为回归测试单独设置 Qt 和 MinGW 运行库的搜索路径。使用 CMake 3.21 时，运行 `ctest` 前还需将 Qt 套件的 `bin` 目录加入当前终端的 `PATH`。

### macOS 构建与验证

安装 Xcode 或 Command Line Tools、CMake、Ninja 和 Qt 的 macOS 套件（含 Qt Serial Port）。以 Qt 6.8.3 为例，将路径替换为本机的套件目录。

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$HOME/Qt/6.8.3/macos" -DBUILD_TESTING=ON
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/out"
codesign --verify --deep --strict --verbose=1 out/FantasyHost.app
open out/FantasyHost.app
```

独立构建默认采用 Qt 套件声明的最低 macOS 版本。可通过 `CMAKE_OSX_DEPLOYMENT_TARGET` 显式指定目标版本。安装时用 `macdeployqt` 打包 Qt 运行依赖并进行本地临时签名（ad hoc），不包含 Developer ID 签名或公证。

跨平台打开工程时，检查串口名称和文件模块的绑定路径。Windows 上保存的 `COM` 端口和盘符路径需要按本机环境重新指定。

### Windows 发布签名

Windows 会根据下载文件及发布者的信誉决定是否显示 SmartScreen 提示。Windows 版默认构建为未签名，适合在本机开发和调试。对外发布时，可以使用受 Windows 信任的 Authenticode 代码签名证书为每次发布签名。新版本即使签名成功，仍可能在积累信誉前显示提示。[Microsoft 的 SmartScreen 发布指南](https://learn.microsoft.com/windows/apps/package-and-deploy/smartscreen-reputation)

将发布证书放在当前用户的个人证书存储中，并将 Windows SDK 的 `signtool.exe` 所在目录加入 `PATH`。在上述 CMake 配置命令末尾加上 `-DFANTASYHOST_SIGNING_CERT_SHA1=<证书指纹>`，再执行构建。每次链接 `FantasyHost.exe` 后都会自动添加 SHA-256 签名和 RFC 3161 时间戳并验证签名，签名失败会中止构建，随后安装步骤复制出的可执行文件同样已签名。也可以通过 `FANTASYHOST_SIGNTOOL` 指定工具的完整路径，通过 `FANTASYHOST_SIGNING_TIMESTAMP_URL` 设置证书服务商的时间戳服务器。

## 在外层应用中扩展模块

把 FantasyHost 保留为独立的源码检出目录。外层 CMake 工程引入该目录，并把自己的启动入口和模块编译到外层应用。

```cmake
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets)
add_subdirectory(FantasyHost)
qt_add_executable(MyToolbox WIN32 MACOSX_BUNDLE main.cpp mymodule.cpp)
target_link_libraries(MyToolbox PRIVATE FantasyHost::Host)
```

直接构建 FantasyHost 时仍会生成独立应用。通过 `add_subdirectory` 引入时默认只构建底座库，可用 `FANTASYHOST_BUILD_APP=ON` 同时构建独立应用。外层应用可用自己的 Qt 部署配置打包。

模块实现继承 `Module` 并提供 `ModuleDefinition`，在定义中填入端口、参数和返回模块实例的工厂。模块 ID 会写入工程文件，建议使用 `mytoolbox.module` 形式的稳定标识。外层启动入口在首次访问模块库之前注册所有模块，再创建窗口。

```cpp
#include "modules.h"
#include "window.h"
#include "mymodule.h" // Declares myModuleDefinition().

#include <QApplication>
#include <QDebug>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setOrganizationName("MyToolbox");
    app.setApplicationName("MyToolbox");

    QString error;
    if (!registerModule(myModuleDefinition(), error)) {
        qCritical().noquote() << error;
        return 1;
    }
    MainWindow window;
    if (app.arguments().size() == 2)
        window.openProject(app.arguments().at(1));
    window.show();
    return app.exec();
}
```

注册后，模块会出现在模块库和画布的添加菜单，与内置模块共用参数编辑、端口类型校验、数据传递和工程保存。读取文件路径用 `FileRead` 输入和 `receive`，写入目标用 `FileWrite` 输出和 `setFileDestination`。开启 `manualOpen` 时，模块通过参数面板启动和停止，可用 `closedStatus` 配置停止提示。

端口随参数变化时，用 `dynamicInputs` 或 `dynamicOutputs` 声明端口，并将对应参数标记为 `affectsPorts`。新接线时需要重放的值可由模块通过 `currentOutput` 提供。

注册限于启动阶段，重复的模块 ID 会被拒绝。首次枚举或查询模块后，模块定义固定，供画布卡片持续引用。缺少所需模块时，打开工程会报告对应的模块 ID。更新底座后重新构建外层应用即可使用新的底座版本。

### 为外层应用生成图标

[主图标](icons/FantasyHost.svg) 把字母 F 和接线端口组合在一起。外层应用可以保留这个轮廓，单独选择底色和右下角的符号。常规构建直接使用仓库中的 PNG、ICO 和 ICNS 文件。只有重新生成图标时才需要 Node.js 18 或更高版本和 npm。

在外层项目根目录运行以下命令，假设底座位于 `FantasyHost` 子目录。

```sh
npm install --prefix FantasyHost/icons --no-save --ignore-scripts @resvg/resvg-js@2.6.2
node FantasyHost/icons/generate.cjs icons/MyToolbox violet wave
```

第一个参数是输出路径（不带扩展名），同名的 `.png`、`.ico` 和 `.icns` 会被覆盖。配色可选 `blue`、`ocean`、`violet`、`ember`，符号可选 `star`、`fish`、`wave`。省略配色和符号时使用主图标的蓝色和星芒。将生成的三个文件保存在外层仓库中。

在外层应用的 `qt_add_executable` 后加入以下调用。它将 PNG 编入 Qt 资源，并将 ICO 嵌入 Windows 程序或将 ICNS 放入 macOS 应用包。

```cmake
fantasyhost_set_icon(MyToolbox icons/MyToolbox)
```

在 `main.cpp` 引入 `#include <QIcon>`，创建 `QApplication app` 后、创建 `MainWindow` 前设置图标。资源路径使用输出文件的文件名。

```cpp
app.setWindowIcon(QIcon(QStringLiteral(":/icons/MyToolbox.png")));
```

要在 FantasyHost 仓库根目录更新主图标，先执行 `npm install --prefix icons --no-save --ignore-scripts @resvg/resvg-js@2.6.2`，再执行 `node icons/generate.cjs icons/FantasyHost`。

### 从零搭建外层应用（Windows x64）

下面沿用 FantasyBigFish 的搭建方式，以 `MyToolbox` 为例。把示例中的应用名换成自己的项目名即可。准备 Git、CMake 3.21 或更高版本、Ninja，以及安装了 **使用 C++ 的桌面开发** 工作负载的 Visual Studio 2022 或 Build Tools。Qt 安装示例使用 `uv` 提供的 `uvx`。

#### 1. 拉取 FantasyHost 子模块

在外层应用的 Git 仓库根目录执行以下命令。新目录先用 `git init` 创建仓库。

```powershell
git submodule add https://github.com/Fantastair/FantasyHost.git FantasyHost
```

提交外层项目时一并提交 `.gitmodules` 和 `FantasyHost` 子模块引用，以固定底座版本。其他开发者克隆外层仓库时可使用 `git clone --recurse-submodules`，也可以在克隆后执行以下命令。

```powershell
git submodule update --init --recursive
```

#### 2. 安装独立的 Qt

外层应用需要和编译器匹配的 Qt 6.5 或更高版本，包含 Widgets、Serial Port 和 Concurrent。以下命令将 Qt 6.8.3 MSVC x64 安装到当前用户的 `%LOCALAPPDATA%\MyToolbox\Qt`。

```powershell
$qtRoot = Join-Path $env:LOCALAPPDATA 'MyToolbox\Qt'
New-Item -ItemType Directory -Force -Path $qtRoot | Out-Null
Push-Location $qtRoot
try {
    uvx --python 3.12 --from 'aqtinstall==3.3.0' aqt install-qt windows desktop 6.8.3 win64_msvc2022_64 --outputdir $qtRoot -m qtserialport
} finally {
    Pop-Location
}
```

#### 3. 创建外层应用

在仓库根目录创建 `main.cpp`，用外层应用自己的名称初始化设置和主窗口。需要添加模块时，按上一节的方式在创建窗口前注册。

```cpp
#include "window.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("MyToolbox"));
    app.setApplicationName(QStringLiteral("MyToolbox"));

    MainWindow window;
    if (app.arguments().size() == 2)
        window.openProject(app.arguments().at(1));
    window.show();
    return app.exec();
}
```

在同一目录创建 `CMakeLists.txt`，链接底座，并为外层应用配置安装规则。Windows 下可执行文件与 MSVC 运行库放在发布目录根部，Qt 部署脚本会复制 Qt DLL 和插件。

```cmake
cmake_minimum_required(VERSION 3.21)
project(MyToolbox LANGUAGES CXX)

if(WIN32)
    set(CMAKE_INSTALL_BINDIR ".")
endif()
include(GNUInstallDirs)

find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets)
add_subdirectory(FantasyHost)

qt_add_executable(MyToolbox WIN32 MACOSX_BUNDLE main.cpp)
target_link_libraries(MyToolbox PRIVATE FantasyHost::Host)

install(TARGETS MyToolbox
    BUNDLE DESTINATION .
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
)

if(MSVC)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION "${CMAKE_INSTALL_BINDIR}")
    include(InstallRequiredSystemLibraries)
    set(qt_compiler_runtime_option NO_COMPILER_RUNTIME)
endif()

qt_generate_deploy_app_script(
    TARGET MyToolbox
    OUTPUT_SCRIPT deploy_script
    NO_TRANSLATIONS
    NO_UNSUPPORTED_PLATFORM_ERROR
    ${qt_compiler_runtime_option}
)
install(SCRIPT "${deploy_script}")
```

#### 4. 配置 CMake 预设

在外层仓库根目录创建 `CMakeUserPresets.json`。Qt 装在其他位置时，把 `CMAKE_PREFIX_PATH` 改为包含 `lib/cmake/Qt6` 的 Qt 套件目录。

```json
{
  "version": 3,
  "configurePresets": [
    {
      "name": "windows-msvc",
      "generator": "Ninja",
      "binaryDir": "${sourceDir}/build",
      "cacheVariables": {
        "CMAKE_BUILD_TYPE": "Release",
        "CMAKE_INSTALL_PREFIX": "${sourceDir}/out",
        "CMAKE_PREFIX_PATH": "$env{LOCALAPPDATA}/MyToolbox/Qt/6.8.3/msvc2022_64"
      }
    }
  ],
  "buildPresets": [
    {
      "name": "windows-msvc",
      "configurePreset": "windows-msvc"
    }
  ]
}
```

将本机预设和生成目录加入外层项目的 `.gitignore`。

```gitignore
/CMakeUserPresets.json
/build/
/out/
```

#### 5. 编译和生成 `out` 发布目录

从开始菜单打开 **x64 Native Tools Command Prompt for VS 2022**，运行 `powershell` 进入带有 MSVC x64 环境的 PowerShell，再切到外层仓库根目录。

```powershell
cmake --preset windows-msvc
cmake --build --preset windows-msvc
cmake --install build --config Release
```

构建产物位于 `build`，发布文件位于 `out`。双击 `out/MyToolbox.exe` 启动应用。发布新版本时使用空的 `out`，分发时保留整个目录。

## 源码结构

- `graph` 管理节点、端口连接约束和工程格式。
- `modules` 定义端口、参数和模块接口，并提供内置模块和外部模块共用的注册表。
- `filemodule` 定义路径绑定。读取模块通过 `DataType::FileRead` 输入接收 `FileReference`，写入模块通过 `DataType::FileWrite` 输出和 `setFileDestination` 接收目标路径及绑定解除通知。
- `runner` 管理模块的独立状态、参数同步和数据传递。
- `scope` 管理各通道的采样缓存、显示时间窗和触发。
- `waveform` 管理波形历史、视口快照和导出，`spectrum` 对视口样本执行 FFT。
- `canvas` 和 `window` 分别实现画布交互与桌面窗口。
- `theme` 维护窗口和画布共用的深浅配色。
