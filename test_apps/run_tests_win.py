#!/usr/bin/env python3
"""lucky-page 单测运行器 · Windows 版（片上 unity：烧录 → 等串口回来 → 读结果）

与 run_tests.py（macOS）语义对齐，差别只有环境与串口细节：
  - 端口：LUCKY_PORT 环境变量或第一个参数（默认 COM10）；USB-Serial-JTAG 复位后会**重新枚举**，
    所以烧录后要循环等端口回来再打开；
  - 环境：自己导出 ESP-IDF v6.1（F:\\esp\\v6.1\\esp-idf + F:\\Espressif\\tools 的 Windows 安装器布局），
    与 scripts/build.ps1 相同；工具目录取版本最高的子目录；
  - 新增测试文件后自动 reconfigure（AGENTS 铁律 21：CMake 只在 configure 时 GLOB）。

用法：
    python test_apps/run_tests_win.py            # 用 LUCKY_PORT 或默认 COM10
    python test_apps/run_tests_win.py COM12
    python test_apps/run_tests_win.py --no-flash # 只读串口（已经烧好测试宿主时）
"""
import os
import re
import subprocess
import sys
import time

try:
    import serial
except ImportError:
    print("需要 pyserial：请用 ESP-IDF 的 venv python 运行（F:\\Espressif\\tools\\python\\v6.1\\venv\\Scripts\\python.exe）")
    sys.exit(2)

IDF_VERSION = "6.1"
IDF_PATH = os.environ.get("IDF_PATH") or r"F:\esp\v6.1\esp-idf"
TOOLS_PATH = os.environ.get("IDF_TOOLS_PATH") or r"F:\Espressif\tools"
PYTHON_ENV = os.environ.get("IDF_PYTHON_ENV_PATH") or os.path.join(TOOLS_PATH, "python", f"v{IDF_VERSION}", "venv")
BAUD = 115200
DIR = os.path.dirname(os.path.abspath(__file__))
BUILD_DIR = os.path.join(DIR, "build")
RESULT_FILE = os.path.join(os.environ.get("TEMP", DIR), "lucky_test_results.txt")


def latest_tool_dir(tool, suffix=""):
    """在 <工具>\\<版本> 下取版本最高的目录（版本键：开头数字段逐段比较）"""
    root = os.path.join(TOOLS_PATH, tool)

    def key(name):
        # ⚠ 必须是 search 而不是 match：Windows 工具目录名形如 "esp-15.2.0_20251204"（以 esp- 开头），
        #   用 re.match 锚在开头会全部失配 → 所有目录 key 相同 → max() 取到 os.listdir 的第一个，
        #   本机就曾因此选中旧的 esp-14.2.0 工具链（IDF 6.1 要求 esp-15.2.0），CMake 直接报
        #   "Tool doesn't match supported version"。取名字里**第一段**版本号即可。
        m = re.search(r"\d+(\.\d+)*", name)
        return [int(x) for x in m.group(0).split(".")] if m else []

    dirs = [d for d in os.listdir(root) if re.search(r"\d", d)]
    if not dirs:
        raise SystemExit(f"工具目录里没有版本子目录：{root}")
    return os.path.join(root, max(dirs, key=key), suffix)


def build_env():
    env = dict(os.environ)
    env.update({
        "IDF_TOOLS_PATH": TOOLS_PATH,
        "IDF_PATH": IDF_PATH,
        "IDF_PYTHON_ENV_PATH": PYTHON_ENV,
        # v6 要求手工导出环境必须带 ESP_IDF_VERSION（否则 Kconfig 展开失败）
        "ESP_IDF_VERSION": IDF_VERSION,
        "ESP_ROM_ELF_DIR": latest_tool_dir("esp-rom-elfs"),
        "IDF_COMPONENT_CHECK_NEWER_VERSIONS": "0",   # 组件管理器不联网查新
        "PYTHONUTF8": "1",
    })
    extra = [
        # Windows 安装器布局（与 build.ps1 一致）：cmake 在 <版本>\bin，其余在 <版本>\[工具]\bin
        latest_tool_dir("cmake", "bin"),
        latest_tool_dir("xtensa-esp-elf", os.path.join("xtensa-esp-elf", "bin")),
        latest_tool_dir("ninja"),
        latest_tool_dir("openocd-esp32", os.path.join("openocd-esp32", "bin")),
        os.path.join(PYTHON_ENV, "Scripts"),
        os.path.join(IDF_PATH, "tools"),
    ]
    env["PATH"] = os.pathsep.join(extra) + os.pathsep + env.get("PATH", "")
    return env


def idf(args, env, timeout=1800):
    python = os.path.join(PYTHON_ENV, "Scripts", "python.exe")
    cmd = [python, os.path.join(IDF_PATH, "tools", "idf.py"), "-B", BUILD_DIR] + args
    print(">", " ".join(cmd[2:]), flush=True)
    return subprocess.run(cmd, cwd=DIR, env=env, capture_output=True, text=True,
                          encoding="utf-8", errors="replace", timeout=timeout)


def build_and_flash(port, env):
    # 首次构建必须 set-target，否则 idf.py 默认 esp32 经典版（AGENTS 铁律 37④）
    if not os.path.exists(os.path.join(BUILD_DIR, "build.ninja")):
        r = idf(["set-target", "esp32s3"], env)
        if r.returncode != 0:
            print("set-target 失败:", (r.stdout + r.stderr)[-2000:])
            sys.exit(1)
    else:
        # 新增测试文件后 CMake 需要重新 configure 才会 GLOB 到（铁律 21）
        idf(["reconfigure"], env)
    r = idf(["-p", port, "flash"], env)
    out = r.stdout + r.stderr
    if r.returncode != 0 or ("Hash of data verified" not in out and "Done" not in out):
        print("烧录失败:", out[-2000:])
        sys.exit(1)
    print("[1/3] 烧录完成")


def open_port(port, wait_s=20):
    """复位后 USB-Serial-JTAG 会重新枚举：循环等端口回来。
    ⚠ Windows 上打开 COM 口本身就会拉 DTR/RTS 让芯片复位 —— 这是预期行为（铁律 37①）"""
    deadline = time.time() + wait_s
    while time.time() < deadline:
        try:
            ser = serial.Serial(port, BAUD, timeout=1)
            ser.reset_input_buffer()
            return ser
        except (serial.SerialException, OSError):
            time.sleep(0.5)
    raise SystemExit(f"串口 {port} 一直打不开（复位后未重新枚举？）")


def capture(ser, max_s=300):
    output = b""
    start = time.time()
    while time.time() - start < max_s:
        chunk = ser.read(8192)
        if chunk:
            output += chunk
            if b"Tests ran" in output or b"unity_result" in output:
                time.sleep(0.5)
                output += ser.read(8192)
                break
        elif output and time.time() - start > 60:
            break
    ser.close()
    return output.decode("utf-8", errors="replace")


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    port = args[0] if args else os.environ.get("LUCKY_PORT", "COM10")
    env = build_env()
    if "--no-flash" not in sys.argv:
        print(f"[1/3] 构建 + 烧录测试宿主 → {port} ...")
        build_and_flash(port, env)
    print("[2/3] 等串口回来 + 采集 ...")
    time.sleep(1.5)
    text = capture(open_port(port))
    print("[3/3] 结果：")
    print("=" * 60)
    for line in text.split("\n"):
        s = line.strip()
        if any(k in s for k in (":PASS", ":FAIL", "Running ", "Tests ", "Test ran", "FAIL")):
            print(s)
    print("=" * 60)
    p, f = text.count(":PASS"), text.count(":FAIL")
    print(f"{p} PASSED, {f} FAILED")
    boots = len(re.findall(r"cpu_start", text))
    print(f"启动次数 cpu_start = {boots}（应为 1；>1 = 测试期间重启）")
    with open(RESULT_FILE, "w", encoding="utf-8") as fh:
        fh.write(text)
    print(f"完整输出：{RESULT_FILE}")
    sys.exit(1 if f > 0 or boots > 1 else 0)


if __name__ == "__main__":
    main()
