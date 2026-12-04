<#
.SYNOPSIS
    FoliaNX Switch SD 卡一键安装脚本
.DESCRIPTION
    将 dist/FoliaNX-Switch.zip 解压至指定的 Switch SD 卡盘符，校验 NRO 的 SHA-256，
    并自动准备 <SD卡>:\music 本地曲库目录。
.EXAMPLE
    .\tools\install_to_sd.ps1 -DriveLetter G
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $false)]
    [string]$DriveLetter
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent $PSScriptRoot
$ZipPath = Join-Path $ProjectRoot "dist\FoliaNX-Switch.zip"
$SumsPath = Join-Path $ProjectRoot "dist\SHA256SUMS.txt"

if (-not (Test-Path $ZipPath)) {
    throw "未找到发布包: $ZipPath，请先生成 dist\FoliaNX-Switch.zip。"
}

if ([string]::IsNullOrWhiteSpace($DriveLetter)) {
    $removable = Get-Volume | Where-Object { $_.DriveType -eq 'Removable' -and $_.DriveLetter }
    if ($removable) {
        Write-Host "检测到以下可移动磁盘（Switch SD 卡候选）：" -ForegroundColor Cyan
        $removable | Format-Table DriveLetter, FileSystemLabel, FileSystem, @{Label="SizeGB";Expression={[math]::Round($_.Size/1GB, 1)}} -AutoSize
    }
    $DriveLetter = Read-Host "请输入 Switch SD 卡盘符（例如 E 或 G）"
}

$DriveLetter = $DriveLetter.Trim().TrimEnd(':', '\', '/').ToUpperInvariant()
if ($DriveLetter -notmatch '^[A-Z]$') {
    throw "无效盘符: $DriveLetter"
}

$TargetRoot = "${DriveLetter}:\"
if (-not (Test-Path $TargetRoot)) {
    throw "目标路径不存在: $TargetRoot"
}

Write-Host "正在安装 FoliaNX 到 $TargetRoot ..." -ForegroundColor Cyan
Expand-Archive -Path $ZipPath -DestinationPath $TargetRoot -Force

$MusicDir = Join-Path $TargetRoot "music"
if (-not (Test-Path $MusicDir)) {
    New-Item -ItemType Directory -Path $MusicDir | Out-Null
    Write-Host "已创建本地音乐目录: $MusicDir" -ForegroundColor Green
}

$InstalledNro = Join-Path $TargetRoot "switch\FoliaNX\FoliaNX.nro"
if (-not (Test-Path $InstalledNro)) {
    throw "安装后未找到 NRO 文件: $InstalledNro"
}

$actualHash = (Get-FileHash -Path $InstalledNro -Algorithm SHA256).Hash.ToLowerInvariant()
if (Test-Path $SumsPath) {
    $expectedLine = Get-Content $SumsPath | Where-Object { $_ -match 'FoliaNX\.nro$' } | Select-Object -First 1
    if ($expectedLine) {
        $expectedHash = ($expectedLine -split '\s+')[0].ToLowerInvariant()
        if ($actualHash -ne $expectedHash) {
            throw "SHA-256 校验不匹配！期望 $expectedHash，实际 $actualHash"
        }
        Write-Host "SHA-256 校验通过: $actualHash" -ForegroundColor Green
    }
}

Write-Host "`n安装完成！请安全弹出 SD 卡并在 Switch 应用模式（按住 R 进 hbmenu）启动 FoliaNX。" -ForegroundColor Green
