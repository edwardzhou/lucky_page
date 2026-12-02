/* ir.js — 红外计数：时间参数（PUT /api/ir）、实时状态轮询（GET /api/ir，每秒）、计数清零（POST /api/ir/reset）。
   设计 specs/2026-11-28-ir-params-ui.md §5：
   - 状态卡每秒刷新；参数输入框只在首次加载 / 保存成功后回填 —— **轮询不得覆盖正在编辑的输入**（输入即标记 dirty）。
   - 校验口径与固件 IrParamsCheck 一致（范围 + 最短遮挡 < 合并窗口）；窗口 ≥ 2 s 给出醒目提示（用户约束：不同物体间隔 ≥ 2 秒）。 */
(function(){
 'use strict';
 const L=window.Lucky,$=id=>document.getElementById(id);
 const S={data:null,dirty:false,busy:false,failShown:false};
 const num=v=>Number(v)||0;
 // µs → 人读时长：<100 ms 保留 2 位小数，<1000 ms 保留 1 位，≥1 s 用"秒"保留 2 位
 const fmtUs=us=>{const ms=num(us)/1000;if(ms>=1000)return (ms/1000).toFixed(2)+' 秒';return (ms<100?ms.toFixed(2):ms.toFixed(1))+' ms'};
 const fmtRate=r=>{r=Math.round(num(r));return r>=1000?(r/1000).toFixed(1)+'k/s':r+' /s'};
 const usToInput=us=>String(+(num(us)/1000).toFixed(3));   // µs → 毫秒输入值，去掉多余的 0
 const inputs=()=>({min_block_us:Math.round(num($('minBlock').value)*1000),gap_merge_us:Math.round(num($('gapMerge').value)*1000)});
 const limits=()=>({minMax:num(S.data&&S.data.min_block_max_us)||100000,gapMin:num(S.data&&S.data.gap_merge_min_us)||100000,gapMax:num(S.data&&S.data.gap_merge_max_us)||10000000});

 // ---------- 渲染 ----------
 function renderStatus(d){
  const s=(d&&d.status)||{},ready=!!(d&&d.ready);
  $('readyChip').textContent=ready?'模块就绪 · GPIO'+d.pin:'模块未就绪';
  $('readyChip').className='chip'+(ready?'':' warn');
  $('stateChip').textContent=ready?(s.state||'—'):'未就绪';
  $('stateChip').className='chip'+(ready&&s.noisy?' warn':'');
  $('levelV').textContent=ready?(s.level_blocked?'遮挡中（电平 '+s.raw_level+'）':'畅通（电平 '+s.raw_level+'）'):'—';
  $('stateV').textContent=ready?(s.state||'—'):'—';
  $('countV').textContent=ready?String(num(s.count)):'—';
  $('passesV').textContent=ready?String(num(s.passes_ended)):'—';
  $('rateV').textContent=ready?fmtRate(s.edge_rate):'—';
  $('stormV').textContent=ready?num(s.storms)+' 次':'—';
  $('glitchV').textContent=ready?String(num(s.glitches)):'—';
  $('lastV').textContent=ready&&num(s.last_start_s)>=0
   ?('开机 '+num(s.last_start_s).toFixed(3)+' 秒开始，经过 '+fmtUs(num(s.last_duration_ms)*1000)+'（遮挡 '+fmtUs(num(s.last_blocked_ms)*1000)+'），空隙 '+num(s.last_gaps)+' 个（最大 '+fmtUs(num(s.last_max_gap_ms)*1000)+'）')
   :'尚无';
  $('rangeV').textContent=ready&&num(s.longest_pass_ms)>0?('最短 '+fmtUs(num(s.shortest_pass_ms)*1000)+' / 最长 '+fmtUs(num(s.longest_pass_ms)*1000)):'—';
  $('noisyZone').hidden=!(ready&&s.noisy);
  $('resetBtn').disabled=!ready||S.busy;
 }
 function fillParams(d){
  $('minBlock').value=usToInput(d.min_block_us);
  $('gapMerge').value=usToInput(d.gap_merge_us);
  const defs=(d.defaults||{}),custom=num(d.min_block_us)!==num(defs.min_block_us)||num(d.gap_merge_us)!==num(defs.gap_merge_us);
  $('paramChip').textContent=custom?'已自定义':'出厂默认';
  $('paramChip').className='chip'+(custom?' warn':'');
  updateGapHint();
 }
 function updateGapHint(){
  const p=inputs();
  $('gapHint').textContent='范围 '+fmtUs(100000)+' ~ '+fmtUs(limits().gapMax)+'。当前 '+(p.gap_merge_us>=1000000?(p.gap_merge_us/1000000).toFixed(2)+' 秒':fmtUs(p.gap_merge_us))+'；出厂 1000 毫秒（1.0 秒）。';
  $('gapWarn').className=p.gap_merge_us>=2000000?'msg show warn':'msg';
 }
 // 与固件 IrParamsCheck 同口径；返回错误文案（空串 = 合法）
 function validate(p){
  const l=limits();
  if(!(p.min_block_us>=0))return '请填写最短有效遮挡';
  if(p.min_block_us>l.minMax)return '最短有效遮挡必须在 0 ~ 100 毫秒之间';
  if(!(p.gap_merge_us>=l.gapMin))return '空隙合并窗口必须在 100 毫秒 ~ 10 秒之间';
  if(p.gap_merge_us>l.gapMax)return '空隙合并窗口必须在 100 毫秒 ~ 10 秒之间';
  if(p.min_block_us>=p.gap_merge_us)return '最短有效遮挡必须小于空隙合并窗口';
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
  const defs=(S.data&&S.data.defaults)||{min_block_us:1000,gap_merge_us:1000000};
  save({min_block_us:num(defs.min_block_us),gap_merge_us:num(defs.gap_merge_us)},'已恢复出厂参数');
 };
 $('resetBtn').onclick=async()=>{
  if(S.busy)return;
  if(!await L.confirm('计数清零','将计数器与经过统计清零（不影响参数），确定？','清零'))return;
  try{await L.api('/api/ir/reset','POST',{});toast('计数已清零');await load()}
  catch(e){showMsg('pageMsg','err',e.message)}
 };
 $('refreshBtn').onclick=()=>load();
 ['minBlock','gapMerge'].forEach(id=>$(id).addEventListener('input',()=>{S.dirty=true;hideMsg('paramMsg');updateGapHint()}));
 load();

  const timer=setInterval(()=>{if(!document.hidden&&!S.busy)load()},1000);
 window.addEventListener('pagehide',()=>clearInterval(timer));
})();
