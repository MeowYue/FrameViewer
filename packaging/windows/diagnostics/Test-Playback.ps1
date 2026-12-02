param([string]$MediaPath)
$ErrorActionPreference = 'Stop'

$package = Split-Path -Parent $PSScriptRoot
$player = Join-Path $package 'FrameViewer.exe'
if (!(Test-Path -LiteralPath $player -PathType Leaf)) {
    throw '请先完整解压 Windows ZIP，再从 FrameViewer.exe 旁边运行 Test-Playback.cmd。'
}
$sample = [string]::IsNullOrWhiteSpace($MediaPath)
if ($sample) {
    $MediaPath = Join-Path $PSScriptRoot 'FrameOrder60.frameview'
    if (!(Test-Path -LiteralPath (Join-Path $PSScriptRoot 'FrameOrder60.mp4') -PathType Leaf)) {
        throw '缺少编号测试片。请完整解压 Windows ZIP。'
    }
}
if (!(Test-Path -LiteralPath $MediaPath -PathType Leaf)) { throw "找不到文件 $MediaPath" }
$MediaPath = (Get-Item -LiteralPath $MediaPath).FullName
$desktop = [Environment]::GetFolderPath('DesktopDirectory')
if (!$desktop -or !(Test-Path -LiteralPath $desktop -PathType Container)) { $desktop = [IO.Path]::GetTempPath() }
$suffix = (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [Guid]::NewGuid().ToString('N').Substring(0, 6)
$session = Join-Path ([IO.Path]::GetTempPath()) "FrameViewer-Playback-$suffix"
$runtime = Join-Path ([IO.Path]::GetTempPath()) "FrameViewer-DiagnosticRuntime-$suffix"
$archive = Join-Path $desktop "FrameViewer-Playback-$suffix.zip"
$null = New-Item -Path $session -ItemType Directory
Write-Host '将依次打开两个窗口。请用相同的显示器、窗口大小和远程连接方式测试这两轮。'
Write-Host '按 Home 回到开头，按空格播放。暂停后按 A，从帧 0 起按住视口单向向右拖。'
if ($sample) {
    Write-Host '片中大数字从 000 递增到 719，全长 12 秒，结尾自动停止。'
} else {
    Write-Host '请关掉播放栏的循环，以免把片尾回到片头看成跳帧。'
}
Write-Host '看到回跳时，可用手机慢动作拍到视频内容和诊断帧号。每轮操作完关闭刚打开的播放器窗口。'
Write-Host "结果 ZIP 将放在 $desktop，里面包含本轮渲染记录、警告、系统显示信息和你输入的观察。"

try {
    $system = [ordered]@{
        started = (Get-Date).ToString('o')
        input = if ($sample) { 'bundled 960x540 H.264 60fps 720 frames' } else { [IO.Path]::GetFileName($MediaPath) }
        session_type = if ($env:SESSIONNAME -match '^RDP-') { 'RDP' } else { 'console or other remote software' }
    }
    try {
        $sha = [Security.Cryptography.SHA256]::Create()
        try {
            $stream = [IO.File]::OpenRead($player)
            try {
                $system.executable_sha256 = [BitConverter]::ToString($sha.ComputeHash($stream)).Replace('-', '')
            } finally { $stream.Dispose() }
        } finally { $sha.Dispose() }
    } catch {
        $system.hash_error = $_.Exception.Message
    }
    try {
        $os = Get-CimInstance Win32_OperatingSystem -OperationTimeoutSec 6
        $system.os = $os | Select-Object Caption, Version, BuildNumber, OSArchitecture
        $system.display = @(Get-CimInstance Win32_VideoController -OperationTimeoutSec 6 |
            Select-Object Name, DriverVersion, CurrentHorizontalResolution, CurrentVerticalResolution, CurrentRefreshRate)
    } catch {
        $system.display_query_error = $_.Exception.Message
    }
    $system | ConvertTo-Json -Depth 4 | Out-File -LiteralPath (Join-Path $session 'system.json') -Encoding utf8

    foreach ($pass in 'default', 'software') {
        $dir = Join-Path $session $pass
        $null = New-Item -Path $dir -ItemType Directory
        $env:FRAMEVIEWER_FRAME_TRACE = Join-Path $dir 'frames.csv'
        $env:FRAMEVIEWER_LOG_DIR = $dir
        $sessionId = (Get-Process -Id $PID).SessionId
        $existing = Get-Process -Name 'FrameViewer' -ErrorAction SilentlyContinue |
            Where-Object { $_.SessionId -eq $sessionId }
        if ($existing) {
            throw '请先在当前 Windows 会话中保存工程并关闭 FrameViewer，再重新运行播放诊断。'
        }
        $env:FRAMEVIEWER_INBOX_DIR = Join-Path $runtime $pass
        $env:FRAMEVIEWER_MCP_BIND = '127.0.0.1'
        $env:FRAMEVIEWER_MCP_PORT = '0'
        $env:FRAMEVIEWER_MCP_READY_FILE = Join-Path $dir 'mcp-ready.json'
        if ($pass -eq 'software') {
            $env:FRAMEVIEWER_SOFTWARE_RENDER = '1'
            Write-Host "`n第二轮   软件画布"
        } else {
            Remove-Item Env:FRAMEVIEWER_SOFTWARE_RENDER -ErrorAction SilentlyContinue
            Write-Host "`n第一轮   默认画布"
        }
        $notes = [ordered]@{ requested_renderer = $pass; started = (Get-Date).ToString('o') }
        try {
            $process = Start-Process -FilePath $player -WorkingDirectory $package -ArgumentList ('"' + $MediaPath + '"') -Wait -PassThru
            $notes.exit_code = $process.ExitCode
            if ($process.ExitCode -ne 0) {
                Write-Warning "播放器退出，代码 $($process.ExitCode)。若 Windows 提示缺少运行库，可运行包里的 vc_redist.x64.exe。"
            }
        } catch {
            $notes.launch_error = $_.Exception.Message
            Write-Warning $notes.launch_error
        }
        Remove-Item -LiteralPath $env:FRAMEVIEWER_MCP_READY_FILE -ErrorAction SilentlyContinue
        $notes.finished = (Get-Date).ToString('o')
        $trace = Get-Item -LiteralPath $env:FRAMEVIEWER_FRAME_TRACE -ErrorAction SilentlyContinue
        $notes.trace_bytes = if ($trace) { $trace.Length } else { 0 }
        if (!$notes.trace_bytes) { Write-Warning '本轮没有记录到画面提交，请把生成的 ZIP 一起发来。' }
        $notes.observation = Read-Host '本轮是否出现回跳？可写下当时帧号、播放或拖动、所用远程软件，也可直接回车'
        $notes | ConvertTo-Json | Out-File -LiteralPath (Join-Path $dir 'trial.json') -Encoding utf8
    }
} catch {
    $_.Exception.Message | Out-File -LiteralPath (Join-Path $session 'error.txt') -Encoding utf8
    Write-Warning $_.Exception.Message
} finally {
    if (Test-Path -LiteralPath $runtime) { Remove-Item -LiteralPath $runtime -Recurse -Force }
}

try {
    Compress-Archive -LiteralPath $session -DestinationPath $archive -CompressionLevel Fastest
} catch {
    Write-Host "压缩失败，已有结果保存在 $session"
    throw
}
Write-Host "`n请发回 $archive"
Remove-Item -LiteralPath $session -Recurse -Force
