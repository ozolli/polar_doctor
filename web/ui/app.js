/* Polar Doctor : la page. Navigateurs visés : ES2018 (pas de ?. ni ??, un écran de bord peut être ancien). */
const $=s=>document.querySelector(s),$$=s=>[...document.querySelectorAll(s)];
const store=(k,v)=>{try{if(v===undefined)return localStorage.getItem(k);localStorage.setItem(k,v);}catch(e){return null;}};
const _fetch=window.fetch;window.fetch=async(...a)=>{const r=await _fetch(...a);if(r.status===401)location.href='/';return r;};   /* session expirée -> connexion */
const jget=u=>fetch(u).then(r=>r.json());
const jpost=(u,b)=>fetch(u,{method:'POST',body:b||''}).then(r=>r.json()).catch(()=>({}));
let lang=store('lang')||((navigator.language||'fr').toLowerCase().startsWith('fr')?'fr':'en');
let theme=store('theme')||((window.matchMedia&&matchMedia('(prefers-color-scheme: light)').matches)?'light':'dark');
const nb=s=>lang==='fr'?s.replace(/ ([:;?!»])/g,'\u00a0$1').replace(/« /g,'«\u00a0'):s;
const T=(k,o)=>{const e=TX[k];if(!e)return k;const s=nb(e[lang==='fr'?0:1]);return o?s.replace(/\{(\w+)\}/g,(m,x)=>o[x]!=null?o[x]:m):s;};
const esc=s=>String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/"/g,'&quot;').replace(/'/g,'&#39;');
const num=v=>Math.max(0,parseFloat(String(v).replace(',','.'))||0);   /* « 5,8 » accepté */
const fmt=(v,d)=>{const s=(+v).toFixed(d==null?1:d);return lang==='fr'?s.replace('.',','):s;};
const fmtw=v=>fmt(v,v%1?1:0);
const list=a=>a.length<2?a.join(''):a.slice(0,-1).join(', ')+(lang==='fr'?' et ':' and ')+a[a.length-1];
const quot=n=>lang==='fr'?'«\u00a0'+n+'\u00a0»':'“'+n+'”';
const day=d=>d.toLocaleDateString(lang,{day:'numeric',month:'long',year:'numeric'}),hour=d=>d.toLocaleTimeString(lang,{hour:'2-digit',minute:'2-digit'});
const errT=e=>TX['e_'+e]?T('e_'+e):T('e_other');
const qb=k=>'<button class="q" type="button" data-q="'+k+'">?</button>';

/* P : polaire affichée. BOAT : /api/boat. CFG : réglages du bateau (en cours d'édition). LIVE : /api/live. */
let P=null,DIRTY=false,BOAT={polars:[],files:[]},BOATS={recent:[]},CFG=null,SCFG=null,CDIRTY=false,LIVE=null,VIEW='home',SUB='diag',GRID=false;
let CMPN='',CMP=null,CMPD=null;   /* polaire comparée, et sa courbe au vent choisi */
let TG={w:12,a:60,c:null};try{const t=JSON.parse(store('target')||'null');if(t&&t.w>0&&t.a>=0)TG={w:t.w,a:t.a,c:null};}catch(e){}
const has=()=>!!(P&&P.tws&&P.tws.length&&P.twa.length);
const pname=()=>P&&P.name||'';
const defs=()=>SCFG&&SCFG.polars||[];
const usable=()=>BOAT.polars.filter((p,i)=>!(BOAT.files[i]&&BOAT.files[i].size===0));
const emptyDefs=()=>{const u=usable(),a=defs().map(d=>d.name).filter(n=>u.indexOf(n)<0);BOAT.polars.forEach(n=>{if(u.indexOf(n)<0&&a.indexOf(n)<0)a.push(n);});return a;};

/* ------------------------------------------------ messages, dialogues, définitions */
let toastT=null;
function toast(txt,undo){const t=$('#toast');clearTimeout(toastT);t.textContent='';const s=document.createElement('span');s.textContent=txt;t.appendChild(s);
 if(undo){const b=document.createElement('button');b.textContent=T('undo');b.onclick=()=>{t.hidden=true;undo();};t.appendChild(b);}
 const x=document.createElement('button');x.textContent=T('close');x.onclick=()=>{t.hidden=true;};t.appendChild(x);t.hidden=false;toastT=setTimeout(()=>{t.hidden=true;},undo?20000:7000);}
/* Dialogue : boutons = [[libellé, valeur, classe]] ; renvoie la valeur, null si refermé. body = HTML déjà échappé. */
function dialog(title,body,buttons,ready){return new Promise(res=>{const from=document.activeElement,v=document.createElement('div');v.className='veil';
 v.innerHTML='<div class="dlg" role="dialog" aria-modal="true" aria-labelledby="dlgt"><h2 id="dlgt">'+esc(title)+'</h2><div class="dlgb">'+body+'</div><div class="end">'+buttons.map((b,i)=>'<button class="btn '+(b[2]||'')+'" data-i="'+i+'">'+esc(b[0])+'</button>').join('')+'</div></div>';
 const end=r=>{removeEventListener('keydown',key,true);v.remove();if(from&&from.focus)from.focus();res(r);};
 const key=e=>{if(e.key==='Escape'){e.stopPropagation();end(null);}else if(e.key==='Tab'){const f=[...v.querySelectorAll('button,input,select,a')].filter(x=>!x.disabled&&x.offsetParent),a=f[0],z=f[f.length-1];
  if(e.shiftKey&&document.activeElement===a){e.preventDefault();z.focus();}else if(!e.shiftKey&&document.activeElement===z){e.preventDefault();a.focus();}}};
 v.addEventListener('mousedown',e=>{if(e.target===v)end(null);});
 v.querySelectorAll('.end button').forEach(b=>b.onclick=()=>{const x=buttons[+b.dataset.i][1];if(typeof x==='function')x(end,v);else end(x);});
 addEventListener('keydown',key,true);document.body.appendChild(v);if(ready)ready(v,end);
 const f=v.querySelector('.dlgb input:not([type=file]),.dlgb select')||v.querySelector('.end .pri')||v.querySelector('.end button');if(f)f.focus();});}
const ask=(title,txt,yes,no)=>dialog(title,'<p>'+esc(txt)+'</p>',[[no||T('cancel'),null],[yes,true,'pri']]);
let popFor=null;
function popClose(){const p=$('#pop');if(p)p.remove();popFor=null;}
document.addEventListener('click',e=>{const q=e.target.closest('.q');
 if(q){e.preventDefault();const same=popFor===q;popClose();if(same)return;const d=QX[q.dataset.q][lang==='fr'?0:1],p=document.createElement('div');p.id='pop';p.setAttribute('role','status');p.innerHTML='<b>'+esc(nb(d[0]))+'</b>'+esc(nb(d[1]));document.body.appendChild(p);
  const r=q.getBoundingClientRect();p.style.left=Math.max(8,Math.min(innerWidth-p.offsetWidth-8,r.left-20))+scrollX+'px';p.style.top=(r.bottom+8+p.offsetHeight>innerHeight?r.top-p.offsetHeight-8:r.bottom+8)+scrollY+'px';popFor=q;return;}
 if(!e.target.closest('#pop'))popClose();
 const m=$('#pmenu');if(m.open&&(!e.target.closest('#pmenu')||e.target.closest('#pmenu button')))m.open=false;});
addEventListener('keydown',e=>{if(e.key!=='Escape')return;if(popFor){popFor.focus();popClose();}else if($('#pmenu').open){$('#pmenu').open=false;$('#pmenu summary').focus();}else if(!$('#help').hidden)helpClose();});
const msg=(lvl,b,txt,btn)=>'<div class="msg '+lvl+'"><div><b>'+esc(b)+'</b>'+(txt?esc(txt):'')+'</div>'+(btn?'<button class="btn mini" data-go="'+btn[1]+'">'+esc(btn[0])+'</button>':'')+'</div>';

/* ------------------------------------------------ tracé */
/* = polar_curve_bsp (polar_data.c) : Hermite cubique, nœuds [TWA, BSP, pente PCHIP] */
function hermAt(P,k,a){const h=P[k+1][0]-P[k][0],t=(a-P[k][0])/h,t2=t*t,t3=t2*t;
 return (2*t3-3*t2+1)*P[k][1]+(t3-2*t2+t)*h*P[k][2]+(-2*t3+3*t2)*P[k+1][1]+(t3-t2)*h*P[k+1][2];}
/* BSP de la courbe tracée sous l'angle twa, 0 hors des nœuds */
function curveAt(c,twa){const P=c&&c.pts;if(!P||!P.length||twa<P[0][0]||twa>P[P.length-1][0])return 0;if(P.length===1)return P[0][1];
 for(let k=0;k<P.length-1;k++)if(twa<=P[k+1][0])return hermAt(P,k,twa);return 0;}
/* Morceau [a0, a1] de la courbe, pas ≤ 1° */
function strokePart(x,P,px,a0,a1){a0=Math.max(a0,P[0][0]);a1=Math.min(a1,P[P.length-1][0]);if(a1<=a0)return;x.beginPath();let f=1;
 for(let k=0;k<P.length-1;k++){const b0=Math.max(a0,P[k][0]),b1=Math.min(a1,P[k+1][0]);if(b1<=b0)continue;const N=Math.max(2,Math.ceil(b1-b0));
  for(let i=f?0:1;i<=N;i++){const a=b0+(b1-b0)*i/N,q=px(a,hermAt(P,k,a));f?x.moveTo(q[0],q[1]):x.lineTo(q[0],q[1]);f=0;}}x.stroke();}
/* Trait plein sur la plage utile, fin au-delà des meilleurs angles (près trop serré, portant trop bas) */
function drawCurve(x,c,px,color,w){x.strokeStyle=color;x.lineWidth=w;strokePart(x,c.pts,px,c.a_up,c.a_dn);
 x.globalAlpha=.6;x.lineWidth=Math.max(.8,w*.4);strokePart(x,c.pts,px,0,c.a_up);strokePart(x,c.pts,px,c.a_dn,180);x.globalAlpha=1;}
/* Couleur d'un vent : du bleu clair (faible) au bleu nuit (fort), l'inverse en thème sombre */
const RAMP={light:[[86,164,232],[33,93,207],[24,26,92]],dark:[[62,96,190],[96,160,246],[216,232,255]]};
function col(i,n){const r=RAMP[theme==='light'?'light':'dark'],t=n>1?i/(n-1)*2:1,k=t<1?0:1,f=t-k;return 'rgb('+r[k].map((v,j)=>Math.round(v+(r[k+1][j]-v)*f)).join(',')+')';}
const colOf=t=>{const i=P.tws.indexOf(t);return col(i<0?0:i,P.tws.length);};
function shownIdx(){let a=+$('#from').value,b=+$('#to').value;if(a>b){const t=a;a=b;b=t;}const r=[];for(let i=a;i<=b;i++)r.push(i);return r;}
const cssv=n=>getComputedStyle(document.body).getPropertyValue(n).trim();
let G={cx:0,cy:0,R:0,top:1},HOV=null;
let Z={k:1,x:0,y:0};   /* zoom ×k ; (x, y) = point (en nœuds, repère du pôle) placé à la position du pôle sans zoom : ancré dans les données */
/* Demi-polaire dans le canevas c. o : items [{c, color, tws, w}], cmps (tirets), pts (mesures), cur, ray, mini. Renvoie le repère. */
function paint(c,o){const x=c.getContext('2d'),W=c.clientWidth,H=c.clientHeight,dpr=window.devicePixelRatio||1;c.width=Math.round(W*dpr);c.height=Math.round(H*dpr);x.setTransform(dpr,0,0,dpr,0,0);x.clearRect(0,0,W,H);
 const bd=cssv('--line'),mu=cssv('--muted'),bg=cssv('--bg'),coral=cssv('--coral'),z=o.mini?{k:1,x:0,y:0}:Z;
 let mx=0;o.items.concat(o.cmps||[]).forEach(it=>it.c.pts.forEach(q=>{mx=Math.max(mx,q[1]);}));
 (o.pts||[]).forEach(q=>{mx=Math.max(mx,q[1]);});if(o.cur)mx=Math.max(mx,o.cur[1]);if(mx<=0)mx=8;
 const ring=mx>24?4:2,top=Math.max(ring,Math.ceil(mx/ring)*ring),by=H*.5,R=Math.min(H*.5-26,W-94),bx=o.mini?34:44+Math.max(0,(W-94-R)*.4),s0=R/top,s=s0*z.k,cx=bx-s*z.x,cy=by+s*z.y,zm=z.k>1;   /* (cx, cy) = pôle à l'écran */
 const g={cx:cx,cy:cy,R:R,top:top,s:s,s0:s0,bx:bx,by:by,W:W,H:H},rad=Math.PI/180;
 const px=(twa,bsp)=>[cx+s*bsp*Math.sin(twa*rad),cy-s*bsp*Math.cos(twa*rad)];
 x.strokeStyle=bd;x.fillStyle=mu;x.font='13px system-ui,sans-serif';x.textAlign='left';x.textBaseline='middle';x.lineWidth=1;
 let rs=ring;if(zm)for(const r of [.5,1])if(s*r>=40){rs=r;break;}   /* zoomé : cercles plus serrés (≥ 40 px) */
 const la=zm?Math.max(0,Math.min(180,Math.atan2(W/2-cx,cy-H/2)/rad)):0;   /* zoomé : graduations le long du rayon qui passe par le centre de la vue */
 for(let r=rs;r<=top+.001;r+=rs){x.beginPath();for(let t=0;t<=180;t+=zm?.5:2){const p=px(t,r);t===0?x.moveTo(p[0],p[1]):x.lineTo(p[0],p[1]);}x.stroke();
  const lp=px(la,r);if(zm)x.fillText(fmtw(r),lp[0]+3,lp[1]+3);else{x.textAlign='right';x.fillText(fmtw(r),lp[0]-6,lp[1]);x.textAlign='left';}}
 const edge=t=>{const d=[Math.sin(t*rad),-Math.cos(t*rad)],q0=[cx,cy],lim=[W,H];let lo=0,hi=s*top*1.06;   /* zoomé : étiquette d'angle au bord de la vue */
  for(let i=0;i<2;i++){if(Math.abs(d[i])<1e-9){if(q0[i]<16||q0[i]>lim[i]-16)return null;continue;}let a=(16-q0[i])/d[i],b=(lim[i]-16-q0[i])/d[i];if(a>b){const q=a;a=b;b=q;}lo=Math.max(lo,a);hi=Math.min(hi,b);}
  return lo<=hi?[q0[0]+d[0]*hi,q0[1]+d[1]*hi]:null;};
 const lab=[];   /* zoomé : pas d'étiquette sous les boutons ni à moins de 34 px d'une autre */
 for(let t=0;t<=180;t+=o.mini?30:z.k>=3?5:15){x.beginPath();x.moveTo(cx,cy);const p=px(t,top);x.lineTo(p[0],p[1]);x.stroke();
  const lp=zm?edge(t):[cx+(R+9)*Math.sin(t*rad),cy-(R+13)*Math.cos(t*rad)];
  if(lp&&(!zm||(!(lp[0]>W-170&&lp[1]<60)&&lab.every(q=>Math.hypot(q[0]-lp[0],q[1]-lp[1])>34)))){x.fillText(t+'°',lp[0]-(t===0||t===180?5:0),lp[1]);lab.push(lp);}}
 x.setLineDash([7,5]);(o.cmps||[]).forEach(q=>{x.strokeStyle=q.color;x.lineWidth=1.6;strokePart(x,q.c.pts,px,0,180);});x.setLineDash([]);
 const it=o.items.filter(q=>q.c.pts.length>1);it.forEach(q=>drawCurve(x,q.c,px,q.color,q.w||2));
 if(o.ray){const p=px(o.ray[0],o.ray[1]),e=px(o.ray[0],top);x.strokeStyle=coral;x.lineWidth=1.5;x.beginPath();x.moveTo(cx,cy);x.lineTo(e[0],e[1]);x.stroke();if(o.ray[1]>0)dot(x,p,6,coral,bg);}
 /* force du vent écrite sur sa courbe, là où elle est la plus large, sauf si elle en recouvre une autre */
 if(!zm){const put=[];x.textAlign='center';x.font='600 12px system-ui,sans-serif';
  it.slice().sort((a,b)=>(b.w||0)-(a.w||0)).forEach(q=>{if(q.tws==null)return;let b=0,ba=0;for(let a=60;a<=130;a+=2){const v=curveAt(q.c,a);if(v>b){b=v;ba=a;}}if(!b)return;
   for(const a of [ba,ba-12,ba+12,ba-24,ba+24]){const v=curveAt(q.c,a);if(!v)continue;const p=px(a,v);if(put.some(r=>Math.abs(r[0]-p[0])<24&&Math.abs(r[1]-p[1])<15))continue;
    const t=fmtw(q.tws),w=x.measureText(t).width+7;x.fillStyle=bg;x.fillRect(p[0]-w/2,p[1]-8,w,16);x.fillStyle=q.w>2?cssv('--coralt'):cssv('--ink');x.fillText(t,p[0],p[1]);put.push(p);break;}});x.textAlign='left';}
 if(o.pts){x.fillStyle=mu;x.globalAlpha=.6;o.pts.forEach(q=>{const p=px(q[0],q[1]);x.beginPath();x.arc(p[0],p[1],2,0,7);x.fill();});x.globalAlpha=1;}
 if(o.cur&&o.cur[1]>0)dot(x,px(o.cur[0],o.cur[1]),7,coral,bg);
 return g;}
function dot(x,p,r,c,bg){x.fillStyle=bg;x.beginPath();x.arc(p[0],p[1],r+2,0,7);x.fill();x.fillStyle=c;x.beginPath();x.arc(p[0],p[1],r,0,7);x.fill();}
/* Courbes du fichier affiché, dans la plage de vents choisie */
const fileItems=()=>has()?shownIdx().map(s=>({c:P.curves[s],color:col(s,P.tws.length),tws:P.tws[s]})).filter(o=>o.c&&o.c.pts.length>1):[];
const cmpCurve=t=>CMP&&CMP.curves.find(c=>c.tws===t);
let ITEMS=[];
function draw(){const cv=$('#cv');if(!cv.clientWidth)return;const live=VIEW==='live';let o;
 if(live){const L=LIVE&&LIVE.on&&LIVE.curves&&LIVE.curves.length,cw=LIVE&&LIVE.on&&LIVE.cur?Math.max(16,Math.ceil(LIVE.cur[2]*1.4/8)*8):999;   /* en mer : les vents proches du vent du moment */
  o={items:L?LIVE.curves.map((c,i)=>({c:c,color:col(i,LIVE.tws.length),tws:LIVE.tws[i]})):fileItems(),pts:LIVE&&LIVE.on?LIVE.pts:null,cur:LIVE&&LIVE.on?LIVE.cur:null};
  o.items=o.items.filter(it=>it.tws<=cw);if(LIVE&&LIVE.on&&LIVE.cur&&TGL.c&&TGL.c.pts.length>1)o.items.push({c:TGL.c,color:cssv('--coral'),tws:TGL.k,w:3.5});
 }else{if(!has())return;const items=fileItems(),cmps=items.map(it=>({c:cmpCurve(it.tws),color:it.color}));
  if(!PRT&&TG.c&&TG.c.pts.length>1){items.push({c:TG.c,color:cssv('--coral'),tws:TG.w,w:3.5});if(CMPD&&CMPD.pts&&CMPD.pts.length>1)cmps.push({c:CMPD,color:cssv('--coral')});}
  if(HOV){const h=items.find(it=>it.tws===HOV&&!it.w);if(h)h.w=3;}
  o={items:items,cmps:cmps.filter(q=>q.c&&q.c.pts.length>1),ray:TG.c&&!PRT?[TG.a,curveAt(TG.c,TG.a)]:null};}
 o.items=o.items.filter((it,i)=>it.w>3||it.tws!==(live?LIVE&&LIVE.on&&TGL.c?TGL.k:-1:TG.c&&!PRT?TG.w:-1));ITEMS=o.items;
 G=paint(cv,o);const zm=Z.k>1;cv.classList.toggle('zoomed',zm);$('#zrst').hidden=!zm;
 cv.setAttribute('aria-label',(live?T('lvcv',{p:livePolar()}):quot(pname()))+' · '+o.items.map(i=>T('windn',{n:fmtw(i.tws)})).join(', '));}
function legend(){if(!has())return;const s=shownIdx(),c=s.map(i=>col(i,P.tws.length)),l=(k,st)=>'<div class="lg"><i style="'+st+'"></i><span>'+esc(k)+'</span></div>';
 $('#leg').innerHTML='<div class="ramp">'+c.map(k=>'<i style="background:'+k+'"></i>').join('')+'</div><div class="ends"><span>'+esc(T('windn',{n:P.tws[s[0]]}))+'</span><span>'+esc(T('windn',{n:P.tws[s[s.length-1]]}))+'</span></div>'
  +l(T('lgtarget'),'border-top-color:var(--coral);border-top-width:4px')+l(T('lgpoor'),'border-top-color:'+c[Math.floor(c.length/2)]+';border-top-width:1px')
  +(CMP?l(T('lgcmp',{p:CMP.name}),'border-top:2px dashed '+c[Math.floor(c.length/2)]):'');}

/* zoom : molette, glisser, pincement */
const cv=$('#cv');
function zClamp(){if(Z.k<=1.0001){Z={k:1,x:0,y:0};return;}const t=G.top,s=G.s0*Z.k;   /* le centre de la vue reste sur la polaire */
 const xc=Math.max(-.2*t,Math.min(1.2*t,Z.x+(G.W/2-G.bx)/s)),yc=Math.max(-1.2*t,Math.min(1.2*t,Z.y+(G.by-G.H/2)/s));Z.x=xc-(G.W/2-G.bx)/s;Z.y=yc-(G.by-G.H/2)/s;}
function zoomAt(mx,my,f){if(!G.s0)return;const k=Math.max(1,Math.min(30,Z.k*f)),dx=(mx-G.cx)/G.s,dy=(G.cy-my)/G.s,s2=G.s0*k;   /* le point sous le curseur ne bouge pas */
 Z={k:k,x:dx-(mx-G.bx)/s2,y:dy+(my-G.by)/s2};zClamp();draw();}
function zPan(ddx,ddy){if(Z.k<=1||!G.s)return;Z.x-=ddx/G.s;Z.y+=ddy/G.s;zClamp();draw();}
function zReset(){Z={k:1,x:0,y:0};draw();}
cv.addEventListener('wheel',e=>{if(!e.ctrlKey&&Z.k<=1&&e.deltaY>0)return;e.preventDefault();const r=cv.getBoundingClientRect();zoomAt(e.clientX-r.left,e.clientY-r.top,Math.exp(-e.deltaY*(e.deltaMode?.05:.0015)));},{passive:false});
cv.addEventListener('dblclick',zReset);$('#zin').onclick=()=>zoomAt(G.W/2,G.H/2,1.5);$('#zout').onclick=()=>zoomAt(G.W/2,G.H/2,1/1.5);$('#zrst').onclick=zReset;
const PTR=new Map();let PIN=null,MOVED=0;   /* glisser (souris, 1 doigt) = déplacer ; 2 doigts = pincer */
cv.addEventListener('pointerdown',e=>{if(e.pointerType==='mouse'&&e.button!==0)return;PTR.set(e.pointerId,[e.clientX,e.clientY]);if(PTR.size===1)MOVED=0;
 if(PTR.size===2){MOVED=99;const [a,b]=[...PTR.values()];PIN={d:Math.hypot(a[0]-b[0],a[1]-b[1]),m:[(a[0]+b[0])/2,(a[1]+b[1])/2]};}
 if(Z.k>1||PTR.size===2)try{cv.setPointerCapture(e.pointerId);}catch(_){}});
cv.addEventListener('pointermove',e=>{const pv=PTR.get(e.pointerId);if(!pv)return;if(e.pointerType==='mouse'&&!e.buttons){PTR.delete(e.pointerId);return;}const cu=[e.clientX,e.clientY];PTR.set(e.pointerId,cu);MOVED+=Math.hypot(cu[0]-pv[0],cu[1]-pv[1]);
 if(PTR.size===1){zPan(cu[0]-pv[0],cu[1]-pv[1]);return;}
 if(PTR.size===2&&PIN){const [a,b]=[...PTR.values()],d=Math.hypot(a[0]-b[0],a[1]-b[1]),m=[(a[0]+b[0])/2,(a[1]+b[1])/2],r=cv.getBoundingClientRect();
  zPan(m[0]-PIN.m[0],m[1]-PIN.m[1]);if(PIN.d>0&&d>0)zoomAt(m[0]-r.left,m[1]-r.top,d/PIN.d);PIN={d:d,m:m};}});
const ptrUp=e=>{PTR.delete(e.pointerId);PIN=null;};
cv.addEventListener('pointerup',ptrUp);cv.addEventListener('pointercancel',ptrUp);
/* survol : la courbe la plus proche et sa valeur ; clic : elle devient le vent et l'angle choisis */
function under(e){if(!G.s||!ITEMS.length)return null;const r=cv.getBoundingClientRect(),mx=e.clientX-r.left,my=e.clientY-r.top,dx=mx-G.cx,dy=G.cy-my;if(dx<-8)return null;
 const a=Math.max(0,Math.min(180,Math.round(Math.atan2(dx,dy)*180/Math.PI))),d=Math.hypot(dx,dy)/G.s;let b=null;ITEMS.forEach(it=>{const v=curveAt(it.c,a);if(v>0&&(!b||Math.abs(v-d)<Math.abs(b.v-d)))b={v:v,w:it.tws,a:a};});
 if(!b||Math.abs(b.v-d)*G.s>70)return null;b.x=mx;b.y=my;return b;}
cv.addEventListener('mousemove',e=>{const h=e.buttons?null:under(e),t=$('#tip'),w=h?h.w:null;t.hidden=!h;
 if(h){t.innerHTML='<b>'+fmt(h.v)+' '+T('kn')+'</b><br>'+esc(T('tiph',{w:fmtw(h.w),a:h.a}));t.style.left=Math.min(h.x+16,G.W-t.offsetWidth-4)+'px';t.style.top=Math.max(4,h.y-t.offsetHeight-10)+'px';}
 if(w!==HOV){HOV=w;draw();}});
cv.addEventListener('mouseleave',()=>{$('#tip').hidden=true;if(HOV!=null){HOV=null;draw();}});
cv.addEventListener('click',e=>{if(MOVED>5||VIEW==='live')return;const h=under(e);if(h)setTarget(h.w,h.a);});

/* ------------------------------------------------ vitesse visée */
const polMax=()=>{let m=0;P.curves.forEach((c,i)=>{if(c.pts.length>1)m=P.tws[i];});return m;};
let tgSeq=0;
async function loadTarget(){const q=++tgSeq;let c=null,d=null;
 if(has()&&TG.w>0&&TG.w<=polMax()){try{c=await jget('/api/curve?tws='+TG.w);const i=BOAT.polars.indexOf(CMPN);if(CMP&&i>=0)d=await jget('/api/curve?tws='+TG.w+'&i='+i);}catch(e){}}
 if(q!==tgSeq)return;TG.c=c&&c.pts&&c.pts.length>1?c:null;CMPD=d;
 if(TG.c&&!store('target')&&!curveAt(TG.c,TG.a))TG.a=Math.round(TG.c.b_dn>0?TG.c.a_dn:TG.c.b_up>0?TG.c.a_up:TG.c.pts[0][0]);   /* premier affichage : un angle mesuré */
 showTarget();draw();}
function setTarget(w,a){const nw=w!==TG.w;TG.w=w;TG.a=a;store('target',JSON.stringify({w:w,a:a}));if(nw)loadTarget();else{showTarget();draw();}}
function showTarget(){const set=(s,v)=>{if(document.activeElement!==$(s))$(s).value=v;};set('#tgws',TG.w);set('#tgwr',TG.w);set('#tgwa',TG.a);set('#tgar',TG.a);if(!has())return;
 $('#tgwr').max=Math.max(1,polMax());const c=TG.c,o=$('#tgout');
 if(!c){o.innerHTML='<p class="mut">'+esc(TG.w>polMax()?T('tgover',{m:polMax()}):T('tgnocurve'))+'</p>';return;}
 const v=curveAt(c,TG.a),r=TG.a*Math.PI/180,li=(a,b,q)=>'<li><span>'+esc(a)+(q||'')+'</span><span>'+b+'</span></li>',best=(l,a,s)=>s>0?li(l,'<button class="lnk" data-tga="'+Math.round(a)+'">'+esc(T('atdeg',{a:Math.round(a),v:fmt(s)}))+'</button>'):'';let h;
 if(v>0){const aws=Math.sqrt(v*v+TG.w*TG.w+2*v*TG.w*Math.cos(r)),awa=Math.atan2(TG.w*Math.sin(r),v+TG.w*Math.cos(r))*180/Math.PI,g=v*Math.cos(r),cv=CMPD?curveAt(CMPD,TG.a):0;
  h='<p id="tgval" class="num">'+fmt(v)+' <small>'+T('kn')+'</small></p>'+(cv?'<p class="mut">'+esc(quot(CMP.name))+' : '+fmt(cv)+' '+T('kn')+'</p>':'')+'<ul class="facts num">'+li(T(g>=0?'gainup':'gaindn'),fmt(Math.abs(g))+' '+T('kn'),' '+qb('vmg'))+li(T('appwind'),esc(T('appval',{s:fmt(aws),a:Math.round(awa)})));}
 else h='<p>'+esc(T('tgnone',{a:TG.a,b:Math.round(c.pts[0][0]),c:Math.round(c.pts[c.pts.length-1][0])}))+'</p><ul class="facts num">';
 o.innerHTML=h+best(T('bestup'),c.a_up,c.b_up)+best(T('bestdn'),c.a_dn,c.b_dn)+'</ul><p class="mut sm" style="margin-top:8px">'+esc(T('tghint'))+'</p>';}
$('#tgout').addEventListener('click',e=>{if(e.target.dataset.tga)setTarget(TG.w,+e.target.dataset.tga);});
['#tgws','#tgwr'].forEach(s=>$(s).addEventListener('input',e=>{const v=Math.min(99,num(e.target.value));if(v>0)setTarget(v,TG.a);}));
['#tgwa','#tgar'].forEach(s=>$(s).addEventListener('input',e=>{if(e.target.value!=='')setTarget(TG.w,Math.min(180,Math.round(num(e.target.value))));}));
$('#from').onchange=$('#to').onchange=()=>{legend();draw();};
const opt=(sel,arr,val)=>{sel.innerHTML=arr.map((v,i)=>'<option value="'+i+'"'+(i===val?' selected':'')+'>'+v+' '+T('kn')+'</option>').join('');};

/* ------------------------------------------------ chargements */
async function load(){const o=P,oi=+$('#from').value,oj=+$('#to').value;try{P=await jget('/api/polar');}catch(e){P=null;}DIRTY=false;
 if(has()){let a=0,b=P.tws.length-1;while(b>0&&!(P.curves[b]&&P.curves[b].pts.length>1))b--;
  if(o&&o.tws&&o.name===P.name){const i=P.tws.indexOf(o.tws[oi]),j=P.tws.indexOf(o.tws[oj]);if(oi>0&&i>=0)a=i;if(oj<o.tws.length-1&&j>=0)b=j;}   /* même polaire relue : plage de vents gardée */
  opt($('#from'),P.tws,a);opt($('#to'),P.tws,b);if(!o&&!store('target')||TG.w>polMax())TG.w=P.tws.filter(t=>t<=Math.min(12,polMax())).pop()||P.tws[0];}
 await loadCmp();await loadTarget();render();}
async function loadCmp(){CMP=null;CMPD=null;const i=BOAT.polars.indexOf(CMPN);if(CMPN&&i>=0&&CMPN!==pname()){try{const d=await jget('/api/compare?i='+i);if(d.ok)CMP=d;}catch(e){}}else CMPN='';}
async function loadBoat(){try{BOAT=await jget('/api/boat');BOATS=await jget('/api/boats');SCFG=await jget('/api/config');if(!CDIRTY)CFG=JSON.parse(JSON.stringify(SCFG));}catch(e){}renderTop();}
async function reload(){await loadBoat();await load();}
function renderTop(){const n=BOAT.name||'';$('#bname').textContent=BOAT.dir?n:n||T('noboat');$('#blogout').hidden=!BOATS.auth;
 const u=usable(),cur=BOAT.polars[BOAT.current];
 $('#polsel').innerHTML=(u.indexOf(cur)<0?'<option value="" selected>—</option>':'')+u.map(p=>'<option value="'+esc(p)+'"'+(p===cur?' selected':'')+'>'+esc(p)+'</option>').join('')+emptyDefs().map(p=>'<option disabled>'+esc(p+' ('+T('nodata')+')')+'</option>').join('');
 $('#polbox').hidden=!u.length&&!emptyDefs().length;
 const o=u.filter(p=>p!==cur);$('#cmpbox').hidden=!o.length;$('#cmpsel').innerHTML='<option value="">'+T('cmpnone')+'</option>'+o.map(p=>'<option value="'+esc(p)+'"'+(p===CMPN?' selected':'')+'>'+esc(p)+'</option>').join('');}
async function keepTable(){if(!DIRTY)return true;return !!await dialog(T('losetab'),'<p>'+esc(T('losetab2',{p:pname()}))+'</p>',[[T('stay'),null],[T('discard1'),true,'pri']]);}
/* Choisit une polaire par son nom : la liste a pu changer depuis (autre appareil, fichier ajouté) */
async function pick(name){await loadBoat();const i=BOAT.polars.indexOf(name);if(i>=0)await fetch('/api/select?i='+i);await reload();if(LIVE&&LIVE.on)await pollLive();}
$('#polsel').onchange=async e=>{const n=e.target.value;if(!n||!await keepTable()){renderTop();return;}Z={k:1,x:0,y:0};await pick(n);};
$('#cmpsel').onchange=async e=>{CMPN=e.target.value;await loadCmp();await loadTarget();render();};

/* ------------------------------------------------ pages */
const VIEWS=['home','polar','live','import','boat'];
function go(v,s){location.hash=v+(s?'/'+s:'');}
function route(){popClose();const [v,s]=location.hash.slice(1).split('/');const nv=VIEWS.indexOf(v)>=0?v:'home',ch=nv!==VIEW;VIEW=nv;if(VIEW==='polar')SUB=['diag','tab','ang'].indexOf(s)>=0?s:'diag';
 VIEWS.forEach(k=>{$('#v-'+k).hidden=k!==VIEW;});$$('#side [data-v]').forEach(b=>{if(b.dataset.v===VIEW)b.setAttribute('aria-current','page');else b.removeAttribute('aria-current');});
 const w=$('#wrap'),to=VIEW==='live'?$('#livewrap'):$('#pdiag');if(w.parentNode!==to){to.insertBefore(w,to.firstChild);Z={k:1,x:0,y:0};}
 $('#tip').hidden=true;HOV=null;document.title=(VIEW==='home'?'':T('n_'+VIEW)+' · ')+'Polar Doctor';render();if(ch)scrollTo(0,0);}
addEventListener('hashchange',route);
$$('#side [data-v]').forEach(b=>b.onclick=()=>{if(b.dataset.v==='import')$('#impres').innerHTML='',$('#impform').hidden=false;go(b.dataset.v,b.dataset.v==='polar'&&SUB!=='diag'?SUB:'');});
$$('[role=tab]').forEach(b=>{b.onclick=()=>go('polar',b.dataset.s);b.onkeydown=e=>{const d=e.key==='ArrowRight'?1:e.key==='ArrowLeft'?-1:0;if(!d)return;const t=$$('[role=tab]'),n=t[(t.indexOf(b)+d+t.length)%t.length];n.focus();n.click();};});
document.addEventListener('click',e=>{const b=e.target.closest('[data-go]');if(!b)return;const g=b.dataset.go;if(ACT[g])ACT[g]();else go(...g.split('/'));});
const ACT={add:()=>addPolar(),dl:()=>download(),newboat:()=>boatDialog(true),openboat:()=>go('boat'),live:()=>go('live')};
function i18n(){document.documentElement.lang=lang;$$('[data-t]').forEach(e=>{e.textContent=T(e.dataset.t);});$$('[data-ph]').forEach(e=>{e.placeholder=T(e.dataset.ph);});$$('[data-ti]').forEach(e=>{e.title=T(e.dataset.ti);e.setAttribute('aria-label',T(e.dataset.ti));});
 $$('.q').forEach(e=>e.setAttribute('aria-label',nb(QX[e.dataset.q][lang==='fr'?0:1][0])));$('#langlbl').textContent=T('otherlang');$('#themelbl').textContent=T(theme==='dark'?'light':'dark');}
function render(){marks();if(VIEW==='home')renderHome();else if(VIEW==='polar')renderPolar();else if(VIEW==='live')renderLive();else if(VIEW==='import')renderImport();else renderCfg();}
/* Repères de la navigation et barre « modifié, pas enregistré » */
function marks(){const m=(k,on,t)=>{const e=$('#mk-'+k);e.hidden=!on;if(t!=null)e.textContent=t;};m('polar',DIRTY,T('modified'));m('boat',CDIRTY,T('modified'));m('live',LIVE&&LIVE.on);
 const bar=(VIEW==='polar'&&DIRTY)?'unsavedtab':(VIEW==='boat'&&CDIRTY)?'unsavedcfg':'';$('#savebar').hidden=!bar;if(bar)$('#savetxt').textContent=T(bar);
 const r=$('#recpill');r.hidden=!(LIVE&&LIVE.on)||VIEW==='live';if(!r.hidden)r.textContent=T(['warn','bad'].indexOf(liveState().lvl)>=0?'recprob':'recording');}
$('#recpill').onclick=()=>go('live');
$('#sbyes').onclick=()=>VIEW==='boat'?saveCfg():saveTable();
$('#sbno').onclick=async()=>{if(VIEW==='boat'){CDIRTY=false;await loadBoat();render();}else await load();};
addEventListener('beforeunload',e=>{if(DIRTY||CDIRTY){e.preventDefault();e.returnValue='';}});

/* --- accueil --- */
function renderHome(){const boat=!!BOAT.dir,n=usable().length,f=BOAT.files[BOAT.current];
 $('#hometitle').textContent=boat?BOAT.name:n?pname():T('welcome');
 $('#homesub').textContent=n?T(n>1?'homesubn':'homesub1',{n:n})+(has()&&f&&f.mtime?' '+T('homemod',{p:pname(),d:day(new Date(f.mtime*1000))}):''):T('welcome2');
 let h='';const live=LIVE&&LIVE.on,ls=live?liveState():null;
 if(ls&&(ls.lvl==='warn'||ls.lvl==='bad'))h+=msg(ls.lvl,T('i_live'),ls.b,[T('see'),'live']);
 if(DIRTY)h+=msg('warn',T('i_unsaved',{p:pname()}),'',[T('see'),'polar/tab']);
 if(n){const d=countDips();if(d)h+=msg('warn',T(d>1?'i_dips':'i_dip',{n:d,p:pname()}),T('i_dips2'),[T('check'),'polar/tab']);
  if(orphans())h+=msg('warn',T('i_orph'),T('i_orph2'),[T('fix'),'boat']);
  const e=emptyDefs();if(e.length)h+=msg('',e.length>1?T('i_empties',{n:e.length,p:list(e)}):T('i_empty',{p:e[0]}),T(e.length>1?'i_empties2':'i_empty2'));}
 $('#issues').innerHTML=h;
 const setup=!n;$('#setup').hidden=!setup;
 if(setup){const sails=SCFG&&(SCFG.mains.length||SCFG.heads.length),st=(d,t,x)=>'<span class="st'+(d?' done':'')+'">'+esc(d?T('done'):t)+'</span>'+(x||''),b=(t,g,p)=>'<button class="btn mini'+(p?' pri':'')+'" data-go="'+g+'">'+esc(t)+'</button>';
  const li=(a,b2,r)=>'<li><div><b>'+esc(T(a))+'</b><div class="mut sm">'+esc(T(b2))+'</div></div>'+r+'</li>';
  $('#steps').innerHTML=li('s_boat','s_boat2',st(boat,T('todo'),boat?'':b(T('newboat'),'newboat',1)+b(T('open'),'openboat')))+li('s_sails','s_sails2',st(sails,T(boat?'optional':'cantyet'),boat&&!sails?b(T('add'),'boat'):''))+li('s_data','s_data2',st(false,T(boat?'todo':'cantyet')));}
 const I={read:'<path d="M6 3v18M6 4c4 0 5 3 9 4s5 6 2 9-8 1-11 3"/>',live:'<circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="3.5" fill="currentColor"/>',imp:'<path d="M12 3v11M7.5 10l4.5 4.5 4.5-4.5M4 16v4h16v-4"/>',add:'<path d="M6 3h8l4 4v14H6zM12 10v7M8.5 13.5h7"/>',exp:'<path d="M12 15V4M7.5 8.5L12 4l4.5 4.5M4 16v4h16v-4"/>'};
 const t=(i,a,b,g)=>'<button class="task" data-go="'+g+'"><svg class="i" viewBox="0 0 24 24">'+I[i]+'</svg><span><b style="color:var(--ink)">'+esc(a)+'</b>'+esc(b)+'</span></button>';
 $('#tasks').innerHTML=(n?t('read',T('k_read'),T('k_read2'),'polar'):'')+((boat||n)?t('live',T(live?'k_livenow':'k_live'),live?ls.b:T('k_live2'),'live')+t('imp',T('k_import'),T('k_import2'),'import'):'')+(boat&&!n?t('add',T('k_add'),T('k_add2'),'add'):'')+(n&&has()?t('exp',T('k_export'),T('k_export2',{p:pname()}),'dl'):'');
 $('#tasks').previousElementSibling.hidden=!$('#tasks').innerHTML;
 $('#homeright').hidden=!has();if(!has())return;
 const w=P.tws.filter((x,i)=>P.curves[i].pts.length>1),k=w.filter(x=>x<=12).pop()||w[0],i=P.tws.indexOf(k);
 if(i<0){$('#homeright').hidden=true;return;}let b=0,ba=0;for(let a=0;a<=180;a++){const v=curveAt(P.curves[i],a);if(v>b){b=v;ba=a;}}
 $('#homefind').textContent=T('find',{w:k,v:fmt(b)});$('#homefind2').textContent=T('find2',{a:ba,p:pname()});
 const m=w.length,sel=w.filter((x,j)=>m<=6||x===k||j%Math.ceil(m/6)===0);
 $('#homecv').setAttribute('aria-label',T('find',{w:k,v:fmt(b)})+' '+T('find2',{a:ba,p:pname()}));
 paint($('#homecv'),{mini:1,items:sel.map(x=>({c:P.curves[P.tws.indexOf(x)],color:x===k?cssv('--coral'):colOf(x),tws:x,w:x===k?3.5:1.6}))});}
$('#homecv').onclick=()=>go('polar');

/* --- polaire --- */
function renderPolar(){const ok=has();$('#pempty').hidden=ok;$$('.tabs [role=tab]').forEach(b=>{const s=b.dataset.s===SUB;b.setAttribute('aria-selected',s);b.tabIndex=s?0:-1;});
 $('#pdiag').hidden=!ok||SUB!=='diag';$('#ptab').hidden=!ok||SUB!=='tab';$('#pang').hidden=!ok||SUB!=='ang';['#mdl','#mprint','#mret'].forEach(s=>{$(s).hidden=!ok;});
 if(!ok){$('#pempty').innerHTML='<div class="panel narrow"><h2>'+esc(T('nopolar'))+'</h2><p style="margin-bottom:14px">'+esc(BOAT.dir?T('nopolar2'):T('e_noboat'))+'</p><div class="row">'+(BOAT.dir?'<button class="btn pri" data-go="live">'+esc(T('n_live'))+'</button><button class="btn" data-go="import">'+esc(T('imptitle'))+'</button><button class="btn" data-go="add">'+esc(T('m_add'))+'</button>':'<button class="btn pri" data-go="boat">'+esc(T('whichboat'))+'</button>')+'</div></div>';return;}
 if(SUB==='diag'){legend();showTarget();draw();}else if(SUB==='tab')renderTable();else renderVmg();}
function renderTable(){const cell=(ai,k)=>{const v=P.bsp[ai]&&P.bsp[ai][k]!=null?+P.bsp[ai][k]:0;return '<td><input inputmode="decimal" autocomplete="off" data-r="'+ai+'" data-c="'+k+'" placeholder="–" aria-label="'+esc(T('celllab',{a:P.twa[ai],w:P.tws[k]}))+'" value="'+(v>0?fmt(v,2):'')+'">'+(CMP?'<div class="dlt"></div>':'')+'</td>';};
 const rm=(d,i,l)=>GRID?'<button class="rm" type="button" data-'+d+'="'+i+'" aria-label="'+esc(l)+'" title="'+esc(l)+'">✕</button>':'';
 $('#dtable').innerHTML='<table class="dt"><thead><tr><th>'+esc(T('windhdr'))+' →</th>'+P.tws.map((t,k)=>'<th scope="col">'+t+rm('dc',k,T('delcol',{x:t}))+'</th>').join('')+'</tr></thead><tbody>'
  +P.twa.map((a,ai)=>'<tr><th scope="row">'+rm('dr',ai,T('delrow',{x:a}))+a+'°</th>'+P.tws.map((t,k)=>cell(ai,k)).join('')+'</tr>').join('')+'</tbody></table>';
 $('#bgrid').setAttribute('aria-pressed',GRID);$('#bgrid').classList.toggle('pri',GRID);$('#gridform').hidden=!GRID;markDips();markCmp();}
function markCmp(){$('#cmpnote').textContent=CMP?T('cmpnote',{a:pname(),b:CMP.name}):'';if(!CMP)return;
 $$('#dtable td input').forEach(e=>{const d=e.nextElementSibling;if(!d)return;const v=num(e.value),i=CMP.twa.indexOf(P.twa[+e.dataset.r]),k=CMP.tws.indexOf(P.tws[+e.dataset.c]),c=i>=0&&k>=0?CMP.grid[i][k]:0,x=v-c;
  if(v>0&&c>0&&Math.abs(x)>=.05){d.textContent=(x>0?'+':'−')+fmt(Math.abs(x),2);d.className='dlt'+(x>0?' up':' dn');}else{d.textContent='';d.className='dlt';}});}
/* Creux : case plus basse (de plus de 0,05 nœud) qu'une case de vent plus faible de la même ligne,
   AVANT le maximum de la ligne. Une baisse après le maximum (brise, toile réduite) est normale. */
function rowScan(r,tw,fix){let n=0,m=-1,L=-1,pend=[],pk=0;r.forEach((v,k)=>{if(+v>+r[pk])pk=k;});
 for(let k=0;k<=pk;k++){const v=+r[k];if(!(v>0))continue;
  if(m>=0&&v<m-.05){pend.push(k);continue;}
  pend.forEach(j=>{n++;if(fix)r[j]=+(+r[L]+(v-r[L])*(tw[j]-tw[L])/(tw[k]-tw[L])).toFixed(2);else r.dips.push(j);});pend=[];
  L=k;if(v>m)m=v;}
 return n;}
const dipsOf=ai=>{const r=(P.bsp[ai]||[]).slice();r.dips=[];rowScan(r,P.tws,false);return r.dips;};
const countDips=()=>has()?P.twa.reduce((n,a,i)=>n+dipsOf(i).length,0):0;
function markDips(){let n=0;const by=P.twa.map((a,i)=>{const d=dipsOf(i);n+=d.length;return d;});$$('#dtable td input').forEach(e=>e.classList.toggle('dip',by[+e.dataset.r].indexOf(+e.dataset.c)>=0));
 $('#dips').innerHTML=n?'<div class="msg warn"><div><b>'+esc(T(n>1?'dips':'dip',{n:n}))+'</b>'+esc(T('dips2'))+'</div><button class="btn mini" id="btnFair">'+esc(T('fillbtn'))+'</button></div>':'';
 if(n)$('#btnFair').onclick=()=>{P.twa.forEach((a,i)=>{if(P.bsp[i])rowScan(P.bsp[i],P.tws,true);});edited();renderTable();toast(T('filled'));};}
function edited(){DIRTY=true;marks();}
const dt=$('#dtable');
dt.addEventListener('input',e=>{if(e.target.dataset.r===undefined)return;P.bsp[+e.target.dataset.r][+e.target.dataset.c]=num(e.target.value);edited();});
dt.addEventListener('change',e=>{if(e.target.dataset.r===undefined)return;const v=num(e.target.value);e.target.value=v>0?fmt(v,2):'';markDips();markCmp();});
dt.addEventListener('focusin',e=>{if(e.target.select)e.target.select();});
dt.addEventListener('keydown',e=>{const t=e.target;if(t.dataset.r===undefined)return;const d={Enter:e.shiftKey?-1:1,ArrowDown:1,ArrowUp:-1}[e.key];if(!d)return;e.preventDefault();const n=dt.querySelector('input[data-r="'+(+t.dataset.r+d)+'"][data-c="'+t.dataset.c+'"]');if(n)n.focus();});
dt.addEventListener('click',e=>{const t=e.target;if(!t.classList.contains('rm'))return;
 if(t.dataset.dc!==undefined){const c=+t.dataset.dc;P.tws.splice(c,1);P.bsp.forEach(r=>r.splice(c,1));}else{const r=+t.dataset.dr;P.twa.splice(r,1);P.bsp.splice(r,1);}edited();renderTable();});
$('#bgrid').onclick=()=>{GRID=!GRID;$('#gridmsg').textContent='';renderTable();};
$('#gridform').onsubmit=e=>e.preventDefault();
function addLine(id,arr,ok,bad,ins){const v=Number(String($(id).value).replace(',','.'));if($(id).value===''||!Number.isInteger(v)||!ok(v)||arr.indexOf(v)>=0){$('#gridmsg').textContent=T(bad);$(id).focus();return;}
 let i=0;while(i<arr.length&&arr[i]<v)i++;arr.splice(i,0,v);ins(i);$('#gridmsg').textContent='';$(id).value='';edited();renderTable();}
$('#btnAddTwa').onclick=()=>addLine('#newtwa',P.twa,v=>v>=0&&v<=180,'badtwa',i=>P.bsp.splice(i,0,P.tws.map(()=>0)));
$('#btnAddTws').onclick=()=>addLine('#newtws',P.tws,v=>v>=1&&v<=99,'badtws',i=>P.bsp.forEach(r=>r.splice(i,0,0)));
[['#newtwa','#btnAddTwa'],['#newtws','#btnAddTws']].forEach(([a,b])=>$(a).addEventListener('keydown',e=>{if(e.key==='Enter'){e.preventDefault();$(b).click();}}));
function buildPol(){let s='TWA\\TWS;0;'+P.tws.join(';')+'\n';P.twa.forEach((a,ai)=>{s+=a+';0.00';P.tws.forEach((t,k)=>{s+=';'+(P.bsp[ai]&&P.bsp[ai][k]!=null?+P.bsp[ai][k]:0).toFixed(2);});s+='\n';});return s;}
const savePol=force=>jpost('/api/save?name='+encodeURIComponent(P.name)+(force?'':'&rev='+P.rev),buildPol());
async function saveTable(){if(!has()){toast(errT('polar'));return;}const n=pname();let d=await savePol(false);
 if(d.err==='changed'){if(!await ask(T('conflict'),T('conflict2',{p:n}),T('replace')))return;d=await savePol(true);}
 if(!d.ok){toast(errT(d.err));return;}await reload();toast(T('savedpol',{p:n}),d.bak?()=>undoAll([{name:n,bak:d.bak}]):null);}
function renderVmg(){const f=(a,b)=>b>0?'<td class="k l">'+Math.round(a)+'°</td><td class="k">'+fmt(b)+'</td><td>'+fmt(Math.abs(b*Math.cos(a*Math.PI/180)))+'</td>':'<td class="l mut">–</td><td class="mut">–</td><td class="mut">–</td>';
 $('#vmgtable').innerHTML='<table class="vt"><thead><tr><th></th><th colspan="3">'+T('up')+'</th><th colspan="3">'+T('dn')+'</th></tr><tr><th style="text-align:left">'+T('truewind')+'</th><th>'+T('a_ang')+'</th><th>'+T('a_spd')+'</th><th>'+T('a_gup')+'</th><th>'+T('a_ang')+'</th><th>'+T('a_spd')+'</th><th>'+T('a_gdn')+'</th></tr></thead><tbody>'
  +P.curves.map((c,k)=>c.pts.length>1?'<tr><th scope="row">'+P.tws[k]+' '+T('kn')+'</th>'+f(c.a_up,c.b_up)+f(c.a_dn,c.b_dn)+'</tr>':'').join('')+'</tbody></table>';}
function download(){if(!has())return;const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([buildPol()],{type:'text/plain'}));a.download=(pname()||'polaire')+'.pol';document.body.appendChild(a);a.click();a.remove();setTimeout(()=>URL.revokeObjectURL(a.href),5000);}
$('#mdl').onclick=download;$('#madd').onclick=()=>addPolar();$('#mver').onclick=()=>versions();$('#mret').onclick=()=>retire();
$('#mprint').onclick=()=>window.print();
let PRT=false,prTheme=null;   /* impression : toujours sur fond clair, diagramme suivi du tableau des angles */
addEventListener('beforeprint',()=>{PRT=true;prTheme=theme;theme='light';document.body.classList.add('light');$('#v-polar').classList.toggle('pr-diag',SUB==='diag');$('#phead').innerHTML='<h1>'+esc((BOAT.name?BOAT.name+' · ':'')+pname())+'</h1><p>'+esc(day(new Date())+(CMP&&SUB==='diag'?' · '+T('lgcmp',{p:CMP.name}):''))+'</p>';if(VIEW==='polar'&&has()){renderVmg();if(SUB==='diag')$('#pang').hidden=false;legend();draw();}});
addEventListener('afterprint',()=>{PRT=false;theme=prTheme||theme;applyTheme();render();});

/* --- versions précédentes, annuler, retirer, ajouter --- */
const vdate=t=>new Date(+t.slice(0,4),+t.slice(4,6)-1,+t.slice(6,8),+t.slice(9,11),+t.slice(11,13),+t.slice(13,15));
const restore=id=>jpost('/api/restore?id='+encodeURIComponent(id));
/* list : [{name, bak}] ; bak "" = polaire créée par l'opération : elle est retirée */
async function undoAll(l){if(!await keepTable())return;const ok=[],ko=[];for(const x of l){const d=x.bak?await restore(x.bak):await jpost('/api/retire?name='+encodeURIComponent(x.name));(d.ok?ok:ko).push(quot(x.name));}
 $('#impres').innerHTML='';$('#impform').hidden=false;LASTREC=null;await reload();toast(ko.length?T('undofail',{p:list(ko)}):T('undone',{p:list(ok)}));}
async function versions(){let V=[];try{V=(await jget('/api/versions')).versions;}catch(e){}const n=pname(),row=(v,w)=>'<li><div>'+(w?'<b>'+esc(v.name)+'</b><br>':'')+esc(day(vdate(v.t))+', '+hour(vdate(v.t)))+'<small>'+esc(T('w_'+v.why))+'</small></div><button class="btn mini" data-id="'+esc(v.id)+'">'+esc(T('bringback'))+'</button></li>';
 const mine=V.filter(v=>v.name===n),seen={},gone=V.filter(v=>BOAT.polars.indexOf(v.name)<0&&!seen[v.name]&&(seen[v.name]=1));
 const id=await dialog(T('vertitle'),'<p class="mut" style="margin-bottom:12px">'+esc(T('verintro'))+'</p>'+(n?'<h3>'+esc(T('verof',{p:n}))+'</h3>'+(mine.length?'<ul class="boats">'+mine.map(v=>row(v)).join('')+'</ul>':'<p style="margin:6px 0 16px">'+esc(T('vernone'))+'</p>'):'')+(gone.length?'<h3>'+esc(T('verret'))+'</h3><ul class="boats">'+gone.map(v=>row(v,1)).join('')+'</ul>':''),[[T('close'),null]],(d,end)=>{d.querySelectorAll('[data-id]').forEach(b=>b.onclick=()=>end(b.dataset.id));});
 if(!id||!await keepTable())return;const d=await restore(id),nm=V.find(v=>v.id===id).name;if(!d.ok){toast(errT(d.err));return;}await reload();toast(T('restored',{p:nm}),()=>undoAll([{name:nm,bak:d.bak}]));}
async function retire(){const n=pname();if(!n||!await keepTable())return;const def=defs().some(d=>d.name===n);
 if(!await dialog(T('ret1',{p:n}),'<p>'+esc(T('ret2'))+'</p>'+(def?'<p style="margin-top:10px">'+esc(T('ret3'))+'</p>':''),[[T('cancel'),null],[T('remove'),true,'pri']]))return;
 const d=await jpost('/api/retire?name='+encodeURIComponent(n));if(!d.ok){toast(errT(d.err));return;}DIRTY=false;await reload();toast(T('retired',{p:n}),async()=>{const r=await restore(d.bak);await reload();toast(r.ok?T('restored',{p:n}):errT(r.err));});}
async function addPolar(){if(!BOAT.dir){toast(T('e_noboat'));go('boat');return;}if(!await keepTable())return;
 const n=await dialog(T('addt'),'<p class="mut" style="margin-bottom:14px">'+esc(T('addt2'))+'</p><label class="fld"><span>'+esc(T('file'))+'</span><input type="file" id="apf" accept=".pol,.csv,.txt"></label><label class="fld"><span>'+esc(T('name'))+'</span><input id="apn" maxlength="60"></label><p id="apm" role="alert" style="color:var(--badfg)"></p>',
  [[T('cancel'),null],[T('add'),async(end,v)=>{const f=v.querySelector('#apf').files[0],nm=v.querySelector('#apn').value.trim(),m=v.querySelector('#apm');if(!f){m.textContent=T('needfile');return;}if(!nm){m.textContent=T('e_name');return;}
   const d=f.size>200000?{err:'polar'}:await jpost('/api/addpolar?name='+encodeURIComponent(nm),await f.text());if(d.ok)end(nm);else m.textContent=errT(d.err);},'pri']],
  v=>{v.querySelector('#apf').onchange=e=>{const f=e.target.files[0],i=v.querySelector('#apn');if(f&&!i.value)i.value=f.name.replace(/\.[^.]*$/,'');};});
 if(n){DIRTY=false;await reload();go('polar');toast(T('addok',{p:n}));}}

/* --- en mer --- */
const SRC=[['udp',2],['tcp',1],['vdr',3],['ngx',4]];
let SEL={src:'udp',addr:{udp:'10110',tcp:'127.0.0.1:10110',vdr:'',ngx:''}},liveTimer=null,LASTREC=null,STARTERR='',BUSY=false,TGL={k:-1,c:null};
let STQ=0;   /* numéro de la dernière voilure envoyée : une réponse plus ancienne ne la remplace pas */
const matches=(d,m,h,s)=>[[d.mains,m],[d.heads,h],[d.seas,s]].every(([a,v])=>!a.length||(!!v&&ci(a,v)>=0));
const destOf=()=>defs().filter(d=>matches(d,LIVE.main,LIVE.head,LIVE.sea)).map(d=>d.name);
const livePolar=()=>{const d=defs().map(x=>x.name),c=BOAT.polars[BOAT.current];return d.length?(d.indexOf(c)>=0?c:d[0]):c||'';};   /* = def_index_for_selected */
/* Messages du serveur, en français : traduits pour la page anglaise */
const ERRS=[['VDR illisible','Unreadable VDR'],['connexion TCP impossible','TCP connection failed'],['écoute UDP impossible','cannot listen on UDP'],['écriture impossible, capture gardée','cannot write, recording kept'],['écriture impossible, mesures du bateau quitté perdues','cannot write, measurements of the previous boat lost']];
const srvErr=e=>{if(lang==='fr')return e;const x=ERRS.find(p=>e.startsWith(p[0]));return x?x[1]+e.slice(x[0].length):e;};
const sidesText=x=>T('sides',{m:T(x.median>0?'faster':'slower'),v:fmt(Math.abs(x.median),2),n:x.cells,b:x.big})+' '+T('sides2');
/* L'état de la capture en une phrase : le premier problème qui empêche d'enregistrer, sinon tout va bien */
function liveState(){const L=LIVE;if(!L||!L.on)return {lvl:'',b:'',t:''};const r=(lvl,k,o,k2)=>({lvl:lvl,b:T(k,o),t:T(k2||k+'2',o)});
 if(L.err)return {lvl:'bad',b:T('l_err'),t:srvErr(L.err)};
 if(L.down!=null)return r('bad','l_down',{s:L.down});if(L.silent)return r('warn','l_silent',{s:L.silent});
 if(L.moteur)return r('warn','l_eng');if(L.engine&&L.engine.auto)return r('','l_eng',{r:Math.round(L.engine.rpm)},'l_auto2');
 if(L.routing&&!L.nmatch)return r('warn',!L.main&&!L.head&&!L.sea?'l_sail':'l_nomatch');
 if(L.routing&&!L.main&&!L.head&&!L.sea&&L.nmatch<L.ndef)return r('warn','l_sail');
 if(!L.cur&&NOCUR>12)return r('warn','l_nowind');
 const tot=L.count;if(!tot&&L.dmatch!==false)return r('','l_first');
 return r('ok','l_ok',{n:tot,s:L.saved_at?T('l_saved',{h:hour(new Date(L.saved_at*1000))}):''});}
let NOCUR=0,netDown=false,SRCOPEN=false;
async function pollLive(){const was=LIVE&&LIVE.on,at=LIVE?LIVE.saved_at:0,q=STQ;let L=null;try{L=await jget('/api/live');}catch(e){if(was&&!netDown){netDown=true;toast(T('offline'));}return;}
 netDown=false;if(q!==STQ&&LIVE){L.main=LIVE.main;L.head=LIVE.head;L.sea=LIVE.sea;}LIVE=L;NOCUR=L.on&&!L.cur?NOCUR+1:0;
 if(L.on&&!liveTimer)liveTimer=setInterval(pollLive,1000);if(!L.on&&liveTimer){clearInterval(liveTimer);liveTimer=null;}
 if(L.on&&L.cur){const k=Math.round(L.cur[2]*2)/2;if(k!==TGL.k&&has()){TGL={k:k,c:null};if(k>0&&k<=polMax())jget('/api/curve?tws='+k).then(c=>{if(TGL.k===k)TGL.c=c;}).catch(()=>{});}}
 if(was&&(!L.on||L.saved_at!==at)&&!DIRTY){TGL.k=-1;await reload();return;}   /* enregistrement automatique ou fin de capture (ici, ailleurs) : la polaire a changé sur le disque */
 marks();if(VIEW==='live')renderLive();else if(VIEW==='home')renderHome();}
setInterval(()=>{if(!liveTimer&&!document.hidden&&!BUSY)pollLive();},15000);   /* capture lancée depuis un autre appareil */
function renderSrc(){const k0=SEL.src;   /* source déjà utilisée : résumée, « Changer » l'ouvre */
 if(LIVE&&LIVE.addr&&!SRCOPEN&&!STARTERR){$('#lvsrcs').innerHTML='<div class="choice on" style="cursor:default"><span style="flex:1"><b>'+esc(T('s_'+k0))+'</b><small>'+esc(SEL.addr[k0])+'</small></span><button class="btn mini" id="srcchg">'+esc(T('srcchg'))+'</button></div>';$('#srcchg').onclick=()=>{SRCOPEN=true;renderSrc();$('#lvsrcs input:checked').focus();};return;}
 $('#lvsrcs').innerHTML=SRC.map(([k])=>'<label class="choice'+(SEL.src===k?' on':'')+'"><input type="radio" name="lvsrc" value="'+k+'"'+(SEL.src===k?' checked':'')+'><span style="flex:1"><b>'+esc(T('s_'+k))+'</b><small>'+esc(T('s_'+k+'2'))+'</small>'+(SEL.src===k?'<span class="in fld" style="margin-bottom:0"><span class="sm" id="lval">'+esc(T('a_'+k))+'</span><input id="lvaddr" aria-labelledby="lval" value="'+esc(SEL.addr[k])+'"></span>':'')+'</span></label>').join('');}
$('#lvsrcs').addEventListener('change',e=>{if(e.target.name==='lvsrc'){SEL.src=e.target.value;renderSrc();const r=$('#lvsrcs input:checked');if(r)r.focus();}});
$('#lvsrcs').addEventListener('input',e=>{if(e.target.id==='lvaddr')SEL.addr[SEL.src]=e.target.value.trim();});
let sailKey='';
function renderSails(){const inv=[['main','mains','main1'],['head','heads','head1'],['sea','seas','sea1']].filter(d=>(BOAT[d[1]]||[]).length),need=defs().some(d=>d.mains.length||d.heads.length||d.seas.length);
 $('#lvstate').hidden=!inv.length||!need;const key=JSON.stringify([lang,inv.map(d=>[BOAT[d[1]],LIVE[d[0]]])]);
 if(key!==sailKey){const f=document.activeElement,fk=f&&f.dataset&&f.dataset.dim?[f.dataset.dim,f.dataset.val]:null;sailKey=key;
  $('#lvsails').innerHTML=inv.map(d=>'<div class="sail" role="group" aria-label="'+esc(T(d[2]))+'"><span class="lab">'+esc(T(d[2]))+'</span><div class="pills">'+BOAT[d[1]].map(v=>'<button type="button" data-dim="'+d[0]+'" data-val="'+esc(v)+'" aria-pressed="'+(LIVE[d[0]]===v)+'">'+esc(v)+'</button>').join('')+'</div></div>').join('');
  if(fk){const b=$$('#lvsails button').find(x=>x.dataset.dim===fk[0]&&x.dataset.val===fk[1]);if(b)b.focus();}}
 const d=destOf();$('#lvdest').textContent=d.length?T('destto',{p:list(d)}):T('destno');$('#lvdest').style.color=d.length?'':'var(--warnfg)';}
$('#lvsails').addEventListener('click',e=>{const b=e.target.closest('button');if(!b)return;const k=b.dataset.dim,v=b.dataset.val;LIVE[k]=LIVE[k]===v?'':v;sendState();renderLive();});
function sendState(){STQ++;fetch('/api/live/state?main='+encodeURIComponent(LIVE.main)+'&head='+encodeURIComponent(LIVE.head)+'&sea='+encodeURIComponent(LIVE.sea)).then(()=>{STQ++;pollLive();}).catch(()=>toast(T('e_other')));}
function renderLive(){if(!LIVE)return;const on=LIVE.on;$('#liveintro').hidden=on;$('#lvsetup').hidden=on;if(!on&&!$('#lvsrcs').innerHTML)renderSrc();
 let h='';if(on){const s=liveState();h=msg(s.lvl,s.b,s.t);if(LIVE.sides&&LIVE.sides.cells&&Math.abs(LIVE.sides.median)>=.3)h+=msg('warn',T('l_sides'),sidesText(LIVE.sides));if(LIVE.bakerr)h+=msg('warn',T('bakerr'));}
 else if(LASTREC){h=msg(LASTREC.length?'ok':'',T('l_done'),LASTREC.length?T('l_done2',{p:list(LASTREC.map(x=>x.name))}):T('l_donenone'));if(LASTREC.length)h+='<div class="row" style="margin-bottom:18px"><button class="btn pri" id="lvsee">'+esc(T('seepolar'))+'</button><button class="btn" id="lvundo">'+esc(T('undo'))+'</button></div>';}
 if(!on&&(STARTERR||LIVE.err))h=msg('bad',STARTERR?T('l_startfail'):T('l_err'),srvErr(STARTERR||LIVE.err)+(STARTERR?'. '+T('l_starthint'):''))+h;
 const st=$('#lvstatus');if(st.dataset.h!==h){st.dataset.h=h;st.innerHTML=h;const s=$('#lvsee'),u=$('#lvundo');if(s)s.onclick=async()=>{await pick(LASTREC[0].name);go('polar');};if(u)u.onclick=()=>undoAll(LASTREC);}
 const c=LIVE.cur,d=(k,v,u)=>'<div><span>'+esc(T(k))+'</span><b class="num">'+v+'</b> <small>'+u+'</small></div>';$('#lvdials').hidden=!on;
 if(on){const t=c&&TGL.c?curveAt(TGL.c,c[0]):0;$('#lvdials').innerHTML=d('d_wind',c?fmt(c[2]):'–','kn')+d('d_ang',c?Math.round(c[0])+'°':'–','')+d('d_spd',c?fmt(c[1]):'–','kn')+d('d_tgt',t>0?Math.round(100*c[1]/t):'–','%');}
 renderSails();const e=$('#lvmot');e.checked=!!LIVE.moteur;$('#lvmotbox').classList.toggle('on',e.checked);$('#lvmotbox').hidden=!on&&!LIVE.moteur;
 const b=$('#lvbtn');b.disabled=BUSY;b.textContent=BUSY?T(on?'stopping':'starting'):T(on?'stoprec':'startrec');$('#lvnote').textContent=(!on&&!defs().length?T('destnew')+' ':'')+T(on?'stopnote':'startnote');
 const p=livePolar();$('#lvcvt').textContent=on?(defs().length?T('lvcv',{p:p}):T('lvcvnew')):has()?T('lvcvidle',{p:pname()}):'';$('#livewrap').parentNode.hidden=!on&&!has();$('#lvleg').hidden=!on||!TGL.c;draw();}
$('#lvbtn').onclick=async()=>{if(BUSY||!LIVE)return;BUSY=true;renderLive();try{
 if(LIVE.on){const L=await jget('/api/live/stop');LASTREC=L.undo||[];if(L.err)STARTERR='';}
 else{STARTERR='';LASTREC=null;await pollLive();   /* déjà lancé depuis un autre appareil : on le rejoint */
  if(!LIVE.on){const L=await jget('/api/live/start?src='+SEL.src+'&addr='+encodeURIComponent(SEL.addr[SEL.src]));if(!L.on)STARTERR=L.err||SEL.addr[SEL.src];else SRCOPEN=false;$('#lvsrcs').innerHTML='';}}
 await pollLive();}catch(e){toast(T('e_other'));}BUSY=false;renderLive();marks();};
$('#lvmot').onchange=async e=>{const on=e.target.checked;try{await fetch('/api/live/moteur?on='+(on?1:0));}catch(x){}await pollLive();renderLive();};

/* --- importer --- */
let FILES=[],IMODE='',IONE='',INEW='';   /* fichiers du poste client (fenêtre de sélection ou glisser-déposer) */
const fmtSize=b=>b<1e6?Math.max(1,Math.round(b/1e3))+(lang==='fr'?' ko':' kB'):fmt(b/1e6)+(lang==='fr'?' Mo':' MB');
const pathLines=()=>$('#imppaths').value.split('\n').map(s=>s.trim()).filter(Boolean);
function renderImport(){const u=usable(),d=defs(),m=[];if(d.length)m.push('boat');if(u.length)m.push('one');m.push('new');if(m.indexOf(IMODE)<0)IMODE=m[0];if(u.indexOf(IONE)<0)IONE=u.indexOf(pname())>=0?pname():u[0]||'';
 if(!INEW){const n=new Date(),z=x=>String(x).padStart(2,'0');INEW='Import '+n.getFullYear()+'-'+z(n.getMonth()+1)+'-'+z(n.getDate());}
 $('#implist').innerHTML=FILES.map((f,i)=>'<li><span>'+esc(f.name)+'</span><span class="mut num">'+fmtSize(f.size)+'</span><button class="btn mini" data-f="'+i+'">'+esc(T('remove'))+'</button></li>').join('');
 const c=(k,x,inp)=>'<label class="choice'+(IMODE===k?' on':'')+'"><input type="radio" name="imode" value="'+k+'"'+(IMODE===k?' checked':'')+'><span style="flex:1"><b>'+esc(T('im_'+k))+'</b><small>'+esc(T('im_'+k+'2',x))+'</small>'+(IMODE===k&&inp?'<span class="in" style="display:block">'+inp+'</span>':'')+'</span></label>';
 $('#impmodes').innerHTML=m.map(k=>k==='boat'?c(k,{p:list(d.map(x=>x.name))}):k==='one'?c(k,{},'<select id="ione" aria-label="'+esc(T('n_polar'))+'">'+u.map(p=>'<option'+(p===IONE?' selected':'')+'>'+esc(p)+'</option>').join('')+'</select>'):c(k,{},'<input id="inew" aria-label="'+esc(T('name'))+'" maxlength="60" value="'+esc(INEW)+'" style="width:min(100%,20rem)">')).join('');
 impSync();}
function impSync(){$('#btnImport').textContent=T('b_'+IMODE,{p:IMODE==='one'?IONE:INEW});
 const nm=FILES.map(f=>f.name).concat(pathLines()),bad=IMODE==='boat'&&nm.length&&nm.some(n=>!/\.(db|sqlite3?)$/i.test(n))&&!defs().some(d=>!d.mains.length&&!d.heads.length&&!d.seas.length);
 $('#impwarn').innerHTML=bad?msg('warn',T('impnmea')):'';
 const own=IMODE==='one'?(defs().find(d=>d.name===IONE&&d.pct)||null):null;$('#pctnote').textContent=own?T('pctown',{p:IONE})+' (P'+own.pct+')':'';}
$('#impmodes').addEventListener('change',e=>{if(e.target.name==='imode'){IMODE=e.target.value;renderImport();const r=$('#impmodes input:checked');if(r)r.focus();}else if(e.target.id==='ione'){IONE=e.target.value;impSync();}});
$('#impmodes').addEventListener('input',e=>{if(e.target.id==='inew'){INEW=e.target.value;impSync();}});
$('#imppaths').oninput=impSync;
$('#implist').addEventListener('click',e=>{if(e.target.dataset.f){FILES.splice(+e.target.dataset.f,1);renderImport();}});
function addFiles(l){for(const f of l)if(!FILES.some(g=>g.name===f.name&&g.size===f.size&&g.lastModified===f.lastModified))FILES.push(f);$('#impmsg').textContent='';renderImport();}
$('#impfiles').onchange=e=>{addFiles([...e.target.files]);e.target.value='';};
$('#picklbl').onkeydown=e=>{if(e.key==='Enter'||e.key===' '){e.preventDefault();$('#impfiles').click();}};
const DZ=$('#drop');
['dragenter','dragover'].forEach(t=>DZ.addEventListener(t,e=>{if(e.dataTransfer&&[...e.dataTransfer.types].includes('Files')){e.preventDefault();DZ.classList.add('over');}}));
DZ.addEventListener('dragleave',e=>{if(!DZ.contains(e.relatedTarget))DZ.classList.remove('over');});
DZ.addEventListener('drop',e=>{e.preventDefault();DZ.classList.remove('over');if(e.dataTransfer)addFiles(e.dataTransfer.files);});
function upOne(f,i,n){return new Promise((ok,ko)=>{const x=new XMLHttpRequest();x.open('POST','/api/upload?name='+encodeURIComponent(f.name));   /* XHR : progression de l'envoi */
 const lbl=T('sending',{i:i+1,n:n,f:f.name});$('#impmsg').textContent=lbl;
 x.upload.onprogress=e=>{if(e.lengthComputable&&e.total)$('#impmsg').textContent=lbl+' · '+Math.round(100*e.loaded/e.total)+' %';};
 x.onload=()=>{let d={};try{d=JSON.parse(x.responseText);}catch(e){}if(x.status===200&&d.ok)ok(d.id);else ko(x.status);};x.onerror=()=>ko(0);x.send(f);});}
$('#btnImport').onclick=async()=>{const m=$('#impmsg'),lines=pathLines();if(!lines.length&&!FILES.length){m.textContent=T('impnofile');$('#picklbl').focus();return;}
 if(IMODE==='new'&&BOAT.polars.some(p=>p.toLowerCase()===INEW.trim().toLowerCase())&&usable().some(p=>p.toLowerCase()===INEW.trim().toLowerCase())){m.textContent=T('e_exists');$('#inew').focus();return;}
 if(!await keepTable())return;const b=$('#btnImport');b.disabled=true;BUSY=true;
 try{for(let i=0;i<FILES.length;i++){try{lines.push('upload:'+await upOne(FILES[i],i,FILES.length));}catch(st){m.textContent=T(st===413?'upbig':'upfail',{f:FILES[i].name});return;}}
  m.textContent=T('working');const u=IMODE==='boat'?'boat':IMODE==='one'?'one&name='+encodeURIComponent(IONE):'create&name='+encodeURIComponent(INEW.trim());
  const d=await jpost('/api/import?mode='+u,lines.join('\n'));m.textContent='';
  if(d.err&&d.files===undefined){m.textContent=errT(d.err);return;}
  if(d.ok){FILES=[];$('#imppaths').value='';DIRTY=false;await loadBoat();const show=d.polars.some(p=>p.name===pname())?pname():d.polars[0].name;await pick(show);INEW='';}
  impResult(d);}finally{b.disabled=false;BUSY=false;}};
function impResult(d){const bad=d.unread?msg('warn',T(d.unread>1?'r_unread':'r_unread1',{n:d.unread,f:d.bad})):'';let h;
 if(d.ok){const t=Math.round(+$('#minsel').value/60)||5;chg=IMODE==='new'||d.polars.some(p=>p.measured);h=msg(chg?'ok':'warn',T(chg?'r_ok':'r_same'),T(d.files>1?'r_sum':'r_sum1',{n:fmtw(d.points),f:d.files}))+bad+'<ul class="res">'+d.polars.map(p=>'<li><b>'+esc(p.name)+'</b><br>'+esc(p.measured?[['r_m',p.measured],['r_k',p.kept],['r_i',p.filled],['r_e',p.empty]].filter(x=>x[1]).map(x=>T(x[0],{n:x[1]})).join(', ')+'.':T('r_none',{t:t}))+'</li>').join('')+'</ul>'
   +(d.sides&&d.sides.cells&&Math.abs(d.sides.median)>=.3?msg('warn',T('l_sides'),sidesText(d.sides)):'')+'<div class="row"><button class="btn pri" data-go="polar">'+esc(T('seepolar'))+'</button>'+(chg?'<button class="btn" id="impundo">'+esc(T('undo'))+'</button>':'')+'<button class="btn" id="impagain">'+esc(T('again'))+'</button></div>';}
 else h=msg('bad',T('r_fail'),d.err==='backup'?errT('backup'):d.files?(d.routed&&!d.points?T('r_few',{n:0}):d.routed?T('r_nomatch'):T('r_few',{n:d.points||0})):d.files===undefined?T('e_other'):'')+bad;
 $('#impres').innerHTML=h;$('#impform').hidden=!!d.ok;scrollTo(0,0);
 if(d.ok){if($('#impundo'))$('#impundo').onclick=()=>undoAll(d.polars.map(p=>({name:p.name,bak:p.bak})));$('#impagain').onclick=()=>{$('#impres').innerHTML='';$('#impform').hidden=false;renderImport();};}else renderImport();}
const PCTS=[50,65,75,80,85,86,87,88,89,90,91,92,93,94,95],pctOpts=v=>(v&&PCTS.indexOf(+v)<0?PCTS.concat(+v).sort((a,b)=>a-b):PCTS).map(p=>'<option value="'+p+'">'+(TX['p'+p]?T('p'+p):'P'+p)+'</option>').join('');
async function loadSettings(){try{const d=await jget('/api/percentile');$('#pctsel').innerHTML=pctOpts(d.p);$('#pctsel').value=d.p;const s=(await jget('/api/mincell')).s,m=[60,120,300,600];if(m.indexOf(s)<0)m.push(s);$('#minsel').innerHTML=m.sort((a,b)=>a-b).map(x=>'<option value="'+x+'">'+fmtw(x/60)+' min</option>').join('');$('#minsel').value=s;}catch(e){}}
$('#pctsel').onchange=e=>fetch('/api/percentile?p='+e.target.value);
$('#minsel').onchange=e=>fetch('/api/mincell?s='+e.target.value);

/* --- bateau --- */
const ci=(a,v)=>(a||[]).findIndex(x=>String(x).toLowerCase()===String(v).toLowerCase());   /* = g_ascii_strcasecmp de boat_in_list */
const DIMS=[['mains','main1'],['heads','head1'],['seas','sea1']];
const orphOf=(c,p,k)=>(p[k]||[]).filter(v=>ci(c[k],v)<0);
const orphans=()=>!!SCFG&&defs().some(p=>DIMS.some(d=>orphOf(SCFG,p,d[0]).length));
const last=p=>p.split(/[\\/]/).filter(Boolean).pop()||p;
function renderBoats(){$('#curboat').innerHTML=BOAT.dir?'<b>'+esc(BOAT.name)+'</b> <span class="mut sm">'+esc(BOAT.dir)+'</span>':esc(T('s_boat2'));
 const r=(BOATS.recent||[]).filter(p=>p!==BOATS.current);$('#recents').hidden=!r.length;$('#recents').innerHTML=r.map(p=>'<li><div>'+esc(last(p))+'<small>'+esc(p)+'</small></div><button class="btn mini" data-open="'+esc(p)+'">'+esc(T('open'))+'</button></li>').join('');}
async function leaveOk(){if(!await keepTable())return false;if(CDIRTY&&!await dialog(T('losecfg'),'<p>'+esc(T('losecfg2'))+'</p>',[[T('stay'),null],[T('discard1'),true,'pri']]))return false;
 return !(LIVE&&LIVE.on)||!!await ask(T('stoprec')+' ?',T('openlive'),T('open'));}
async function opened(d){if(!d)return;DIRTY=CDIRTY=false;CFG=null;CMPN='';Z={k:1,x:0,y:0};LASTREC=null;STARTERR='';P=null;IMODE='';sailKey='';await pollLive();await reload();if(LIVE&&LIVE.err)toast(srvErr(LIVE.err));go(usable().length||!BOAT.dir?'home':VIEW==='boat'?'boat':'home');render();}
async function openBoat(f){let r;try{r=await fetch('/api/open?folder='+encodeURIComponent(f));}catch(e){toast(T('e_other'));return false;}if(!r.ok){toast(T('e_folder'));return false;}await opened(true);return true;}
$('#recents').addEventListener('click',async e=>{const f=e.target.dataset.open;if(f&&await leaveOk())await openBoat(f);});
$('#bopen').onclick=()=>boatDialog(false);$('#bnew').onclick=()=>boatDialog(true);
$('#bchange').onclick=()=>{go('boat');scrollTo(0,0);};
async function boatDialog(create){if(!await leaveOk())return;const par=BOAT.dir?BOAT.dir.replace(/[\\/][^\\/]*$/,'')||'~':'~',sep=/\\/.test(par)?'\\':'/';
 const r=await dialog(T(create?'newboat':'openother'),(create?'<label class="fld"><span>'+esc(T('boatname'))+'</span><input id="nbn" maxlength="60"></label>':'')+'<label class="fld"><span>'+esc(T('folder'))+'</span><input id="nbf" value="'+(create?'':esc(BOAT.dir||'~/'))+'"></label><p id="nbm" role="alert" style="color:var(--badfg)"></p>',
  [[T('cancel'),null],[T(create?'create':'open'),async(end,v)=>{const f=v.querySelector('#nbf').value.trim(),n=create?v.querySelector('#nbn').value.trim():'',m=v.querySelector('#nbm');if(create&&!n){m.textContent=T('e_config');return;}if(!f){m.textContent=T('e_folder');return;}
   let d={};try{d=await jget(create?'/api/newboat?folder='+encodeURIComponent(f)+'&name='+encodeURIComponent(n):'/api/open?folder='+encodeURIComponent(f));}catch(e){}
   if(create?d.ok:d.polars)end(d);else m.textContent=d.err==='folder'?T('e_folder'):errT(d.err);},'pri']],
  v=>{const n=v.querySelector('#nbn'),f=v.querySelector('#nbf');let own=false;f.addEventListener('input',()=>{own=true;});if(n)n.addEventListener('input',()=>{if(!own){const s=n.value.trim().replace(/[\/\\:*?"<>|]/g,'-');f.value=s?par+sep+s:'';}});});
 if(r){await opened(true);if(r.existing)toast(T('existing'));}}
const crit=p=>{const x=[['mains','anymain'],['heads','anyhead'],['seas','anysea']].map(d=>(p[d[0]]||[]).length?p[d[0]].join(', '):T(d[1]));return DIMS.every(d=>!(p[d[0]]||[]).length)?T('sumall'):T('sum',{x:x.join(' ; ')});};
function renderCfg(){renderBoats();if(!CFG||!BOAT.dir){$('#cfgform').innerHTML='';return;}const c=CFG;
 const op=$$('#cfgform details').map(d=>d.open);
 let h='<div class="panel"><label class="fld" style="margin:0"><span>'+esc(T('boatname'))+'</span><input id="cfgname" maxlength="60" value="'+esc(c.name||'')+'"></label></div>';
 h+='<div class="panel"><h2>'+esc(T('inv'))+'</h2><p class="mut" style="margin:-6px 0 14px">'+esc(T('inv2'))+'</p>'+DIMS.map(d=>'<div style="margin-bottom:14px"><span class="lab">'+esc(T(d[1]))+'</span><div class="chips">'+(c[d[0]]||[]).map((v,i)=>'<span class="chip">'+esc(v)+'<button type="button" data-rm="'+d[0]+'" data-i="'+i+'" aria-label="'+esc(T('remove')+' '+v)+'">✕</button></span>').join('')+'<form data-add="'+d[0]+'"><input aria-label="'+esc(T('add')+' : '+T(d[1]))+'" placeholder="'+esc(T('addph'))+'" maxlength="30"><button class="btn mini">'+esc(T('add'))+'</button></form></div></div>').join('')+'</div>';
 h+='<div class="panel"><h2>'+esc(T('pols'))+'</h2><p class="mut" style="margin:-6px 0 14px">'+esc((c.polars||[]).length?T('pols2'):T('nopols'))+'</p>';
 (c.polars||[]).forEach((p,i)=>{const o=p.was&&p.was!==p.name&&usable().indexOf(p.was)>=0;
  h+='<div class="pcard"><div class="row" style="margin-bottom:12px"><input class="pname" data-i="'+i+'" aria-label="'+esc(T('name'))+'" value="'+esc(p.name||'')+'"><button class="btn mini" data-delp="'+i+'" style="margin-left:auto">'+esc(T('remove'))+'</button></div>'+'<div class="msg warn renw"'+(o?'':' hidden')+'><div>'+esc(T('renwarn',{p:p.was||p.name}))+'</div></div>'
   +DIMS.map(d=>{const orp=orphOf(c,p,d[0]),all=(c[d[0]]||[]).concat(orp);if(!all.length)return '';return '<span class="lab sm">'+esc(T(d[1]))+'</span><div class="checks">'+all.map((v,k)=>{const x=k>=(c[d[0]]||[]).length;return '<label'+(x?' class="orph" title="'+esc(T('orph'))+'"':'')+'><input type="checkbox" class="pcb" data-i="'+i+'" data-d="'+d[0]+'" value="'+esc(v)+'"'+(x||ci(p[d[0]],v)>=0?' checked':'')+'>'+esc(v)+(x?' ('+esc(T('orph'))+')':'')+'</label>';}).join('')+'</div>';}).join('')
   +'<p class="mut sum" style="margin-bottom:12px">'+esc(crit(p))+'</p><label class="row"><span>'+esc(T('pct'))+'</span>'+qb('pct')+'<select class="ppct" data-i="'+i+'"><option value="0">'+esc(T('pctglobal'))+'</option>'+pctOpts(p.pct)+'</select></label></div>';});
 h+='<button class="btn" id="btnAddPolar">'+esc(T('addpolar'))+'</button></div>';
 const inp=(id,k,v,t,x)=>'<label class="fld"><span>'+esc(T(k))+'</span><input id="'+id+'" '+(x||'')+' value="'+esc(v)+'">'+(t?'<small class="mut">'+esc(T(t))+'</small>':'')+'</label>';
 h+='<div class="panel"><details><summary>'+esc(T('instr'))+'</summary>'+inp('cfgwh','windh',c.wind_height||0,'windh2','type="number" min="0" max="80" step="0.5"')+inp('cfgwa','windexp',c.wind_shear||.11,'windexp2','type="number" min="0.05" max="0.3" step="0.01"')+inp('cfgmot','kwmot',c.moteur||'')+inp('cfgchg','kwchg',c.charge||'')+'</details></div>';
 $('#cfgform').innerHTML=h;(c.polars||[]).forEach((p,i)=>{$('.ppct[data-i="'+i+'"]').value=p.pct||0;});$$('#cfgform details').forEach((d,i)=>{d.open=!!op[i];});}
const cedit=()=>{CDIRTY=true;marks();},cf=$('#cfgform');
const term=s=>s.replace(/[,;=]/g,' ').replace(/^[\s\[#]+/,'').replace(/\s+/g,' ').trim();   /* , ; [ # : séparateurs du boat.cfg */
cf.addEventListener('submit',e=>{e.preventDefault();const k=e.target.dataset.add,v=term(e.target.querySelector('input').value);if(!k||!v)return;if(ci(CFG[k],v)<0){(CFG[k]=CFG[k]||[]).push(v);cedit();}renderCfg();const n=$('#cfgform form[data-add="'+k+'"] input');if(n)n.focus();});
cf.addEventListener('click',e=>{const t=e.target;if(t.dataset.rm){CFG[t.dataset.rm].splice(+t.dataset.i,1);cedit();renderCfg();}
 else if(t.dataset.delp!==undefined){CFG.polars.splice(+t.dataset.delp,1);cedit();renderCfg();}
 else if(t.id==='btnAddPolar'){let n=1;while(CFG.polars.some(p=>p.name===T('newpolname')+' '+n))n++;CFG.polars.push({name:T('newpolname')+' '+n,mains:[],heads:[],seas:[],pct:0});cedit();renderCfg();const i=$$('.pname').pop();i.focus();i.select();}});
cf.addEventListener('input',e=>{const t=e.target;if(t.closest('form'))return;const p=t.dataset.i!==undefined?CFG.polars[+t.dataset.i]:null;
 if(t.id==='cfgname')CFG.name=t.value.trim();else if(t.id==='cfgmot')CFG.moteur=t.value.trim();else if(t.id==='cfgchg')CFG.charge=t.value.trim();
 else if(t.id==='cfgwh'){const h=num(t.value);CFG.wind_height=h>=1&&h<=80?h:0;}else if(t.id==='cfgwa'){const a=num(t.value);CFG.wind_shear=a>0&&a<=.3&&Math.abs(a-.11)>1e-9?a:0;}
 else if(t.classList.contains('pname')){if(p.was===undefined)p.was=p.name;p.name=t.value.trim();t.closest('.pcard').querySelector('.renw').hidden=p.was===p.name||usable().indexOf(p.was)<0;}else if(t.classList.contains('ppct'))p.pct=+t.value||0;
 else if(t.classList.contains('pcb')){const a=p[t.dataset.d]||(p[t.dataset.d]=[]),j=ci(a,t.value);if(t.checked){if(j<0)a.push(t.value);}else if(j>=0)a.splice(j,1);t.closest('.pcard').querySelector('.sum').textContent=crit(p);}
 else return;cedit();});
function genCfg(){const c=CFG,sec=(n,a)=>'\n['+n+']\n'+(a||[]).join('\n')+'\n',cr=a=>a&&a.length?a.join(', '):'*';
 return '[boat]\nname = '+c.name+'\n'+(c.wind_height>0?'wind_height = '+c.wind_height+'\n':'')+(c.wind_shear>0?'wind_shear = '+c.wind_shear+'\n':'')+sec('mainsail',c.mains)+sec('headsails',c.heads)+sec('seastates',c.seas)+'\n[engine]\nmoteur = '+(c.moteur||'')+'\ncharge = '+(c.charge||'')+'\n\n[polars]\n'
  +(c.polars||[]).map(p=>p.name+' = mains: '+cr(p.mains)+' ; heads: '+cr(p.heads)+' ; seas: '+cr(p.seas)+(p.pct?' ; pct: '+p.pct:'')+'\n').join('');}
async function saveCfg(){$$('#cfgform form[data-add]').forEach(f=>{const v=term(f.querySelector('input').value),k=f.dataset.add;if(v&&ci(CFG[k],v)<0)(CFG[k]=CFG[k]||[]).push(v);});   /* terme saisi sans « Ajouter » */
 const d=await jpost('/api/config',genCfg());if(!d.ok){toast(d.err==='name'?T('e_name')+' ('+d.name+')':d.err==='dup'?T('e_dup',{n:d.name}):errT(d.err));return;}CDIRTY=false;IMODE='';await loadBoat();render();toast(T('savedcfg'));}

/* ------------------------------------------------ aide, langue, thème */
function helpOpen(){const h=$('#help'),k=VIEW;$('#hbody').innerHTML=HELP[lang==='fr'?'fr':'en'].map(s=>'<details'+(s[0]===k?' open':'')+'><summary>'+esc(nb(s[1]))+'</summary>'+nb(s[2])+'</details>').join('');h.hidden=false;$('#hclose').focus();}
function helpClose(){$('#help').hidden=true;$('#bhelp').focus();}
$('#bhelp').onclick=()=>$('#help').hidden?helpOpen():helpClose();$('#hclose').onclick=helpClose;
$('#blogout').onclick=async()=>{if(await keepTable()){DIRTY=CDIRTY=false;location.href='/logout';}};
function applyTheme(){document.body.classList.toggle('light',theme==='light');$('#themelbl').textContent=T(theme==='dark'?'light':'dark');}
$('#blang').onclick=()=>{lang=lang==='fr'?'en':'fr';store('lang',lang);const a=+$('#from').value,b=+$('#to').value;i18n();if(has()){opt($('#from'),P.tws,a);opt($('#to'),P.tws,b);}   /* sans recharger la polaire : les modifications en cours du tableau restent */
 $('#lvsrcs').innerHTML='';sailKey='';renderTop();loadSettings();render();if(!$('#help').hidden)helpOpen();};
$('#btheme').onclick=()=>{theme=theme==='dark'?'light':'dark';store('theme',theme);applyTheme();render();};
let rsT=null;addEventListener('resize',()=>{clearTimeout(rsT);rsT=setTimeout(()=>{if(VIEW==='home')renderHome();else draw();},60);});

/* ------------------------------------------------ démarrage */
(async()=>{i18n();applyTheme();const p=location.hash.slice(1).split('/');if(VIEWS.indexOf(p[0])>=0)VIEW=p[0];await loadBoat();
 try{LIVE=await jget('/api/live');SEL.addr.vdr=LIVE.vdr_default||'';SEL.addr.ngx=LIVE.serial_default||'';const s=SRC.find(x=>x[1]===LIVE.src);if(LIVE.addr&&s){SEL.src=s[0];SEL.addr[s[0]]=LIVE.addr;}}catch(e){}
 await load();loadSettings();route();if(LIVE&&LIVE.on)pollLive();})();
