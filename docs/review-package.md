# FrameViewer 审阅包 v1

一个 `.frameviewpkg` 包含一个工程、一份素材清单以及工程引用的原始文件字节。发送原片无需重新编码。工程中的帧率、剪辑、对齐、排布、裁切和逐帧 Grease Pencil 标注均可随包交付。FrameViewer 0.5.0 已支持这种包体。

## 给 Agent 和工具作者

在支持交换模式的播放器或交换服务器的 MCP 上，调用 `get_review_kit`，参数 `part` 取 `format`、`schema` 或 `python`。工具的 `content[0].text` 分别是本说明、完整清单 JSON Schema、可直接保存为 `frameviewer_review.py` 的代码。也可用 `resources/read` 读取 `frameviewer://review/format`、`frameviewer://review/schema`、`frameviewer://review/python`。仓库中的对应文件是 [JSON Schema](review-package.schema.json) 和 [单文件 Python 客户端](../tools/frameviewer_review.py)。

机器上有 Python 3.9 或更新版本即可打包。将以下命令中的脚本和素材路径换成实际路径。第一个命令打包已有工程，第二个从两段视频直接新建并排对比工程。

```sh
python3 frameviewer_review.py pack shot.frameview -o shot.frameviewpkg
python3 frameviewer_review.py pack blocking.mp4 spline.mov --title "走路 · 第三版" --note "请看第 31 帧的手腕弧线" --fps 60 -o walk.frameviewpkg
python3 frameviewer_review.py receivers --server 192.168.1.20
python3 frameviewer_review.py send walk.frameviewpkg --server 192.168.1.20 --target-id RECEIVER_UUID --title "请看第 31 帧"
```

Windows 可将 `python3` 换成 `py -3`。新建视频工程默认 24 fps，`--fps` 可配置小数帧率。打包已有工程时沿用它的帧率、布局和标注。处理已经压缩的 MP4、MOV 等大文件时，可在 `pack` 命令后加 `--store`，直接分块拷贝并校验原片，跳过尝试再次压缩的时间。在终端交互发送时输入服务器 token，或通过环境变量 `FRAMEVIEWER_EXCHANGE_TOKEN`、参数 `--token-file 私有文件路径` 提供。返回 JSON 中的 `review_id` 可用于核对服务器记录。相同包体和发送参数重试时可固定 `--request-id UUID`。Python 代码也可直接调用 `pack_review(inputs, output, title=..., fps=..., store=...)` 、`list_receivers(server, token)` 和 `send_review(package, server, token=token, target_id=receiver_uuid, request_id=...)`。旧版 IP 投递继续使用 `--target IP`。

## 文件布局

所有协议整数均为 **4 字节无符号小端**，哈希均为 **32 字节 SHA‑256 原始摘要**。下面依次给出文件偏移和数据。设 `N` 为 UTF‑8 清单的字节长度。

| 偏移 | 长度 | 内容 |
| --- | ---: | --- |
| 0 | 8 | 固定字节 `46 56 50 4b 0d 0a 1a 0a`，即 `FVPK\r\n\x1a\n` |
| 8 | 4 | 容器版本 `1` |
| 12 | 4 | 清单长度 `N`，范围 1 至 33,554,432 |
| 16 | N | UTF‑8 JSON 对象，含 `scene` 与 `assets` |
| 16 + N | 32 | 上一行原始 N 字节的 SHA‑256。键顺序、空格和换行均参与计算 |
| 48 + N | 可变 | 按 `assets` 的数组顺序逐一写入素材块和各素材的摘要 |

对每项素材，令 `remaining = asset.bytes`。循环直到剩余字节数为零。每个块的解压长度 `wanted = min(remaining, 1048576)`。

1. 写入块头 `uint32`。最高位是存储标志，低 31 位是紧接块头的载荷长度 `L`。
2. 存储标志为 1 时，`L == wanted`，载荷为原始字节。标志为 0 时，`0 < L < wanted`，载荷为一个完整的 zlib 数据流，封装 DEFLATE。该数据流须消耗恰好 L 字节、产出恰好 wanted 字节。每个压缩块使用独立的数据流。
3. 将 remaining 减去 wanted。所有块之后追加整份**原始素材字节**的 SHA‑256。零字节文件直接写空字节串的摘要。
4. 接着写下一项素材。最后一个摘要后立即结束文件。零素材时，清单摘要后立即结束。

清单的 `assets` 是数组，最多 4096 项。`assets[i].bytes` 是原始长度，所有素材原始字节总和最多 1 TiB（2⁴⁰ 字节）。上传时另按完整包的实际文件大小计数，服务器可设置更低的配额。`assets[i].name` 是单个跨平台文件名。写入 NFC 规范化文本，最长 160 个 UTF‑8 字节，裁去首尾空白及尾部句点。排除 U+0000–001F、U+007F 以及 `< > : " / \ | ? *`。Windows 设备名及带扩展名的设备名应加下划线前缀，如 `_CON.mp4`、`_LPT1.mov`。空名使用 `review`。参考实现还处理 `CONIN$`、`CONOUT$` 及上标数字 ¹、²、³。

工程内的素材地址固定为 `media/{十进制数组下标}/{name}`，下标从零开始且无前导零。每项资产都必须被至少一条剪辑引用。多条剪辑可复用一个包内地址。同名的不同素材使用各自的序号目录。

**校验样例**　空工程清单使用以下单行的 69 个 ASCII 字节，编码时不附加换行。

```json
{"scene":{"format":"FrameViewer","version":1,"clips":[]},"assets":[]}
```

文件头 16 字节为 `4656504b0d0a1a0a0100000045000000`。清单 SHA‑256 的十六进制表示为 `e7b1e5bdd9efb4719355e726b3d062beef251e590c3f2f1bbff34108d73ed1c2`。完整文件为 117 字节，SHA‑256 为 `e486e55ae9e73550fa6cc46b67ac01cd88c20899dcdd5f8063ab567a47262f88`。

## 工程 `scene`

`format`、`version`、`clips` 必填。写入工程时，全局倍速非 1× 或有局部倍速区间即使用 v4，必填 `playback_speed`，可选 `annotations`。仅支持 v1–v3 的播放器会提示工程版本不兼容。常速且无局部区间的工程沿用原有版本，普通工程用 v1，带手绘设置或笔迹用 v2，带文字或超出旧画笔宽度范围的笔迹用 v3。v2 和 v3 必须包含完整的 `annotations`。以上四种工程均使用 v1 包容器。所有字段名区分大小写，数值须为有限 JSON 数值。

| 字段 | 类型与缺省值 | 含义 |
| --- | --- | --- |
| `format`、`version` | 固定字符串 `"FrameViewer"`、整数 1 / 2 / 3 / 4 | 工程格式和版本 |
| `title` | 字符串，可省略 | 标签名，最多 160 个 UTF‑16 代码单元。省略时播放器从工程文件名等信息推导 |
| `metadata` | 对象，可省略 | 全工程属性。可选的 `metadata.note` 是多行纯文本，最多 4096 个 UTF‑16 码元。旧工程默认为空，编辑备注时应保留其他属性。 |
| `clips` | 数组，最多 4096 项 | 素材顺序决定 A、B 等索引及并排顺序 |
| `fps` | 数值 24 | 工程帧率，含端点 0.001–1000。59.94 等小数直接写数值 |
| `playback_speed` | 对象，默认 `{"global":1,"ranges":[]}` | 审阅时的全局倍速和局部倍速区间，适用于整个工程的所有素材 |
| `frame` | 32 位有符号整数 0 | 保存时的工程播放头帧号 |
| `timelineStart` | 整数 0 | 时间线起点，−100000000 至 0 |
| `primary`、`reference` | 零基整数 0、1 | 主素材和参考素材的剪辑下标。读取时按实际剪辑数限制 |
| `mode` | 整数 1 | 0 单画面、1 并排、2 擦除、3 叠化 |
| `mix` | 数值 0.5 | 范围 0–1。擦除模式为分界位置，叠化模式为第二画面的不透明度 |
| `loop`、`sound`、`overlapOnly` | 布尔 true、true、false | 循环、声音、只审阅公共时间段 |
| `annotations` | 对象 | 下节的逐帧标注数据 |

读取 v1–v3 工程时也兼容其中已有的 `playback_speed`。填写时须包含 `global` 和 `ranges`。每段用 `first` 和 `last` 指定起止工程帧号，两端均包含，可取负数。单帧区间使用相同的起止帧号。区间最多 4096 个，按起点升序排列，后一段的起点须大于前一段的终点。全局倍速 `global` 与每段的 `rate` 各自在 0.1 至 8 之间，含端点。

例如在全局 1.5× 的工程中，将第 24 至 47 帧设为局部 0.5×，这段的实际速度为 0.75×，第 48 帧恢复 1.5×。倍速只调整播放期间每帧的停留时间，逐帧定位、批注和截图使用原有工程帧号。

每项 `clips[]` 的字段如下。

| 字段 | 类型与缺省值 | 含义 |
| --- | --- | --- |
| `path` | 必填字符串 | 在包中必须精确引用清单成员。打包前的普通 `.frameview` 可以用相对工程所在目录的路径或本机绝对路径 |
| `in`、`out` | 整数 0、−1 | 素材的源帧号，起止均包含。−1 表示沿用片尾 |
| `offset` | 整数 0 | 入点所在的**绝对工程帧**，范围 ±100000000。相对时间线起点的 UI 偏移等于 `offset - timelineStart` |
| `phaseSeconds` | 数值 0 | 入点源时间到首个工程采样时刻的小数秒差，范围 `0 ≤ phaseSeconds < 1/fps` |
| `crop` | 四个非负整数，默认全 0 | 以原素材像素为单位，依次裁左、上、右、下 |
| `transform` | 对象，默认恒等变换 | `x`、`y` 各默认 0，单位分别是整个视口宽、高的倍数，向右、向下为正，各限 ±10000。`rotation` 默认 0，绕轴心顺时针旋转，单位度。`scale` 默认 1，范围 0.01–100。例如 `x: 0.5` 平移半个视口，`scale: 0.8` 等于 Inspector 的 80%。可选的 `pivot` 和 `pivotAnchor` 都是二元数组，以裁后画面中心为原点，两轴单位均为裁后画面宽度。`pivot` 指旋转和缩放前的局部轴心，默认 `[0,0]`。`pivotAnchor` 指变换后的轴心（不含 `x/y` 平移），缺省时取 `pivot`。`pivotAngle` 为操纵轴相对于素材的顺时针角度，默认 0，仅改变操纵器方向 |

## 逐帧文字与笔划

`annotations` 必填画笔设置 `color`、`width`、`ghosting`、`before`、`after`、`fade` 和数组 `frames`。可选 `marker_width`、`font_size` 和 `referenceSize`。

| 字段 | 写入值及单位 |
| --- | --- |
| `color`、`width` | 下次绘画的颜色和参考画布线宽。可移植颜色用 `#AARRGGBB`，不透明也可用 `#RRGGBB`。默认 `#ffffcf4a`、3，画笔设置范围 0.25–256 |
| `marker_width` | 下次使用马克笔的粗细，单位为参考像素，默认 24，范围 0.25–256，与普通画笔独立 |
| `font_size` | 下次文字字号，参考像素，默认 24，范围 1–1024 |
| `ghosting`、`before`、`after`、`fade` | 是否显示相邻标注、之前和之后可见的工程帧数、是否随距离渐淡。默认 false、2、2、true，各侧 0–1000 帧 |
| `referenceSize` | `[width,height]`，两项均为至少 1 的数值。有标注帧时必填。以参考画布左上角为原点，x 向右、y 向下 |
| `frames[]` | 每项必填唯一的 32 位有符号工程 `frame` 及 `strokes` 数组，可带 `texts` 数组。建议按帧号升序写入 |

每个笔划含 `color`、正的 `width`、`points`。坐标用 `[x0,y0,x1,y1,…]` 平铺，至少一对，数组长度为偶数。一个点绘制为圆点。文字含 `color`、参考画布左上角位置 `x` / `y`、正的 `font_size`、纯文本 `text` 和绘制次序 `index`。字符串支持 Unicode 和换行，最长 4096 个 UTF‑16 代码单元，去掉空白后须有内容。文字可由 Agent 直接读取。可选的 `rotation_degrees` 表示围绕文字原点 `x`、`y` 顺时针旋转的角度，省略时为 0。移动和旋转笔迹会直接更新点坐标，线宽保持不变。旧版播放器可读文字原文，但会忽略文字角度。

笔划的可选布尔字段 `marker` 为 `true` 时表示马克笔。省略或为 `false` 时按普通笔迹处理，颜色的透明度不会改变笔的类型。马克笔只取颜色的 RGB，写出时颜色为 `#66RRGGBB`。所有马克笔在普通笔迹和文字下方合成，交叠处后画的马克笔颜色在上。重复涂画后马克笔的总不透明度仍不超过 40%。旧版播放器可按半透明笔迹显示，重叠处可能加深。

在同一帧内，`texts[].index` 是该文字在**全部笔划和文字**中的零基序号。同帧有 N 项标注时，有效值为 0 至 N−1。文字数组的 index 严格递增，笔划按数组顺序填入余下的位置。工程文件使用参考坐标。MCP 向截图添加文字或笔划时则提供截图的实际像素宽、高，由播放器完成坐标转换。调用 `add_stroke_annotation` 时传入 `"marker": true` 可添加马克笔。省略 `width` 时使用工程的 `marker_width`。通过 `capture_viewport` 返回的 `grease_pencil.layers[].strokes[]` 可读取同一标记。

以下为带原片、逐帧文字和一笔红线的完整清单示例。制作真实包时，`bytes` 取源文件实际大小，随后追加对应的载荷与校验值。

```json
{
  "scene": {
    "format": "FrameViewer", "version": 4, "title": "手腕弧线", "fps": 60, "frame": 31,
    "playback_speed": {"global": 1.5, "ranges": [{"first": 24, "last": 47, "rate": 0.5}]},
    "clips": [{"path": "media/0/take.mp4", "in": 0, "out": -1, "offset": 0}],
    "annotations": {
      "color": "#ffff0000", "width": 3, "ghosting": true, "before": 2, "after": 2, "fade": true,
      "referenceSize": [1920, 1080],
      "frames": [{"frame": 31,
        "strokes": [{"color": "#ffff0000", "width": 3, "points": [411, 302, 458, 319]}],
        "texts": [{"index": 1, "color": "#ffffffff", "x": 468, "y": 320, "font_size": 26, "text": "手腕晚一帧"}]
      }]
    }
  },
  "assets": [{"name": "take.mp4", "bytes": 95312}]
}
```

## 交付协议

- **播放器直连**　向目标播放器的 `/mcp` 调用 `submit_review`，传 `title`、准确的包文件字节数 `size_bytes`。再用播放器 token 向同一源的返回路径 PUT 包体。
- **交换服务器**　向交换服务器的 `/mcp` 调用 `submit_review`，先用 `list_receivers` 查询，再传 `target_id`、`title`、`size_bytes`。兼容旧客户端时也可用 `target_ip` 代替 `target_id`，可带幂等 UUID `request_id`。成功结果的 `content[0].text` 是 JSON，含 `review_id`、`method: "PUT"`、`upload_path`。向同一服务器的上传路径 PUT **原始二进制**，设置 `Authorization: Bearer …`、`Content-Type: application/octet-stream` 及 `Content-Length`。服务器存包，接收端按设备 ID 或旧版 IP 队列领取并在完成本地校验、持久化后确认。
- **直接调用发送端播放器 MCP**　使用 `send_review` 发送标签中的工程快照，指定 `server_ip`、`server_token` 和选中的 `target_id`（或 `target_ip`），必要时加 `tab_id`。已在播放器配置同一服务器的 token 时可省略 `server_token`。

服务器 IP 可写裸地址（默认 HTTP 端口 45782）、`IP:端口` 或显式 HTTP(S) 地址。示例中的 IP 须换成实际地址。目标 IP 应为交换服务器直接观察到的接收端地址。接收机可在配置连接后查看这个地址，或从接收机用服务器 token 请求 `GET /v1/whoami`。旧版 IP 投递在共享 NAT 后需要为各接收机提供独立可路由地址，例如每台机器的 VPN 地址。服务端验证用的 token 只发给选定服务器，传输经可信局域网、加密 VPN 或 HTTPS。

接收时，播放器先显示传输进度，完成清单、素材及工程校验后保存为未读条目。接收目录保留原包、可打开的工程和原片。打开条目后单独记录已读状态。

## 读取审阅者的现场批注

iPhone / iPad 可以按指定桌面 IP 在交换服务器上只读镜像原包。领取不改变桌面的收件状态。手机在本地保存逐帧笔迹和原始文字，发回时把更新的工程和原片作为新的审阅包提交给制作端 IP。服务端以 UTC Unix 秒记录每次提交的 `submitted_at`。桌面与手机各自按本地时区显示。[镜像列表、分页及下载接口](https://github.com/MeowYue/FrameViewer/blob/main/exchange/README.md)

收到“查看审阅结果”的要求时，制作端 Agent 应连接**审阅端播放器**的 MCP。使用审阅机「关于 → MCP 连接」中的局域网或 VPN URL（默认端口 `45781`），以及同一页的播放器访问令牌。交换服务器的 URL 和令牌用于离线投递，状态 `delivered` 仅表示审阅包已进入收件列表。

审阅者打开收到的工程后，调用 `list_tabs` 找到当前或指定工程的 `tab_id`，再用 `list_annotations` 获取已批注帧。对同一标签调用 `capture_viewport`，传入该帧号和 `grease_pencil: "separate"`，即可同时读取 PNG、文字原文和笔划坐标。省略该模式参数可获取带批注的画面。两种方式均可读取已画完、尚未保存的批注。

同一标签的 `get_state` 返回当前完整的 `playback_speed` 和播放头上的实际倍速 `effective_playback_rate`。`capture_viewport` 的文本结果也包含这两个字段，实际倍速取截图所在帧的值，适用于所有 `grease_pencil` 模式。
