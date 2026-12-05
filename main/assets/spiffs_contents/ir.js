/* ir.js — 红外计数：检测参数（PUT /api/ir，7 项）、实时状态轮询（GET /api/ir，每秒）、计数清零（POST /api/ir/reset）。
   设计 specs/2026-11-28-ir-params-ui.md §5 + specs/2026-12-03-ir-all-params.md + specs/2026-12-04-ir-cooldown.md：
   - 状态卡每秒刷新；参数输入框只在首次加载 / 保存成功后回填 —— **轮询不得覆盖正在编辑的输入**（输入即标记 dirty）。
   - 校验口径与固件 IrAllParamsCheck 一致（范围 + 最短遮挡 < 合并窗口 + 退出安静 ≥ 畅通确认）；窗口 ≥ 2 s 给出醒目提示。 */
(function(){
  'use strict';
  const L=window.Lucky,$=id=>document.getElementById(id);
  const S={data:null,dirty:false,busy:false,failShown:false};
  const num=v=>Number(v)||0;
  // µs → 人读时长：<100 ms 保留 2 位小数，<1000 ms 保留 1 位，≥1 s 用"秒"保留 2 位
  const fmtUs=us=>{const ms=num(us)/1000;if(ms>=1000)return (ms/1000).toFixed(2)+' 秒';return (ms<100?ms.toFixed(2):ms.toFixed(1))+' ms'};
  const fmtRate=r=>{r=Math.round(num(r));return r>=1000?(r/1000).toFixed(1)+'k/s':r+' /s'};
  const usToInput=us=>String(+(num(us)/1000).toFixed(3));   // µs → 毫秒输入值，去掉多余的 0
  const secToInput=us=>String(+(num(us)/1000000).toFixed(2));   // µs → 秒输入值
  const INPUTS=['minBlock','gapMerge','cooldown','clearConfirm','quietExit','chatterEdges','noisyPoll'];
  // 输入框 → 固件字段（时长一律 µs）
  const inputs=()=>({min_block_us:Math.round(num($('minBlock').value)*1000),gap_merge_us:Math.round(num($('gapMerge').value)*1000),
    cooldown_us:Math.round(num($('cooldown').value)*1000),
    clear_confirm_us:Math.round(num($('clearConfirm').value)*1000),quiet_exit_us:Math.round(num($('quietExit').value)*1000),
    chatter_edges:Math.round(num($('chatterEdges').value)),noisy_poll_us:Math.round(num($('noisyPoll').value)*1000000)});
  const FIELDS=['min_block_us','gap_merge_us','cooldown_us','clear_confirm_us','quiet_exit_us','chatter_edges','noisy_poll_us'];
  // 兼容旧固件（没有 range 对象）：沿用旧的上限/下限字段与出厂值
  const limits=()=>{const r=(S.data&&S.data.range)||{};return {
    min_block_us:[num(r.min_block_us_min),num(r.min_block_us_max)||num(S.data&&S.data.min_block_max_us)||100000],
    gap_merge_us:[num(r.gap_merge_us_min)||num(S.data&&S.data.gap_merge_min_us)||100000,num(r.gap_merge_us_max)||num(S.data&&S.data.gap_merge_max_us)||10000000],
    cooldown_us:[num(r.cooldown_us_min)||0,num(r.cooldown_us_max)||60000000],
    clear_confirm_us:[num(r.clear_confirm_us_min)||1000,num(r.clear_confirm_us_max)||50000],
    quiet_exit_us:[num(r.quiet_exit_us_min)||5000,num(r.quiet_exit_us_max)||1000000],
    chatter_edges:[num(r.chatter_edges_min)||20,num(r.chatter_edges_max)||2000],
    noisy_poll_us:[num(r.noisy_poll_us_min)||1000000,num(r.noisy_poll_us_max)||60000000]}};
  const RANGE_TEXT={min_block_us:'0 ~ 100 毫秒',gap_merge_us:'100 毫秒 ~ 10 秒',cooldown_us:'0 ~ 60 秒',clear_confirm_us:'1 ~ 50 毫秒',quiet_exit_us:'5 ~ 1000 毫秒',
    chatter_edges:'20 ~ 2000',noisy_poll_us:'1 ~ 60 秒'};
  const LABEL={min_block_us:'最短有效遮挡',gap_merge_us:'空隙合并窗口',cooldown_us:'计数冷却时间',clear_confirm_us:'轮询畅通确认',quiet_exit_us:'轮询退出安静时间',
    chatter_edges:'抖动判定边沿数',noisy_poll_us:'输入异常判定时长'};
  const UNIT={min_block_us:'ms',gap_merge_us:'ms',cooldown_us:'ms',clear_confirm_us:'ms',quiet_exit_us:'ms',chatter_edges:'',noisy_poll_us:'s'};
  const toInput=(k,us)=>UNIT[k]===''?String(Math.round(num(us))):(UNIT[k]==='s'?secToInput(us):usToInput(us));

  // ---------- 渲染 ----------
  function renderStatus(d){
    const s=(d&&d.status)||{},ready=!!(d&&d.ready);
    $('readyChip').textContent=ready?'模块就绪 · GPIO'+d.pin:'模块未就绪';
    $('readyChip').className='chip'+(ready?'':' warn');
    $('stateChip').textContent=ready?(s.state||'—'):'未就绪';
    $('stateChip').className='chip'+(ready&&s.noisy?' warn':'');
    $('levelV').textContent=ready?(s.level_blocked?'遮挡中（电平 '+s.raw_level+'）':'畅通（电平 '+s.raw_level+'）'):'—';
    $('stateV').textContent=ready?(s.state||'—'):'—';
    $('modeV').textContent=ready?(s.polling?'轮询跟踪（线路在抖）':'中断（微秒级）'):'—';
    $('countV').textContent=ready?String(num(s.count)):'—';
    $('passesV').textContent=ready?String(num(s.passes_ended)):'—';
    $('rateV').textContent=ready?fmtRate(s.edge_rate):'—';
    $('stormV').textContent=ready?num(s.storms)+' 次':'—';
    $('glitchV').textContent=ready?String(num(s.glitches)):'—';
    $('suppressedV').textContent=ready?String(num(s.suppressed)):'—';
    $('lastV').textContent=ready&&num(s.last_start_s)>=0
    ?('开机 '+num(s.last_start_s).toFixed(3)+' 秒开始，经过 '+fmtUs(num(s.last_duration_ms)*1000)+'（遮挡 '+fmtUs(num(s.last_blocked_ms)*1000)+'），空隙 '+num(s.last_gaps)+' 个（最大 '+fmtUs(num(s.last_max_gap_ms)*1000)+'）')
    :'尚无';
    $('rangeV').textContent=ready&&num(s.longest_pass_ms)>0?('最短 '+fmtUs(num(s.shortest_pass_ms)*1000)+' / 最长 '+fmtUs(num(s.longest_pass_ms)*1000)):'—';
    $('noisyZone').hidden=!(ready&&s.noisy);
    $('resetBtn').disabled=!ready||S.busy;
  }
  function fillParams(d){
    $('minBlock').value=toInput('min_block_us',d.min_block_us);
    $('gapMerge').value=toInput('gap_merge_us',d.gap_merge_us);
    if(d.cooldown_us!==undefined)$('cooldown').value=toInput('cooldown_us',d.cooldown_us);
    if(d.clear_confirm_us!==undefined)$('clearConfirm').value=toInput('clear_confirm_us',d.clear_confirm_us);
    if(d.quiet_exit_us!==undefined)$('quietExit').value=toInput('quiet_exit_us',d.quiet_exit_us);
    if(d.chatter_edges!==undefined)$('chatterEdges').value=toInput('chatter_edges',d.chatter_edges);
    if(d.noisy_poll_us!==undefined)$('noisyPoll').value=toInput('noisy_poll_us',d.noisy_poll_us);
    const defs=(d.defaults||{});
    const custom=FIELDS.some(k=>d[k]!==undefined&&defs[k]!==undefined&&num(d[k])!==num(defs[k]));
    $('paramChip').textContent=custom?'已自定义':'出厂默认';
    $('paramChip').className='chip'+(custom?' warn':'');
    updateHints();
  }
  function updateHints(){
    const p=inputs();
    $('gapHint').textContent='范围 '+fmtUs(100000)+' ~ '+fmtUs(limits().gap_merge_us[1])+'。当前 '+(p.gap_merge_us>=1000000?(p.gap_merge_us/1000000).toFixed(2)+' 秒':fmtUs(p.gap_merge_us))+'；出厂 1000 毫秒（1.0 秒）。';
    $('gapWarn').className=p.gap_merge_us>=2000000?'msg show warn':'msg';
    // 冷却提示：与合并窗口的关系（两者独立；冷却 < 窗口时基本不起作用，因为窗口内的再次遮挡已算同一物体）
    $('coolHint').textContent=p.cooldown_us<=0?'已关闭冷却：每个被确认的经过都计数。':'范围 0 ~ 60000 毫秒，出厂 2000 毫秒。上一次经过开始后 '+
      fmtUs(p.cooldown_us)+' 内出现的新经过不计数（记入「冷却抑制」），并以它重新计时。'+(p.cooldown_us<p.gap_merge_us?' 当前小于合并窗口：几乎不起作用（窗口内的再次遮挡已算同一物体），建议不小于合并窗口。':'');
    $('quietWarn').className=(p.quiet_exit_us>0&&p.clear_confirm_us>0&&p.quiet_exit_us<p.clear_confirm_us)?'msg show warn':'msg';
  }
  // 与固件 IrAllParamsCheck 同口径；返回错误文案（空串 = 合法）
  function validate(p){
    const l=limits();
    for(const k of FIELDS){
      if(!(p[k]>=0))return '请填写'+LABEL[k];
      if(p[k]<l[k][0]||p[k]>l[k][1])return LABEL[k]+'必须在 '+RANGE_TEXT[k]+' 之间';
    }
    if(p.min_block_us>=p.gap_merge_us)return '最短有效遮挡必须小于空隙合并窗口';
    if(p.clear_confirm_us>=p.gap_merge_us)return '轮询畅通确认必须小于空隙合并窗口（否则每个空隙都会结束经过）';
    if(p.quiet_exit_us<p.clear_confirm_us)return '轮询退出安静时间必须不小于轮询畅通确认';
    return '';
  }

  // ---------- 取数 ----------
  async function load(){
    try{const d=await L.api('/api/ir');S.data=d;renderStatus(d);if(!S.dirty)fillParams(d);if(S.failShown){S.failShown=false;hideMsg('pageMsg')}}
    catch(e){L.connection(false);if(!S.failShown){S.failShown=true;showMsg('pageMsg','err','读取失败：'+e.message)}}
  }
  async function save(body,okText){
    if(S.busy)return;
    S.busy=true;renderStatus(S.data);
    try{const r=await L.api('/api/ir','PUT',body);S.dirty=false;hideMsg('paramMsg');toast(okText+(r.applied===false?'（模块当前未就绪，下次启动生效）':''));await load()}
    catch(e){showMsg('paramMsg','err',e.message)}
    finally{S.busy=false;renderStatus(S.data)}
  }

  // ---------- 接线 ----------
  $('saveBtn').onclick=()=>{
    const p=inputs(),err=validate(p);
    if(err){showMsg('paramMsg','err',err);return}
    save(p,'参数已保存并立即生效');
  };
  $('defaultsBtn').onclick=()=>{
    const defs=(S.data&&S.data.defaults)||{};
    const body={};
    // 出厂值以固件 defaults 为准；旧固件缺的字段用内置出厂值
    const fallback={min_block_us:1000,gap_merge_us:1000000,cooldown_us:2000000,clear_confirm_us:3000,quiet_exit_us:20000,chatter_edges:150,noisy_poll_us:5000000};
    for(const k of FIELDS)body[k]=num(defs[k]!==undefined?defs[k]:fallback[k]);
    save(body,'已恢复出厂参数');
  };
  $('resetBtn').onclick=async()=>{
    if(S.busy)return;
    if(!await L.confirm('计数清零','将计数器与经过统计清零（不影响参数），确定？','清零'))return;
    try{await L.api('/api/ir/reset','POST',{});toast('计数已清零');await load()}
    catch(e){showMsg('pageMsg','err',e.message)}
  };
  $('refreshBtn').onclick=()=>load();
  INPUTS.forEach(id=>$(id).addEventListener('input',()=>{S.dirty=true;hideMsg('paramMsg');updateHints()}));
  load();

   const timer=setInterval(()=>{if(!document.hidden&&!S.busy)load()},1000);
  window.addEventListener('pagehide',()=>clearInterval(timer));
})();
