# FrameViewer

用于动画、镜头和版本对比的逐帧播放器。桌面端支持 macOS 和 Windows，iPhone 可从交换服务器镜像桌面收件列表，并在手机上批注、发回工程。首次构建请参阅 [Windows x64 构建](#windows-x64-构建)、[macOS 构建](#macos-构建) 或 [iOS 审阅](#ios-审阅)。

打包后，Windows 运行 `dist/FrameViewer-win64/FrameViewer.exe`，Mac 双击 `dist/FrameViewer.app`。将要对比的视频一起拖入画布，选择「并排」，即可在同一条工程时间线上逐帧审阅。

## 审阅操作

- **导入与对比**　把视频从 Finder 或资源管理器拖到视口，松手即追加到当前工程。可一次拖入多段。在单画面模式拖入一段会直接切到新素材。并排模式按右侧素材列表的顺序从左到右、逐行排列。两路默认左右并排，四路为 2 × 2，末行不足时居中。单画面显示主素材。擦除与叠化可任选两路，拖动擦除线中央的手柄或调节混合比例。监看倍率支持适应、50%、100%、200%。100% 时每个源像素占用一个屏幕物理像素，使用中键或 Option / Alt 加左键拖动可同步平移。
- **视口逐帧（A）**　默认使用逐帧工具。在画面上按住左键左右拖动，每走 8 个逻辑像素移动一个工程帧。向右前进，向左后退，灵敏度与片长、窗口大小和显示缩放无关。下方时间线仍可按全段比例大范围定位。左右方向键前后一步，Shift 加方向键移动十帧。J / K / L 分别倒放、暂停、正放。时间线支持滚轮逐帧、⌘ / Ctrl 加滚轮缩放，双击恢复全长。
- **平移画布**　按住空格，再用鼠标左键拖动即可平移整个画布，松开空格返回当前工具。在适应和固定倍率下均可使用，双击视口恢复适应并居中。轻按空格播放或暂停。
- **Grease Pencil（B）**　按 B，用左键在当前显示的工程帧上画线或点一下做标记。Inspector 可选「画线」或「文字」。选文字后点击画面放置多行文字，可调字号和颜色。打开 Ghosting 后，可分别设置过去和未来可见的工程帧数，某一侧填 0 即隐藏该侧。选择「随距离渐淡」时，离当前帧越远笔迹越淡，「实心」保留笔迹原来的颜色和不透明度。视口获得焦点时按 ⌘Z / Ctrl+Z 撤销当前帧最后一笔。笔迹覆盖整个对比画布，按住空格拖动时会随画布移动，切回 A 或 V 仍可查看。
- **工程帧率与录屏**　点击左下角「工程帧」可切换到工程时间，输入帧号或时、分、秒和毫秒都能跳转。第 0 帧对应 00:00:00.000，之前的帧显示负时间。每步经过的工程时间是 1 秒除以工程帧率。倍速改变播放头移动的速度，同一工程帧的时间读数始终相同。新工程默认采用首条素材的帧率，播放栏也可选其他素材的帧率，或输入小数（如 58.73）和分数（如 30000/1001）。每步按同一工程时刻和每路素材的显示时间戳取帧。以 60 fps 工程审阅 24 fps 动画和可变帧率录屏时，动画的一张画面可能保持两到三步，录屏则在其下一张画面的时间戳到达时更新。
- **审阅倍速**　点击工程帧号旁的「1×」即可在播放中调整全局速度。在时间线底部的倍速轨拖选，或按住 Shift 在时间线上拖选，再右键选「倍速」。色条覆盖原来的工程帧，右键色条可以改速或移除。每帧最多属于一个局部区间，实际速度是全局与局部的乘积。例如全局 2×、局部 0.25× 时，该段以 0.5× 播放。逐帧和批注沿用原工程帧号。保存带倍速的工程或审阅包时会使用 v4 工程格式，收件方需使用支持倍速的播放器。
- **单素材变换（V）**　点击画面选中一路，拖动画面移动，拖角点等比缩放，拖圆点绕画面中心旋转。并排画面可以移出原来的格子，自由排成上下或左右布局。画面重叠时，可先从右侧列表选中要操作的素材。在擦除或叠化中点选当前对比的任意一路会同步切换素材设置，并保留两路原有的合成顺序。「重置变换」恢复所选素材的初始排布，按 A 回到逐帧。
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

从 0.7 开始，服务器长期保留已送达的原包，桌面和手机可以按任意顺序领取。升级时复用原数据目录，旧版已经删除的原包需要重新提交。提交时间取自服务器最初接受这一条提交的时刻。新包可以携带多行工程备注：桌面右键工程标签编辑，悬停查看；MCP 的 `send_review` 可传 `note`，Python 客户端的 `pack` 可传 `--note`。

FrameViewer 0.6 支持按局域网或 VPN 的唯一 IP 投递。发送成功后可以关闭发送端，接收端下次上线时会自动领取。原片和工程内容校验成功后，播放器才确认送达并在审阅列表亮起红点。

制作端 Agent 可以同时配置两条连接。投递给离线审阅者时，使用**交换服务器地址**（默认端口 `45782`）和**服务器令牌**。需要看审阅反馈时，使用**审阅端播放器地址**（默认 `http://审阅机IP:45781/mcp`）和**播放器访问令牌**。后两项从审阅机的「关于 → MCP 连接」复制，选择制作机可达的局域网或 VPN 地址。首次通过私密渠道配置后，可以反复使用同一条直连。

审阅者从右上角的审阅列表打开工程并批注后，制作端 Agent 直连该播放器，调用 `list_tabs` 找出正在看的 `active_tab_id`，再用 `list_annotations` 列出有批注的工程帧。对目标标签和帧调用 `capture_viewport`，默认返回带笔迹的画面、文字原文和笔划坐标。`grease_pencil: "separate"` 可取干净画面与同一份结构化批注。直连能读到刚完成、尚未保存的修改。取帧会暂停所读取标签的播放。此时交换服务器可以离线。

| 角色 | 使用方式 |
| --- | --- |
| 交换服务器 | 在一台可直连、地址稳定的机器上解压交换服务包，或克隆本仓库。运行下方命令，在 `http://服务器IP:45782/` 输入服务器令牌可查看队列、接收端和投递状态。首次启动在指定数据目录生成 `exchange.token`。服务也支持原生 HTTPS。[服务器操作说明](exchange/README.md) |
| 接收端播放器 | 在「关于 FrameViewer → 审阅交换服务器」填写服务器地址、服务器令牌，勾选接收并应用。将界面显示的「本机收件 IP」提供给发送方。该地址来自接收机连接服务器的实际网络接口。 |
| 有播放器的发送端 | Agent 调用播放器 MCP 的 `send_review`，传 `server_ip`、`server_token`、`target_ip`，可选 `tab_id` 和标题。播放器直接把该标签的工程快照与原片打包上传。已在「关于」保存同一服务器的令牌时，可以省略 `server_token`。 |
| 无播放器的发送端 | 用下方 Python 客户端从一份工程或若干视频快速打包，再调用 `send`。服务器令牌可在交互提示中输入，或使用环境变量 `FRAMEVIEWER_EXCHANGE_TOKEN`。Python 3.9 及以上均可使用标准库运行。 |

Windows x64 部署包内置运行时。解压整个 `FrameViewer-exchange-windows-x64.zip`，打开根目录的 `Start-Exchange.cmd` 即可启动。交给其他 Codex 部署时，让它从同目录的 `DEPLOY-CODEX.md` 开始。根目录的 `Review-Client.cmd` 支持同样的 `pack` 和 `send` 命令。[Windows 部署手册](packaging/exchange-windows/DEPLOY-CODEX.md) · [Windows 服务端构建](https://github.com/MeowYue/FrameViewer/actions/workflows/exchange-windows.yml)

从源码或跨平台包启动服务时，保留 `review-store` 目录作为队列和令牌的持久存储。示例地址应换成自己局域网或 VPN 的地址。

```sh
python3 exchange/server.py --data-dir ./review-store
```

用 Python 从两段原片制作审阅包并向目标 IP 投递，已有工程也可以作为 `pack` 的输入。Windows 可用 `py -3` 代替 `python3`。

```sh
python3 tools/frameviewer_review.py pack take-A.mp4 take-B.mp4 --fps 60 --store -o compare.frameviewpkg
python3 tools/frameviewer_review.py send compare.frameviewpkg --server 192.168.1.10 --target 192.168.1.25
```

Agent 可以在桌面端或交换服务器的 MCP 中直接调用 `get_review_kit`。参数 `part` 取 `format` 得到逐字节格式及例子，取 `schema` 得到清单、工程和标注的 JSON Schema，取 `python` 得到可直接保存运行的完整脚本。这三份内容也可通过 `resources/list` 发现并通过 `resources/read` 读取。[包体规范](docs/review-package.md) · [JSON Schema](docs/review-package.schema.json) · [Python 客户端](tools/frameviewer_review.py)

## iOS 审阅

1. 在 Xcode 27.2 打开 iOS 工程，选择 `FrameViewerMobile` scheme 和 iPhone Duo 模拟器，展开内屏运行。应用面向 iOS 17 或更新版本的 iPhone。真机运行时，在 Signing & Capabilities 中选择开发团队和可用的 Bundle Identifier。[iOS 工程](ios/FrameViewerMobile.xcodeproj)
2. 首次打开时，填写 **0.7 或更新版本的交换服务器**地址、令牌和目标桌面审阅机 IP，点「连接服务器」。该 IP 可从桌面「关于 → 审阅交换服务器」复制。连接成功就会看到这台审阅机的稿件列表。点稿件即可审片。下次启动直接进入列表，离线时也能重看这条连接下已下载的稿件。[镜像接口与保留规则](exchange/README.md)
3. 在展开内屏的横向布局中，左侧画布和时间线用于对比与逐帧定位，右侧工具可给当前帧加画笔或文字批注。点「发回」核对制作端收件 IP。交换服务器收到含原片、工程备注和新批注的工程包后返回新的审阅 ID。制作端打开这份包，即可在桌面或通过播放器 MCP 查看画面与批注。[iPhone 操作与端到端测试](ios/README.md)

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
| `add_media` | 按给定顺序追加本机视频。 |
| `remove_media`、`reload_media` | 用 `index` 移除单项，源文件保留。若在原路径重新出片，可用 `reload_media` 清除该素材旧帧并重读，沿用排布与批注。移除后可在返回结果中核对新的素材编号。 |
| `list_annotations` | 列出有标注的工程帧、各帧笔数和文字条数。 |
| `add_text_annotation`、`add_stroke_annotation` | 给指定工程帧添加文字或笔划。输入截图的 `image_width`、`image_height`；文字用左上角 `x`、`y`、`text` 原文和 `font_size` 字号，笔划用平铺的像素坐标数组 `points` 和线宽。两者均可指定颜色。 |
| `send_review` | 将当前或指定标签的快照连同原片投递到交换服务器。 |
| `get_review_kit` | 获取格式规范、JSON Schema 或单文件 Python 客户端。 |
| `submit_review` | 分配接收 ID 和上传路径，用于发送含原始素材的审阅包。 |
| `set_compare` | 选择单画面、并排、擦除或叠化。可指定从 0 开始的主素材和参考素材编号，以及 0 至 1 的混合比例。 |
| `set_transforms` | 从 0.3.3 起可按素材编号设置位置、旋转角和等比缩放，一次可调整多个素材。 |
| `seek_frame` | 暂停并定位到指定工程帧，等待可见素材就绪。 |
| `capture_viewport` | 暂停并读取当前或指定工程帧，返回一段 JSON 文本和一张视口 PNG。文本包含倍速设置及所取帧的实际倍速。画面保留素材排布、变换和裁切，默认最大宽度 1280 像素，可调至 2048。 |

例如可以说「把新版 playblast 放在后台新标签，停在第 45 帧，给我看一张带批注的图。我看完旧版再切过去」。AI 可以为每个版本保存独立工程。

可以直接对 Codex 说「把 B 调到原来大小的 80%，顺时针转 10 度，给我看第 60 帧」。`set_transforms` 使用 Inspector 的绝对值。每项用 `index` 指定素材，`x_percent` 和 `y_percent` 分别表示相对默认排布位置偏移了整个视口宽、高的百分之几，向右和向下为正。`rotation_degrees` 绕裁切后的画面中心顺时针旋转，`scale_percent` 为 100 时采用默认大小。每项至少写一个要调整的字段。调用会返回每个素材的 `transform`，可用 `get_state` 随时读回。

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

文字标注在 `layers[].texts` 中直接给出 Unicode 原文、位置、字号、颜色和绘制次序。`has_text` 表示当前帧包含文字。返回的 `grease_pencil.has_strokes` 表示这一工程帧自身有笔迹，`has_ghosts` 单独表示有可见的相邻帧笔迹。完整数据的 `layers` 按绘制顺序列出来源工程帧 `frame`、图层不透明度 `opacity` 和 `strokes`。每一笔包含 `#AARRGGBB` 颜色、参考画布上的线宽，以及按 `[x0, y0, x1, y1, …]` 排列的点。单点是一枚圆点。无笔迹时图层数组为空。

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
