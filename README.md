# FrameViewer

用于动画、镜头和版本对比的桌面逐帧播放器。支持 macOS 和 Windows。首次构建见 [Windows x64 构建](#windows-x64-构建) 和 [macOS 构建](#macos-构建)。

## 下载

Windows x64 播放器已更新到 0.13.0，支持自动更新和画布内文字编辑。Mac、交换服务器、Python 客户端和发布技能仍提供 0.12.0。

| 我想做什么 | 下载 |
| --- | --- |
| 在 Mac 上审片 | [macOS · Apple Silicon](https://github.com/MeowYue/FrameViewer/releases/download/v0.12.0/FrameViewer-macos-arm64.zip) |
| 在 Windows 上审片 | [Windows x64 播放器](https://github.com/MeowYue/FrameViewer/releases/download/v0.13.0/FrameViewer-windows-x64.zip) |
| 在内网部署交换服务器 | [Windows x64 服务端，内含 Python 运行时](https://github.com/MeowYue/FrameViewer/releases/download/v0.12.0/FrameViewer-exchange-windows-x64.zip) |
| 在没有播放器的制作机上打包、投递 | [Python 小客户端](https://github.com/MeowYue/FrameViewer/releases/download/v0.12.0/FrameViewer-review-client-python.zip) |
| 让 Codex 查询审阅机并发送成片 | [独立发布技能 ZIP](https://github.com/MeowYue/FrameViewer/releases/download/v0.12.0/frameviewer-publish-review.zip) · [技能源码目录](skills/frameviewer-publish-review/) |

完整解压后，Mac 打开 `FrameViewer.app`，Windows 运行 `FrameViewer.exe`。把视频和参考图一起拖入画布，选择「并排」即可逐帧对比。[Windows 0.13.0 发行说明与校验值](https://github.com/MeowYue/FrameViewer/releases/tag/v0.13.0) · [其他下载的校验值](https://github.com/MeowYue/FrameViewer/releases/tag/v0.12.0) · [连接服务器与发布审阅](#交换服务器与离线审阅)

## 桌面播放器自动更新

Windows 0.12.0 和更早版本需要手动下载一次 0.13.0，完整解压到可写的独立文件夹，再运行其中的 `FrameViewer.exe`。请保留旁边的更新助手和清单。新版默认在启动约 8 秒后检查 [GitHub 最新正式版](https://github.com/MeowYue/FrameViewer/releases/latest)，运行期间每 6 小时再检查一次。「帮助 → 检查更新…」可随时查看进度或重试。「帮助 → 自动检查并下载更新」可关闭后台联网检查。

1. 检测到更高版本时，播放器自动下载对应平台的 ZIP。下载期间可以继续审阅。点击标签栏右侧的更新按钮查看进度、发行说明或取消下载。
2. 选择「更新并重启」后，播放器在安装目录旁解压并试启动新版。每个未保存的标签都会询问是否保存，取消可中止重启。正在收件或导出审阅包时会暂缓更新。
3. 播放器退出后，独立助手原位替换并重新启动。macOS 交换应用包内容，Windows 只替换清单中的程序文件。新版启动后立即退出时，助手会尝试恢复旧版。重启前请保存工程，重启后手动重新打开。

只更新 Mac Apple Silicon 和 Windows x64 播放器。安装目录和上一级目录需要可写，请保留更新助手和 Windows 包内的 `FrameViewer-files.txt`、`FrameViewer-version.txt`。下载走 HTTPS，核对 GitHub 返回的文件大小和 SHA-256，再检查 ZIP 路径、平台和版本。macOS 还会验证应用包的临时签名。当前信任来源为本仓库的 GitHub Release，暂无独立的发布者签名。

## 画布快捷键

画布内文字编辑从 0.13.0 开始支持。

| 想做什么 | 操作 |
| --- | --- |
| 逐帧看动作 | `A` 进入逐帧工具，左右拖动每 8 个逻辑像素步进一帧 |
| 只看一项素材 | 在右侧素材列表选中它，点「独显」。再点一次恢复原有对比布局 |
| 将选中素材撑满可用画布 | 按 `F` 居中并等比适屏。焦点在素材列表或画布都有效。用画笔时可在列表选素材，画布仍保持画笔模式 |
| 浏览画布 | 按住 `Ctrl` 或空格，用左键拖动平移。按住 `Z`，左键左右拖动，围绕起拖位置缩放。双击画布恢复适应并居中 |
| 移动、旋转或缩放素材 | 用 `V` 切到变换工具，`W` 移动、`E` 旋转、`R` 等比缩放。也可在 Inspector 输入数值 |
| 改变旋转或缩放中心 | 在变换工具下按 `D`，拖动枢轴中心或旋转环，再按 `D` 确定。编辑枢轴时画面保持原位。自定义枢轴随工程保存，请用 0.10.0 或更新的桌面端打开 |
| 移动或旋转批注 | `V` 后点击笔迹或文字，按住 `Shift` 增减选中项。`W` 拖动，`E` 绕选区中心旋转，`Esc` 取消选择 |
| 调整时间线范围 | 触控板双指滑动只平移时间线，捏合缩放。斜滑只取左右位移，竖滑和惯性滚动不会触发逐帧。鼠标按住 `Alt`（Mac 上为 `Option`），中键拖动平移，右键左右拖动缩放 |
| 画、擦、撤销本帧批注 | 按 `B` 进入画笔，在 Inspector 顶部点击画线、马克笔、文字、橡皮擦或框选。橡皮擦点击整笔擦除，`⌘Z` / `Ctrl+Z` 撤销本帧上一步编辑 |
| 在画面上写字或改字 | 在画笔下选「文字」，点空白处输入，点已有文字块修改。`Enter` 换行，点击外部或按 `⌘Enter` / `Ctrl+Enter` 确认，`Esc` 取消 |
| 框选多条批注 | 在画笔下点「框选」，拖框碰到本帧笔迹或文字的任一像素即可选中整项。`Shift` 拖框加选，`Shift` 单击增减单项。`W` 移动，`E` 旋转，`Esc` 取消选择 |
| 播放或全屏 | 轻按空格播放或暂停，`F11` 切换窗口全屏 |

独显、适屏和浏览画布只影响当前标签的监看视图，保存的素材排布保持原样。使用变换工具调整素材则会写入工程。

## 审阅操作

- **时间线 Focus**　右下角两个输入框控制当前标签的起止帧，包含首尾。可直接输入或按住上下拖动，也可按住 Shift 用左键在时间线上拖选，再右键选择「设为 Focus 范围」。点左下角「工程帧」可将输入框切换为工程时间。播放、循环、逐帧、Home 和 End 都遵循 Focus。启用「公共区间」后，播放只取两者交集。暂停时平移或缩放都不会改变当前帧。播放中平移时间线会保留当前播放和循环范围，暂停后再播放才使用平移后的 Focus。点「全长」或双击时间线可恢复。Focus 只在当前标签中生效，既不裁切原片，也不写入工程。MCP 的 `get_state` 可读取 `focus_range`，显式定位和截图仍可访问整个工程。
- **批注变换**　每次落笔和每条文字分别选取。按 Shift 可以混选笔迹和文字，拖动选中的一项即可一起变换。按下 E 后拖动旋转环，所选内容会绕共同中心转动。一次拖动可以用 ⌘Z / Ctrl+Z 一起撤销。切帧自动清空选择，前后帧残影不能选。笔迹和文字会随工程、审阅包保存，文字仍是可读取的原文。

- **导入与对比**　把视频或图片从 Finder 或资源管理器拖到视口，松手即追加到当前工程。可一次拖入多段。在单画面模式拖入一段会直接切到新素材。并排模式按右侧素材列表的顺序从左到右、逐行排列。两路默认左右并排，四路为 2 × 2，末行不足时居中。单画面显示主素材。擦除与叠化可任选两路，拖动擦除线中央的手柄或调节混合比例。监看倍率支持适应、50%、100%、200%。100% 时每个源像素占用一个屏幕物理像素，使用中键或 Option / Alt 加左键拖动可同步平移。
- **静态参考图**　可导入 PNG、JPEG、BMP、TIFF、WebP 和 TGA 等图片。图片从工程首帧保持到末帧，保留透明通道，逐帧移动时复用同一张缓存。仅有静态图片的新工程显示一帧。加入视频后，图片随工程时间线延展，公共播放区间由视频决定。图片原件也可随审阅包发送。
- **视口逐帧（A）**　默认使用逐帧工具。在画面上按住左键左右拖动，每走 8 个逻辑像素移动一个工程帧。向右前进，向左后退，灵敏度与片长、窗口大小和显示缩放无关。下方时间线仍可按全段比例大范围定位。左右方向键前后一步，Shift 加方向键移动十帧。J / K / L 分别倒放、暂停、正放。时间线支持鼠标滚轮逐帧、⌘ / Ctrl 加滚轮缩放，双击恢复全长。
- **Grease Pencil（B）**　画线、马克笔、文字、橡皮擦和框选固定在 Inspector 顶部，参数区可以独立滚动。左键拖动画线，单击画点。橡皮擦点击整笔或整条文字即可擦除。用视口工具栏的撤销按钮或 ⌘Z / Ctrl+Z，逐次撤销本帧的添加、擦除和变换。「批注」轨上的紫色标记可以直接点选跳帧。Ghosting 可分别设置前后帧数量和淡化方式，残影只供参考。批注覆盖整个对比画布，并随画布一同平移。
- **马克笔**　按 B 进入画笔，在 Inspector 顶部选择「马克笔」。颜色可选，粗细默认 24 px，可在 0.25–256 px 之间调整，和画线分别记忆。所有马克笔笔迹合并后只叠加一次，不透明度固定为 40%。反复涂抹、不同颜色重叠或显示残影时，仍会保留至少 60% 的底图。重叠处以后画的颜色为主，普通笔迹和文字显示在马克笔上方。请用 0.12.0 或更新版本查看和保存马克笔批注。旧版会将马克笔当作普通半透明笔迹，重叠时颜色可能加深。
- **文字批注**　编辑时，点击本帧文字的整个外框范围都能选中，包括字间和短行末尾的空白。重叠时先编辑最上面的文字，可用变换工具移开它。改字保留原位置、字号、颜色、旋转和绘制顺序。切帧、切标签或保存时会确认输入。清空内容会保留原文，删除整条请用橡皮擦。确认后可一次撤销这次修改，工程和 MCP 仍保存可读原文。
- **框选批注**　任意方向拖框，松开时按实际笔迹和字形选中本帧的所有命中项，包括线条边缘和圆头。透明处、字间空白和其他帧的残影不会被框选。普通拖框替换选区，按住 Shift 拖框可继续加选。点「变换选区」或按 V 会带着选区切换到变换工具，也可直接按 W 或 E。每次整组变换只需撤销一次。框选时点空白处、按 Esc 或切帧即可清空选择。选框不会写入工程或 MCP 截图。要保留文字的旋转角度，请用 0.11.0 或更新版本打开并保存。
- **工程帧率与录屏**　点击左下角「工程帧」可切换到工程时间，输入帧号或时、分、秒和毫秒都能跳转。第 0 帧对应 00:00:00.000，之前的帧显示负时间。每步经过的工程时间是 1 秒除以工程帧率。倍速改变播放头移动的速度，同一工程帧的时间读数始终相同。新工程默认采用第一条视频的帧率，播放栏也可选其他素材的帧率，或输入小数（如 58.73）和分数（如 30000/1001）。每步按同一工程时刻和每路素材的显示时间戳取帧。以 60 fps 工程审阅 24 fps 动画和可变帧率录屏时，动画的一张画面可能保持两到三步，录屏则在其下一张画面的时间戳到达时更新。
- **审阅倍速**　点击工程帧号旁的「1×」即可在播放中调整全局速度。在时间线底部的倍速轨拖选，或按住 Shift 在时间线上拖选，再右键选「倍速」。色条覆盖原来的工程帧，右键色条可以改速或移除。每帧最多属于一个局部区间，实际速度是全局与局部的乘积。例如全局 2×、局部 0.25× 时，该段以 0.5× 播放。逐帧和批注沿用原工程帧号。保存带倍速的工程或审阅包时会使用 v4 工程格式，收件方需使用支持倍速的播放器。
- **Offset 与首帧保持**　「距起点 Offset」以工程帧为单位。例如时间线从 −10 开始，Offset 设为 6，素材从工程帧 −4 起播放。此前显示裁剪后的入点帧并静音。切换到「起始工程帧」可直接输入绝对帧号。公共播放区间取各素材实际播放段的交集。
- **对齐**　要对齐某个动作，先把播放头停在参考动作上，选中另一路素材，输入对应的源帧号，点击「对齐到播放头」。混合帧率对齐保留不足一个工程帧的时间差。`[` / `]` 可将选中素材向前或向后移动一个工程帧。
- **素材检查器**　监看工具栏最右侧的侧栏按钮可收起或展开 Inspector。在「画面变换」里输入 X/Y 位置（按视口宽、高的百分比）、旋转角度和缩放百分比。按住数值上下拖动可连续增减，每 6 个逻辑像素调整一个步长。入点、出点、Offset、裁剪和播放头帧号都支持。
- **裁剪**　I / O 将当前素材帧设为入点或出点，也可直接输入帧号。入点和出点都包含在内。展开「画面裁剪」可以分别裁去四边的像素。切换播放头旁的「全段」至「公共区间」，可只播放当前对比画面都有内容的部分。
- **工程标签**　Mac 和 Windows 每个桌面用户共用一个窗口。再次启动会回到原窗口，从系统打开其他工程会交给原窗口的标签页。点击最后一个标签右边的「＋」或按 ⌘T / Ctrl+T 新建工程。双击标签名即可改名，回车确认，Esc 取消。首次保存或另存时默认用标签名。已保存的工程改名后，下一次保存会让你确认新文件名，旧工程文件会保留。打开另一个工程会新增标签，打开已在审阅的工程会切到对应标签。标签可拖动排序，标签多时可滚轮横向浏览。切换标签会暂停离开的工程，保留它的播放头、排布和笔迹。⌘W / Ctrl+W 关闭当前标签，有修改时会询问是否保存。
- **工程与声音**　一个 `.frameview` 文件记录素材相对路径、时间与画面裁剪、各素材的位置、角度与缩放、同步偏移、对比模式、循环范围选项、工程帧率和播放头位置。旧工程会按原来的布局打开。移动工程时保持素材的相对位置，缺失素材可在右侧重新定位。正放使用主素材的音轨，逐帧与倒放时静音。
- **远端审阅**　在「文件」中将工程另存为带原始素材的审阅包（`.frameviewpkg`）。通过 MCP 发来的包自动接收，右上角「审阅列表」在传输中显示百分比，校验成功后亮起未读红点。后台收到审阅时，Windows 在任务栏提示，Mac 在 Dock 提示。点击列表中的工程打开，已读状态按条目保存。[审阅包格式](docs/review-package.md)
- **渐进加载**　打开长片后，首帧就绪即可开始播放。把播放头拖到其他位置，会优先解码新位置的画面，再从那里向前、向后预读。每条素材轨上的绿色细条标出该素材已经缓存在内存里的区间，缓存回收后标记也会更新。
- **缓存设置**　右下角分别显示应用内存和帧缓存用量。点击「缓存设置」可填写应用内存目标、单工程和单文件的帧缓存上限，并设置前后预读比例。默认给播放头之前约 33%、之后约 67%。一侧到达片头或片尾时，剩余额度会用到另一侧；额度充足时可以缓存整片。多个标签竞争空间时，优先回收最近最少使用的后台工程，再回收当前工程里较久未看的画面。应用根据系统报告的实际内存调整缓存，解码工作缓冲和正在显示的画面会影响实际占用。设置保存在本机。

在「关于 FrameViewer」（Mac 应用菜单，Windows 帮助菜单）可查看程序版本与架构、系统显示适配器、当前画布使用的 OpenGL 渲染器和驱动，或软件渲染的原因。视频解码使用 FFmpeg 多线程 CPU 路径。「关于」的诊断报告也列出工程帧率和所有已打开素材，可复制到剪贴板，或导出为 UTF-8 文本随反馈发送。每条素材分别列出实际封装、视频编码、分辨率、帧率、时长、码率和音轨信息。根据文件大小和时长估算的码率会标明来源。

通过「帮助 → 打开日志文件夹」可查看本机的 `FrameViewer.log`。打开工程、媒体解码、渲染和音频的警告及错误会写入日志，附带时间和来源。

笔迹、颜色、线宽与 Ghosting 设置随 `.frameview` 一起保存。带手绘数据的工程需要 FrameViewer 0.2 或更新版本。调整工程帧率时，标记按时间换算到最近的工程帧。若多帧落到同一帧，会保留所有笔迹。

## 交换服务器与离线审阅

### 连接与选择接收电脑

1. **启动交换服务器。** 在可信内网或 VPN 上选一台地址稳定的机器，解压服务端包。Windows 运行 `Start-Exchange.cmd`。从源码启动可用 `python3 exchange/server.py --data-dir ./review-store`。默认端口为 `45782`，首次启动会在数据目录生成 `exchange.token`。升级时保留这个数据目录。
2. **在每台审阅机登记。** 打开「关于 FrameViewer → 审阅交换服务器」，填服务器 IP 和共享 Token，勾选接收并应用。接收名称默认取电脑名，可以改成「家里工作站」或「公司剪辑机」等。要启用设备发现，交换服务器和接收端都需使用 0.10.0 或更新版本。
3. **在制作端选目标。** 连同一台服务器，用 MCP 的 `list_receivers` 或 Python 小客户端的 `receivers` 查询。目录包含已登记的在线和离线电脑。超过 30 秒未轮询会显示离线。选定一台后以 `receiver_id` 投递，即使改名或更换 IP 也可找到它。重名时用设备 ID 区分。旧版接收端只显示 IP，仍可按 IP 投递。
4. **打开审阅。** 服务器收到工程与原片后会返回 `review_id`，接收端离线也能先投递。审阅机下次连接时会自动领取，完成校验后右上角「审阅列表」亮起红点。提交时间采用服务器时间。制作端可以随包写备注，审阅端将鼠标悬停在工程标签上就能看到。

同一服务器的登记、查询和投递共用服务器 Token。通过私密渠道交付令牌。服务器状态页在 `http://服务器IP:45782/`，登录后可查看队列、接收端和投递状态。已送达的包会继续保留。[服务端操作说明](exchange/README.md) · [Windows 部署手册](packaging/exchange-windows/DEPLOY-CODEX.md)

### 让 Codex 发布审阅

下载[发布技能 ZIP](https://github.com/MeowYue/FrameViewer/releases/download/v0.12.0/frameviewer-publish-review.zip)，将里面的 `frameviewer-publish-review` 文件夹放到制作机的 Codex 技能目录。macOS 默认是 `~/.codex/skills/`，Windows 默认是 `%USERPROFILE%\.codex\skills\`。技能随附 Python 客户端，使用系统 Python 3.9 或更高版本即可运行。[仓库中的独立技能目录](skills/frameviewer-publish-review/)可直接复制到同一技能目录安装。从源码构建技能包使用 `python3 scripts/package-publish-skill.py`。

- 「看看这台服务器上有哪些审阅电脑」会列出电脑名和在线状态。
- 「把做完的动画发给我审阅」会在多台可能的电脑之间询问目标。选定后，Codex 打包工程与原片，投递并给出回执。服务器回执表示包已收到，审阅者可能稍后才会打开。

### 从 Python 或 MCP 发布

Python 小客户端可把已有的 `.frameview` 工程连同原片打包，也可用多个视频和图片创建对比工程。以下命令在仓库根目录运行；使用独立下载包时按包内脚本位置调整。Windows 可用 `py -3` 代替 `python3`。令牌可在终端提示中输入，或通过环境变量 `FRAMEVIEWER_EXCHANGE_TOKEN` 或 `--token-file` 提供。

```sh
python3 tools/frameviewer_review.py receivers --server 192.168.1.10
python3 tools/frameviewer_review.py pack take-A.mp4 take-B.mp4 --fps 60 --note "请看起步时的重心" -o compare.frameviewpkg
python3 tools/frameviewer_review.py send compare.frameviewpkg --server 192.168.1.10 --target-id RECEIVER_UUID
```

将 `RECEIVER_UUID` 换为目录内选定电脑的 `receiver_id`。旧接收端可将 `--target-id RECEIVER_UUID` 换为 `--target 接收端IP`。Windows 服务端包也附有 `Review-Client.cmd`，可直接运行相同的 `pack`、`receivers`、`send` 子命令。

在已打开工程的制作端播放器上，可用 MCP 的 `send_review` 将当前工程快照与原片一起发送，包括尚未保存的修改。传入 `server_ip`、`target_id` 和服务器凭据，可选 `tab_id`、`note`。已配置同一台交换服务器时可以复用已存令牌。自建客户端可以通过桌面端或交换服务器 MCP 的 `get_review_kit` 获取包体规范、JSON Schema 和单文件 Python 实现，对应的 `part` 为 `format`、`schema` 和 `python`。[包体规范](docs/review-package.md) · [JSON Schema](docs/review-package.schema.json) · [Python 客户端](tools/frameviewer_review.py)

### 直接读取未保存的批注

审阅者从审阅列表打开工程并批注后，制作端 Agent 可直连这台播放器的 MCP，地址和播放器访问令牌在审阅机的「关于 → MCP 连接」里。默认地址为 `http://审阅机IP:45781/mcp`。用 `list_tabs` 找出对应标签、`list_annotations` 查找有批注的帧，随后用 `capture_viewport` 读取画面、文字原文和笔划坐标。传 `grease_pencil: "separate"` 可取干净画面与结构化批注。读取会暂停该标签的播放。这条连接在交换服务器离线时仍可使用。

## iOS 版本已暂停

保留 [iOS 源码与旧版使用说明](ios/README.md)，本阶段不再更新或发布 iOS App。

## 让 Codex 查看对比画面

FrameViewer 0.5 主程序内置 Streamable HTTP MCP。本机客户端默认连接 `http://127.0.0.1:45781/mcp`。远端客户端使用「关于 FrameViewer → MCP 连接」列出的局域网地址。从同一页面复制访问令牌，通过私密渠道交给客户端。服务随播放器启动和退出，适合可信局域网或加密 VPN。

在 Codex 的运行环境中设置环境变量 `FRAMEVIEWER_TOKEN`，值取自播放器里的「复制令牌」。然后在 Mac 终端或 Windows PowerShell 注册连接，远端客户端把 URL 换成播放器列出的可达地址。

```sh
codex mcp add frameviewer --url http://127.0.0.1:45781/mcp --bearer-token-env-var FRAMEVIEWER_TOKEN
```

`list_tabs` 返回当前标签及各标签的 `tab_id`。素材、布局、定位、批注、截图与保存操作均可指定 `tab_id`，省略时使用当前标签。工具所接收的文件路径位于播放器所在机器。跨机器交付时，发送方先将工程和原始视频保存为审阅包，在接收端调用 `submit_review`，传入 `title` 和准确的 `size_bytes`。按返回的 `upload_path` 向同一服务器 PUT 包的原始字节，设置相同的 Bearer 授权、`Content-Type: application/octet-stream` 和 `Content-Length`。接收方可以直接从审阅列表打开素材。

在能使用该 MCP 的 Codex 对话里，可以直接说「用 FrameViewer 把当前工程的 A 和 B 并排，给我看第 40 帧和第 46 帧，比较手腕的位置」。可用工具如下。

| 工具 | 在播放器里的效果 |
| --- | --- |
| `list_tabs`、`new_tab` | 列出工程标签，或创建新标签。传 `activate: false` 可在后台准备新版预览。 |
| `rename_tab` | 用 `name` 修改标签名，随工程保存。 |
| `switch_tab`、`close_tab` | 通过 `tab_id` 切到某个工程或关闭它。关闭有未保存修改的标签前须先保存，或在界面确认放弃。 |
| `get_state` | 读取工程帧率、播放头、已提交的工程帧、各素材路径、对应源帧号和 Inspector 中的 Transform 值。素材 `ready` 表示可以开始审阅，`index_complete` 表示总帧数已确认，尚待确认的 `source_frame` 为 `null`。`playback_speed` 包含全局倍速和全部局部区间，`effective_playback_rate` 是播放头所在帧的实际倍速。 |
| `open_project` | 按绝对路径打开工程，保留当前工程。传 `tab_id` 可在指定标签中打开，目标中有未保存修改时会提示先保存。 |
| `save_project` | 首次保存提供新的绝对路径。选 `.frameview` 保存工程，选 `.frameviewpkg` 一起保存原始视频。已保存的标签改名后省略 `path` 会使用同目录的新文件名。 |
| `add_media` | 按给定顺序追加本机视频或图片。 |
| `remove_media`、`reload_media` | 用 `index` 移除单项，源文件保留。若在原路径重新出片，可用 `reload_media` 清除该素材旧帧并重读，沿用排布与批注。移除后可在返回结果中核对新的素材编号。 |
| `list_annotations` | 列出有标注的工程帧、各帧笔数和文字条数。 |
| `add_text_annotation`、`add_stroke_annotation` | 给指定工程帧添加文字或笔划。输入截图的 `image_width`、`image_height`；文字用左上角 `x`、`y`、`text` 原文和 `font_size` 字号，笔划用平铺的像素坐标数组 `points` 和线宽。两者均可指定颜色。用 `marker: true` 添加马克笔。 |
| `list_receivers`、`send_review` | 查询接收电脑，再将指定工程的快照和原片按设备 ID 或 IP 投递到交换服务器。 |
| `get_review_kit` | 获取格式规范、JSON Schema 或单文件 Python 客户端。 |
| `submit_review` | 分配接收 ID 和上传路径，用于发送含原始素材的审阅包。 |
| `set_compare` | 选择单画面、并排、擦除或叠化。可指定从 0 开始的主素材和参考素材编号，以及 0 至 1 的混合比例。 |
| `set_transforms` | 按素材编号设置位置、旋转、等比缩放与枢轴，一次可调整多个素材。 |
| `seek_frame` | 暂停并定位到指定工程帧，等待可见素材就绪。 |
| `capture_viewport` | 暂停并读取当前或指定工程帧，返回一段 JSON 文本和一张视口 PNG。文本包含倍速设置及所取帧的实际倍速。画面保留素材排布、变换和裁切，默认最大宽度 1280 像素，可调至 2048。 |

例如可以说「把新版 playblast 放在后台新标签，停在第 45 帧，给我看一张带批注的图。我看完旧版再切过去」。AI 可以为每个版本保存独立工程。

可以直接对 Codex 说「把 B 调到原来大小的 80%，顺时针转 10 度，给我看第 60 帧」。`set_transforms` 使用 Inspector 的绝对值。每项用 `index` 指定素材，`x_percent` 和 `y_percent` 分别表示相对默认排布位置偏移了整个视口宽、高的百分之几，向右和向下为正。`rotation_degrees` 按所设枢轴顺时针旋转，默认枢轴位于裁切后的画面中心，`scale_percent` 为 100 时采用默认大小。`pivot_x_percent` 和 `pivot_y_percent` 以裁后画面中心为原点，两轴均以画面宽度的百分比计量。`pivot_angle_degrees` 控制操纵器的朝向。使用自定义枢轴的工程应在新版桌面端打开，旧播放器会忽略这些字段。每项至少写一个要调整的字段。调用会返回每个素材的 `transform`，可用 `get_state` 随时读回。

例如，A 和 B 使用默认的左右双画面排布时，以下 `set_transforms` 参数会一次将 A 放到右侧、B 放到左侧。把两个 `x_percent` 都设为 0 即可恢复。每个编号在同一批里最多出现一次，所有条目通过校验后才会应用。

```json
{"clips":[{"index":0,"x_percent":50},{"index":1,"x_percent":-50}]}
```

从 0.3.2 起，读取时可用 `grease_pencil` 选择笔迹的交付方式。逐帧读取时，先用 `get_state` 获取 `first_frame` 和 `last_frame`，再按工程帧号依次调用。例如 `capture_viewport({"frame": 60, "grease_pencil": "separate"})` 会返回第 60 工程帧的干净画面和笔迹文本。

| `grease_pencil` | PNG 里的笔迹 | JSON 文本里的笔迹 |
| --- | --- | --- |
| `overlay`（默认） | 显示本帧笔迹和按工程设置可见的前后帧笔迹 | 完整笔划与文字 |
| `separate` | 干净画面 | 与 `overlay` 相同的完整笔划与文字，可独立分析或重绘 |
| `omit` | 干净画面 | 只报告是否有笔迹，省去坐标数据 |

文字标注在 `layers[].texts` 中直接给出 Unicode 原文、位置、字号、颜色和绘制次序。`rotation_degrees` 是文字绕原点顺时针旋转的角度，省略时为 0。`has_text` 表示当前帧包含文字。返回的 `grease_pencil.has_strokes` 表示这一工程帧自身有笔迹，`has_ghosts` 单独表示有可见的相邻帧笔迹。完整数据的 `layers` 按绘制顺序列出来源工程帧 `frame`、图层不透明度 `opacity` 和 `strokes`。每一笔包含 `#AARRGGBB` 颜色、参考画布上的线宽，以及按 `[x0, y0, x1, y1, …]` 排列的点。单点是一枚圆点。带有 `marker: true` 的笔迹为马克笔。重绘时先在独立图层上按顺序画出所有马克笔，忽略颜色中的透明度，保留各残影层的 `opacity`。再将整层以 40% 不透明度叠加到底图，最后绘制普通笔迹和文字。无笔迹时图层数组为空。

坐标从参考画布 `reference_size` 左上角起算，向右、向下为正。使用 `reference_to_image` 可映射到本次返回 PNG 的像素位置，`px = x * scale_x + offset_x`，`py = y * scale_y + offset_y`。尚未建立笔迹参考画布时，这两个字段为 `null`。

## 性能与媒体格式

解封装、索引和解码均在本地完成。前台请求的解码器和后台索引器独立读取素材。MP4 / MOV 的常用编码优先从容器样本建立索引，其他格式按解码的展示顺序逐步补齐索引。索引未完成时，可以播放已有的部分，也可以按时间戳定位到远处。画面按实际显示时间戳选取，能确认源帧号后再显示帧号。常用的 YUV420p 和 NV12 格式以原始平面缓存在内存中，由 GPU 完成颜色转换以及缩放和合成。多路对比的各路目标帧全部就绪后一起提交。

首版面向 SDR 素材，暂未实现 HDR 色调映射或 HDR 显示输出。随附的 FFmpeg 支持 MP4、MOV、MKV、AVI、WebM 等容器，视频解码器包括 H.264、HEVC、VP8、VP9、AV1、ProRes、DNxHD / DNxHR、MPEG-4 Part 2 和 MJPEG。容器内实际使用的编码决定其可解码性。ProRes Proxy / LT 每帧独立压缩，制作长片段审阅代理时可降低冷缓存随机定位需要解码的帧数，代价是更大的文件。可以直接审阅已有的 H.264 / HEVC 文件。[FFmpeg 格式与编码列表](https://ffmpeg.org/general.html) · [Apple ProRes 白皮书](https://www.apple.com/final-cut-pro/docs/Apple_ProRes.pdf)

## 在测试素材上的表现

测试机器为 Apple M5 Max、128 GiB 内存。下表使用 Release 构建、默认 2 GiB 帧缓存和 Retina 窗口。两路测试各用一段 24 fps 和 60 fps 的 H.264 短片，四路测试另加入两段 H.264 短片。

| 审阅操作 | 两路 | 四路 |
| --- | ---: | ---: |
| 缓存命中后，跳帧到窗口提交新画面，中位数 | 4.29 ms | 5.94 ms |
| 同一组双向跳帧，P95 | 4.41 ms | 6.05 ms |
| 60 fps 工程正放，每秒提交的不同帧 | 59.70 | 59.57 |

跳帧数据来自每组 32 次前后跳转，计时截止于 Qt 窗口交换缓冲区。测试也读取渲染结果，对照各路应显示的源帧检查像素。首次打开、远距离跳到尚未解码的长 GOP 以及屏幕面板自身的延迟须分别考虑。把每路缓存限制为 4 MiB，再对每段原片各做 48 次含首尾和随机位置的定位，各片从请求到取得解码帧的 P95 为 24–84 ms。使用大文件、不同编码或更小的缓存时，结果会变化。

另外将同一段素材分别转成 H.264 和 HEVC，两段均为 3840 × 2160、60 fps、311 帧，用相同的取帧和缓存负载比较解码方案。6 线程 CPU 解码加缓存的顺序吞吐分别约为 615 和 483 帧/秒，VideoToolbox 映射解码表面的原型约为 297 和 330 帧/秒。H.264 随机冷定位的 CPU 路径也更快，HEVC 的冷定位接近。首版据此选择多线程 CPU 解码，GPU 负责监看画面。这里的吞吐仅计解码与入缓存，实际显示速度见上表。

`review_test` 测量交互、渲染和播放，`decoder_reference` 将指定源帧与 FFmpeg 顺序解码的校验值逐帧对照，覆盖反向、随机跳转、可变帧率、旋转和 10 位 ProRes 的 8 位预览。`mixed_timing` 使用已知时间戳和灰度的两路素材，检查逐帧进退、切换工程帧率和重开工程后实际显示的像素。这些测试可通过下方的 CTest 命令重跑。

## macOS 与 Windows 共用代码的可行性

| 组件 | 两端的实现与维护成本 |
| --- | --- |
| C++20 / CMake | 界面控制、工程读写、逐帧索引、缓存和播放时钟共用源码。Mac 使用 Apple Clang，Windows 使用 MSVC。 |
| Qt 6 Widgets / Multimedia | 两端共用窗口、拖放、快捷键和音频 API。Mac 安装包带 Cocoa 与 Darwin 音频插件，Windows 使用 Qt 的 Windows 平台与多媒体插件。Qt 6.8 官方覆盖 Apple Silicon、Intel Mac、Windows x64 和 Windows ARM64。[官方平台表](https://doc.qt.io/qt-6.8/supported-platforms.html) · [多媒体后端](https://doc.qt.io/qt-6.8/qtmultimedia-index.html) |
| FFmpeg / dav1d | `libavformat` 读容器，`libavcodec` 解码，`libswscale` 处理需要转换的像素格式，dav1d 提供 AV1 软件解码。两端使用相同的帧与时间戳映射逻辑。视频使用 CPU 多线程解码，适用于反向和随机取帧。[FFmpeg 平台与编译器说明](https://ffmpeg.org/platform.html) |
| OpenGL / Qt | 同一组着色器和纹理上传逻辑支持两端，显卡需要支持桌面 OpenGL 3.2。无合适上下文时可切换到软件画布。Apple 已将 OpenGL 标为弃用，将来要提高零拷贝和硬解性能，可在现有画布接口后分别接 Metal、Direct3D，索引与工程格式可沿用。[Qt OpenGL 控件](https://doc.qt.io/qt-6.8/qopenglwidget.html) · [Apple 图形 API 迁移说明](https://developer.apple.com/documentation/apple-silicon/porting-your-macos-apps-to-apple-silicon) |
| 打包与验证 | Mac 使用 `macdeployqt` 生成应用包，Windows 使用 `windeployqt` 收集 DLL 和插件。平台差异主要集中于打包、音频后端和显卡驱动。在 Windows 上应以同一批素材复测帧号、回拖和多路播放。[macOS 部署](https://doc.qt.io/qt-6.8/macos-deployment.html) · [Windows 部署](https://doc.qt.io/qt-6.8/windows-deployment.html) |

本次 macOS 包为 arm64，部署目标 macOS 13，在本机 macOS 27 上验证。Windows x64 工作流在 Windows Server 2022 上使用 MSVC 编译、测试并打包，随后在清除开发工具路径的环境中启动便携包。Windows 11 实机显卡性能与音频体验仍待验证。[Windows 构建记录](https://github.com/MeowYue/FrameViewer/actions/workflows/windows.yml)

Mac 包使用本地 ad-hoc 签名，公开分发时需要单独完成 Developer ID 签名和公证。

## macOS 构建

最初开发用的 Mac 在本地 `.deps` 目录中使用 Qt 6.8.3、FFmpeg 8.1.3 和 dav1d 1.5.5。在新机器上克隆时，需按本节下方说明安装 SDK。需要 Xcode 或 Command Line Tools。下面的命令重新构建、测试并打包。

```sh
export PATH="$PWD/.deps/bin:$PATH"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON \
  "-DCMAKE_PREFIX_PATH=$PWD/.deps/ffmpeg;$PWD/.deps/qt"
cmake --build build
ctest --test-dir build --output-on-failure
scripts/package-macos.sh build dist
open dist/FrameViewer.app
```

在其他 Mac 上，可从 Qt 安装器选择 Qt 6.8.x 的桌面组件和 Qt Multimedia，安装 Ninja、CMake、带头文件和动态库的 FFmpeg 8.x，将上面两个路径分别换成 FFmpeg SDK 和 Qt SDK 的根目录。打包脚本从构建配置读取这两个位置，复制依赖、生成 Finder 图标、签名并校验动态链接。运行时无需安装 SDK。

## 下载 Windows 测试包

进入仓库的 [Windows x64 工作流](https://github.com/MeowYue/FrameViewer/actions/workflows/windows.yml)，选择一次成功的运行，在页面底部的 **Artifacts** 下载 `FrameViewer-windows-x64`。将 ZIP 完整解压后运行 `FrameViewer.exe`，Qt 插件与 DLL 须保留在包内原有位置。每份构建产物保留 7 天。

排查 Windows 播放回跳时，解压后双击 `Test-Playback.cmd`，依次使用默认和软件画布播放带编号的 60 fps 测试片。也可以直接把问题视频拖到这个脚本上。每轮关闭播放器后按提示记录结果，最后将桌面的 `FrameViewer-Playback-*.zip` 随反馈发回。[实机操作步骤](packaging/windows/diagnostics/播放回跳测试.txt)

有写入权限的成员可以在工作流页面选择 **Run workflow**，指定 `main` 并开始构建。流程使用标准 Windows Server 2022 x64 运行器和 MSVC。CTest 检查审阅交互和解码输出，并用 Qt 的原生 Windows 后端检查悬停提示的文字与背景。打包后还会清除开发工具路径并启动成品。桌面显卡的播放性能需要在目标电脑上测量。

### 从 Mac 调试 Windows 包

日常测试可以由 Actions 编译，在 Windows 里直接启动便携包。需要断点时，从同一次运行下载 `FrameViewer-windows-x64-symbols`，将 `FrameViewer.pdb` 放在 `FrameViewer.exe` 旁边。Release 保留优化，部分局部变量或单步顺序会受优化影响。

Windows 虚拟机启用 OpenSSH Server 后，Mac 上的 VS Code 可通过 Remote – SSH 连接该机。在远端安装 Microsoft C/C++ 扩展，打开与构建提交一致的源码目录。先在 Windows 桌面启动程序，再通过 `cppvsdbg` 的 `attach` 选择该用户的 FrameViewer 进程。若断点无法定位源码，可用 `sourceFileMap` 将 CI 工作目录映射至远端的源码目录。这个工作流通过 CI 生成二进制和符号，虚拟机无需安装编译器。[VS Code Remote – SSH](https://code.visualstudio.com/docs/remote/ssh) · [C/C++ 调试配置](https://code.visualstudio.com/docs/cpp/launch-json-reference)

## Windows x64 构建

在有仓库读取权限的 GitHub 账号下克隆项目。已克隆的工作目录使用 `git pull --ff-only` 更新。

```powershell
git clone https://github.com/MeowYue/FrameViewer.git
cd FrameViewer
```

在 Windows 上安装 Visual Studio 2022 的 C++ 桌面工具、CMake、Git、vcpkg，以及 Qt 6.8.3 的 `msvc2022_64` 与 Qt Multimedia。将 `VCPKG_ROOT` 设为已经运行过 `bootstrap-vcpkg.bat` 的 vcpkg 目录。项目的清单将 FFmpeg SDK 固定在 8.1 分支。在 x64 Native Tools PowerShell 中执行下列命令。

```powershell
$qtRoot = "C:/Qt/6.8.3/msvc2022_64"
$env:PATH = "$qtRoot/bin;$env:PATH"
cmake -S . -B build-win -G "Visual Studio 17 2022" -A x64 `
  "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" `
  "-DCMAKE_PREFIX_PATH=$qtRoot" -DVCPKG_TARGET_TRIPLET=x64-windows `
  -DVCPKG_MANIFEST_FEATURES=reference-tests
cmake --build build-win --config Release --parallel
ctest --test-dir build-win -C Release --output-on-failure
./scripts/package-windows.ps1 -QtRoot $qtRoot
& "./dist/FrameViewer-win64/FrameViewer.exe"
```

输出目录为 `dist/FrameViewer-win64`。目标机器需要对应的微软 VC++ 运行时。Windows 上 Qt 自带的多媒体后端和应用使用的 FFmpeg 都随部署目录交付。[vcpkg 与 CMake 集成](https://learn.microsoft.com/en-us/vcpkg/users/buildsystems/cmake-integration)
