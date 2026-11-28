<#
build.ps1 - lucky-page Windows 构建脚本（语义与 scripts/build.sh 对齐；Linux/macOS 仍用 build.sh）

用法（与 build.sh 相同的动作与参数）：
    scripts\build s3 build                # 编译到 build-esp32s3\（首次自动 set-target esp32s3）
    scripts\build s3 flash -p COM5        # 整包烧录（含分区表 + SPIFFS 页面）
    scripts\build s3 appflash -p COM5     # 只 app + 分区表（不动 SPIFFS；素材在独立分区不受影响）
    scripts\build s3 merge-bin            # 合并固件 -> output\lucky-page-esp32s3-<ver>-<ts>.bin
    scripts\build s3 monitor -p COM5      # 串口监控
    scripts\build s3 reconfigure          # 重新配置（新增测试文件后必须跑，见 AGENTS.md 铁律 21）
    scripts\build s3 clean                # 删除 build-esp32s3\
    scripts\build s3-eth build            # Waveshare ESP32-S3-ETH（W5500）：独立 sdkconfig.eth + build-esp32s3-eth\
    scripts\build s3-eth flash -p COM5    # 两个板型的产物可并存，切板不用 fullclean

环境来源（优先级）：参数 > 已有环境变量 > 自动探测常见安装位置；探测不到会报错并提示 -IdfPath / -ToolsPath。
    -IdfPath   ESP-IDF 6.1 根目录（含 tools\idf.py）
    -ToolsPath 工具链根目录（cmake\ninja\xtensa-esp-elf\openocd-esp32\esp-rom-elfs\python）
    -PythonEnv Python venv 目录（缺省取 <ToolsPath>\python\v6.1\venv）
脚本会校验 IDF 版本必须是 6.1.x，拒绝用别的版本构建（本项目按 v6.1 约束写代码）。

执行策略：本机若禁止运行 .ps1，用 scripts\build.cmd 调用（它以 -ExecutionPolicy Bypass 启动本脚本，仅本次进程生效）。

⚠ 本文件必须保存为带 BOM 的 UTF-8：Windows PowerShell 5.1 会把无 BOM 文件按 GBK 解析，中文注释会导致语法错误。
   兼容 Windows PowerShell 5.1 与 PowerShell 7（不要用 7 独有语法）。
#>
[CmdletBinding()]
param(
    [Parameter(Position = 0)]
    [ValidateSet('s3', 'esp32s3', 's3-eth')]
    [string]$Target = 's3',

    [Parameter(Position = 1)]
    [ValidateSet('build', 'flash', 'appflash', 'merge-bin', 'monitor', 'clean', 'reconfigure')]
    [string]$Action = 'build',

    # 与 build.sh 的 `-p PORT` 对齐（别名只留 p：别名不能与参数名同名，PowerShell 不区分大小写）
    [Alias('p')]
    [string]$Port,

    [string]$IdfPath,
    [string]$ToolsPath,
    [string]$PythonEnv,

    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$Rest = @()
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }

$scriptDir = Split-Path -Parent $PSCommandPath
$projectDir = Split-Path -Parent $scriptDir
# 板型变体：s3-eth（Waveshare ESP32-S3-ETH，W5500）→ 独立 sdkconfig.eth / 构建目录；默认板型不变
$variant = ''
if ($Target -eq 's3-eth') { $variant = 'eth' }
$suffix = ''
if ($variant) { $suffix = "-$variant" }
$buildDir = Join-Path $projectDir "build-esp32s3$suffix"
$outputDir = Join-Path $projectDir 'output'
$idfVersion = '6.1'   # 本项目约定的 ESP-IDF 大版本（与 build.sh / AGENTS.md 一致）
if ($variant) {
    # 变体用自己的 sdkconfig 文件（首次由 sdkconfig.defaults + sdkconfig.defaults.<变体> 生成）。
    # ⚠ IDF 6.1 只认 CMake 变量 SDKCONFIG（-DSDKCONFIG=），**不读同名环境变量**；只导出环境变量的
    #   后果是变体构建改写默认板型的 sdkconfig（本机真踩到）。SDKCONFIG_DEFAULTS 环境变量则是读的。
    $env:SDKCONFIG_DEFAULTS = "$(Join-Path $projectDir 'sdkconfig.defaults');$(Join-Path $projectDir "sdkconfig.defaults.$variant")"
    $sdkconfigArgs = @("-DSDKCONFIG=$(Join-Path $projectDir "sdkconfig.$variant")")
} else {
    $sdkconfigArgs = @()
}

# clean 不依赖工具链
if ($Action -eq 'clean') {
    if (Test-Path $buildDir) {
        Remove-Item -Recurse -Force $buildDir
        Write-Output "已删除 $buildDir"
    } else {
        Write-Output "$buildDir 不存在，无需清理"
    }
    exit 0
}

# ---------------------------------------------------------------------------
# 环境：参数 > 环境变量 > 自动探测
# ---------------------------------------------------------------------------
function Find-FirstExisting([string[]]$candidates) {
    foreach ($c in $candidates) {
        if ($c -and (Test-Path -LiteralPath $c)) { return (Resolve-Path -LiteralPath $c).Path }
    }
    return $null
}

# 目录名 → 可比较的版本键：取开头的数字段，每段补零到 6 位（不用 [version]：它要求至少两段，
# 而 esp-rom-elfs\20241011 这种单段日期会抛异常）。"15.2.0_20251204" → "000015.000002.000000"
function ConvertTo-VersionKey([string]$name) {
    $m = [regex]::Match($name, '\d+(\.\d+)*')
    if (-not $m.Success) { return '' }
    return ((($m.Value -split '\.') | ForEach-Object { '{0:D6}' -f [int]$_ }) -join '.')
}

# 在 "<工具>\<版本>" 下取版本最高的目录（本机若装了多个版本也能工作）
function Get-LatestToolDir([string]$toolRoot, [string]$what) {
    if (-not (Test-Path -LiteralPath $toolRoot)) {
        throw "找不到 $what 的工具目录：$toolRoot（请用 -ToolsPath 指定工具链根目录）"
    }
    $dirs = Get-ChildItem -LiteralPath $toolRoot -Directory | Where-Object { $_.Name -match '\d' }
    if (-not $dirs) { throw "工具目录里没有版本子目录：$toolRoot" }
    $best = $dirs | Sort-Object -Property @{ Expression = { ConvertTo-VersionKey $_.Name } } -Descending | Select-Object -First 1
    return $best.FullName
}

if (-not $IdfPath) {
    $IdfPath = Find-FirstExisting @(
        $env:IDF_PATH,
        (Join-Path $HOME '.espressif\v6.1\esp-idf'),
        (Join-Path $HOME 'esp\v6.1\esp-idf'),
        'F:\esp\v6.1\esp-idf',
        'C:\esp\v6.1\esp-idf',
        'C:\Espressif\frameworks\esp-idf-v6.1'
    )
}
if (-not $IdfPath -or -not (Test-Path -LiteralPath (Join-Path $IdfPath 'tools\idf.py'))) {
    throw "找不到 ESP-IDF $idfVersion（需包含 tools\idf.py）。请用 -IdfPath 指定，例如 F:\esp\v6.1\esp-idf"
}
$idfPy = Join-Path $IdfPath 'tools\idf.py'

# 版本闸门：本项目按 v6.1 写代码与依赖（cJSON 组件化、UART/GPIO 独立组件），拒绝其它版本。
# 版本来源优先级：esp_idf_version.h（任何安装方式都有）> version.txt（发行包才有，git 检出没有）> git describe
function Get-IdfVersion([string]$root) {
    $hdr = Join-Path $root 'components\esp_common\include\esp_idf_version.h'
    if (Test-Path -LiteralPath $hdr) {
        $h = Get-Content -LiteralPath $hdr -Raw
        $maj = [regex]::Match($h, '#define\s+ESP_IDF_VERSION_MAJOR\s+(\d+)').Groups[1].Value
        $min = [regex]::Match($h, '#define\s+ESP_IDF_VERSION_MINOR\s+(\d+)').Groups[1].Value
        $pat = [regex]::Match($h, '#define\s+ESP_IDF_VERSION_PATCH\s+(\d+)').Groups[1].Value
        if ($maj -ne '' -and $min -ne '' -and $pat -ne '') { return "v$maj.$min.$pat" }
    }
    $vf = Join-Path $root 'version.txt'
    if (Test-Path -LiteralPath $vf) {
        $t = (Get-Content -LiteralPath $vf -Raw).Trim()
        if ($t) { return $t }
    }
    $gitDir = Join-Path $root '.git'
    if (Test-Path -LiteralPath $gitDir) {
        $d = (& git -C $root describe --tags 2>$null | Select-Object -First 1)
        if ($d) { return "$d".Trim() }
    }
    return $null
}
$idfVerText = Get-IdfVersion $IdfPath
if (-not $idfVerText) { throw "无法识别 ESP-IDF 版本（$IdfPath 下既没有 esp_idf_version.h 也没有 version.txt）" }
if ($idfVerText -notmatch "^v$([regex]::Escape($idfVersion))(?:\.|$)") {
    throw "ESP-IDF 版本不符：$IdfPath 是 $idfVerText，本项目需要 v$idfVersion.x。请用 -IdfPath 指向 $idfVersion 安装。"
}

if (-not $ToolsPath) {
    $ToolsPath = Find-FirstExisting @(
        $env:IDF_TOOLS_PATH,
        (Join-Path $HOME '.espressif\tools'),
        'F:\Espressif\tools',
        'C:\Espressif\tools'
    )
}
if (-not $ToolsPath) {
    throw "找不到工具链根目录（cmake\ninja\xtensa-esp-elf…）。请用 -ToolsPath 指定，例如 F:\Espressif\tools"
}

if (-not $PythonEnv) {
    $PythonEnv = Find-FirstExisting @(
        $env:IDF_PYTHON_ENV_PATH,
        (Join-Path $ToolsPath ("python\v$idfVersion\venv")),
        (Join-Path $ToolsPath ("python_env\idf$idfVersion" + '_py3.11_env'))
    )
}
if (-not $PythonEnv) {
    throw "找不到 ESP-IDF 的 Python venv。请用 -PythonEnv 指定（含 Scripts\python.exe 的目录）"
}
$python = Join-Path $PythonEnv 'Scripts\python.exe'
if (-not (Test-Path -LiteralPath $python)) { throw "venv 里没有 python.exe：$python" }

# 各工具 bin 目录（Windows 安装器布局：<工具>\<版本>\...）
$cmakeBin   = Join-Path (Get-LatestToolDir (Join-Path $ToolsPath 'cmake') 'cmake') 'bin'
$ninjaDir   = Get-LatestToolDir (Join-Path $ToolsPath 'ninja') 'ninja'
$xtensaBin  = Join-Path (Get-LatestToolDir (Join-Path $ToolsPath 'xtensa-esp-elf') 'xtensa-esp-elf') 'xtensa-esp-elf\bin'
$openocdBin = Join-Path (Get-LatestToolDir (Join-Path $ToolsPath 'openocd-esp32') 'openocd-esp32') 'openocd-esp32\bin'
$romElfDir  = Get-LatestToolDir (Join-Path $ToolsPath 'esp-rom-elfs') 'esp-rom-elfs'
foreach ($pair in @(@($cmakeBin, 'cmake.exe'), @($ninjaDir, 'ninja.exe'), @($xtensaBin, 'xtensa-esp32s3-elf-g++.exe'))) {
    if (-not (Test-Path -LiteralPath (Join-Path $pair[0] $pair[1]))) {
        throw "工具链不完整：缺少 $(Join-Path $pair[0] $pair[1])（请检查 -ToolsPath）"
    }
}

# 与 build.sh 相同的环境变量（v6 要求手工导出环境必须带 ESP_IDF_VERSION，否则 Kconfig 展开失败）
$env:IDF_TOOLS_PATH = $ToolsPath
$env:IDF_PATH = $IdfPath
$env:IDF_PYTHON_ENV_PATH = $PythonEnv
$env:ESP_IDF_VERSION = $idfVersion
$env:ESP_ROM_ELF_DIR = $romElfDir
$env:IDF_COMPONENT_CHECK_NEWER_VERSIONS = '0'   # 组件管理器不联网查新（与 build.sh 一致）
$env:PYTHONUTF8 = '1'
$env:PATH = "$cmakeBin;$xtensaBin;$ninjaDir;$openocdBin;$PythonEnv\Scripts;$IdfPath\tools;$env:PATH"

Write-Output "ESP-IDF : $IdfPath ($idfVerText)"
Write-Output "工具链  : $ToolsPath"
Write-Output "Python  : $python"
Write-Output "动作    : $Action$(if ($Port) { "  端口 $Port" })  构建目录 $buildDir"

# ---------------------------------------------------------------------------
# 调用 idf.py（-C 固定项目目录；非零退出码立即向上传递，避免失败被后续步骤掩盖）
# ---------------------------------------------------------------------------
function Invoke-Idf([string[]]$IdfArgs) {
    & $python $idfPy -B $buildDir @sdkconfigArgs @IdfArgs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$portArgs = @()
if ($Port) { $portArgs = @('-p', $Port) }

if ($Action -eq 'monitor') {
    Invoke-Idf ($portArgs + @('monitor') + $Rest)
    exit 0
}

# 首次构建：必须先 set-target，否则 idf.py 默认 esp32 经典版（GPIO_NUM_43 都不存在，满屏编译错）
if (-not (Test-Path -LiteralPath (Join-Path $buildDir 'build.ninja'))) {
    Write-Output "首次构建 $buildDir（可能需要联网拉取组件元数据）..."
    Invoke-Idf @('set-target', 'esp32s3')
} else {
    Write-Output "增量构建: $buildDir"
}

if ($Action -eq 'reconfigure') {
    Invoke-Idf (@('reconfigure') + $Rest)
    exit 0
}

if ($Action -eq 'merge-bin') {
    Invoke-Idf (@('build') + $Rest)
    # 版本号取自 CMakeLists 的 project(lucky-page VERSION x.y.z)（与 build.sh 一致）
    $cmakeText = Get-Content -LiteralPath (Join-Path $projectDir 'CMakeLists.txt') -Raw
    $m = [regex]::Match($cmakeText, 'project\(lucky-page\s+VERSION\s+([0-9.]+)')
    if (-not $m.Success) { throw '无法从 CMakeLists.txt 解析版本号（project(lucky-page VERSION …)）' }
    $stamp = Get-Date -Format 'yyyyMMddHHmmss'
    New-Item -ItemType Directory -Force -Path $outputDir | Out-Null
    $out = Join-Path $outputDir ("lucky-page-esp32s3{0}-{1}-{2}.bin" -f $suffix, $m.Groups[1].Value, $stamp)
    Invoke-Idf (@('merge-bin', '--output', $out) + $Rest)
    Write-Output "固件已合并: $out"
    exit 0
}

# build / flash / appflash
$idfAction = @($Action)
if ($Action -eq 'appflash') { $idfAction = @('partition-table-flash', 'app-flash') }
Invoke-Idf ($portArgs + $idfAction + $Rest)
