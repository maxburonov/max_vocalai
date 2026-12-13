import random, math
random.seed(7)
def notes_svg(w,h,n=11,learned=(),pink=(),grey=(),fit=True,label=True):
    xs=[];x=30;out=[]
    rows=9; rh=(h-20)/rows
    lvl=[3,4,2,5,5,2,1,4,6,3,2,5][:n]
    names=["F4","F#4","E4","G4","G4","E4","D#4","F#4","A4","F4","E4","G4"]
    pts=[]
    for i in range(n):
        wdt=random.randint(55,120) if i%3 else random.randint(110,170)
        y=10+(rows-1-lvl[i])*rh
        col="#7c6cf0" if i not in pink else "#e0508f"
        if i in grey: col="#5b6070"
        fill=col+"66"; edge=col
        sw=2 if i in learned else 1
        st="#22d3ee" if i in learned else edge
        out.append(f'<rect x="{x}" y="{y+4}" width="{wdt}" height="{rh-8}" rx="7" fill="{fill}" stroke="{st}" stroke-width="{sw+ (1 if i in learned else 0)}"/>')
        if i in learned: out.append(f'<circle cx="{x+wdt-9}" cy="{y+12}" r="4" fill="#22d3ee"/>')
        if label and wdt>100: out.append(f'<text x="{x+8}" y="{y+18}" fill="#ffffffb0" font-size="11" font-family="Inter,system-ui">{names[i]}</text>')
        cy=y+rh/2
        for k in range(0,wdt,6): pts.append((x+k,cy+4*math.sin(k/9)))
        x+=wdt+random.randint(14,30)
    d="M"+" L".join(f"{a:.0f},{b:.0f}" for a,b in pts)
    out.append(f'<path d="{d}" fill="none" stroke="#fff" stroke-width="1.6" opacity=".95"/>')
    grid="".join(f'<rect x="0" y="{10+r*rh}" width="{w}" height="{rh}" fill="{"#ffffff06" if r%2 else "#ffffff02"}"/>' for r in range(rows))
    return f'<svg viewBox="0 0 {w} {h}" width="100%" height="{h}" preserveAspectRatio="none">{grid}{"".join(out)}</svg>'
def wave(w,h,col,op=1):
    s=[];
    for i in range(0,w,3):
        a=(abs(math.sin(i/37))*0.6+0.25*random.random())*(0.2 if 420<i<620 else 1)*h/2
        s.append(f'<rect x="{i}" y="{h/2-a:.0f}" width="2" height="{2*a:.0f}" fill="{col}" opacity="{op}"/>')
    return f'<svg viewBox="0 0 {w} {h}" width="100%" height="{h}" preserveAspectRatio="none">{"".join(s)}</svg>'
CSS='''*{box-sizing:border-box;margin:0}body{background:#0b0d12;color:#e8eaf0;font:14px/1.45 Inter,system-ui,-apple-system,Segoe UI,sans-serif;padding:0 40px 40px}
.top{display:flex;align-items:center;gap:28px;height:58px;border-bottom:1px solid #1c2030;margin:0 -40px 28px;padding:0 40px}
.logo{font-weight:800;letter-spacing:.14em;font-size:15px}.logo b{color:#10e0a0}
.nav a{color:#9aa0b4;margin-right:22px}.nav a.on{color:#fff;border-bottom:2px solid #10e0a0;padding-bottom:17px}
.free{margin-left:auto;border:1px solid #2a3044;border-radius:20px;padding:5px 12px;font-size:12px;color:#cfd3df}.free i{display:inline-block;width:7px;height:7px;border-radius:50%;background:#10e0a0;margin-right:6px}
.lang{display:flex;border:1px solid #2a3044;border-radius:8px;overflow:hidden}.lang span{padding:4px 10px;font-size:12px;color:#9aa0b4}.lang .on{background:#10e0a0;color:#06120d;font-weight:700}
.sec{display:flex;align-items:center;gap:10px;margin:26px 0 14px;color:#8b91a6;font-size:11px;letter-spacing:.16em;font-weight:700}.sec b{background:#10e0a0;color:#06120d;border-radius:6px;padding:2px 7px}.sec:after{content:"";flex:1;height:1px;background:#1c2030}
.card{background:#11141c;border:1px solid #1e2333;border-radius:14px;padding:18px}
.row{display:flex;gap:16px}.dim{color:#8b91a6}.small{font-size:12px}
.btn{display:inline-flex;align-items:center;justify-content:center;gap:8px;border-radius:10px;padding:11px 16px;font-weight:700;border:1px solid #2a3044;color:#e8eaf0}
.btn.g{background:#10e0a0;color:#06120d;border:0}.btn.p{border-color:#7c6cf0;color:#c8c0ff;background:#7c6cf01a}
.chip{border:1px solid #2a3044;border-radius:10px;padding:10px 12px;flex:1}.chip b{display:block;font-size:20px}
.tag{font-size:11px;border-radius:6px;padding:2px 7px;font-weight:700}
.note{background:#7c6cf01a;border:1px dashed #7c6cf066;border-radius:10px;padding:10px 12px;color:#c8c0ff;font-size:12px}
.anno{position:absolute;background:#e0508f;color:#fff;border-radius:50%;width:22px;height:22px;font:700 12px/22px Inter,system-ui;text-align:center;box-shadow:0 0 0 3px #0b0d12}
.legend span{margin-right:16px;font-size:12px;color:#aab0c2}.legend i{display:inline-block;width:12px;height:8px;border-radius:2px;margin-right:6px;vertical-align:middle}
kbd{font:600 10px ui-monospace,monospace;border:1px solid #2a3044;border-radius:4px;padding:1px 4px;color:#9aa0b4;margin-left:6px}
'''
def page():
    h=[f'<html><head><meta charset="utf-8"><style>{CSS}</style></head><body style="width:1440px">']
    h.append('''<div class="top"><div class="logo">MAX <b>MATCH</b></div><div class="nav"><a class="on">Studiya</a><a>Loyihalarim</a><a>Narxlar</a><a>Qanday ishlaydi</a></div>
<div class="free"><i></i>1 ta bepul qo'shiq qoldi</div><div class="lang"><span class="on">UZ</span><span>RU</span><span>EN</span></div></div>''')
    # 1 START
    h.append('<div class="sec"><b>1</b>BOSHLASH</div>')
    h.append('''<div class="row" style="align-items:stretch">
<div class="card" style="flex:1.15;position:relative"><div style="font-size:30px;font-weight:800;line-height:1.15">Ovozingiz toza,<br><span style="color:#10e0a0">original kabi</span></div>
<div class="dim" style="margin:10px 0 14px">Vokalingizni tashlang — 1 daqiqada notalar joyiga tushadi. Keyin xohlagan notani o'zingiz tuzatasiz.</div>
<div class="row" style="gap:10px"><div class="chip"><span class="small dim">Studiyada</span><b>200 000 so'm</b><span class="small dim">2 kun</span></div><div class="chip" style="border-color:#10e0a0"><span class="small dim">Max Match</span><b style="color:#10e0a0">29 000 so'm</b><span class="small dim">1 daqiqa</span></div></div>
<div style="margin-top:14px" class="row"><div class="btn g" style="flex:1">▶ 10 soniyalik namuna: oldin / keyin</div></div>
<span class="anno" style="right:-10px;top:-10px">1</span></div>
<div class="card" style="flex:1;position:relative"><div style="font-weight:700">Mening ovozim <span class="tag" style="background:#10e0a022;color:#10e0a0">YUKLANDI</span></div>
<div class="small dim">ajratilgan vokal (musiqasiz)</div><div style="margin:10px 0">'''+wave(520,54,"#4f8cff")+'''</div><div class="small dim">vocal_take3.wav · 3:24 · <span style="color:#10e0a0">✓ 48 kHz, 24-bit, 3:24 — mos</span></div>
<div class="note" style="margin-top:12px">Akapellangiz yo'qmi? <b>Qo'shiqdan ovozni ajratish</b> — 3 qadamli yo'riqnoma</div><span class="anno" style="right:-10px;top:-10px">2</span></div>
<div class="card" style="flex:.95;position:relative"><div class="small dim" style="letter-spacing:.12em;font-weight:700">QANDAY TOZALAYMIZ?</div>
<div style="margin-top:10px;border:1px solid #10e0a0;border-radius:10px;padding:10px 12px;background:#10e0a011"><b>Faqat mening ovozim</b><div class="small dim">tonallikka moslab tozalanadi · tavsiya</div></div>
<div style="margin-top:8px;border:1px solid #2a3044;border-radius:10px;padding:10px 12px"><b>Original vokal bilan</b><div class="small dim">original qo'shiqchining notalariga moslanadi</div></div>
<div class="row" style="margin-top:12px;justify-content:space-between"><span>Ritmni ham to'g'rilash</span><span class="tag" style="background:#2a3044">o'chiq</span></div>
<div class="btn g" style="width:100%;margin-top:12px">Boshlash · ~1 daqiqa</div><span class="anno" style="right:-10px;top:-10px">3</span></div></div>''')
    # 2 WORKING
    h.append('<div class="sec"><b>2</b>ISHLAYAPTI</div>')
    h.append('''<div class="card row" style="padding:0;position:relative"><div style="width:300px;padding:18px;border-right:1px solid #1e2333"><div class="small dim">VOCAL_TAKE3.WAV</div><div style="font-size:30px;font-weight:800">62 %</div><div class="small dim">taxminan 25 soniya qoldi</div>
<div style="height:5px;background:#1e2333;border-radius:3px;margin:12px 0"><div style="width:62%;height:5px;background:#10e0a0;border-radius:3px"></div></div>
<div>✅ Ovoz tahlil qilindi</div><div>✅ Notalar topildi · 276</div><div style="color:#10e0a0">◐ Tozalanyapti · 171 / 276</div><div class="dim">○ Sifat tekshiruvi</div>
<div class="small dim" style="margin-top:10px">Sahifani yopsangiz ham bo'ladi — tayyor bo'lganda Telegram'ga yuboramiz</div></div>
<div style="flex:1;padding:10px">'''+notes_svg(1000,210,n=11)+'''</div><span class="anno" style="right:-10px;top:-10px">4</span></div>''')
    # 3 RESULT
    h.append('<div class="sec"><b>3</b>NATIJA</div>')
    h.append('''<div class="row" style="align-items:stretch"><div style="flex:1;display:flex;flex-direction:column;gap:14px">
<div class="card" style="position:relative"><div class="row" style="align-items:center;gap:14px"><div class="btn g" style="border-radius:50%;width:46px;height:46px;padding:0">▶</div><div style="font:700 26px ui-monospace,monospace">0:41.2 <span class="small dim">/ 2:06</span></div>
<div class="row" style="gap:0;border:1px solid #2a3044;border-radius:10px;overflow:hidden"><span style="padding:9px 18px">Oldin <kbd>B</kbd></span><span style="padding:9px 18px;background:#10e0a0;color:#06120d;font-weight:700">Keyin</span></div>
<div class="btn p" style="margin-left:auto">Joylarni tinglash <kbd>N</kbd> · 2 / 5</div></div>
<div style="margin-top:12px;border-top:1px solid #1e2333;padding-top:10px"><div class="small dim">OLDIN</div>'''+wave(1000,34,"#4f8cff",.45)+'''<div class="small dim">KEYIN</div>'''+wave(1000,34,"#10e0a0",.8)+'''</div><span class="anno" style="right:-10px;top:-10px">5</span></div>
<div class="card" style="padding:0;position:relative"><div class="row" style="align-items:center;padding:10px 14px;border-bottom:1px solid #1e2333;gap:8px;flex-wrap:wrap">
<span class="btn" style="padding:6px 10px;background:#7c6cf0;border:0">1 Pitch</span><span class="btn" style="padding:6px 10px">2 Vibrato</span><span class="btn" style="padding:6px 10px">3 Dreyf</span><span class="btn" style="padding:6px 10px">4 Balandlik</span><span class="btn" style="padding:6px 10px">5 Tembr</span><span class="btn" style="padding:6px 10px">6 Kesish</span><span class="btn" style="padding:6px 10px">Bekor <kbd>⌘Z</kbd></span><span class="btn" style="padding:6px 10px">Qaytarish <kbd>⇧⌘Z</kbd></span>
<span class="legend" style="margin-left:auto"><span><i style="background:#7c6cf0"></i>tuzatildi</span><span><i style="background:#e0508f"></i>o'zidek</span><span><i style="background:#5b6070"></i>referenssiz</span><span><i style="border:2px solid #22d3ee;background:none"></i>siz o'rgatgan</span></span></div>
<div style="padding:8px 0">'''+notes_svg(1040,300,n=11,learned=(5,),pink=(2,8),grey=(10,))+'''</div>
<div class="row small dim" style="padding:8px 14px;border-top:1px solid #1e2333;justify-content:space-between"><span>Tanlangan: <b style="color:#fff">E4</b> · +34 c dan tuzatildi · <span style="color:#22d3ee">sizning 3 ta o'xshash tuzatishingizdan o'rganildi</span> · <u>bekor qilish</u></span><span>sahifa 3 / 12</span></div><span class="anno" style="right:-10px;top:-10px">6</span></div></div>
<div style="width:350px;display:flex;flex-direction:column;gap:14px">
<div class="card" style="position:relative"><div class="small dim" style="letter-spacing:.12em;font-weight:700">NATIJA</div><div style="font-size:52px;font-weight:800;color:#10e0a0;line-height:1">78<span style="font-size:22px">%</span></div><div class="dim">notalar originalga mos (oldin 49 %)</div>
<div class="row" style="gap:8px;margin-top:12px"><div class="chip"><b>199</b><span class="small dim">tuzatildi</span></div><div class="chip"><b>20</b><span class="small dim">o'zidek</span></div><div class="chip"><b style="color:#22d3ee">4</b><span class="small dim">o'rgangan</span></div></div>
<div class="small dim" style="margin-top:10px">▸ batafsil: kalit G minor · 276 nota · 67 s</div><span class="anno" style="right:-10px;top:-10px">7</span></div>
<div class="card" style="position:relative"><div class="small dim" style="letter-spacing:.12em;font-weight:700">ESHITIB KO'RING · 5</div>
'''+''.join(f'<div class="row" style="align-items:center;gap:10px;padding:8px 0;border-bottom:1px solid #1e2333"><span class="btn" style="border-radius:50%;width:30px;height:30px;padding:0">▶</span><div style="flex:1"><b style="font-family:ui-monospace,monospace">{t}</b><div class="small dim">{k}</div></div><span class="tag" style="background:#2a3044">{a}</span></div>' for t,k,a in (("0:27","o'tishni tinglang ×2","✓"),("0:41","o'tishni tinglang",""),("1:25","nota qatordan chiqqan · 70 c",""),("1:51","o'tishni tinglang ×2",""),("2:04","referensda yo'q nota","")))+'''<div class="small dim" style="margin-top:8px">1 / 5 tekshirildi</div><span class="anno" style="right:-10px;top:-10px">8</span></div>
<div class="card" style="display:flex;flex-direction:column;gap:8px;position:relative"><div class="btn g">↓ Yuklab olish · vocal_take3_tuned.wav</div><div class="btn p">✦ Hammasini bajarish: tozalash + dinamika + 2 dubl</div>
<div class="row" style="gap:8px"><div class="btn" style="flex:1">Dinamika →</div><div class="btn" style="flex:1">Dubl →</div></div><div class="small dim">Tayyor sozlamalar: To'y — keng · Estrada — tabiiy · Bek-vokal</div><span class="anno" style="right:-10px;top:-10px">9</span></div>
</div></div>''')
    h.append('''<div class="card small" style="margin-top:22px;columns:3;column-gap:30px;line-height:1.6"><b style="color:#e0508f">Mockup v6 — raqamlar izohi</b><br>
1 Bosh sahifa: o'zbekcha, studiya bilan narx taqqoslash, 10 s oldin/keyin namuna (narx — misol, siz hal qilasiz).<br>
2 Fayl tekshiruvi yuklashdan oldin; akapellasi yo'qlar uchun yo'riqnoma.<br>
3 "Faqat mening ovozim" asosiy yo'l, original vokal — ixtiyoriy.<br>
4 Bosqichma-bosqich progress, notalar paydo bo'lib boradi; Telegram xabar.<br>
5 Oldin/Keyin klaviaturada (B), to'lqinlar xiraroq — ko'z pitch qatorida.<br>
6 Tinch muharrir: diapazon notalarga moslanadi, shaffof bloklar, legend tepada, o'rgangan nota havorang ramka, Redo, holat qatori sabab bilan.<br>
7 Bitta asosiy raqam + 3 chip, qolgani "batafsil"da.<br>
8 Joylar guruhlangan, yumshoq so'zlar, tekshirildi belgisi.<br>
9 Fayl qo'shiq nomi bilan; "Hammasini bajarish"; Dubl/Dinamika tayyor sozlamalari.</div>''')
    h.append('</body></html>')
    return "".join(h)
open('/tmp/v6/v6.html','w').write(page())
