# 读 COM10 启动日志并可选发送命令（Windows）。dtr/rts=False，避免把芯片带进下载模式（AGENTS §1.1）
import sys, time, os, serial
port = sys.argv[1]; secs = float(sys.argv[2]); cmds = sys.argv[3:]
s = serial.Serial(); s.port = port; s.baudrate = 115200; s.timeout = 0.2; s.dtr = False; s.rts = False
s.open()
if os.environ.get('SERIAL_RESET') == '1':
    # 经典 esptool 自动复位序列（USB-Serial-JTAG 实测可用）：DTR/RTS 组合先拉 EN 进 ROM，再释放 → 正常启动
    s.dtr = False; s.rts = True; time.sleep(0.1)
    s.dtr = True; s.rts = False; time.sleep(0.05)
    s.dtr = False
buf = b''; t0 = time.time()
# 首行可能被打开端口的复位污染；读够时长
while time.time() - t0 < secs:
    buf += s.read(4096)
if cmds:
    for c in cmds:
        s.write((c + '\n').encode()); time.sleep(1.5)
    t0 = time.time()
    tail = float(os.environ.get('SERIAL_TAIL', '2'))
    while time.time() - t0 < tail:
        buf += s.read(4096)
s.close()
text = buf.decode('utf-8', 'replace')
# 过滤：环境变量 SERIAL_GREP（正则，逗号分隔=任一）；未设置则输出全部
import os, re
pat = os.environ.get('SERIAL_GREP')
pats = [re.compile(p) for p in pat.split('|')] if pat else None
for line in text.splitlines():
    if pats is None or any(p.search(line) for p in pats):
        sys.stdout.buffer.write((line.rstrip() + '\n').encode('utf-8'))
