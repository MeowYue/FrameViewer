# 在 Windows x64 部署 FrameViewer 审阅交换服务器

给接手部署的 Codex：用 `FrameViewer-exchange-windows-x64.zip` 在目标 Windows 机器上运行服务，并完成一次“目标离线时入队，上线后进入播放器审阅列表”的交付验证。ZIP 自带 x64 Python 标准库和运行时。下面命令可用于 Windows PowerShell 5.1，在部署账户下执行。

## 1. 确认机器、文件和现有服务

```powershell
$os = Get-CimInstance Win32_OperatingSystem
$os | Select-Object Caption, OSArchitecture
Get-CimInstance Win32_Processor | Select-Object Name, Architecture  # x64 的 Architecture 为 9
Get-NetIPConfiguration | Select-Object InterfaceAlias, IPv4Address, IPv6Address
Get-NetConnectionProfile | Select-Object InterfaceAlias, NetworkCategory
Get-NetTCPConnection -State Listen -LocalPort 45782 -ErrorAction SilentlyContinue |
    Select-Object LocalAddress, LocalPort, OwningProcess
Get-ScheduledTask | Where-Object TaskName -like '*FrameViewer*' | Select-Object TaskPath, TaskName, State
```

根据绑定网卡、现有监听进程的实际路径和计划任务确认是否已有服务。已有部署先记录运行账户、程序目录、端口、数据目录、令牌来源以及防火墙规则，再按第 6 节升级。若端口由其他服务占用，选一个空闲端口并同步修改各端配置。

从私有仓库对应的成功构建或交接方获得 Windows x64 部署 ZIP 和 SHA-256。GitHub Actions 的 `FrameViewer-exchange-windows-x64` 构建产物就是部署 ZIP，根目录包含 `Start-Exchange.cmd` 和 `runtime\python.exe`。可用该产物的 SHA-256 与下载文件核对。将示例变量改为现场值。

```powershell
$zip = Join-Path $env:USERPROFILE 'Downloads\FrameViewer-exchange-windows-x64.zip'
$expected = (Read-Host '输入交接方或构建记录中的部署 ZIP SHA-256').Trim()
$hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $zip).Hash
if ($expected -notmatch '^[a-fA-F0-9]{64}$' -or $hash -ne $expected) { throw '部署 ZIP 校验失败' }
$appDir = Join-Path $env:LOCALAPPDATA ('FrameViewer Exchange\releases\' + $hash.Substring(0,12))
if (Test-Path -LiteralPath $appDir) { throw '请核对已有程序目录，首次安装应使用新目录' }
Expand-Archive -LiteralPath $zip -DestinationPath $appDir
$python = Join-Path $appDir 'runtime\python.exe'
$server = Join-Path $appDir 'exchange\server.py'
& $python -c "import platform, ssl, sqlite3; print(platform.machine(), ssl.OPENSSL_VERSION, sqlite3.sqlite_version)"
if ($LASTEXITCODE -ne 0) { throw '随包运行时检查失败' }
```

## 2. 绑定地址，首次启动

选收、发两端均可到达的**本机静态 LAN 或 VPN IP**。示例使用 IPv4。目标机地址稍后从接收播放器读取，服务器和接收机分别填写各自的地址。

```powershell
$serverIp = '192.168.1.20'   # 换成本机对应网卡 IP
$port = 45782
$null = Get-NetIPAddress -IPAddress $serverIp -ErrorAction Stop
$base = ([System.UriBuilder]::new('http', $serverIp, $port)).Uri.AbsoluteUri.TrimEnd('/')
$dataDir = Join-Path $env:USERPROFILE '.frameviewer-exchange'
$tokenFile = Join-Path $dataDir 'exchange.token'
& (Join-Path $appDir 'Start-Exchange.cmd') --bind $serverIp --port $port --data-dir "$dataDir"
```

这个命令在前台运行，另开同一账户的 PowerShell 做下面的检查，沿用 `$appDir`、`$serverIp`、`$port`、`$base`、`$dataDir` 和 `$tokenFile` 的实际值。启动器也接受 `--help`。无参数启动默认监听 `0.0.0.0:45782`，默认数据目录为当前运行账户的 `~\.frameviewer-exchange`。需要大容量卷时，把 `--data-dir` 指向该账户可读写的本地专用目录，放在解压目录以外。上传预留、待收包和签收后保留的原包共用 64 GiB 默认额度，可用 `--quota-gib` 调整。额度用完会拒绝新预留，已收原包仍可下载。

首次启动会在数据目录生成 `exchange.token`。保留原令牌，检查目录的 NTFS 权限仅授予部署账户和必要管理员。通过已约定的私密渠道向两端交付令牌。聊天、终端输出、命令参数、日志和 URL 只写令牌文件路径。已有部署使用 `--token-file` 或环境变量 `FRAMEVIEWER_EXCHANGE_TOKEN` 时沿用原来源，验证命令从同一来源在进程内读取令牌。

HTTP 适合可信局域网或加密 VPN。需要 HTTPS 时给启动参数增加 `--tls-cert "证书链.pem" --tls-key "私钥.pem"`，沿用到自启动任务，并将 `$base` 的协议改为 `https`。证书的 IP SAN 须包含连接用的服务器 IP，发送端与接收端都要信任其签发方。

## 3. 验证状态与授权

浏览器打开 `$base/`，例如 `http://192.168.1.20:45782/`，输入交换令牌后查看队列、最近投递和接收端。用下列命令验证受保护接口。成功时输出无授权的 `401` 以及已授权请求的 `ip`。

```powershell
$url = "$base/v1/whoami"
try {
    $r = Invoke-WebRequest -UseBasicParsing -Uri $url -MaximumRedirection 0 -TimeoutSec 5 -ErrorAction Stop
    $code = [int]$r.StatusCode
} catch {
    if ($null -eq $_.Exception.Response) { throw }
    $code = [int]$_.Exception.Response.StatusCode
}
if ($code -ne 401) { throw "预期无授权返回 401，实际为 $code" }
$code
$headers = @{ Authorization = 'Bearer ' + (Get-Content -LiteralPath $tokenFile -Raw).Trim() }
try {
    (Invoke-RestMethod -Uri $url -Headers $headers -MaximumRedirection 0 -TimeoutSec 5).ip
} finally { Remove-Variable headers }
```

在接收机运行 `Test-NetConnection -ComputerName $serverIp -Port $port`。若本机测试正常、其他机器不可达，先检查所选地址、路由、VPN 和现有入站规则。**需要新增规则且已有管理员授权时**，在提升权限的 PowerShell 中只放行部署使用的程序、端口、网卡和受信网段。示例适用于已核实为 Private 的网卡，CIDR 换成实际授权范围。组织管理的域网络沿用管理员批准的配置。

```powershell
$ifAlias = (Get-NetIPAddress -IPAddress $serverIp -ErrorAction Stop).InterfaceAlias
$trusted = '192.168.1.0/24'  # 换成批准的 LAN/VPN CIDR 或客户端 IP
if ((Get-NetConnectionProfile -InterfaceAlias $ifAlias).NetworkCategory -ne 'Private') {
    throw '此示例只适用于 Private 配置文件'
}
$ruleName = "FrameViewer-Exchange-$port"
New-NetFirewallRule -Name $ruleName -DisplayName "FrameViewer Exchange $port" -Direction Inbound -Action Allow `
    -Profile Private -InterfaceAlias $ifAlias -LocalAddress $serverIp -RemoteAddress $trusted `
    -Protocol TCP -LocalPort $port -Program (Join-Path $appDir 'runtime\python.exe')
```

## 4. 发送和收件验收

1. 在可收件的 FrameViewer 上打开「关于 → 审阅交换服务器」，填服务器地址、服务器令牌，勾选接收并应用。复制显示的**本机收件 IP** 给发送端。这是服务器从 TCP 连接实际看到的源 IP。若两台机器经 NAT 共用一个源 IP，给它们配置服务器可见的独立 VPN 地址。记录目标 IP 后，在这台测试播放器暂时关闭交换收件并应用，保留当前工程。
2. 在发送端任选下面一种方式投递，记下 `review_id`。状态页应先显示这条审阅已经排队（`queued`）。
3. 重新启用接收播放器的交换收件。打开其右上角审阅列表，看到新条目后检查工程能打开、视频能解码。在网页上按标题和目标 IP 找到这条记录，确认已变为「已送达」。需要按 ID 精确核对时，用交换令牌请求 `GET /v1/status`，在响应的 `reviews` 数组中检查对应 `review_id` 的 `status` 为 `delivered`。如果现场暂时没有接收机，交接时记录该 ID 和 `queued`，明确注明跨机送达待验。

4. 在手机镜像里选择同一服务器和桌面目标 IP，核对该条目的提交时间，再下载并打开。也可用交换令牌请求 `GET /v1/mirror/reviews?target_ip=<目标IP>` 查找对应 ID，通过 `GET /v1/mirror/<review_id>/package?target_ip=<目标IP>` 取包并核对列表内的 SHA-256。桌面签收后原包仍可获取。镜像只能读取经此服务器提交的审阅，持有服务器令牌的客户端可以选择任一收件 IP。
5. 需要验收手机批注回传时，打开手机保存后的工程包并投递到制作机收件 IP。确认或修改由首次提交 TCP 来源地址预填的目标，代发机、代理和旧记录可能需要手动填写。收到新 `review_id` 后，在制作端开包检查批注。

**播放器 MCP。** 让 Agent 在发送方播放器上调用 `send_review`。三个路由字段为服务器地址 `server_ip`、服务器令牌 `server_token`、接收机 IP `target_ip`。可在发送方的「关于 → 审阅交换服务器」预存同一地址的令牌，Agent 即可省略 `server_token`。例如工具参数可以是 `{"server_ip":"192.168.1.20:45782","target_ip":"192.168.1.35","title":"走路镜头复核"}`。可指定 `tab_id` 选择要发的标签。

**无播放器的 Python 客户端。** 在有原始素材的 Windows 机器解压同一份部署包，设置 `$appDir` 为该机的解压目录，`$base` 为服务器地址。传工程会把所引用的原片一起打包，也可以直接传一段或多段视频。令牌由发送方终端隐藏输入，非交互环境用 `--token-file` 传私密文件路径。

```powershell
$client = Join-Path $appDir 'Review-Client.cmd'
$targetIp = '192.168.1.35'  # 换成播放器显示的本机收件 IP
$package = Join-Path $env:TEMP '镜头 A 验收.frameviewpkg'
& $client pack 'D:\动画素材\镜头 A.mp4' -o "$package" --title '镜头 A 验收'
if ($LASTEXITCODE -ne 0) { throw '打包失败' }
$requestId = [guid]::NewGuid().ToString()
& $client send "$package" --server "$base" --target $targetIp --request-id $requestId
```

在同一包的一次投递中，重试使用相同 `$requestId` 和相同文件。直接连接交换服务器 MCP 时使用 `$base/mcp`，认证为 HTTP Bearer。工具 `get_review_kit` 的 `part` 可取 `format`、`schema`、`python`。工具 `submit_review` 接受目标 IP、标题和确切字节数，返回同源二进制上传路径。在解压根目录可查阅接口说明 `exchange/README.md`、完整包体规范 `docs/review-package.md` 和清单结构 `docs/review-package.schema.json`。

**交接给制作端 Agent。** 投递和查看反馈各自有一套连接信息。审阅者在播放器里打开已收工程后，从「关于 → MCP 连接」选择制作机可达的 LAN/VPN 地址，并私下分享该页的播放器访问令牌。制作端直连这个地址（默认端口 `45781`），用 `list_tabs`、`list_annotations` 和 `capture_viewport` 读取刚完成的批注和对应画面。记录两端连通性时，分别验证交换服务器的投递端口与审阅播放器的直连端口。

## 5. 需要登录后常驻时，注册计划任务

先在状态页确认无上传，回到前台服务器按 Ctrl+C，等待该监听端口释放。以下示例将服务注册为**当前部署用户登录时启动**，随后立即运行一次。使用原账户、相同数据目录和原有启动参数。任务直接调用内置运行时，工作目录固定为发布目录。使用单独令牌文件或 TLS 时，执行注册命令前在 `$arguments` 中补上原有文件参数。持续跨注销、登录前运行的服务器，使用现场已配置的服务账户和运行策略。[Windows 计划任务操作](https://learn.microsoft.com/en-us/powershell/module/scheduledtasks/new-scheduledtaskaction)

```powershell
$name = 'FrameViewer Review Exchange'
$account = [Security.Principal.WindowsIdentity]::GetCurrent().Name
if (Get-ScheduledTask -TaskName $name -ErrorAction SilentlyContinue) { throw '存在同名任务，请核对后更新' }
$python = Join-Path $appDir 'runtime\python.exe'
$server = Join-Path $appDir 'exchange\server.py'
$arguments = '-X utf8 "{0}" --bind "{1}" --port {2} --data-dir "{3}"' -f $server,$serverIp,$port,$dataDir
$action = New-ScheduledTaskAction -Execute $python -Argument $arguments -WorkingDirectory $appDir
$trigger = New-ScheduledTaskTrigger -AtLogOn -User $account
$principal = New-ScheduledTaskPrincipal -UserId $account -LogonType Interactive -RunLevel Limited
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew `
    -RestartCount 3 -RestartInterval (New-TimeSpan -Minutes 1) -StartWhenAvailable
Register-ScheduledTask -TaskName $name -Action $action -Trigger $trigger -Principal $principal -Settings $settings
Start-ScheduledTask -TaskName $name
Get-ScheduledTask -TaskName $name | Select-Object TaskName,State
```

任务运行后重做第 3 节授权检查，核实监听 PID 的程序路径。使用自定义数据目录时，确认任务账户对该目录有写权限。

## 6. 升级、回滚和交接

- **升级前**记录原发布目录、任务账户、绑定参数、令牌来源以及防火墙规则名。选无活动上传的时段停止前台服务或使用 `Stop-ScheduledTask -TaskName $name`。确认指定端口的旧进程已退出。在同一账户的私密备份位置复制整个数据目录，包括数据库、包和令牌文件。自定义令牌、证书私钥按原有保密方式备份。
- **升级**另选新目录解压并校验新版，把启动命令或原任务的 Action 指向新的运行时、脚本和工作目录，保持原来的数据目录。例如使用新版路径生成第 5 节的 `$action` 后执行 `Set-ScheduledTask -TaskName $name -Action $action`。防火墙若限制了程序路径，按同一授权范围将该条规则的程序更新为新版的 `runtime\python.exe`。启动一个实例，用原令牌验证仍可访问，核对原有的待收 ID 和离线交付。
- **回滚**停新版并保留当前数据快照，把任务和程序路径规则切回原发布目录。启用镜像后，旧版服务器会在启动时删除已经签收的原包。回滚到这种版本时，为旧程序使用独立目录和升级前的备份，保管新版数据目录以便恢复镜像和核对期间新增的审阅。
- **交接报告**填写包 SHA-256、运行账户、发布目录和数据目录、实际绑定的服务器 IP/端口、状态页和 MCP URL、认证检测结果、验收 `review_id` 与状态、是否启用了自启动、实际的防火墙范围。令牌只记录来源和私密交付方式。
