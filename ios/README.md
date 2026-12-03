# FrameViewer iPhone 审阅

用 Xcode 打开 [FrameViewerMobile.xcodeproj](FrameViewerMobile.xcodeproj)，选择 `FrameViewerMobile` scheme。应用面向 iPhone，最低系统版本为 iOS 17，使用 SwiftUI、AVFoundation 和系统 zlib。

## 运行与签名

- **展开内屏**　在 Xcode 27.2 中选择安装了 iOS 27.2 运行时的 iPhone Duo 模拟器，运行应用并将模拟设备切至展开状态。横持审片时画布和右侧工具并排，竖持时画布在上，时间线和工具在下。
- **真机开发签名**　在 Xcode 的 `FrameViewerMobile` target 中打开 **Signing & Capabilities**，启用 **Automatically manage signing**，选择自己的开发 Team 和该团队可用的 Bundle Identifier，再选择连接的 iPhone 运行。工程未预置开发团队。模拟器可以直接运行。

## 选稿与打开

1. 首次打开直接进入连接页。填写 0.7 或更新版本的交换服务器地址、服务器令牌，以及想镜像的桌面审阅机 IP，点「连接服务器」。桌面「关于 → 审阅交换服务器」可复制该 IP。首次连接局域网时，在 iPhone 上允许访问本地网络。
2. 验证成功后显示稿件列表，列出服务器记录的提交时间。点稿件即开始下载，校验完成后自动打开播放器。已下载的稿件会立即从本机打开。需要看包大小、来源或已下载工程的备注时，点稿件旁的信息按钮。
3. 下次启动直接进入上次连接的列表。服务器离线时，之前从该服务器下载给这台审阅机的工程和原片仍可打开。要更换服务器、令牌或审阅机 IP，使用列表的连接设置。

交换服务器默认端口为 `45782`。可通过可信局域网 HTTP、加密 VPN 或配置可信证书的 HTTPS 连接。服务器令牌保存在系统钥匙串。镜像列表收录经该服务器发送给目标审阅机的原包，手机和桌面可按任意顺序收件。升级前服务器已清除的历史原包需要制作端重新投递。[服务器镜像与保留规则](../exchange/README.md)

## 播放、批注与发回

横向使用展开的内屏时，左侧是画布及下方工程时间线，右侧是播放、单帧步进和批注工具。「查看」工具支持在画布左右拖动逐帧检查。一次步进对应一个工程帧，各素材按自己的显示时间戳、入出点和偏移对齐。素材的解码支持取决于设备的 AVFoundation。

轻点当前帧旁的倍速可选预设，也可输入 0.1 到 8 之间的自定义值，播放中调整立即生效。在进度条下方拖选起止帧设置局部倍速，轻点已有色条可修改或移除。蓝绿色表示慢放，琥珀色到红棕色表示快放。各区间含首尾帧，互不重叠，保留原来的时间线宽度。区间的实际播放速度等于全局倍速乘以局部倍速。调整结果随批注保存在本机工程，也包含在发回制作端的审阅包内。

点顶栏的「检查器」可以收起工具，再点一次展开。横持收起后画布占满可用宽度，播放、前一帧和后一帧留在时间线旁。竖持时同一个按钮控制画布下方的工具区。应用会记住上次的选择。

在右侧选择画笔或文字，再在画布上落笔或点选文字位置。可以调整颜色、线宽和字号，也可跳到已有批注的帧。笔划和文字随编辑保存在本机工程中。

点「发回」，核对**制作端收件 IP**，可选填本次审阅标题。应用会优先使用此前为同一来源确认的回传地址，其次使用服务器记录的提交来源地址。通过代理或代发机提交时，可手动改为制作机 IP。保持应用在前台，直到交换服务器返回新的 `review_id`。制作端上线收件后，打开这份包含原片、工程备注和批注的新包，或用桌面播放器 MCP 在打开的工程上读取逐帧笔迹和文字。

## 验证

端到端测试需要专用的 iPhone Duo 模拟器和展开的内屏。先按[桌面端构建说明](../README.md#macos-构建)配置启用了测试的 `build` 目录，再从仓库根目录生成两段带帧号的测试视频。将 `duo_id` 换成该模拟器的 UUID。

```sh
cmake --build build --config Release --target review_media
xcrun simctl list devices available
duo_id="替换为 iPhone Duo 模拟器的 UUID"
qa_dir="$(mktemp -d)"
python3 tests/ios_mirror_test.py "$duo_id" build/test-media/frame24.mp4 \
  --reference build/test-media/frame60.mp4 \
  --check-arrivals --result "$qa_dir/FrameViewerMobile.xcresult"
open "$qa_dir/FrameViewerMobile.xcresult"
```

脚本在 Mac 回环地址启动临时交换服务器，在同一台 Duo 模拟器上用独立的测试应用验证首次连接、错误令牌、切换收件 IP、离线重开和恢复联网。它还把两条不同帧率的素材打进同一个 24 fps 工程，验证点稿即开、并排逐帧、拖选局部倍速、重叠限制、收起检查器和批注回传。回传后会核对原片的每个字节、工程备注、全局与局部倍速，以及同一帧的笔迹和文字。`--check-arrivals` 还会覆盖新稿到达、列表翻页和下载校验失败后的重试。

包格式与播放时钟也能在 Mac 上独立验证。以下命令分别核对 Python 与 Swift 的工程包往返，以及实际 AVPlayer 的混合帧率定位和同步播放。

```sh
python3 tests/ios_package_test.py
python3 tests/ios_timeline_test.py
```

若要检查横竖屏连续性，加上 `--manual-portrait`。按终端提示将已展开的 Duo 内屏转为竖向，再恢复横向。测试会核对帧号、画布与工具的相对位置，并将两种方向的内屏截图保存到测试结果。
