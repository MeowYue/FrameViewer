# FrameViewer 审阅交换服务器

服务器为离线播放器暂存审阅包。发送方提供服务器地址、服务器令牌和目标机 IP。播放器启用交换收件后主动领取包，校验成功并写入自己的审阅列表，再通知服务器释放文件。服务器首页显示传输状态和最近连接的接收端。

## 启动

在运行交换服务的机器上安装 Python 3.9 或更新版本，从仓库根目录运行以下命令。服务器和打包客户端均使用 Python 标准库。

```sh
python3 exchange/server.py --bind 0.0.0.0 --port 45782
```

Windows 可将 `python3` 换为 `py -3`。首次启动时，服务器会在当前用户的 `~/.frameviewer-exchange/exchange.token` 生成随机令牌。通过私密渠道把令牌交给发送方和接收端。可指定 `--data-dir` 更改存储位置，或用 `--token-file` 读取已有的私密令牌文件。在服务管理器中也可以设置 `FRAMEVIEWER_EXCHANGE_TOKEN` 环境变量。更换令牌后重启服务器并更新各端配置。

运行独立服务时请一同复制仓库中的 `exchange/`、`tools/frameviewer_review.py`、`docs/review-package.md` 和 `docs/review-package.schema.json`，保留相对目录结构。服务器会把这三个文件的原文提供给 MCP 客户端。

假设服务器 IP 为 `192.168.1.20`，在浏览器打开 `http://192.168.1.20:45782/`，输入服务器令牌即可查看队列、容量、最近的审阅和接收端。页面每四秒更新，令牌只保留在该页内存中。系统服务可以从相同的数据目录重新启动并继续交付已排队的包。

内建 HTTP 适合可信局域网或加密 VPN。需要 HTTPS 时，可同时指定 `--tls-cert` 和 `--tls-key` 使用 PEM 证书及私钥。客户端需要信任此证书，按 IP 连接时证书需要包含该 IP。文件接收身份来自直连 TCP 对端地址，每个接收端应具备在服务器看来唯一而稳定的 IP。接收端设置显示服务器看到的地址，也可在状态页「接收端」中核对。经 NAT 或反向代理共享同一来源地址的多台设备需要使用各自的 VPN 地址。

制作端 Agent 查看批注时，直连正在运行的审阅端播放器。使用审阅机「关于 → MCP 连接」里的 LAN/VPN URL（默认端口 `45781`）和该页的播放器访问令牌。审阅者打开收到的工程后，Agent 调用 `list_tabs`、`list_annotations` 和 `capture_viewport` 即可读取当前工程的批注和画面。

## 发送

Agent 连接交换机的 `/mcp` 并提供 `Authorization: Bearer` 请求头。通过 `get_review_kit` 获取完整包体说明（`format`）、清单及工程 JSON Schema（`schema`），或独立 Python 脚本（`python`）。同样的三个文件可通过 `resources/list` 与 `resources/read` 读取。

从已有 FrameViewer 工程生成审阅包并发送的示例如下。没有设置环境变量或令牌文件时，客户端会在终端隐藏输入令牌。

```sh
python3 tools/frameviewer_review.py pack "镜头A.frameview" -o "镜头A.frameviewpkg"
python3 tools/frameviewer_review.py send "镜头A.frameviewpkg" --server 192.168.1.20:45782 --target 192.168.1.35
```

自编客户端可以对交换机调用 MCP 工具 `submit_review`。下例的 `size_bytes` 须替换为实际包长，重试同一次发送应复用同一 UUID。

```json
{"target_ip":"192.168.1.35","title":"镜头 A 复核","size_bytes":1048576,"request_id":"c23d8800-9a7c-46b4-a77a-490bb8854d33"}
```

`content[0].text` 是 JSON，包含 `review_id`、`method: "PUT"`、`upload_path` 和 `status`。向同一服务器的相对上传路径 PUT 原始包字节，带相同 Bearer 令牌、准确的 `Content-Length` 和 `Content-Type: application/octet-stream`。上传完成返回 HTTP 201 和 `queued`。同一请求 ID 的参数必须一致。重试预留操作时若状态已是 `queued` 或 `delivered`，包已上传完成。再次 PUT 完全相同的字节也可成功，内容不同会返回 409。由目标机读取原始包并本地校验。接收端明确报告包体永久无效时，状态页显示「包校验失败」。

## 接收接口

下列 HTTP 请求均使用服务器令牌。服务器把 IPv4 映射地址规范为 IPv4，IPv6 使用规范文本。领取内容仅匹配连接到服务器的真实源 IP。

| 请求 | 返回或作用 |
| --- | --- |
| `GET /v1/whoami` | `{"ip":"192.168.1.35"}`，登记最近连接时间 |
| `GET /v1/inbox/next` | 没有待收包时返回 204，否则为 `{review_id,title,size_bytes}` |
| `GET /v1/inbox/<review_id>/package` | 流式返回原包和 `Content-Length`。再次请求可从头下载 |
| `POST /v1/inbox/<review_id>/ack` | 本地审阅列表持久保存后发送 JSON 对象 `{}`。状态变为 `delivered` |
| `POST /v1/inbox/<review_id>/reject` | 仅用于本地完整校验确认的永久格式错误。发送 JSON 对象 `{}`。状态变为 `rejected` |
| `GET /v1/status` | 状态计数、当前额度、最近 100 条审阅以及最近 100 个接收端 |

ACK 和拒收请求均可安全重复。磁盘满、断网、播放器退出时留在队列中，恢复后继续领取。同一接收端收到重复下载时应以 `review_id` 去重，本地收件凭据须先于 ACK 持久化。

## 存储

待处理包与上传预留共用额度，默认 64 GiB，可通过 `--quota-gib` 调整至 1–1024 GiB。入队前核对声明长度，写入磁盘并保存 SHA-256。离线目标的完整包会一直保留到确认送达或拒收。未完成的上传预留在 24 小时后过期，网络中断后可重新 PUT。最多同时有 4096 条待处理审阅。最近 4096 条完成记录用于幂等重试及状态统计。

`--data-dir` 保存 SQLite 队列、原始包和服务锁，同一目录由一个服务器进程使用。备份时停止服务器，备份整个数据目录即可。
