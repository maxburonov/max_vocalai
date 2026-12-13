import re,os,shutil
src=open('/home/claude/max-match/index.html').read()
V={
 "A":dict(name="Binafsha studiya",a=(139,92,255),hex="#8b5cff",b="#ff4d8a",bg="#0e0c16",panel="#161325",panel2="#1d1930",line="#2b2640",dim="#9a93b5",faint="#5f5878",on="#ffffff"),
 "B":dict(name="Pushti sahna",a=(255,61,139),hex="#ff3d8b",b="#8b5cff",bg="#110c13",panel="#19131c",panel2="#211926",line="#322636",dim="#a8949f",faint="#6b5a66",on="#ffffff"),
 "C":dict(name="Tungi ko'k",a=(61,123,255),hex="#3d7bff",b="#ff4d8a",bg="#0a111d",panel="#101a2b",panel2="#152238",line="#213150",dim="#8fa0bd",faint="#566685",on="#ffffff"),
}
for k,v in V.items():
    s=src.replace("#00e0a4",v["hex"])
    s=re.sub(r"rgba\(0,224,164",f"rgba({v['a'][0]},{v['a'][1]},{v['a'][2]}",s)
    for c in ("#06140f","#04140e","#03140e","#04120d","#06120d","#03110c"): s=s.replace("color:"+c,"color:"+v["on"])
    s=s.replace(":root{--bg:#0b0d11;--panel:#13161c;--panel2:#191d25;--line:#262b35;--txt:#e7eaf0;--dim:#8891a1;--faint:#565e6c;",
      f":root{{--bg:{v['bg']};--panel:{v['panel']};--panel2:{v['panel2']};--line:{v['line']};--txt:#eeeaf6;--dim:{v['dim']};--faint:{v['faint']};")
    s=s.replace("--a:#00e0a4;--b:#3d8bff;",f"--a:{v['hex']};--b:{v['b']};") if "--a:#00e0a4" in s else s
    s=re.sub(r'--mono:[^;}]*',"--mono:-apple-system,Segoe UI,Inter,sans-serif",s,count=1)
    s=s.replace("</style>",f".ok6,.fchk.ok{{color:#10d98f}}</style>",1)
    d=f"/tmp/pal/{k}";os.makedirs(d,exist_ok=True);open(d+"/index.html","w").write(s);shutil.copy("/home/claude/max-match/server.py",d)
