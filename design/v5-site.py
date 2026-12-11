exec(open('/tmp/v5/build.py').read())
os.environ['EXTRA']='''
.wrap{padding:0 48px}
.label{display:flex;align-items:center;gap:12px;margin:46px 0 16px}.label .n{width:26px;height:26px;border-radius:8px;background:var(--a);color:#03140e;font:800 12px var(--mono);display:grid;place-items:center}
.label h2{margin:0;font-size:13px;font:700 11px var(--mono);letter-spacing:2.4px;color:var(--dim);text-transform:uppercase}.label i{flex:1;height:1px;background:var(--ln)}
.hero{display:grid;grid-template-columns:1.05fr 1fr;gap:40px;align-items:center;padding:46px 0 34px}
.hero h1{font-size:50px;line-height:1.04;letter-spacing:-1.6px;margin:12px 0 16px;font-weight:800}.hero h1 em{font-style:normal;background:linear-gradient(90deg,var(--a),var(--b));-webkit-background-clip:text;color:transparent}
.hero p{font-size:17px;color:var(--dim);max-width:560px;margin:0 0 22px}
.chips{display:flex;gap:10px;flex-wrap:wrap}.chip{border:1px solid var(--ln2);border-radius:20px;padding:7px 14px;font-size:12.5px;color:var(--dim);display:flex;gap:8px;align-items:center}.chip i{width:6px;height:6px;border-radius:50%;background:var(--a)}
.demo{height:250px;border-radius:18px;border:1px solid var(--ln);background:linear-gradient(180deg,#10141b,#0b0e13);position:relative;overflow:hidden}
.demo canvas{position:absolute;inset:0;width:100%;height:100%}
.demo .tg{position:absolute;top:14px;left:16px;display:flex;gap:6px}.demo .tg b{font:700 10px var(--mono);letter-spacing:1.4px;padding:5px 9px;border-radius:6px;background:rgba(255,255,255,.07);color:var(--dim)}.demo .tg .on{background:var(--a);color:#03140e}
.demo .legend{position:absolute;bottom:12px;right:16px;display:flex;gap:16px;font:11px var(--mono);color:var(--dim)}.legend s{display:inline-block;width:14px;height:3px;border-radius:2px;vertical-align:middle;margin-right:6px;text-decoration:none}
.up{display:grid;grid-template-columns:1fr 1fr 390px;gap:18px}
.drop{padding:22px;min-height:300px;display:flex;flex-direction:column}
.hd{display:flex;align-items:center;gap:13px}.ic{width:42px;height:42px;border-radius:12px;display:grid;place-items:center;background:color-mix(in srgb,var(--c) 15%,transparent);color:var(--c)}
.hd h3{margin:0;font-size:17px}.hd small{color:var(--dim);font-size:12.5px}
.tag{margin-left:auto;font:700 10px var(--mono);letter-spacing:1px;padding:5px 9px;border-radius:6px;color:var(--c);background:color-mix(in srgb,var(--c) 13%,transparent)}
.file{margin-top:20px;border:1px solid var(--ln);background:var(--p2);border-radius:12px;padding:14px 16px}
.file .nm{display:flex;justify-content:space-between;font:600 13px var(--mono)}.file .nm span{color:var(--dim);font-weight:500}
.file canvas{width:100%;height:70px;margin-top:10px}.meta{display:flex;gap:14px;margin-top:8px;font:11.5px var(--mono);color:var(--dim)}.meta .ok{color:var(--a)}
.empty{margin-top:20px;flex:1;border:1.5px dashed var(--ln2);border-radius:12px;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:9px;color:var(--dim)}
.empty .big{width:52px;height:52px;border-radius:50%;display:grid;place-items:center;border:1px solid var(--ln2);color:var(--tx);background:var(--p2)}.empty b{color:var(--tx);font-size:15px}.empty u{color:var(--a);text-decoration:none;font-weight:600}
.side{padding:22px;display:flex;flex-direction:column;gap:15px}
.seg{display:grid;grid-template-columns:1fr 1fr;background:var(--p2);border:1px solid var(--ln);border-radius:11px;padding:3px}.seg div{padding:10px;border-radius:9px;text-align:center}.seg b{display:block;font-size:13px}.seg small{color:var(--dim);font-size:11px}.seg .on{background:var(--p3);box-shadow:inset 0 0 0 1px var(--ln2)}.seg .on b{color:var(--a)}
.t{display:flex;align-items:center;justify-content:space-between;font-size:13.5px}.t span{color:var(--dim);font-size:11.5px;margin-left:6px}
.sw{width:36px;height:21px;border-radius:12px;background:var(--ln2);position:relative}.sw::after{content:"";position:absolute;left:3px;top:3px;width:15px;height:15px;border-radius:50%;background:#c9ced8}.sw.on{background:var(--a)}.sw.on::after{left:18px;background:#03140e}
.go{margin-top:auto;height:54px;border-radius:12px;background:var(--a);color:#03140e;font:700 16px Inter;display:flex;align-items:center;justify-content:center;gap:10px;box-shadow:0 8px 30px -8px rgba(0,229,168,.55)}.go small{font-weight:600;opacity:.65}
.fine{color:var(--fa);font-size:11.5px;text-align:center}
/* processing */
.proc{display:grid;grid-template-columns:330px 1fr;overflow:hidden}.proc .l{padding:26px;border-right:1px solid var(--ln)}
.stg{display:flex;flex-direction:column;gap:16px;margin-top:18px}.stg div{display:flex;gap:12px;align-items:center;color:var(--dim);font-size:14px}.stg b{width:22px;height:22px;border-radius:50%;display:grid;place-items:center;font:700 11px var(--mono);border:1px solid var(--ln2)}
.stg .d{color:var(--tx)}.stg .d b{background:var(--a);color:#03140e;border-color:var(--a)}.stg .c{color:var(--tx)}.stg .c b{border-color:var(--a);color:var(--a);box-shadow:0 0 0 4px rgba(0,229,168,.15)}.stg small{margin-left:auto;font:11px var(--mono);color:var(--fa)}
.bar{height:6px;border-radius:4px;background:var(--ln);margin-top:24px;overflow:hidden}.bar i{display:block;height:100%;width:62%;background:linear-gradient(90deg,var(--a),var(--b))}
.proc .r{position:relative;height:270px}.proc .r canvas{position:absolute;inset:0;width:100%;height:100%}
.scan{position:absolute;top:0;bottom:0;left:62%;width:2px;background:var(--a);box-shadow:0 0 24px 4px rgba(0,229,168,.55)}
.proc .tgs{position:absolute;top:14px;left:18px;right:18px;display:flex;justify-content:space-between;font:700 10px var(--mono);letter-spacing:1.4px;color:var(--fa)}.tgs .a{color:var(--a)}
/* result */
.res{display:grid;grid-template-columns:1fr 360px;gap:18px}
.rh{display:flex;align-items:center;gap:16px;padding:18px 22px;border-bottom:1px solid var(--ln)}
.play{width:52px;height:52px;border-radius:50%;background:var(--a);display:grid;place-items:center;box-shadow:0 8px 24px -6px rgba(0,229,168,.6)}
.time{font:600 26px var(--mono);letter-spacing:-.5px}.time span{color:var(--fa);font-size:14px}
.ab{display:flex;background:var(--p2);border:1px solid var(--ln);border-radius:12px;padding:4px;margin-left:12px}.ab div{padding:10px 22px;border-radius:9px;font-weight:600;color:var(--dim)}.ab .on{background:var(--a);color:#03140e}.ab small{opacity:.6;font:600 10px var(--mono);margin-left:6px}
.lane{position:relative;height:470px;margin:0}.lane canvas{position:absolute;inset:0;width:100%;height:100%}
.lane .ph{position:absolute;top:0;bottom:0;left:46%;width:2px;background:#fff;box-shadow:0 0 14px rgba(255,255,255,.5)}.lane .ph::before{content:"";position:absolute;top:0;left:-5px;border:6px solid transparent;border-top:9px solid #fff}
.keys{position:absolute;left:0;top:0;bottom:0;width:46px;background:linear-gradient(90deg,#0b0d12,#10131a);border-right:1px solid var(--ln)}.keys i{position:absolute;left:0;width:28px;height:15px;background:#06080b;border-radius:0 4px 4px 0}.keys b{position:absolute;right:6px;font:10px var(--mono);color:var(--fa)}
.mk{position:absolute;bottom:10px;width:10px;height:10px;border-radius:50%;background:var(--pink);box-shadow:0 0 10px var(--pink)}
.rf{display:flex;align-items:center;gap:18px;padding:14px 22px;border-top:1px solid var(--ln);font:11.5px var(--mono);color:var(--dim)}.rf .lg s{display:inline-block;width:16px;height:3px;border-radius:2px;margin-right:6px;vertical-align:middle}
.col{display:flex;flex-direction:column;gap:18px}
.score{padding:22px}.score .big{font:800 54px/1 Inter;letter-spacing:-2px;color:var(--a)}.score .big small{font-size:22px;color:var(--dim);letter-spacing:0}
.kv{display:grid;grid-template-columns:1fr 1fr 1fr;gap:10px;margin-top:18px}.kv div{background:var(--p2);border:1px solid var(--ln);border-radius:11px;padding:11px 12px}.kv b{display:block;font:700 18px var(--mono)}.kv small{color:var(--dim);font-size:11px}.kv .g b{color:var(--a)}
.spots{padding:18px 20px}.spots h4,.score h4,.acts h4{margin:0 0 12px;font:700 10.5px var(--mono);letter-spacing:2px;color:var(--fa);text-transform:uppercase}
.sp1{display:flex;align-items:center;gap:12px;padding:10px 0;border-top:1px solid var(--ln)}.sp1:first-of-type{border-top:0}.sp1 .pl{width:30px;height:30px;border-radius:50%;border:1px solid var(--ln2);display:grid;place-items:center}.sp1 b{font:600 13px var(--mono)}.sp1 small{display:block;color:var(--dim);font-size:11.5px}.sp1 em{margin-left:auto;font:700 11px var(--mono);font-style:normal;color:var(--pink)}
.acts{padding:20px;display:flex;flex-direction:column;gap:10px}
/* history */
.hist{display:grid;grid-template-columns:repeat(4,1fr);gap:16px}
.hc{padding:16px}.hc canvas{width:100%;height:64px;margin-bottom:12px}.hc b{font:600 13px var(--mono);display:block}.hc small{color:var(--dim);font-size:12px}.hc .row{display:flex;justify-content:space-between;align-items:center;margin-top:10px}.hc .st{font:700 10px var(--mono);letter-spacing:1px;padding:4px 8px;border-radius:5px}.ok2{color:var(--a);background:rgba(0,229,168,.12)}.wk{color:var(--b);background:rgba(61,139,255,.14)}
.hc.new{border:1.5px dashed var(--ln2);background:transparent;display:grid;place-items:center;color:var(--dim);text-align:center;gap:8px}
.foot{margin:54px 0 0;padding:26px 48px;border-top:1px solid var(--ln);display:flex;gap:30px;color:var(--fa);font-size:12.5px}.foot b{color:var(--dim);font-weight:600}
.note{color:var(--fa);font:11.5px var(--mono);padding:18px 48px 26px}
'''
IC={'mic':'<svg width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><rect x="9" y="3" width="6" height="12" rx="3"/><path d="M5 11a7 7 0 0 0 14 0M12 18v3"/></svg>',
'note':'<svg width="20" height="20" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><path d="M9 18V5l11-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="17" cy="16" r="3"/></svg>',
'up':'<svg width="22" height="22" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><path d="M12 16V4M6 10l6-6 6 6M4 20h16"/></svg>',
'play':'<svg width="22" height="22" viewBox="0 0 24 24" fill="#03140e"><path d="M7 4l13 8-13 8z"/></svg>',
'pl2':'<svg width="12" height="12" viewBox="0 0 24 24" fill="#e9ecf2"><path d="M7 4l13 8-13 8z"/></svg>',
'dl':'<svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2" stroke-linecap="round"><path d="M12 4v12M6 12l6 6 6-6M4 21h16"/></svg>',
'ed':'<svg width="18" height="18" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><path d="M4 20l4-1L19 8l-3-3L5 16z"/></svg>',
'logo':'<svg width="26" height="26" viewBox="0 0 32 32" fill="none" stroke="#00e5a8" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"><path d="M2 17h5l3-9 5 17 4-12 3 4h8"/></svg>'}
keys=''.join(f'<i style="top:{y}%"></i>' for y in (4,17,25,38,51,59,72,85))+'<b style="top:44%">C4</b><b style="top:11%">C5</b><b style="top:78%">C3</b>'
body=f'''
<div class="top"><div class="logo">{IC['logo']}MAX <i>MATCH</i></div>
<div class="nav"><b>Studiya</b><span>Loyihalarim</span><span>Qanday ishlaydi</span><span>Yordam</span></div><div class="sp"></div>
<div class="pill"><i></i>3 ta bepul tozalash qoldi</div><div class="lang"><span class="on">UZ</span><span>RU</span></div></div>

<div class="wrap">
<div class="label"><div class="n">1</div><h2>Boshlash</h2><i></i></div>
<div class="hero"><div>
 <div class="cap">Ovoz tozalash · avtomatik + qo'lda</div>
 <h1>Ovozingiz toza,<br><em>original kabi</em></h1>
 <p>Ikki fayl tashlang. Ovozingiz originalning notalariga moslab tozalanadi, keyin xohlagan notani o'zingiz tuzatasiz. Natija 1 daqiqada.</p>
 <div class="chips"><div class="chip"><i></i>Ovoz tembri buzilmaydi</div><div class="chip"><i></i>Tiqir va "robot" tekshiriladi</div><div class="chip"><i></i>Fayllar 24 soatda o'chadi</div></div>
</div>
<div class="demo"><canvas id="d1"></canvas><div class="tg"><b class="on">KEYIN</b><b>OLDIN</b></div>
<div class="legend"><span><s style="background:#7b5cff"></s>nota</span><span><s style="background:#fff"></s>sizning ovozingiz</span></div></div></div>

<div class="up">
 <div class="card drop" style="--c:var(--b)"><div class="hd"><div class="ic">{IC['mic']}</div><div><h3>Mening ovozim</h3><small>ajratilgan vokal, musiqasiz</small></div><span class="tag">YUKLANDI</span></div>
  <div class="file"><div class="nm">vocal_take3.wav<span>×</span></div><canvas id="w1"></canvas><div class="meta"><span class="ok">● tayyor</span><span>3:24</span><span>48 kHz · 24-bit</span><span>38 MB</span></div></div></div>
 <div class="card drop" style="--c:var(--v2)"><div class="hd"><div class="ic">{IC['note']}</div><div><h3>Original vokal</h3><small>qaysi ovozga moslash — ixtiyoriy</small></div><span class="tag">IXTIYORIY</span></div>
  <div class="empty"><div class="big">{IC['up']}</div><b>Faylni shu yerga tashlang</b><span>yoki <u>kompyuterdan tanlang</u></span><small class="mono" style="color:var(--fa)">wav · mp3 · m4a · flac — 10 daqiqagacha</small></div></div>
 <div class="card side"><div class="cap">Sozlamalar</div>
  <div class="seg"><div class="on"><b>Originalga yaqin</b><small>uning chizig'iga ergashadi</small></div><div><b>Tabiiyroq</b><small>o'zingizdagidek ko'proq</small></div></div>
  <div class="t"><div>Notalarni markazga<span>kuch 80 %</span></div><div class="sw on"></div></div>
  <div class="t"><div>Ritmni ham to'g'rilash<span>sinovda</span></div><div class="sw"></div></div>
  <div class="go">Boshlash <small>~ 1 daqiqa</small></div><div class="fine">Original bo'lmasa ham ishlaydi: nota A=440 ga o'tiradi</div></div>
</div>

<div class="label"><div class="n">2</div><h2>Ishlayapti</h2><i></i></div>
<div class="card proc"><div class="l"><div class="cap">vocal_take3.wav</div>
 <div style="font:800 34px Inter;letter-spacing:-1px;margin-top:8px">62 %</div><div class="dim" style="font-size:13px">taxminan 25 soniya qoldi</div><div class="bar"><i></i></div>
 <div class="stg"><div class="d"><b>✓</b>Ovoz tahlil qilindi<small>2 s</small></div><div class="d"><b>✓</b>Notalar topildi<small>129</small></div><div class="c"><b>3</b>Tozalanyapti<small>78 / 129</small></div><div><b>4</b>Sifat tekshiruvi</div></div></div>
 <div class="r"><canvas id="p1"></canvas><div class="scan"></div><div class="tgs"><span class="a">TOZALANDI</span><span>HALI ISHLANMAGAN</span></div></div></div>

<div class="label"><div class="n">3</div><h2>Natija</h2><i></i></div>
<div class="res"><div class="card" style="overflow:hidden">
 <div class="rh"><div class="play">{IC['play']}</div><div class="time">0:09.42 <span>/ 3:24</span></div>
  <div class="ab"><div>Oldin<small>1</small></div><div class="on">Keyin<small>2</small></div></div><div class="sp"></div>
  <span class="btn vio" style="height:42px">Joylarni tinglash <span class="mono" style="opacity:.6;font-size:11px">N · 3/4</span></span></div>
 <div class="lane"><canvas id="l1"></canvas><div class="keys">{keys}</div><div class="ph"></div><div class="mk" style="left:21%"></div><div class="mk" style="left:68%"></div></div>
 <div class="rf"><span class="lg"><s style="background:#7b5cff"></s>nota</span><span class="lg"><s style="background:#fff"></s>tozalangan ovoz</span><span class="lg"><s style="background:rgba(255,255,255,.3)"></s>asl ovoz</span><span class="lg"><s style="background:#ff4d8a"></s>eshitib ko'ring</span><div class="sp"></div><span>E — to'liq ekran editor</span></div></div>
 <div class="col">
  <div class="card score"><h4>Natija</h4><div class="big">94<small> %</small></div><div class="dim" style="font-size:13px;margin-top:4px">notalar originalga mos keladi</div>
   <div class="kv"><div class="g"><b>95</b><small>tuzatildi</small></div><div><b>34</b><small>tegilmadi</small></div><div class="g"><b>0</b><small>tiqir</small></div></div></div>
  <div class="card spots"><h4>Eshitib ko'ring</h4>
   <div class="sp1"><div class="pl">{IC['pl2']}</div><div><b>0:38.2</b><small>uzun nota, katta siljish</small></div><em>!</em></div>
   <div class="sp1"><div class="pl">{IC['pl2']}</div><div><b>1:19.0</b><small>sirpanish, qaysi nota?</small></div><em>!</em></div>
   <div class="sp1"><div class="pl">{IC['pl2']}</div><div><b>2:04.6</b><small>nafas oldidan</small></div></div></div>
  <div class="card acts"><span class="btn pri" style="justify-content:center;height:52px;font-size:15.5px">{IC['dl']} Yuklab olish · WAV 24-bit</span><span class="btn vio" style="justify-content:center">{IC['ed']} Qo'lda tahrirlash <span class="mono" style="opacity:.6;font-size:11px">E</span></span><span class="btn" style="justify-content:center;color:var(--dim)">Boshqa sozlama bilan qayta</span></div>
 </div></div>

<div class="label"><div class="n">4</div><h2>Loyihalarim</h2><i></i></div>
<div class="hist">
 <div class="card hc"><canvas id="h1"></canvas><b>vocal_take3.wav</b><small>bugun, 21:40 · 3:24</small><div class="row"><span class="st wk">ISHLANYAPTI</span><span class="dim mono" style="font-size:11px">23 s 14 soat</span></div></div>
 <div class="card hc"><canvas id="h2"></canvas><b>chorus_main.wav</b><small>kecha · 1:12</small><div class="row"><span class="st ok2">TAYYOR · 96 %</span><span class="dim mono" style="font-size:11px">17 soat</span></div></div>
 <div class="card hc"><canvas id="h3"></canvas><b>verse_01.wav</b><small>3 kun oldin · 2:40</small><div class="row"><span class="st ok2">TAYYOR · 91 %</span><span class="dim mono" style="font-size:11px">o'chdi</span></div></div>
 <div class="card hc new"><div><div style="font:300 34px Inter;color:var(--a)">+</div>Yangi tozalash</div></div>
</div></div>
<div class="foot"><b>MAX MATCH</b><span>Yordam</span><span>Maxfiylik: fayllar 24 soatdan keyin o'chiriladi</span><span>Telegram</span><div class="sp" style="flex:1"></div><span>© Max Studio</span></div>
<div class="note">Mockup v5: raqamlar va fayl nomlari namuna. Rang: yashil — asosiy amal, binafsha — notalar, ko'k — ovozingiz, pushti — eshitib ko'rish kerak joy.</div>
'''
script='''
art(document.getElementById('d1'),{seed:11,notes:12,clean:1,bh:22,row:34,pad:20});
wave(document.getElementById('w1'),{seed:5,phr:9});
art(document.getElementById('p1'),{seed:21,notes:16,split:.62,bh:22,row:36,pad:20});
art(document.getElementById('l1'),{seed:33,notes:13,clean:1,bh:30,row:34,pad:60,lw:2.4,ghost:true,dev:.2});
for(const [i,s] of [['h1',41],['h2',42],['h3',43]])wave(document.getElementById(i),{seed:s,phr:7+s%3,color:['#3d8bff','#7b5cff','#00e5a8'][s-41]});
'''
page('v5-site','Max Match v5 site',body,script)
