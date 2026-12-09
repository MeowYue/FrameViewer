# FrameViewer 审阅发布小客户端

使用 Python 3.9 或更新版本即可运行，无需安装播放器或第三方 Python 包。在解压目录运行下面的命令。Windows 可将 `python3` 换为 `py -3`。

```sh
python3 tools/frameviewer_review.py receivers --server 192.168.1.20
python3 tools/frameviewer_review.py pack shot.frameview --note "请看第 31 帧的手腕弧线" -o shot.frameviewpkg
python3 tools/frameviewer_review.py send shot.frameviewpkg --server 192.168.1.20 --target-id RECEIVER_UUID
```

将服务器地址换成自己的内网或 VPN 地址，从返回的电脑列表中选中目标，把 `RECEIVER_UUID` 换成该行的 `receiver_id`。已经登记的离线电脑也可以收件，等它再次连接便会领取。旧版接收端只有 IP 时使用 `--target 接收端IP`。按名称查找需要支持接收端目录的交换服务器。

发送与查询使用同一服务器令牌。交互运行时可在隐藏提示中输入，自动化可使用环境变量 `FRAMEVIEWER_EXCHANGE_TOKEN` 或 `--token-file` 传入私有文件的路径。执行 `pack` 时可用一个已有工程，也可用若干视频、图片作为输入。输出包内含原始素材。成功回执中的 `review_id` 用于核对服务器记录。

[格式规范和更多示例](docs/review-package.md) · [清单 JSON Schema](docs/review-package.schema.json)
