import os
OUT='/home/claude/max-match/design'
CSS='''
:root{--bg:#090b0f;--p:#11141a;--p2:#161a21;--p3:#1c212a;--ln:#242a34;--ln2:#323946;--tx:#eef1f6;--dim:#8f98a8;--fa:#5b6474;
--a:#00e5a8;--b:#3d8bff;--v:#7b5cff;--v2:#a08cff;--pink:#ff4d8a;--bad:#ff3b5c;--mono:"SF Mono",ui-monospace,"DejaVu Sans Mono",Menlo,Consolas,monospace}
*{box-sizing:border-box}html,body{margin:0}
body{background:radial-gradient(1200px 500px at 70% -10%,#12202a 0,transparent 60%),var(--bg);color:var(--tx);font:14px/1.45 Inter,-apple-system,"Segoe UI",sans-serif;width:1600px;min-height:1000px}
.top{height:58px;display:flex;align-items:center;gap:30px;padding:0 48px;border-bottom:1px solid var(--ln);background:rgba(14,16,21,.8)}
.logo{display:flex;align-items:center;gap:10px;font:800 14px/1 var(--mono);letter-spacing:3.5px}.logo i{font-style:normal;color:var(--a)}
.nav{display:flex;gap:26px;color:var(--dim);font-size:13.5px}.nav b{color:var(--tx);font-weight:600;position:relative}.nav b::after{content:"";position:absolute;left:0;right:0;bottom:-19px;height:2px;background:var(--a)}
.sp{flex:1}.pill{border:1px solid var(--ln2);border-radius:20px;padding:6px 13px;font:600 11.5px var(--mono);color:var(--dim);display:flex;gap:7px;align-items:center}.pill i{width:7px;height:7px;border-radius:50%;background:var(--a);display:block}
.lang{display:flex;border:1px solid var(--ln2);border-radius:8px;overflow:hidden}.lang span{padding:6px 11px;font:700 11px var(--mono);color:var(--dim)}.lang .on{background:var(--a);color:#03140e}
.cap{font:700 10.5px var(--mono);letter-spacing:2.2px;color:var(--fa);text-transform:uppercase}
.card{background:linear-gradient(180deg,var(--p) 0,#0f1217 100%);border:1px solid var(--ln);border-radius:16px}
.btn{height:46px;padding:0 20px;border-radius:11px;border:1px solid var(--ln2);background:var(--p2);color:var(--tx);font:600 14px Inter,sans-serif;display:inline-flex;align-items:center;gap:9px}
.btn.pri{background:var(--a);border-color:var(--a);color:#03140e;font-weight:700}.btn.vio{border-color:color-mix(in srgb,var(--v) 60%,transparent);background:color-mix(in srgb,var(--v) 14%,transparent);color:#cfc5ff}
.mono{font-family:var(--mono)}.dim{color:var(--dim)}
svg{display:block}
'''
JS='''
// deterministic pitch art: notes as violet blocks, the singer's line (wobbly) or the cleaned line (settled on the blocks)
function rnd(s){return function(){s=(s*1664525+1013904223)>>>0;return s/4294967296}}
function art(cv,o){o=o||{};const dpr=2,W=cv.clientWidth,H=cv.clientHeight;cv.width=W*dpr;cv.height=H*dpr;const g=cv.getContext('2d');g.scale(dpr,dpr);
 const R=rnd(o.seed||7),N=o.notes||9,pad=o.pad||14,span=(W-pad*2)/N;const pts=[];let y0=H*.5;const notes=[];
 for(let i=0;i<N;i++){const tgt=H*(.22+.56*R());const dev=(R()-.5)*H*(o.dev||.16);notes.push({x:pad+i*span+span*.06,w:span*.88,y:tgt,off:dev})}
 // grid
 g.strokeStyle='rgba(255,255,255,.045)';g.lineWidth=1;const rows=Math.round(H/(o.row||26));for(let r=0;r<=rows;r++){const y=Math.round(H*r/rows)+.5;g.beginPath();g.moveTo(0,y);g.lineTo(W,y);g.stroke()}
 const clean=o.clean==null?0:o.clean; // 0..1 how settled the line is; o.split = x fraction where cleaned starts (progress view)
 if(o.blocks!==false)for(const n of notes){const h=o.bh||16;g.fillStyle=o.dim?'rgba(123,92,255,.35)':'rgba(123,92,255,.95)';const x=n.x,y=n.y-h/2;g.beginPath();g.roundRect(x,y,n.w,h,6);g.fill();g.strokeStyle='rgba(255,255,255,.22)';g.stroke()}
 // line
 const steps=Math.floor(W/2);
 function ln(force,col,lw,glow){g.beginPath();let started=false;
 for(let s=0;s<=steps;s++){const x=pad+(W-pad*2)*s/steps;const idx=Math.min(N-1,Math.max(0,Math.floor((x-pad)/span)));const n=notes[idx];const loc=((x-pad)-idx*span)/span;
  let sung=n.y+n.off+Math.sin(s*.31+idx*1.7)*H*.018*(.6+.8*Math.sin(idx*2.1)**2)+Math.sin(s*.07+idx)*H*.012;
  const nx=notes[Math.min(N-1,idx+1)];const gl=Math.max(0,(loc-.78)/.22);sung=sung*(1-gl)+(nx.y+nx.off)*gl;
  let c=n.y+Math.sin(s*.31+idx*1.7)*H*.007;c=c*(1-gl)+(nx.y)*gl;
  const k=force!=null?force:(o.split!=null?(x/W<o.split?1:0):clean);const y=sung*(1-k)+c*k;
  if(!started){g.moveTo(x,y);started=true}else g.lineTo(x,y)}
 g.strokeStyle=col;g.lineWidth=lw;g.shadowColor='rgba(255,255,255,.35)';g.shadowBlur=glow?6:0;g.stroke();g.shadowBlur=0}
 if(o.ghost)ln(0,'rgba(143,152,168,.55)',1.4,false);
 ln(null,o.line||'#fff',o.lw||1.8,true);
}
function wave(cv,o){o=o||{};const dpr=2,W=cv.clientWidth,H=cv.clientHeight;cv.width=W*dpr;cv.height=H*dpr;const g=cv.getContext('2d');g.scale(dpr,dpr);
 const R=rnd(o.seed||3);const cols=Math.floor(W/3);let env=0;g.fillStyle=o.color||'#3d8bff';
 for(let c=0;c<cols;c++){const ph=c/cols;const phrase=Math.max(0,Math.sin(ph*Math.PI*(o.phr||9)))**.6;env=env*.55+(.25+.75*R())*phrase*.45;const h=Math.max(1.5,env*H*(o.amp||1));g.fillRect(c*3,(H-h)/2,2,h)}
}
'''
def page(name,title,body,script=''):
    html=f'<!DOCTYPE html><html lang="uz"><head><meta charset="utf-8"><title>{title}</title><style>{CSS}{os.environ.get("EXTRA","")}</style></head><body>{body}<script>{JS}{script}</script></body></html>'
    open(f'{OUT}/{name}.html','w').write(html)
