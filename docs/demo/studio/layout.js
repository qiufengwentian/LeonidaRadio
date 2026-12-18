// Standalone preview only. Store motion as fractions of the stage, independent of resolution.
(()=>{
 const scene=document.querySelector('.scene'), toolbar=document.querySelector('footer.bar');
 const keys=['board','lyrics','radio','police'], labels=['战术板','歌词','汽车电台','警频'];
 let editing=false, drag=null, positions={};
 try{positions=JSON.parse(localStorage.getItem('studio.positions'))||{}}catch{}
 const button=(title,fn)=>{
 const b=document.createElement('button');b.textContent=title;b.onclick=fn;
 toolbar.insertBefore(b,document.getElementById('swap'));return b};
 const edit=button('编辑布局',()=>{
 editing=!editing;edit.textContent=editing?'完成布局':'编辑布局';reset.hidden=!editing;
 edit.classList.toggle('active',editing);
 if(editing)setDemo({hud:true});
 refresh();
 });
 const reset=button('恢复位置',()=>{positions={};save();refresh()});reset.hidden=true;
 function save(){try{localStorage.setItem('studio.positions',JSON.stringify(positions))}catch{}}
 const handles=keys.map((key,i)=>{
 const target=document.querySelector(key==='lyrics'?'.lyrics':'#'+key);
 const handle=document.createElement('button');handle.className='grip';handle.hidden=true;
 handle.textContent='✥ '+labels[i];scene.append(handle);
 handle.onpointerdown=e=>{
 const stage=scene.getBoundingClientRect(),box=region(),pos=positions[key]||[0,0];
 drag={id:e.pointerId,x:e.clientX,y:e.clientY,stage,box,pos};
 handle.setPointerCapture(e.pointerId);
 };
 handle.onpointermove=e=>{
 if(!drag||drag.id!==e.pointerId||!handle.hasPointerCapture(e.pointerId))return;
 const {stage,box,pos,x,y}=drag;
 const move=(delta,lo,hi)=>Math.max(lo,Math.min(hi,delta));
 let dx=move(e.clientX-x,stage.left-box.left+4,stage.right-box.right-4);
 let dy=move(e.clientY-y,stage.top-box.top+4,stage.bottom-box.bottom-4);
 if(Math.abs(pos[0]*stage.width+dx)<7)dx=-pos[0]*stage.width;
 if(Math.abs(pos[1]*stage.height+dy)<7)dy=-pos[1]*stage.height;
 positions[key]=[pos[0]+dx/stage.width,pos[1]+dy/stage.height];render()
 };
 handle.onlostpointercapture=()=>{drag=null;save()};
 function region(){
 if(key!=='lyrics')return target.getBoundingClientRect();
 const b=target.getBoundingClientRect();
 return new DOMRect(b.left+b.width*.62,b.top+b.height*.18,b.width*.35,b.height*.6)
 }
 function render(){
 const [x,y]=positions[key]||[0,0];
 target.style.translate=x*100+'cqw '+y*100+'cqh';
 const s=scene.getBoundingClientRect(),b=region();
 handle.hidden=!editing||!b.width||!b.height;
 if(!handle.hidden)Object.assign(handle.style,{left:b.left-s.left+'px',top:b.top-s.top+'px',width:b.width+'px',height:b.height+'px'});
 }
 return render;
 });
 function refresh(){handles.forEach(fn=>fn())}
 new ResizeObserver(refresh).observe(scene);
 document.fonts.ready.then(refresh);refresh();
 window.addEventListener('keydown',e=>{if(editing&&e.key==='Escape'&&document.querySelector('#settings').hidden)edit.click()});
 window.addEventListener('click',()=>{if(editing)requestAnimationFrame(refresh)});
 window.addEventListener('input',()=>{if(editing)requestAnimationFrame(refresh)});
})();
