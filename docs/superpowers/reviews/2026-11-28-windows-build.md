# 评审 43：Windows 版构建脚本（scripts/build.ps1 + build.cmd）

日期：2026-11-28 · 结果：**通过**（真实首次构建 + merge-bin + reconfigure 均在本机跑通；烧录/监控无设备未验）
关联：评审 42（同日；那次所有编译都是手工导出环境跑的，这个脚本把那套环境固化下来）

## 现象（需求）

用户要求"升级到 idf 6.1"。核对后本项目**已是 v6.1.0**（2026-10-10 升级，评审记录在案），兄弟项目也都已是 6.1.0，
没有可升级的东西。真正的缺口是：`scripts/build.sh` 写死 macOS 路径（`~/.espressif/v6.1/…`），
在 Windows 上必须手工导出环境才能用 6.1 构建。用户确认要的是 **Windows 版构建脚本**。

## 方案

- `scripts/build.ps1`：动作/参数与 `build.sh` 一一对应（`build / flash / appflash / merge-bin / monitor / clean`，`-p PORT`），
  另加 `reconfigure`（铁律 21：新增测试文件后必须跑）。
- **自己导出环境**，不依赖激活脚本（与 `build.sh` 同思路）：本机官方 `export.ps1` 跑不通
  （`esp-clangd` 版本校验 + 激活脚本失败），且执行策略禁止运行 .ps1。
- 环境来源优先级：参数 `-IdfPath / -ToolsPath / -PythonEnv` > 已有环境变量 > 自动探测常见安装位置；探测不到报中文错误并提示参数。
- **版本闸门**：必须是 v6.1.x，否则拒绝构建（本项目按 v6.1 约束写代码与依赖）。
- 首次构建自动 `set-target esp32s3`（否则 idf.py 默认 esp32 经典版）。
- `scripts/build.cmd`：以 `-ExecutionPolicy Bypass` 启动 build.ps1（仅本次进程，不改系统策略），纯 ASCII。

## 本机踩坑（真跑才抓到，负例测试全绿也没拦住）

1. `[Alias('p','port')]` 与参数名 `Port` 冲突 → PowerShell 一启动就报元数据错误。别名只留 `p`。
2. 版本闸门先读 `version.txt` —— **git 检出的 IDF 根本没有这个文件**，真实 IDF 被误拒。
   改为优先读 `components/esp_common/include/esp_idf_version.h`（三个宏，任何安装方式都有），其次 version.txt，最后 git describe。
3. `[version]'20241011'` 抛异常（.NET 要求至少两段），`esp-rom-elfs\20241011` 这种单段日期目录名让工具目录解析失败。
   改为"每段补零到 6 位再按字符串比"的版本键（`1.12.1 > 1.9.0` 也正确）。
4. 临时测试脚本没带 BOM → PowerShell 5.1 按 GBK 解析，中文乱码并吞掉引号（正是脚本头部写的那条坑）。
   `.ps1` 一律以**带 BOM 的 UTF-8 + CRLF** 保存，`build.cmd` 纯 ASCII。
5. 在 harness 命令行里内联带反引号/嵌套引号的 PowerShell 会被吃掉字符 → 测试逻辑写进文件再 `-File` 跑。

## 验证证据（本机 Windows 10/11，Windows PowerShell 5.1，执行策略禁止脚本）

| 用例 | 结果 |
|---|---|
| 语法：5.1 `Parser::ParseFile` | 0 错误；文件 BOM `ef bb bf`、CRLF、无裸 LF |
| 负例：`-IdfPath` 不存在 | 中文报错，EXIT=1 |
| 负例：伪造 v5.5.4（version.txt / esp_idf_version.h 两种） | "ESP-IDF 版本不符…需要 v6.1.x"，EXIT=1 |
| 负例：无任何版本信息 | "无法识别 ESP-IDF 版本"，EXIT=1 |
| 负例：工具链路径错误 | 通过版本闸门后在 venv 检查处中文报错，EXIT=1 |
| 工具目录解析 | cmake 4.0.3 / ninja 1.12.1 / xtensa esp-15.2.0_20251204 / openocd v0.12.0-esp32-20260703 / rom-elfs 20241011 —— 与 build.sh 写死的版本一致 |
| `clean`（删除分支） | 删除成功，EXIT=0 |
| **真实首次构建** `scripts\build s3 build -p COM99` | 自动 `set-target esp32s3` → `Project build complete`，app 0x24df50（与评审 42 手工构建字节数一致，23% 余量），`CONFIG_IDF_INIT_VERSION "6.1.0"`，`dependencies.lock` 仍为 esp32s3 |
| `merge-bin` | 增量构建 → `output\lucky-page-esp32s3-0.1.0-<ts>.bin`（9,961,472 B；版本号从 CMakeLists 正确解析） |
| `reconfigure` | `Configuring done (22.6s)`，EXIT=0 |
| `flash / appflash / monitor` | **未验**（本机无串口设备）；参数拼装与 build.sh 相同，首次真机烧录时请顺带确认 |

## 维护提示

- 工具版本目录**动态取最高版本**，不写死；换了工具链版本不用改脚本。
- 自动探测的候选路径：IDF `F:\esp\v6.1\esp-idf`、`~\.espressif\v6.1\esp-idf`、`C:\esp\v6.1\esp-idf`、`C:\Espressif\frameworks\esp-idf-v6.1`；
  工具链 `~\.espressif\tools`、`F:\Espressif\tools`、`C:\Espressif\tools`；别的机器用 `-IdfPath/-ToolsPath` 指定即可。
- `test_apps/run_tests.py` 仍是 macOS 路径（`/dev/cu.*` + bash）；Windows 上片上单测请手动
  `scripts\build` 不覆盖它 —— 需要时另加。
