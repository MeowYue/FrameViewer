# FrameViewer 审阅交换服务器

发送方连接服务器后，可以看到已登记的接收电脑，从中选择名称投递。桌面播放器下次上线时会领取排队的审阅，校验并写入本地审阅列表。服务器保留原包，首页显示提交时间、传输状态、存储占用和接收端目录。

## 启动

在运行交换服务的机器上安装 Python 3.9 或更新版本，从仓库根目录运行以下命令。服务器和打包客户端均使用 Python 标准库。

```sh
python3 exchange/server.py --bind 0.0.0.0 --port 45782
```

Windows 可将 `python3` 换为 `py -3`。首次启动时，服务器会在当前用户的 `~/.frameviewer-exchange/exchange.token` 生成随机令牌。通过私密渠道把令牌交给发送方和接收端。可指定 `--data-dir` 更改存储位置，或用 `--token-file` 读取已有的私密令牌文件。在服务管理器中也可以设置 `FRAMEVIEWER_EXCHANGE_TOKEN` 环境变量。更换令牌后重启服务器并更新各端配置。

运行独立服务时请一同复制仓库中的 `exchange/`、`tools/frameviewer_review.py`、`docs/review-package.md` 和 `docs/review-package.schema.json`，保留相对目录结构。服务器会把这三个文件的原文提供给 MCP 客户端。

假设服务器 IP 为 `192.168.1.20`，在浏览器打开 `http://192.168.1.20:45782/`，输入服务器令牌即可查看队列、容量、最近的审阅和接收端。页面每四秒更新，令牌只保留在该页内存中。系统服务可以从相同的数据目录重新启动并继续交付已排队的包。

内建 HTTP 适合可信局域网或加密 VPN。需要 HTTPS 时，可同时指定 `--tls-cert` 和 `--tls-key` 使用 PEM 证书及私钥。客户端需要信任此证书，按 IP 连接时证书需要包含该 IP。所有持有共享令牌的客户端均受信任，可查询接收电脑、投递和读取镜像。接收名称与标识用于路由。如果使用旧版 IP 路由，各接收机仍应具备服务器可见的独立、稳定的局域网或 VPN 地址。

制作端 Agent 查看批注时，直连正在运行的审阅端播放器。使用审阅机「关于 → MCP 连接」里的 LAN/VPN URL（默认端口 `45781`）和该页的播放器访问令牌。审阅者打开收到的工程后，Agent 调用 `list_tabs`、`list_annotations` 和 `capture_viewport` 即可读取当前工程的批注和画面。

## 登记电脑和查询接收端

在桌面播放器的「关于 → 审阅交换服务器」填服务器 IP 和服务器令牌，勾选接收并应用。「接收端名称」默认使用电脑名，支持自定义。使用环境变量部署时可指定 `FRAMEVIEWER_EXCHANGE_NAME`。播放器首次连接后，电脑会在同一服务器的 `list_receivers`、Python 客户端以及服务器首页出现。

目录包含电脑名 `display_name`、稳定的 `receiver_id`、最近一次连接的 `ip`、最近轮询的 Unix 秒数 `seen` 和 `online`。最近 30 秒内联系过服务器的接收端标为在线。已登记的电脑离线后仍可选，下次打开播放器时收件。同名电脑按 IP、最近连接时间和标识区分。标识保存在本机配置目录的 `review-receiver-id` 文件中，改名或更换 IP 不会改变标识。备份和恢复同一台机的配置时请保留此文件，为另一台电脑部署时请让它生成自己的标识。

旧版接收端只显示 IP，名称及标识为 `null`。旧版服务器不会提供电脑目录，新版播放器仍可连接它并按 IP 收件。

## 发送

Agent 连接交换机的 `/mcp` 并提供 `Authorization: Bearer` 请求头。通过 `get_review_kit` 获取完整包体说明（`format`）、清单及工程 JSON Schema（`schema`），或独立 Python 脚本（`python`）。同样的三个文件可通过 `resources/list` 与 `resources/read` 读取。

从已有 FrameViewer 工程生成审阅包并发送的示例如下。没有设置环境变量或令牌文件时，客户端会在终端隐藏输入令牌。

```sh
python3 tools/frameviewer_review.py pack "镜头A.frameview" -o "镜头A.frameviewpkg"
python3 tools/frameviewer_review.py receivers --server 192.168.1.20:45782
python3 tools/frameviewer_review.py send "镜头A.frameviewpkg" --server 192.168.1.20:45782 --target-name "分镜审阅"
```

名称必须唯一。也可用 `--target-id` 指定目录中选中的标识，使用旧版 IP 路由时传 `--target`。自编客户端先调用交换机 MCP 工具 `list_receivers`，再把选中的 `receiver_id` 作为 `target_id` 传给 `submit_review`。下例的 `size_bytes` 须替换为实际包长，重试同一次发送应复用同一 UUID。

```json
{"target_id":"d9afea14-28d0-4369-a370-0216dd00798f","title":"镜头 A 复核","size_bytes":1048576,"request_id":"c23d8800-9a7c-46b4-a77a-490bb8854d33"}
```

`content[0].text` 是 JSON，包含 `review_id`、`method: "PUT"`、`upload_path` 和 `status`。向同一服务器的相对上传路径 PUT 原始包字节，带相同 Bearer 令牌、准确的 `Content-Length` 和 `Content-Type: application/octet-stream`。上传完成返回 HTTP 201 和 `queued`。同一请求 ID 的参数必须一致。重试预留操作时若状态已是 `queued` 或 `delivered`，包已上传完成。再次 PUT 完全相同的字节也可成功，内容不同会返回 409。由目标机读取原始包并本地校验。接收端明确报告包体永久无效时，状态页显示「包校验失败」。

## 接收接口

下列 HTTP 请求均使用服务器令牌。服务器把 IPv4 映射地址规范为 IPv4，IPv6 使用规范文本。新版桌面客户端在所有收件请求中附上 `FrameViewer-Receiver-Id`（本机 UUID）和 `FrameViewer-Receiver-Name`（名称的 UTF-8 字节经标准 Base64 编码）。服务器在 `whoami` 与 `inbox/next` 请求时更新电脑目录，检查名称最长 160 个 UTF-16 单元。具名投递按电脑标识匹配，旧 IP 投递按真实 TCP 来源匹配。Token 是唯一认证凭证，电脑标识没有认证作用。

| 请求 | 返回或作用 |
| --- | --- |
| `GET /v1/receivers` | 和 MCP `list_receivers` 一样，返回 `{"receivers":[…]}`，查询不会把发送方登记为接收端 |
| `GET /v1/whoami` | 返回 `ip` 并登记最近连接时间。附带新客户端标头时还返回 `receiver_id`、`display_name` |
| `GET /v1/inbox/next` | 没有待收包时返回 204，否则为 `{review_id,title,size_bytes,submitted_at,sha256}` |
| `GET /v1/inbox/<review_id>/package` | 流式返回原包和 `Content-Length`。再次请求可从头下载 |
| `POST /v1/inbox/<review_id>/ack` | 本地审阅列表持久保存后发送 JSON 对象 `{}`。状态变为 `delivered` |
| `POST /v1/inbox/<review_id>/reject` | 仅用于本地完整校验确认的永久格式错误。发送 JSON 对象 `{}`。状态变为 `rejected` |
| `GET /v1/status` | 状态计数、额度 `quota_bytes`、原包 `stored_bytes`、上传预留 `reserved_bytes`、合计 `used_bytes`、最近 100 条含提交时间的审阅和接收端目录 |

ACK 和拒收请求均可安全重复。磁盘满、断网、播放器退出时留在队列中，恢复后继续领取。同一接收端收到重复下载时应以 `review_id` 去重，本地收件凭据须先于 ACK 持久化。

## 旧版镜像接口

iOS 客户端已暂停维护。以下接口保留对已安装客户端的兼容。按电脑标识投递时，IP 镜像沿用服务器接受预留时该电脑最后登记的 IP。

将服务器地址、服务器令牌和要镜像的桌面收件 IP 填入手机。**持有服务器令牌的客户端可指定任一目标 IP 读取该目标的原包。** 查询参数中只放路由信息，令牌仍放在 `Authorization: Bearer` 请求头中。

| 请求 | 返回 |
| --- | --- |
| `GET /v1/mirror/reviews?target_ip=192.168.1.35` | `{"reviews":[…],"next_cursor":null}`，每项含 `review_id`、`title`、`size_bytes`、`submitted_at`、`sha256`、`source_ip` |
| `GET /v1/mirror/reviews?target_ip=192.168.1.35&before=<cursor>` | 下一页。原样 URL 编码上一页的 `next_cursor`，直到返回 `null` |
| `GET /v1/mirror/<review_id>/package?target_ip=192.168.1.35` | 与上传内容逐字节相同的原包，带 `Content-Length`。记录和目标 IP 必须匹配 |

列表每页最多 50 条，按服务器首次接受预留的时间从新到旧排列，同一秒内较晚提交的排在前面。`submitted_at` 是 Unix UTC 整秒，签收和重试均沿用最初时间。原包写入完成后才可见；本地以 `review_id` 去重，并核对长度与 SHA-256。镜像请求只读，桌面仍可独立签收。桌面明确拒收的无效包会退出镜像。工程备注随包保存在 `scene.metadata.note`。

手机把带批注和素材的新工程包按「发送」一节重新投递到制作机的收件 IP。可用 `source_ip` 预填，然后请用户核对或修改。该地址是服务器首次接受预留时看到的 TCP 对端，可能属于代理或代发机；旧记录可为 `null`。新一次投递使用新的 `request_id`，仅在重试这次回传时复用。制作机与审阅机各自收到独立的工程版本。

## 存储

所有排队包、已送达的保留原包和上传预留共用额度，默认 64 GiB，可通过 `--quota-gib` 调整至 1–1024 GiB。额度用完后服务器拒绝新的预留，已有审阅仍可读取；可在剩余磁盘空间允许时调高额度并重启。服务器核对声明长度，流式写入并保存 SHA-256。未完成的上传预留在 24 小时后过期，网络中断后可重新 PUT。最多同时有 4096 条待处理审阅。所有保留原包的送达记录和最近 4096 条无原包的终态记录可用于重试。

升级会识别数据目录内仍存在的原包。旧版送达后已清除的包在状态页可显示为「已送达（原包缺失）」，不会列入镜像或占用包额度。要使该审阅可供手机读取，请从持有素材的机器重新投递，使用新的 `request_id`。

`--data-dir` 保存 SQLite 队列、原始包和服务锁，同一目录由一个服务器进程使用。备份时停止服务器，备份整个数据目录即可。
