(()=>{
const $=q=>document.querySelector(q), all=q=>document.querySelectorAll(q), scene=$('.scene');
const defaults={mode:'a',reverse:false,language:'both',sweep:true,originalOnly:false,color:'auto',info:true,gap:-4,scale:.7,hud:true,mica:false,ped:'head',radio:'zh',police:'zh',board:true,version:2};
let saved={};try{saved=JSON.parse(localStorage.getItem('leonida.studio.v1'))}catch{}
if(saved && saved.version!==2){delete saved.scale;delete saved.hud}
const d=window.demo={...defaults,...saved};
if(['#a','#b'].includes(location.hash))d.mode=location.hash.slice(1);
const rows=[
['风从|海面|吹来','Wind |off |the water',[0,.23,.56,1]],
['电台|唤醒|夜晚','Radio |wakes |the night',[0,.32,.53,1]],
['霓虹|落在|你肩头','Neon |on |your shoulders',[0,.28,.46,1]],
['车灯|吻过|海岸线','Lights |kiss |the coast',[0,.25,.49,1]],
['转过|最后|一个弯','Take |the last |turn',[0,.18,.61,1]],
['让月光|带我们|回家','Moonlight |leads us |home',[0,.41,.68,1]],
['留住|这片|蓝色','Hold |on to |the blue',[0,.34,.54,1]],
['直到|天边|破晓','Till |the break |of dawn',[0,.23,.62,1]]
];
const verses=rows.map(row=>{
 const el=document.createElement('div');el.className='verse';
 const lines=['zh','en'].map((lang,k)=>{
 const line=document.createElement('div');line.className='line '+lang;
 const groups=row[k].split('|'), words=groups.join('');
 line.innerHTML='<span class="base">'+words+'</span><span aria-hidden="true" class="sung">'+words+'</span>';
 el.append(line);let n=0;
 return {line,lang,sung:line.lastChild,stops:[0,...groups.map(g=>(n+=g.length)/words.length)]}
 });$('.lyrics').append(el);return{el,lines}
});
let t=0,playing=true,last=performance.now(),active=-1;
function paint(){
 window.paintPed?.(t);
 const idx=Math.floor(t/4)%8;
 if(active!==idx){
 active=idx;verses.forEach(({el,lines},i)=>{
 el.dataset.offset=((i-idx+12)%8)-4;
 for(const {sung} of lines)sung.style.clipPath='inset(0 100% 0 0)';
 })}
 const p=Math.min(1,(t%4)/3.72),beat=rows[idx][2],j=p<beat[1]?0:p<beat[2]?1:2;
 for(const {sung,stops} of verses[idx].lines){
 const fill=stops[j]+(stops[j+1]-stops[j])*(p-beat[j])/(beat[j+1]-beat[j]);
 sung.style.clipPath='inset(0 '+(100*(1-fill))+'% 0 0)';
 }
 $('#song').classList.toggle('out',!d.info||t>=4);
 $('#seek').value=t;$('footer.bar time').textContent='00:'+String(Math.floor(t)).padStart(2,'0');
}
function caption(id,lang,zh,en){
 $(id).innerHTML=lang==='off'?'':lang==='en'?'<small>'+en+'</small>':zh+(lang==='both'?'<br><small>'+en+'</small>':'')
}
window.setDemo=patch=>{
 Object.assign(d,patch);d.scale=Math.max(.5,Math.min(1,Number(d.scale)||.7));
 try{localStorage.setItem('leonida.studio.v1',JSON.stringify(d))}catch{}
 scene.className='scene mode-'+d.mode+(d.reverse?' reverse':'')+(d.language==='both'?'':' single')+(d.sweep?'':' steady');
 scene.style.setProperty('--tracking',d.gap/27+'em');scene.style.setProperty('--zoom',d.scale);
 for(const {lines} of verses)for(const {line,lang,sung} of lines){
 line.hidden=d.language!=='both'&&d.language!==lang;sung.hidden=!d.sweep||(d.originalOnly&&lang==='zh');
 sung.style.color=d.color==='auto'?'':d.color;
 }
 all('[data-mode]').forEach(b=>b.classList.toggle('active',b.dataset.mode===d.mode));
 $('#swap').classList.toggle('active',d.reverse);$('#hud').classList.toggle('active',d.hud);
 $('#layout').hidden=!d.hud;$('#board').hidden=!d.board;scene.classList.toggle('mica',d.mica);
 window.updatePed?.(d);
 caption('#radio',d.radio,'<span>DJ：</span> 今晚天晴，绕点远路回家吧。','Clear skies tonight. Take the long way home.');
 caption('#police',d.police,'<span>警频：</span> 发现嫌疑人，正沿海洋大道北行。','Suspect spotted heading north on Ocean Drive.');
 paint();
};
all('[data-mode]').forEach(b=>b.onclick=()=>setDemo({mode:b.dataset.mode}));
$('#hud').onclick=()=>setDemo({hud:!d.hud});$('#swap').onclick=()=>setDemo({reverse:!d.reverse});
$('#gear').onclick=()=>openSettings();
$('#full').onclick=()=>document.fullscreenElement?document.exitFullscreen():scene.requestFullscreen();
$('#play').onclick=()=>{playing=!playing;$('#play').textContent=playing?'Ⅱ':'▶'};
$('#seek').oninput=e=>{
 t=Math.min(31.999,+e.target.value);paint();
 // A seek can skip several verses. Finish their transitions before they cross.
 $('.lyrics').getAnimations({subtree:true}).forEach(animation=>animation.finish());
};
document.addEventListener('keydown',e=>{
 if(e.ctrlKey&&e.altKey&&(e.code==='Digit0'||e.code==='Numpad0')){e.preventDefault();if(document.fullscreenElement)document.exitFullscreen();$('#settings').hidden?openSettings():closeSettings()}
 if(!$('#settings').hidden)return;
 if(e.code==='Space'&&e.target===document.body){e.preventDefault();$('#play').click()}
 if(!e.ctrlKey&&!e.altKey&&['a','b'].includes(e.key))setDemo({mode:e.key});
});
setDemo({});
function tick(now){if(playing&&!document.hidden){t=(t+Math.min(.15,(now-last)/1000))%32;paint()}last=now;requestAnimationFrame(tick)}
requestAnimationFrame(tick)
})();
