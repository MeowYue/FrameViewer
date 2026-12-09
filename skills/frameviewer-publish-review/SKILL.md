---
name: frameviewer-publish-review
description: 使用 FrameViewer 交换服务器查询可接收审阅的电脑，或将动画、对比工程和原片打包投递给选中的审阅机。适用于“谁在这台服务器上”和“动画做完发给我审阅”等请求。
---

# FrameViewer 审阅发布

使用用户指定的交换服务器。若已有连接，复用其地址和凭据。缺少地址时询问服务器 IP，可带端口。默认端口为 45782。服务面向可信内网或 VPN，认证用共享的交换服务器 Token。让用户通过环境变量 `FRAMEVIEWER_EXCHANGE_TOKEN` 或私有令牌文件提供凭据，避免把令牌写入对话、工程、命令行参数或输出。

## 查找接收电脑

在已配置的交换服务器 MCP 调用 `list_receivers`。也可用随技能附带的 `scripts/frameviewer_review.py`，需要 Python 3.9 或更新版本。下面的脚本路径相对于本 `SKILL.md` 的目录，从其他工作目录运行时使用脚本的完整路径。在 Windows 上可用 `py -3`，Windows 部署包还可用 `Review-Client.cmd` 替代解释器和脚本名。

```sh
python3 scripts/frameviewer_review.py receivers --server SERVER
```

向用户列出电脑名和在线状态，重名时带上地址或 ID 以便区分。目录包含向该服务器登记过的设备，已经离线的机器仍可排队收件。目录为空时，提示用户在接收机的「关于 → 审阅交换服务器」连接同一台服务器。旧版接收端可能只有 IP。如果用户选中了没有 `receiver_id` 的旧端，使用目录中的 `ip`，发送参数改为 `--target IP`。

仅询问“有谁”时到此结束。如果用户明确指定了可唯一识别的电脑，可直接使用它的 `receiver_id`。用户只说“发给我”且有多种可能时，列出候选并询问目标。电脑名可以自定义，不能据此证明它属于当前用户。切勿猜测接收人的 IP。

## 发布

已有 `.frameviewpkg` 可以直接发送。已有 `.frameview` 工程则将它作为打包输入，保留布局、工程帧率、批注和播放设置。只有媒体文件时可一起打包，有指定的工程帧率或审阅备注时用 `--fps`、`--note` 传入。只包含本次送审需要的原片。

```sh
python3 scripts/frameviewer_review.py pack shot.frameview -o shot-v3.frameviewpkg
python3 scripts/frameviewer_review.py send shot-v3.frameviewpkg --server SERVER --target-id RECEIVER_UUID --request-id DELIVERY_UUID
```

每次新的投递生成一个 UUID 用作 `DELIVERY_UUID`。遇到超时，可用同一个 ID、目标和原包重试，避免重复入队。若仍无确认，报告投递状态未确认。收到回执后，报告电脑名和 `review_id`。回执表示服务器收到了包，不能证明对方已经打开看过。

如需发布已在桌面标签里打开且有未保存修改的工程，可用桌面 MCP 的 `send_review` 将该标签的当前快照发往同一交换服务器和选中的 `target_id`。交换服务器只保管已提交的审阅包。需要读接收端当前尚未保存的笔迹或文字时，单独直连该桌面的 MCP，使用该播放器自己的凭据。
