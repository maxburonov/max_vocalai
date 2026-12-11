# drives index.html in headless Chrome against a real server.py + worker: pick two files, run, check the result page.
# usage: MM_WORKER=... python3 test_ui.py <vocal.wav> <reference.wav>   (screenshots go to /tmp/mmshots)
import os, shutil, socket, subprocess, sys, tempfile, time
from playwright.sync_api import sync_playwright
HERE = os.path.dirname(os.path.abspath(__file__)); V, R = sys.argv[1], sys.argv[2]
os.makedirs('/tmp/mmshots', exist_ok=True)
s = socket.socket(); s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]; s.close()
data = tempfile.mkdtemp()
p = subprocess.Popen([sys.executable, HERE + "/server.py"], env=dict(os.environ, MM_PORT=str(port), MM_DATA=data, MM_QUIET="1"), stdout=subprocess.PIPE, text=True); p.stdout.readline()
fails = []
def chk(c, n):
    print(("ok   " if c else "FAIL ") + n)
    if not c: fails.append(n)
try:
    with sync_playwright() as pw:
        b = pw.chromium.launch(executable_path='/usr/bin/google-chrome', args=['--no-sandbox', '--autoplay-policy=no-user-gesture-required'])
        pg = b.new_page(viewport={'width': 1600, 'height': 1000}); errs = []
        pg.on('pageerror', lambda e: errs.append(str(e))); pg.on('console', lambda m: errs.append(m.text + ' @ ' + str(m.location.get('url'))) if m.type == 'error' else None); pg.on('response', lambda r: errs.append('%d %s' % (r.status, r.url)) if r.status >= 400 else None)
        pg.goto("http://127.0.0.1:%d/" % port); pg.wait_for_timeout(300)
        chk(pg.is_disabled('#go'), "start disabled before files")
        pg.screenshot(path='/tmp/mmshots/1_empty.png')
        pg.set_input_files('#f_vocal', V); chk(not pg.is_disabled('#go'), "the vocal alone is enough to start (no reference)")
        pg.set_input_files('#f_reference', R); chk(not pg.is_disabled('#go'), "enabled with two files")
        pg.screenshot(path='/tmp/mmshots/2_ready.png')
        pg.click('#go'); pg.wait_for_timeout(1500); pg.screenshot(path='/tmp/mmshots/3_working.png')
        pg.wait_for_selector('#s_res:not(.hide)', timeout=240000)
        pg.wait_for_timeout(1200); pg.screenshot(path='/tmp/mmshots/4_result.png', full_page=True)
        chk(pg.locator('#stats .meter').count() >= 3, "report chips shown")
        n = pg.locator('#places div[onclick]').count(); print("info places with a jump link:", n); chk(pg.locator('#places div').count() >= 1, "places block filled")
        chk(pg.evaluate("document.getElementById('au').duration") > 3, "audio loads (duration %.1f s)" % pg.evaluate("document.getElementById('au').duration"))
        chk(pg.evaluate("place") == "after" and pg.evaluate("au().src.startsWith('blob:') && !!mem.after && !!mem.before"), "plays the tuned take first, from memory")
        pg.click('#b_before'); pg.wait_for_timeout(800)
        chk(pg.evaluate("place") == "before" and pg.evaluate("au().src") == pg.evaluate("mem.before"), "Before switches to the original")
        pg.click('#b_after'); pg.wait_for_timeout(800)
        pg.click('#pp'); pg.wait_for_timeout(1500)
        t = pg.evaluate("document.getElementById('au').currentTime"); chk(t > 0.5, "playback advances (%.2f s)" % t)
        pg.click('#pp'); bb = pg.locator('#ruler').bounding_box(); pg.mouse.click(bb['x'] + bb['width'] / 2, bb['y'] + 8); pg.wait_for_timeout(500)
        chk(pg.evaluate("Object.keys(peaks).length") == 2, "both waveforms drawn")
        d = pg.evaluate("document.getElementById('au').duration"); t = pg.evaluate("document.getElementById('au').currentTime")
        chk(abs(t - d / 2) < 1.0, "seek to the middle (%.1f of %.1f)" % (t, d))
        if n: pg.click('#places div >> nth=0'); pg.wait_for_timeout(1200); chk(pg.evaluate("!document.getElementById('au').paused"), "clicking a place starts playback there")
        chk(pg.evaluate("!!curves && curves.vocal.length > 100 && curves.notes.length > 5") and pg.is_visible('#c_pitch'), "pitch lane has its curves")
        cv = pg.locator('#c_pitch').bounding_box(); pg.mouse.click(cv['x'] + 44 + (cv['width'] - 44) * 0.75, cv['y'] + 50); pg.wait_for_timeout(300)
        chk(pg.evaluate("au().currentTime") > 1.0, "a click in the pitch lane seeks")

        # --- the hand editor: open it (analyses once, ~a minute), drag a note, undo ---
        pg.evaluate("au().pause(); au().currentTime=0; drawPitch()"); pg.wait_for_timeout(200)
        md5_before = pg.evaluate("fetch('/api/job/'+job+'/raw/tuned',{cache:'no-store'}).then(r=>r.arrayBuffer()).then(b=>b.byteLength+':'+new Uint8Array(b).slice(-4000).reduce((a,x)=>(a*31+x)>>>0,0))")
        for _ in range(120):
            if pg.evaluate("edit.on"): break
            pg.wait_for_timeout(1000)
        chk(pg.evaluate("edit.on") and pg.is_visible('#tools'), "the editor gets ready by itself (no button)")
        chk(pg.evaluate("fetch('/api/job/'+job+'/raw/tuned',{cache:'no-store'}).then(r=>r.arrayBuffer()).then(b=>b.byteLength+':'+new Uint8Array(b).slice(-4000).reduce((a,x)=>(a*31+x)>>>0,0))") == md5_before, "opening the editor leaves the result file as it was")
        coord = pg.evaluate("""() => { if(!PM) return null;
            let best=-1,bl=0; for(let i=0;i<curves.notes.length;i++){const n=curves.notes[i];if(n[0]<PM.t0+0.15||n[1]>PM.t1-0.15)continue;if(n[1]-n[0]>bl){bl=n[1]-n[0];best=i}}
            if(best<0) return null; const n=curves.notes[best], r=document.getElementById('c_pitch').getBoundingClientRect();
            const X=t=>r.left+PM.left+(t-PM.t0)/(PM.t1-PM.t0)*(PM.w-PM.left), Y=c=>r.top+PM.h-6-(c-PM.yr[0])/(PM.yr[1]-PM.yr[0])*(PM.h-12);
            const tm=(n[0]+n[1])/2; return {i:best, x:X(tm), y:Y(n[4]), y2:Y(n[4]-250), target:n[4]}; }""")
        chk(bool(coord) and coord['i']>=0, "a note is in the pitch window to edit")
        def settle():
            for _ in range(50):
                if not pg.evaluate("edit.busy"): return
                pg.wait_for_timeout(200)
        # pixel for (note center time, cents) from the CURRENT pitch map (yr animates, so compute live)
        def px(cents, tnote):
            return pg.evaluate("""(a)=>{const r=document.getElementById('c_pitch').getBoundingClientRect();
                const X=t=>r.left+PM.left+(t-PM.t0)/(PM.t1-PM.t0)*(PM.w-PM.left),Y=c=>r.top+PM.h-6-(c-PM.yr[0])/(PM.yr[1]-PM.yr[0])*(PM.h-12);
                return {x:X(a.t),y:Y(a.c)};}""", {"c": cents, "t": tnote})
        if coord:
            ti = coord['i']
            pg.evaluate("document.getElementById('c_pitch').scrollIntoView({block:'center'})"); pg.wait_for_timeout(150)
            settle(); pg.wait_for_timeout(250)                       # let yr converge
            nt = pg.evaluate("curves.notes[%d]" % ti); tm = (nt[0] + nt[1]) / 2
            p0 = px(nt[4], tm); pg.mouse.move(p0['x'], p0['y']); pg.mouse.down()
            sel = pg.evaluate("edit.sel")
            chk(sel == ti and len(pg.evaluate("document.getElementById('e_sel').textContent")) > 3, "pressing a note selects it and shows its values")
            pre = pg.evaluate("curves.notes[%d][4]" % sel)
            p1 = px(pre - 250, tm); pg.mouse.move(p1['x'], p1['y'], steps=2); pg.mouse.up(); settle()
            chk(abs(pg.evaluate("curves.notes[%d][4]" % sel) - pre) > 80, "dragging a note changes its pitch")
            def tool_drag(key, dy):
                pg.keyboard.press(key); nt2 = pg.evaluate("curves.notes[%d]" % sel); q = px(nt2[4], (nt2[0] + nt2[1]) / 2)
                pg.mouse.move(q['x'], q['y']); pg.mouse.down(); pg.mouse.move(q['x'], q['y'] + dy, steps=4)
                live = pg.evaluate("edit.drag && edit.drag.moved ? fmtVal(edit.drag) : ''"); pg.mouse.up(); pg.wait_for_timeout(150); settle(); return live
            live = tool_drag("2", 110)
            chk(pg.evaluate("curves.notes[%d][6]" % sel) < 0.5 and "%" in live, "tool 2: dragging down on a note takes vibrato out (" + live + ")")
            live = tool_drag("3", 110)
            chk(pg.evaluate("curves.notes[%d][9]" % sel) < 0.5, "tool 3: dragging down flattens the drift (" + live + ")")
            live = tool_drag("4", 40)
            chk(pg.evaluate("curves.notes[%d][8]" % sel) < -1, "tool 4: dragging down lowers the level (" + live + ")")
            live = tool_drag("5", -40)
            chk(pg.evaluate("curves.notes[%d][7]" % sel) > 40, "tool 5: dragging up moves the timbre (" + live + ")")
            pg.keyboard.press("Control+z"); pg.wait_for_timeout(150); settle()
            chk(abs(pg.evaluate("curves.notes[%d][7]" % sel)) < 1, "Ctrl+Z undoes the last edit")
            pg.keyboard.press("1")
            pg.evaluate("(i)=>sendEdit({cmd:'note',index:i,cents:Math.round(noteC(i)+37)})", sel); settle()
            nt5 = pg.evaluate("curves.notes[%d]" % sel); q = px(pg.evaluate("noteC(%d)" % sel), (nt5[0] + nt5[1]) / 2)
            pg.mouse.dblclick(q['x'], q['y']); pg.wait_for_timeout(200); settle()
            offc = pg.evaluate("(i)=>noteC(i)-gridC(noteC(i))", sel)
            chk(abs(offc) <= 6, "double-click puts the note on the semitone centre (%+.1f c off)" % offc)
            pg.keyboard.press("Delete"); pg.wait_for_timeout(150); settle()
            chk(not pg.evaluate("!!edit.manual[%d]" % sel), "Delete gives the note back to automatic")
            # cut the note in the middle and drag the 2nd piece up (fresh coords each time)
            nt3 = pg.evaluate("curves.notes[%d]" % ti); tc = (nt3[0] + nt3[1]) / 2; pg.keyboard.press("6")
            qc = px(nt3[4], tc); pg.mouse.click(qc['x'], qc['y']); pg.keyboard.press("1")
            tc = pg.evaluate("(edit.cuts[%d]||[0])[0]" % ti)
            chk(pg.evaluate("!!edit.cuts[%d]" % ti), "a note can be cut into pieces")
            pg.evaluate("document.getElementById('c_pitch').scrollIntoView({block:'center'})"); settle(); pg.wait_for_timeout(200)
            n4 = pg.evaluate("curves.notes[%d][4]" % ti); segt = (tc + pg.evaluate("curves.notes[%d][1]" % ti)) / 2
            q0 = px(n4, segt); pg.mouse.move(q0['x'], q0['y']); pg.mouse.down()
            chk(pg.evaluate("edit.drag && edit.drag.si!=null"), "pressing a piece grabs that piece, not the whole note")
            q1 = px(n4 + 200, segt); pg.mouse.move(q1['x'], q1['y'], steps=2); pg.mouse.up(); settle()
            chk(pg.evaluate("Object.keys(edit.regionOff).length") > 0, "dragging a cut piece moves just that piece")
            pg.screenshot(path='/tmp/mmshots/8_edit.png', full_page=True)
            off = pg.evaluate("""()=>{const out=[];const h=curves.hop;for(let i=0;i<curves.notes.length;i++){const n=curves.notes[i];const b=segBounds(i);
                for(let si=0;si<b.length-1;si++){const cc=edit.cuts[i]?segC(i,b[si],b[si+1]):noteC(i);const v=[];for(let k=Math.round((b[si]+.05)/h);k<Math.round((b[si+1]-.05)/h);k++)if(curves.tuned[k]>0)v.push(curves.tuned[k]);
                 if(v.length<5)continue;v.sort((x,y)=>x-y);out.push([i,si,Math.round(v[v.length>>1]-cc),b[si]])}}return out}""")
            bad = [x for x in off if abs(x[2]) > 30]
            print("   line vs block, worst:", sorted(off, key=lambda x: -abs(x[2]))[:5])
            chk(len(bad) == 0, "the white line sits on its block (%d of %d pieces off by more than 30 c)" % (len(bad), len(off)))
            pg.evaluate("editReset()"); settle()
            chk(pg.evaluate("Object.keys(edit.cuts).length") == 0 and pg.evaluate("Object.keys(edit.regionOff).length") == 0, "reset clears every edit")
        for _ in range(60):
            if not pg.evaluate("edit.busy") and pg.evaluate("heldPos===null && au().readyState>0"): break
            pg.wait_for_timeout(200)
        cur0 = pg.evaluate("au().currentTime"); pg.keyboard.press("Space"); pg.wait_for_timeout(600);
        chk(not pg.evaluate("au().paused"), "Space plays");
        nn = pg.evaluate("curves.notes.findIndex(n=>n[0]>au().currentTime+1)")
        pg.evaluate("(i)=>{edit.sel=i;sendEdit({cmd:'gain',index:i,db:-2})}", nn); pg.wait_for_timeout(200); settle()
        for _ in range(30):
            if pg.evaluate("heldPos===null"): break
            pg.wait_for_timeout(100)
        t_a = pg.evaluate("au().currentTime"); pg.wait_for_timeout(700)
        chk(not pg.evaluate("au().paused") and pg.evaluate("au().currentTime") > t_a + 0.4, "an edit while playing: playback goes on")
        pg.keyboard.press("Space"); pg.wait_for_timeout(200); chk(pg.evaluate("au().paused"), "Space stops")
        pg.set_input_files('#f_minus', R); pg.wait_for_timeout(1500)
        chk(pg.evaluate("minusOn && !!peaks.minus"), "minus added: waveform drawn")
        if pg.evaluate("au().paused"): pg.click('#pp')
        pg.wait_for_timeout(1500)
        chk(pg.evaluate("!au2().paused && Math.abs(au2().currentTime - au().currentTime) < 0.15"), "minus plays in step with the voice")
        pg.evaluate("document.getElementById('v_minus').value=30; vol()"); chk(abs(pg.evaluate("au2().volume") - 0.3) < 0.01, "minus fader sets its level")
        pg.click('#m_voice'); chk(pg.evaluate("au().volume") == 0, "voice mute"); pg.click('#m_voice')
        pg.click('#pp'); pg.wait_for_timeout(400); chk(pg.evaluate("au().paused && au2().paused"), "pause stops both"); pg.screenshot(path='/tmp/mmshots/4b_minus.png', full_page=True)
        pg.click('#l_ru'); chk('Скачать' in pg.inner_text('#dl'), "RU language switch")
        pg.screenshot(path='/tmp/mmshots/5_ru.png', full_page=True)
        pg.click('#l_uz')
        pg.click('#s_res .again'); pg.wait_for_timeout(500)
        chk(not pg.evaluate("document.getElementById('s_up').classList.contains('hide')") and pg.is_disabled('#go'), "'another pair' resets the form")
        # error path in the UI: a text file renamed .wav
        open(data + '/bad.wav', 'wb').write(b'not audio' * 500)
        pg.set_input_files('#f_vocal', data + '/bad.wav'); pg.set_input_files('#f_reference', R); pg.click('#go')
        pg.wait_for_selector('#s_err:not(.hide)', timeout=60000); chk(len(pg.inner_text('#e_txt')) > 5, "bad file shows an error: " + pg.inner_text('#e_txt')[:80])
        pg.screenshot(path='/tmp/mmshots/6_error.png')
        pg.set_viewport_size({'width': 390, 'height': 800}); pg.click('#s_err .again'); pg.wait_for_timeout(400); pg.screenshot(path='/tmp/mmshots/7_phone.png', full_page=True)
        chk(not errs, "no console/page errors %s" % errs[:3])
        b.close()
finally:
    p.terminate(); shutil.rmtree(data, ignore_errors=True)
ue=[e for e in errs if ("TypeError" in e or "ReferenceError" in e or " is not " in e)]
if ue: print("PAGE ERRORS:", ue[:6])
print("FAILED:", fails if fails else "none"); sys.exit(1 if fails else 0)
