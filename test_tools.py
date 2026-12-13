# drives the v5 pages (home, Dinamika, Double, Loyihalarim) in headless Chrome against a real server.py + the dyn / double workers.
# usage: MM_DYN_WORKER=... MM_DOUBLE_WORKER=... python3 test_tools.py <vocal.wav>   (screenshots: /tmp/mmshots/v5_*.png)
import os, socket, subprocess, sys, tempfile, time
from playwright.sync_api import sync_playwright
HERE=os.path.dirname(os.path.abspath(__file__)); V=sys.argv[1]
s=socket.socket(); s.bind(("127.0.0.1",0)); port=s.getsockname()[1]; s.close()
data=tempfile.mkdtemp()
p=subprocess.Popen([sys.executable,HERE+"/server.py"],env=dict(os.environ,MM_PORT=str(port),MM_DATA=data,MM_QUIET="1"),stdout=subprocess.PIPE,text=True); p.stdout.readline()
fails=[]
def chk(c,n):
    print(("ok   " if c else "FAIL ")+n)
    if not c: fails.append(n)
try:
    with sync_playwright() as pw:
        b=pw.chromium.launch(executable_path='/usr/bin/google-chrome',args=['--no-sandbox','--autoplay-policy=no-user-gesture-required'])
        pg=b.new_page(viewport={'width':1500,'height':950}); errs=[]
        pg.on('pageerror',lambda e:errs.append(str(e))); pg.on('console',lambda m:errs.append(m.text) if m.type=='error' else None)
        base="http://127.0.0.1:%d/"%port
        pg.goto(base); pg.wait_for_timeout(500); pg.screenshot(path='/tmp/mmshots/v5_home.png')
        chk(pg.is_visible('#v_home') and not pg.is_visible('#v_tune'),"home visible")
        pg.click('.tool >> nth=1'); pg.wait_for_timeout(300)
        chk(pg.evaluate("location.hash")=="#/dyn" and pg.is_visible('#v_dyn'),"dyn view by card")
        chk(pg.is_disabled('#dy_go'),"dyn start disabled")
        pg.set_input_files('#dy_file',V); chk(not pg.is_disabled('#dy_go'),"dyn start enabled after file")
        pg.screenshot(path='/tmp/mmshots/v5_dyn_up.png')
        pg.click('#dy_go'); pg.wait_for_selector('#dy_res:not(.hide)',timeout=120000); pg.wait_for_timeout(1500)
        pg.screenshot(path='/tmp/mmshots/v5_dyn_res.png',full_page=True)
        chk(pg.locator('#dy_cards .card4').count()==3,"dyn cards")
        pg.wait_for_timeout(1500); chk(pg.evaluate("!!TS.dy.wa && !!TS.dy.wb"),"dyn waveforms loaded")
        chk(pg.evaluate("(()=>{const c=document.getElementById('dy_wave'),g=c.getContext('2d'),d=g.getImageData(0,0,c.width,c.height).data;let n=0;for(let i=0;i<d.length;i+=4)if(Math.max(d[i],d[i+1],d[i+2])-Math.min(d[i],d[i+1],d[i+2])>80&&d[i+3]>100)n++;return n})()")>200,"dyn waveform drawn (coloured pixels)")
        chk(pg.evaluate("document.getElementById('dy_au').duration")>3,"dyn audio loads")
        # drag a note
        ids=pg.evaluate("TS.dy.data.notes.map((n,i)=>[i,n[0],n[1],n[6]]).filter(x=>x[3]).slice(0,40)")
        pg.evaluate("tsSeek('dy',%f)"%(ids[5][1]-0.3)); pg.wait_for_timeout(300)
        i=ids[6][0]
        bb=pg.locator('#dy_wave').bounding_box()
        pos=pg.evaluate("(()=>{const s=TS.dy,n=s.data.notes[%d],P=s.PM;return [P.left+(((n[0]+n[1])/2)-P.t0)/(P.t1-P.t0)*(P.w-P.left), P.h*0.75]})()"%i)
        x=bb['x']+pos[0]; y=bb['y']+pos[1]
        pg.mouse.move(x,y); pg.mouse.down(); pg.mouse.move(x,y-40,steps=5); pg.mouse.up(); pg.wait_for_timeout(4000)
        m=pg.evaluate("TS.dy.data.notes[%d][5]"%i); chk(m is not None,"manual gain set by drag (%s)"%m)
        pg.screenshot(path='/tmp/mmshots/v5_dyn_drag.png')
        chk(pg.evaluate("TS.dy.ver")>=1,"re-render happened")
        chk(not pg.is_visible('#v_dyn .nxt .vio'),"v6: Double is hidden for now"); pg.evaluate("document.body.classList.remove('nodbl')"); pg.click('#v_dyn .nxt .vio'); pg.wait_for_timeout(500)
        chk(pg.evaluate("location.hash").startswith("#/double?from="),"to double with from")
        chk(not pg.is_disabled('#db_go'),"double start enabled (from previous)")
        pg.screenshot(path='/tmp/mmshots/v5_dbl_up.png')
        pg.click('#db_go'); pg.wait_for_selector('#db_res:not(.hide)',timeout=180000); pg.wait_for_timeout(1500)
        pg.screenshot(path='/tmp/mmshots/v5_dbl_res.png',full_page=True)
        chk(pg.locator('#db_cards .card4').count()==2,"double cards")
        chk(pg.evaluate("document.getElementById('db_au').duration")>3,"double audio loads")
        chk(pg.locator('#db_chain a').count()>=1,"chain links")
        pg.click('#db_sw button[data-pl=only]'); pg.wait_for_timeout(500)
        pg.goto(base+"#/projects"); pg.wait_for_timeout(1000)
        pg.screenshot(path='/tmp/mmshots/v5_proj.png')
        chk(pg.locator('#p_list .hc[onclick]').count()==2,"2 projects listed")
        pg.locator('#p_list .hc[onclick]').first.click(); pg.wait_for_timeout(1500)
        chk("#/double" in pg.evaluate("location.hash") and pg.is_visible('#db_res'),"open project -> double result")
        print("errors:",errs); chk(not errs,"no page errors")
        b.close()
finally:
    p.terminate()
print("FAILED:",fails or "none")
