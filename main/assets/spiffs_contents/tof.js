/* tof.js — 红外测距（VL53L0X TOF）独立设置页（设计 specs/2026-12-02-tof-page.md）
   - 每 200 ms 轮询 GET /api/tof：实时距离（不论是否在窗口内）画成最近 30 s 曲线（环形缓冲 150 点）；没探测到物体 = 0
   - 触发检测：设备 status.count 递增 → ★ 图标高亮闪动 600 ms（连续触发重新计时），会话内触发次数 +1
   - 参数：PUT /api/tof（near_mm / threshold_mm / confirm_frames / cooldown_ms / gap_merge_ms / min_sig_x100 / trigger）；校验口径与固件 TofParamsCheck 一致；
     输入框 dirty 期间轮询不覆盖（与 ir.js 同纪律） */
(function(){
  'use strict';
  const L=window.Lucky,$=id=>document.getElementById(id);
  const S={data:null,dirty:false,busy:false,failShown:false,lastCount:-1,hits:0,hitTimer:0,raf:0};
  const num=v=>Number(v)||0;
  const POLL_MS=200,CAP=150;              // 30 s × 5 点/秒
  const buf=new Array(CAP).fill(null);    // {mm,valid,below} | null
  const NO_TARGET_MAX=20;                 // < 20 mm 视为无目标（芯片下限，与固件 TOF_RANGE_MIN_VALID_MM 一致）

  // ---------- 曲线 ----------
  const cv=$('chart');let ctx=null,dpr=1,W=0,H=0;
  function resize(){
    if(!cv)return;
    dpr=Math.min(window.devicePixelRatio||1,2);
    const r=cv.getBoundingClientRect();W=Math.max(10,Math.round(r.width));H=Math.max(10,Math.round(r.height));
    cv.width=W*dpr;cv.height=H*dpr;ctx=cv.getContext('2d');ctx.setTransform(dpr,0,0,dpr,0,0);draw();
  }
  const css=n=>getComputedStyle(document.documentElement).getPropertyValue(n).trim()||'#19465a';
  function colors(){return{brand:css('--brand')||'#194658',ok:css('--ok')||'#2e8b57',dim:css('--tx-dim')||'#8a9490',grid:'rgba(0,0,0,.08)'}}
  function draw(){
    if(!ctx)return;
    const c=colors(),d=S.data||{},near=num(d.near_mm),far=num(d.threshold_mm);
    const yMax=Math.max(Math.max(200,far*1.25),Math.round(far*1.2/100)*100);
    const x=i=>i/(CAP-1)*W,y=mm=>H-(mm/yMax)*H;
    ctx.clearRect(0,0,W,H);
    // 横向网格（每 200 mm 一条）
    ctx.strokeStyle=c.grid;ctx.lineWidth=1;ctx.font='10px system-ui,sans-serif';ctx.fillStyle=c.dim;ctx.textAlign='left';
    for(let v=0;v<=yMax;v+=200){ctx.beginPath();ctx.moveTo(0,y(v)+.5);ctx.lineTo(W,y(v)+.5);ctx.stroke();ctx.fillText(v+' mm',4,y(v)-3)}
    // 窗口带
    if(far>near){ctx.fillStyle='rgba(25,70,56,.12)';ctx.fillRect(0,y(far),W,y(near)-y(far));ctx.strokeStyle=c.ok;ctx.setLineDash([4,4]);ctx.lineWidth=1.5;
      ctx.beginPath();ctx.moveTo(0,y(near));ctx.lineTo(W,y(near));ctx.moveTo(0,y(far));ctx.lineTo(W,y(far));ctx.stroke();ctx.setLineDash([])}
    // 折线：没探测到物体画 0（用户要求"没探测到就为零"，不再断线）
    ctx.strokeStyle=c.brand;ctx.lineWidth=2;ctx.lineJoin='round';ctx.beginPath();let pen=false;
    for(let i=0;i<CAP;i++){const p=buf[i];if(!p){pen=false;continue}
      const v=p.valid?p.mm:0;
      if(!pen){ctx.moveTo(x(i),y(v));pen=true}else ctx.lineTo(x(i),y(v))}
    ctx.stroke();
    // 点：窗口内高亮
    for(let i=0;i<CAP;i++){const p=buf[i];if(!p||!p.below)continue;
      ctx.fillStyle=c.ok;ctx.beginPath();ctx.arc(x(i),y(p.mm),3.2,0,Math.PI*2);ctx.fill()}
  }

  // ---------- 渲染 ----------
  function renderStatus(d){
    const s=(d&&d.status)||{},ready=!!(d&&d.ready);
    const ageMs=num(s.last_frame_age_ms),stalled=ready&&ageMs>1500;   // 与固件 kTofStallUs 同口径
    // 未就绪时把固件归因（纯函数 tof_fail_reason）直接写进 chip，例如「未就绪·测量中复位·查模块供电」；
    // 鼠标悬停/长按看完整说明（fail_detail）。老固件没有这两个字段 → 仍显示「未就绪」。
    const failShort=typeof s.fail_reason==='string'&&s.fail_reason&&s.fail_reason!=='正常'?s.fail_reason:'';
    $('readyChip').textContent=ready?(s.cal_fallback?'就绪·校准回退⚠':'传感器就绪'):failShort?((d&&d.degraded)?'降级·':'未就绪·')+failShort:(d&&d.degraded)?'运行中降级':'未就绪';$('readyChip').title=(!ready&&typeof s.fail_detail==='string')?s.fail_detail:'';$('readyChip').className='chip'+(ready?'':' warn');
    $('stateChip').textContent=ready?(stalled?'停滞':(s.state||'—')):'—';
    $('stateChip').className='chip'+(stalled?' warn':'');
    $('trigChip').textContent=!!(d&&d.trigger)?'触发抽奖：开':'触发抽奖：关';$('trigChip').className='chip'+(d&&d.trigger?' warn':'');
    $('winLabel').textContent=num(d&&d.near_mm)+' ~ '+num(d&&d.threshold_mm)+' mm';
    const valid=!!s.last_valid,mm=num(s.last_mm);
    const dv=$('distV');
    if(!ready){dv.textContent='—';dv.className='tof-dist no-target';$('distSub').textContent=((d&&d.degraded)?'传感器已中断，':'传感器未就绪，')+'正在自动重试（点「重启传感器」可立即重试）'}
    else if(stalled){dv.textContent='停滞';dv.className='tof-dist no-target';$('distSub').textContent='已 '+(ageMs/1000).toFixed(1)+' 秒没有新帧，正在自动恢复（原地重新初始化）'}
    // 没探测到物体 = 0（用户要求）：固件对无效帧已把 last_mm 置 0，这里按 last_valid 切灰色样式
    else if(!valid){dv.textContent='0 mm';dv.className='tof-dist no-target';$('distSub').textContent='未探测到物体 · 回波 '+(num(s.last_sig_mcps)).toFixed(2)+' Mcps · 环境 '+(num(s.last_amb_mcps)).toFixed(2)+' Mcps · SPAD '+num(s.last_spads)}
    else{dv.textContent=mm+' mm';dv.className='tof-dist'+(s.last_below?' in-window':'');$('distSub').textContent='有效 · 回波 '+(num(s.last_sig_mcps)).toFixed(2)+' Mcps · 环境 '+(num(s.last_amb_mcps)).toFixed(2)+' Mcps · SPAD '+num(s.last_spads)+(s.last_below?' · 在触发窗口内':' · 窗口外')}
    $('countV').textContent=ready?String(num(s.count)):'—';
    $('endsV').textContent=ready?String(num(s.passes_ended)):'—';
    $('glitchV').textContent=ready?(num(s.glitches)+' / '+num(s.suppressed)):'—';
    $('framesV').textContent=ready?(num(s.frames_total)+' / '+num(s.interrupts)):'—';
    $('errV').textContent=ready?(num(s.i2c_errors)+' / '+num(s.queue_overflow)):'—';
    $('stallV').textContent=num(s.stalls)+' 次';
    $('lastV').textContent=ready&&num(s.last_start_s)>=0?('开机 '+num(s.last_start_s).toFixed(3)+' 秒起，'+num(s.last_frames)+' 帧，首帧 '+num(s.last_first_mm)+' mm，最近 '+num(s.last_min_mm)+' mm，历时 '+num(s.last_duration_ms).toFixed(0)+' ms'):'尚无';
    const hex=n=>num(n).toString(16).toUpperCase().padStart(2,'0');
    $('pinV').textContent=('SDA G'+num(d&&d.sda)+' / SCL G'+num(d&&d.scl)+' / INT G'+num(d&&d.pin_int))+(ready&&num(d&&d.model_id)?' · 0x'+hex(d.model_id)+' rev '+num(d&&d.rev_major)+'.'+num(d&&d.rev_minor):'');
    $('resetBtn').disabled=!ready||S.busy;
  $('restartBtn').disabled=S.busy;
    // 触发检测：计数递增
    if(ready&&S.lastCount>=0&&num(s.count)>S.lastCount){flashHit()}
    if(ready)S.lastCount=num(s.count);
    // 曲线推进
    if(ready){buf.push({mm,valid,below:!!s.last_below});buf.shift()}else{buf.push(null);buf.shift()}
    scheduleDraw();
  }
  function flashHit(){
    S.hits++;$('hitCount').textContent=String(S.hits);
    const el=$('hitIcon');el.classList.remove('hit');void el.offsetWidth;el.classList.add('hit');
    clearTimeout(S.hitTimer);S.hitTimer=setTimeout(()=>el.classList.remove('hit'),600);
  }
  function scheduleDraw(){if(S.raf)return;S.raf=requestAnimationFrame(()=>{S.raf=0;draw()})}
  function fillParams(d){
    $('near').value=String(num(d.near_mm));$('far').value=String(num(d.threshold_mm));$('confirm').value=String(num(d.confirm_frames));$('cool').value=String(num(d.cooldown_ms));$('gap').value=String(num(d.gap_merge_ms));$('sig').value=(num(d.min_sig_x100)/100).toFixed(2);$('trig').checked=!!d.trigger;
    const defs=d.defaults||{},custom=num(d.near_mm)!==num(defs.near_mm)||num(d.threshold_mm)!==num(defs.threshold_mm)||num(d.confirm_frames)!==num(defs.confirm_frames)||num(d.cooldown_ms)!==num(defs.cooldown_ms)||num(d.gap_merge_ms)!==num(defs.gap_merge_ms)||num(d.min_sig_x100)!==num(defs.min_sig_x100)||!!d.trigger!==!!defs.trigger;
    $('paramChip').textContent=custom?'已自定义':'出厂默认';$('paramChip').className='chip'+(custom?' warn':'');
  }
  const inputs=()=>({near_mm:Math.round(num($('near').value)),threshold_mm:Math.round(num($('far').value)),confirm_frames:Math.round(num($('confirm').value)),cooldown_ms:Math.round(num($('cool').value)),gap_merge_ms:Math.round(num($('gap').value)),min_sig_x100:Math.round(num($('sig').value)*100),trigger:$('trig').checked});
  // 与固件 TofParamsCheck 同口径（用响应里的 range）；返回错误文案（空串 = 合法）
  function validate(p){
    const r=(S.data&&S.data.range)||{near_mm_min:0,near_mm_max:2000,threshold_mm_min:50,threshold_mm_max:2000,confirm_frames_min:1,confirm_frames_max:10,cooldown_ms_min:0,cooldown_ms_max:10000,gap_merge_ms_min:100,gap_merge_ms_max:10000,min_sig_x100_min:0,min_sig_x100_max:2000};
    if(!(p.near_mm>=r.near_mm_min&&p.near_mm<=r.near_mm_max))return '窗口内边界必须在 '+r.near_mm_min+' ~ '+r.near_mm_max+' 毫米之间';
    if(!(p.threshold_mm>=r.threshold_mm_min&&p.threshold_mm<=r.threshold_mm_max))return '窗口外边界必须在 '+r.threshold_mm_min+' ~ '+r.threshold_mm_max+' 毫米之间';
    if(p.near_mm>=p.threshold_mm)return '窗口内边界必须小于外边界';
    if(!(p.confirm_frames>=r.confirm_frames_min&&p.confirm_frames<=r.confirm_frames_max))return '连续确认帧数必须在 '+r.confirm_frames_min+' ~ '+r.confirm_frames_max+' 之间';
    if(!(p.cooldown_ms>=r.cooldown_ms_min&&p.cooldown_ms<=r.cooldown_ms_max))return '冷却时间必须在 '+r.cooldown_ms_min+' ~ '+r.cooldown_ms_max+' 毫秒之间';
    if(!(p.gap_merge_ms>=r.gap_merge_ms_min&&p.gap_merge_ms<=r.gap_merge_ms_max))return '合并窗口必须在 '+r.gap_merge_ms_min+' ~ '+r.gap_merge_ms_max+' 毫秒之间';
    if(!(p.min_sig_x100>=r.min_sig_x100_min&&p.min_sig_x100<=r.min_sig_x100_max))return '回波门限必须在 '+(r.min_sig_x100_min/100).toFixed(2)+' ~ '+(r.min_sig_x100_max/100).toFixed(2)+' Mcps 之间（0 = 关闭）';
    return '';
  }

  // ---------- 取数 ----------
  async function load(){
    if(S.busy)return;
    try{const d=await L.api('/api/tof');S.data=d;renderStatus(d);if(!S.dirty)fillParams(d);if(S.failShown){S.failShown=false;hideMsg('pageMsg')}}
    catch(e){L.connection(false);if(!S.failShown){S.failShown=true;showMsg('pageMsg','err','读取失败：'+e.message)}}
  }
  async function save(body,okText){
    if(S.busy)return;
    S.busy=true;renderStatus(S.data);
    try{const r=await L.api('/api/tof','PUT',body);S.dirty=false;hideMsg('paramMsg');toast(okText+(r.applied===false?'（传感器当前未就绪，下次启动生效）':''));await load()}
    catch(e){showMsg('paramMsg','err',e.message)}
    finally{S.busy=false;renderStatus(S.data)}
  }

  // ---------- 接线 ----------
  $('saveBtn').onclick=()=>{const p=inputs(),err=validate(p);if(err){showMsg('paramMsg','err',err);return}save(p,'参数已保存并立即生效')};
  $('defaultsBtn').onclick=()=>{
    const defs=(S.data&&S.data.defaults)||{near_mm:100,threshold_mm:200,confirm_frames:1,cooldown_ms:2000,gap_merge_ms:1000,min_sig_x100:100,trigger:false};
    save({near_mm:num(defs.near_mm),threshold_mm:num(defs.threshold_mm),confirm_frames:num(defs.confirm_frames),cooldown_ms:num(defs.cooldown_ms),gap_merge_ms:num(defs.gap_merge_ms),min_sig_x100:num(defs.min_sig_x100)||0,trigger:!!defs.trigger},'已恢复出厂参数（触发关闭）');
  };
  $('resetBtn').onclick=async()=>{
    if(S.busy)return;
    if(!await L.confirm('计数清零','将 TOF 计数与统计清零（不影响参数），确定？','清零'))return;
    try{await L.api('/api/tof/reset','POST',{});S.lastCount=-1;toast('计数已清零');await load()}
    catch(e){showMsg('pageMsg','err',e.message)}
  };
  $('restartBtn').onclick=async()=>{
    if(S.busy)return;
    if(!await L.confirm('重启传感器','将硬复位 TOF 芯片并重新初始化（约 1~3 秒，期间距离显示短暂中断），确定？','重启'))return;
    $('restartBtn').disabled=true;
    try{await L.api('/api/tof/restart','POST',{});toast('已提交重启，约 2 秒后刷新状态');setTimeout(()=>load(),2200)}
    catch(e){showMsg('pageMsg','err',e.message)}
    finally{$('restartBtn').disabled=false}
  };
  $('refreshBtn').onclick=()=>load();
  ['near','far','confirm','cool','gap','sig','trig'].forEach(id=>$(id).addEventListener('input',()=>{S.dirty=true;hideMsg('paramMsg')}));
  window.addEventListener('resize',resize);
  resize();
  const timer=setInterval(()=>{if(!document.hidden&&!S.busy)load()},POLL_MS);
  window.addEventListener('pagehide',()=>clearInterval(timer));
  load();
})();
