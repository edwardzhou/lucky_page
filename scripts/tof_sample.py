#!/usr/bin/env python3
"""TOF 逐帧采样与统计（真机标定「回波门限 / 窗口」的现场工具）

打开串口会复位芯片（Windows 纪律），复位后开 `tof stream on` 逐帧打印距离/状态/回波，采样 N 秒后统计：
有效帧占比、有效帧回波 sig 分布、距离直方图、落在窗口内的帧、期间落体事件，最后关掉流式模式。
流式期间固件强制不触发抽奖。用法（用 IDF venv 的 python，需要 pyserial）：

    python scripts/tof_sample.py COM10 12       # 采 12 秒
    python scripts/tof_sample.py COM10 60       # 采 60 秒（面前无物时应：有效帧全是低回波、窗口内 0 帧）

2026-12-03 定回波门限时就是用它量出：无物噪声 0.10~0.29 Mcps、Ø25 mm 白瓶 5~13 cm 处 12~15 Mcps。
"""
import sys, time, re, serial, collections
PORT = sys.argv[1] if len(sys.argv) > 1 else "COM10"
SECS = float(sys.argv[2]) if len(sys.argv) > 2 else 12.0
s = serial.Serial(); s.port = PORT; s.baudrate = 115200; s.timeout = 0.2; s.dtr = False; s.rts = False
s.open()
try: s.dtr = False; s.rts = False
except Exception: pass
buf = bytearray()
def drain(sec):
    end = time.time() + sec
    while time.time() < end:
        d = s.read(4096)
        if d: buf.extend(d)
    t = bytes(buf).decode("utf-8", "replace"); buf.clear(); return t

time.sleep(16)
s.write(b"tof\r\n"); s.flush(); head = drain(2.5)
for l in head.splitlines():
    if "参数:" in l or "最近一帧" in l: print(l.strip(), flush=True)
s.write(b"tof stream on\r\n"); s.flush(); drain(1.5)
s.write(b"tof reset\r\n"); s.flush(); drain(0.5)
txt = drain(SECS)
s.write(b"tof stream off\r\n"); s.flush(); tail = drain(1.5)

pat = re.compile(r"TOF t=(\d+) mm=(-?\d+) st=(-?\d+)\(([^)]*)\) sig=([\d.]+) amb=([\d.]+) spad=(\d+) below=(\d)")
frames = [dict(mm=int(m.group(2)), st=int(m.group(3)), stn=m.group(4), sig=float(m.group(5)),
               amb=float(m.group(6)), spad=int(m.group(7)), below=int(m.group(8))) for m in pat.finditer(txt)]
print("\n===== 采样 %0.0f s：共 %d 帧（≈%.1f fps）=====" % (SECS, len(frames), len(frames)/SECS))
valid = [f for f in frames if f["st"] == 0]
inwin = [f for f in valid if f["below"] == 1]
print("有效帧 %d（%.1f%%），其中落在窗口内(被当作物体) %d 帧" % (len(valid), 100.0*len(valid)/max(1,len(frames)), len(inwin)))
print("状态分布:", dict(collections.Counter(f["stn"] for f in frames)))
def stats(xs):
    xs = sorted(xs)
    return ("min %.2f / 中位 %.2f / max %.2f" % (xs[0], xs[len(xs)//2], xs[-1])) if xs else "无"
print("无效帧 回波 sig: %s ; 环境 amb: %s" % (stats([f["sig"] for f in frames if f["st"] != 0]), stats([f["amb"] for f in frames if f["st"] != 0])))
print("有效帧 回波 sig: %s ; 环境 amb: %s" % (stats([f["sig"] for f in valid]), stats([f["amb"] for f in valid])))
if valid:
    print("有效帧 距离 mm: %s" % stats([f["mm"] for f in valid]))
    print("有效帧 距离直方图(每 50 mm 一档):")
    h = collections.Counter((f["mm"]//50)*50 for f in valid)
    for k in sorted(h): print("   %4d~%4d mm : %s (%d)" % (k, k+49, "#" * min(60, h[k]), h[k]))
print("\n窗口内的帧明细（前 30 帧）:")
for f in inwin[:30]:
    print("   mm=%4d sig=%.2f amb=%.2f spad=%d" % (f["mm"], f["sig"], f["amb"], f["spad"]))
print("\n期间的落体事件:")
for l in (txt + tail).splitlines():
    if "落体" in l or "毛刺" in l: print("  ", l.strip()[:150])
s.write(b"tof\r\n"); s.flush(); fin = drain(2.5)
for l in fin.splitlines():
    if "计数=" in l or "最近一帧" in l or "上次下落" in l: print(l.strip())
s.close()
