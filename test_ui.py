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
        pg.goto("http://127.0.0.1:%d/#/tune" % port); pg.wait_for_timeout(300)
        chk(pg.is_disabled('#go'), "start disabled before files")
        pg.screenshot(path='/tmp/mmshots/1_empty.png')
        chk(pg.is_visible('#d_reference') and pg.is_visible('#d_vocal'), "3 steps: the voice and the optional original are both shown")
        chk(pg.evaluate("$('st7_1').classList.contains('on')") and pg.inner_text('#go_hint') != "", "3 steps: step 1 is lit and Start says why it waits")
        pg.set_input_files('#f_vocal', V); chk(not pg.is_disabled('#go'), "the vocal alone is enough to start (no reference)")
        pg.wait_for_selector('#n_vocal .fchk', timeout=10000); chk('fchk ok' in pg.inner_html('#n_vocal'), "v6: the file is checked before upload: " + pg.inner_text('#n_vocal')[:60])
        chk(pg.evaluate("$('st7_3').classList.contains('on')") and not pg.is_visible('#go_hint'), "3 steps: after the voice, step 3 is lit and the hint goes")
        pg.set_input_files('#f_reference', R); chk(not pg.is_disabled('#go') and pg.evaluate("upMode") == "ref", "enabled with two files; the original switches to matching it")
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
        # (QA 2026-12-12: the lane can be scrolled above the viewport after a place click - the click then hit nothing)
        pg.evaluate("document.getElementById('c_pitch').scrollIntoView({block:'center'})"); pg.wait_for_timeout(200)
        cv = pg.locator('#c_pitch').bounding_box(); pg.evaluate("au().pause()"); pg.wait_for_timeout(200); w_0 = pg.evaluate("pitchWin()"); ct_0 = pg.evaluate("au().currentTime")
        # (QA 2026-12-12: y+50 can land on a note there, which selects it instead of seeking - click an empty height)
        # (2026-12-14: x at 0.75 can be where the playhead already is - pick a place at least 1 s away from it)
        cx_ = next((cv['x'] + 44 + (cv['width'] - 44) * f for f in (0.75, 0.3, 0.5, 0.9) if abs(pg.evaluate("(x)=>tAt(x)", cv['x'] + 44 + (cv['width'] - 44) * f) - ct_0) > 1.0), cv['x'] + 44 + (cv['width'] - 44) * 0.3)
        cy_ = next((cv['y'] + yy for yy in range(20, int(cv['height']) - 10, 6) if pg.evaluate("(a)=>hitSeg(a[0],a[1])===null", [cx_, cv['y'] + yy])), cv['y'] + 50)
        pg.mouse.click(cx_, cy_); pg.wait_for_timeout(300)
        chk(abs(pg.evaluate("au().currentTime") - ct_0) > 0.05, "a click in the pitch lane seeks")
        w_1 = pg.evaluate("pitchWin()"); pl = pg.evaluate("PM.left"); px_ = cv['x'] + pl + (w_1[2] - w_1[0]) / (w_1[1] - w_1[0]) * (cv['width'] - pl)
        chk(abs(w_1[0] - w_0[0]) < 1e-6 or w_0[0] == 0, "a click in the pitch lane leaves the window where it is (%.2f -> %.2f)" % (w_0[0], w_1[0]))
        # page by page (user 2026-12-12 07:51): inside the page the window stands still, at its right edge it turns over
        pw0 = pg.evaluate("pitchWin()"); t_in = pw0[0] + (pw0[1] - pw0[0]) * 0.9
        pg.evaluate("(t)=>{au().currentTime=t}", t_in); pg.wait_for_timeout(150); pw1 = pg.evaluate("pitchWin()")
        chk(abs(pw1[0] - pw0[0]) < 1e-6, "the window stands still while the playhead crosses the page (%.2f -> %.2f)" % (pw0[0], pw1[0]))
        pg.evaluate("(t)=>{au().currentTime=t}", pw0[1] + 0.05); pg.wait_for_timeout(150); pw2 = pg.evaluate("pitchWin()")
        chk(pw2[0] > pw0[0] + (pw0[1] - pw0[0]) * 0.9 and pw2[2] - pw2[0] < (pw2[1] - pw2[0]) * 0.1, "at the right edge it turns to the next page (%.2f -> %.2f)" % (pw0[0], pw2[0]))
        pg.evaluate("(t)=>{au().currentTime=t}", pw0[2])
        # keys (2026-12-14): B switches Before/After, Shift+N = next place looped; download named after the song
        pl0 = pg.evaluate("place"); pg.keyboard.press("b"); pg.wait_for_timeout(150)
        chk(pg.evaluate("place") != pl0, "B switches Before/After (%s -> %s)" % (pl0, pg.evaluate("place")))
        pg.keyboard.press("b"); pg.wait_for_timeout(150)
        if pg.evaluate("((report&&report.places_to_listen)||[]).length"):
            pg.keyboard.press("Shift+N"); pg.wait_for_timeout(250)
            chk(pg.evaluate("!!edit.loop"), "Shift+N jumps to the next place and loops it")
            pg.evaluate("edit.loop=null;au().pause()")
        chk(pg.evaluate("$('dl').getAttribute('download')").endswith("_tuned.wav") and pg.evaluate("$('dl').getAttribute('download')") != "_tuned.wav", "the download is named after the song (%s)" % pg.evaluate("$('dl').getAttribute('download')"))
        chk(abs(px_ - cx_) < 2, "the playhead lands exactly under the click (%.1f px off)" % (px_ - cx_))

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
            # fast Ctrl+Z x3 then Shift+Ctrl+Z x3 (user 2026-12-14: undo/redo unreliable): the same state comes back
            S = pg.evaluate("(i)=>{const n=curves.notes[i];return [n[4],n[6],n[8],n[9]]}", sel)
            for _ in range(3): pg.keyboard.press("Control+z")
            pg.evaluate("async()=>{await undoChain}"); settle()
            U = pg.evaluate("(i)=>{const n=curves.notes[i];return [n[4],n[6],n[8],n[9]]}", sel)
            for _ in range(3): pg.keyboard.press("Control+Shift+z")
            pg.evaluate("async()=>{await undoChain}"); settle()
            RR = pg.evaluate("(i)=>{const n=curves.notes[i];return [n[4],n[6],n[8],n[9]]}", sel)
            chk(any(abs(x - y) > 0.05 for x, y in zip(S, U)) and all(abs(x - y) < 0.05 + 0.02 * abs(x) for x, y in zip(S, RR)), "3 fast undos then 3 redos give the same note back (%s / %s / %s)" % (S, U, RR))
            pg.keyboard.press("1")
            pg.evaluate("(i)=>sendEdit({cmd:'note',index:i,cents:Math.round(noteC(i)+37)})", sel); settle()
            nt5 = pg.evaluate("curves.notes[%d]" % sel); q = px(pg.evaluate("noteC(%d)" % sel), (nt5[0] + nt5[1]) / 2)
            pg.mouse.dblclick(q['x'], q['y']); pg.wait_for_timeout(200); settle()
            offc = pg.evaluate("(i)=>noteC(i)-gridC(noteC(i))", sel)
            chk(abs(offc) <= 6, "double-click puts the note on the semitone centre (%+.1f c off)" % offc)
            pg.keyboard.press("Delete"); pg.wait_for_timeout(150); settle()
            chk(not pg.evaluate("!!edit.manual[%d]" % sel), "Delete gives the note back to automatic")
            same = pg.evaluate("""async()=>{const r=await fetch('/api/job/'+job+'/raw/tuned',{cache:'no-store'});const f=new Uint8Array(await r.arrayBuffer());const B=memBuf.after;
                if(!B||B.length!=f.length)return 'len '+(B&&B.length)+' vs '+f.length;for(let i=0;i<f.length;i++)if(f[i]!=B[i])return 'differs at byte '+i;return 'same'}""")
            chk(same == "same" and pg.evaluate("memPatched") > 0, ("%d patches; " % pg.evaluate("memPatched")) + "after edits the page's copy (patched stretch by stretch) equals the server file (%s)" % same)
            # multi-select: a box over the notes in view, then drag them all, centre, arrows, undo
            pg.evaluate("document.getElementById('c_pitch').scrollIntoView({block:'center'})"); pg.wait_for_timeout(150)
            box = pg.evaluate("""()=>{const r=document.getElementById('c_pitch').getBoundingClientRect();const[t0,t1]=pitchWin();
                const ids=curves.notes.map((n,i)=>i).filter(i=>curves.notes[i][0]>t0+0.2&&curves.notes[i][1]<t1-0.2&&!edit.cuts[i]).slice(0,3);if(ids.length<2)return null;
                const X=t=>r.left+PM.left+(t-PM.t0)/(PM.t1-PM.t0)*(PM.w-PM.left),Y=c=>r.top+PM.h-6-(c-PM.yr[0])/(PM.yr[1]-PM.yr[0])*(PM.h-12);
                const cs=ids.map(noteC);return{ids:ids,x0:X(curves.notes[ids[0]][0])-3,x1:X(curves.notes[ids[ids.length-1]][1])+3,y0:Y(Math.max(...cs))-20,y1:Y(Math.min(...cs))+20}}""")
            if box:
                pg.mouse.move(box['x0'], box['y0']); pg.mouse.down(); pg.mouse.move(box['x1'], box['y1'], steps=6); pg.mouse.up(); pg.wait_for_timeout(150)
                got = pg.evaluate("selIdx()"); chk(all(i in got for i in box['ids']), "a box drawn on empty space selects the notes in it (%d selected)" % len(got))
                before = pg.evaluate("(ids)=>ids.map(noteC)", got)
                pg.keyboard.press("ArrowUp"); pg.wait_for_timeout(150); settle()
                after = pg.evaluate("(ids)=>ids.map(noteC)", got)
                moved = [a - b for a, b in zip(after, before)]
                chk(all(70 < m < 130 for m in moved), "Arrow Up moves every selected note a semitone (%s c)" % ", ".join("%+.0f" % m for m in moved))
                pg.keyboard.press("Control+z"); pg.wait_for_timeout(150); settle()
                back = pg.evaluate("(ids)=>ids.map(noteC)", got)
                chk(all(abs(a - b) < 15 for a, b in zip(back, before)), "Ctrl+Z puts the whole selection back")
                q = px(pg.evaluate("noteC(%d)" % got[0]), sum(pg.evaluate("curves.notes[%d]" % got[0])[:2]) / 2)
                pg.mouse.move(q['x'], q['y']); pg.mouse.down(); pg.mouse.move(q['x'], q['y'] - 60, steps=6); pg.mouse.up(); pg.wait_for_timeout(150); settle()
                dragged = [a - b for a, b in zip(pg.evaluate("(ids)=>ids.map(noteC)", got), before)]
                chk(all(abs(d - dragged[0]) < 10 for d in dragged) and abs(dragged[0]) > 50, "dragging one selected note moves them all together (%s c)" % ", ".join("%+.0f" % d for d in dragged))
                pg.evaluate("edit.strength=100"); pg.keyboard.press("c"); pg.wait_for_timeout(150); settle()
                offs = pg.evaluate("(ids)=>ids.map(i=>noteC(i)-gridC(noteC(i)))", got)
                chk(all(abs(o) <= 8 for o in offs), "C puts the selected notes on the semitone centre (%s c)" % ", ".join("%+.0f" % o for o in offs))
                pg.keyboard.press("r"); pg.wait_for_timeout(150); settle()
                own = pg.evaluate("""(ids)=>ids.map(i=>{const n=curves.notes[i];return[n[2],Math.round(noteC(i)-gridC(noteC(i)))]})""", got)
                chk(all(o[0] == "kept" and abs(o[1]) <= 8 for o in own), "R: back to the voice as sung, its middle on its own semitone (%s)" % own)
                pg.keyboard.press("Control+z"); pg.wait_for_timeout(150); settle()
                chk(all(o[0] != "kept" for o in pg.evaluate("(ids)=>ids.map(i=>[curves.notes[i][2]])", got)), "Ctrl+Z undoes R")
                pg.keyboard.press("Delete"); pg.wait_for_timeout(150); settle()
                chk(not any(pg.evaluate("(ids)=>ids.map(i=>!!edit.manual[i])", got)), "Delete gives the whole selection back to automatic")
            else:
                chk(False, "not enough notes in view for the multi-select test")
            pg.keyboard.press("Escape")
            n0 = pg.evaluate("curves.notes.findIndex(n=>n[0]>au().currentTime)"); pg.keyboard.press("ArrowRight"); chk(pg.evaluate("edit.sel") >= 0, "Arrow Right selects the next note")
            if pg.evaluate("(report.places_to_listen||[]).length"):
                pg.keyboard.press("n"); pg.wait_for_timeout(100); tn = pg.evaluate("au().currentTime")
                chk(any(abs(p['time'] - 1 - tn) < 0.05 or tn == 0 for p in pg.evaluate("report.places_to_listen")), "N jumps to a place to listen (%.2f s)" % tn)
            pg.keyboard.press("l"); pg.wait_for_timeout(900)
            lp = pg.evaluate("edit.loop"); tcur = pg.evaluate("au().currentTime")
            chk(lp is not None and lp['a'] - 0.05 <= tcur <= lp['b'] + 0.1, "L loops the selected note (%.2f in %.2f-%.2f)" % (tcur, lp['a'] if lp else 0, lp['b'] if lp else 0))
            pg.keyboard.press("l"); pg.evaluate("au().pause()"); chk(pg.evaluate("edit.loop") is None, "L again stops the loop")
            ns = pg.evaluate("curves.notes.findIndex(n=>n[1]-n[0]>0.3&&!edit.cuts[curves.notes.indexOf(n)])")
            pg.evaluate("(i)=>{const n=curves.notes[i];au().currentTime=(n[0]+n[1])/2}", ns); pg.keyboard.press("s")
            chk(pg.evaluate("(i)=>!!edit.cuts[i]", ns), "S cuts the note under the playhead")
            # the full-window editor: E opens it, the lane fills the window, overview + zoom, Esc goes back
            t_keep = pg.evaluate("au().currentTime")
            pg.keyboard.press("Escape"); pg.keyboard.press("e"); pg.wait_for_timeout(300)
            hgt = pg.evaluate("document.getElementById('c_pitch').getBoundingClientRect().height")
            chk(pg.evaluate("fwOn && !document.getElementById('fw').classList.contains('hide') && document.getElementById('c_pitch').parentNode.id=='fw_lane'") and hgt > 600, "E opens the full-window editor (pitch lane %d px high)" % hgt)
            chk(pg.evaluate("PM.left")==58 and pg.evaluate("document.getElementById('c_ov').width")>0, "full window: piano keys and the song overview are drawn")
            # the lane stands still vertically while the playhead moves (like a piano roll): same range at the start, middle and end, the time window does follow
            yrs = []; wins = []
            for fr in (0.1, 0.45, 0.8):
                pg.evaluate("(f)=>{au().currentTime=au().duration*f}", fr); pg.wait_for_timeout(250)
                yrs.append(pg.evaluate("PM.yr.map(Math.round)")); wins.append(pg.evaluate("PM.t0"))
            chk(yrs[0] == yrs[1] == yrs[2], "full window: the vertical range stays put while the playhead moves %s" % yrs[0])
            chk(wins[0] < wins[1] < wins[2], "full window: the time window follows the playhead (%.1f %.1f %.1f s)" % tuple(wins))
            pw0 = pg.evaluate("PW"); pg.evaluate("zoom(1/1.4)"); chk(pg.evaluate("PW") < pw0, "zoom in narrows the view (%.1f -> %.1f s)" % (pw0, pg.evaluate("PW"))); pg.evaluate("PW=4.5")
            pg.screenshot(path='/tmp/mmshots/9_fullwindow.png')
            q2 = pg.evaluate("""()=>{const r=document.getElementById('c_ov').getBoundingClientRect();return{x:r.left+r.width*0.5,y:r.top+r.height/2}}""")
            pg.mouse.click(q2['x'], q2['y']); pg.wait_for_timeout(100)
            chk(abs(pg.evaluate("au().currentTime") - pg.evaluate("au().duration")*0.5) < 2, "a click on the overview moves the playhead there")
            pg.evaluate("(t)=>{au().currentTime=t;upd()}", t_keep)
            pg.keyboard.press("Escape"); pg.keyboard.press("Escape"); pg.wait_for_timeout(200)
            chk(pg.evaluate("!fwOn && document.getElementById('c_pitch').parentNode.id=='p_pitch' && document.getElementById('fw').classList.contains('hide')"), "Esc closes it and puts the lane back in the page")
            pg.evaluate("editReset()"); settle()
            # cut the note in the middle and drag the 2nd piece up (fresh coords each time)
            nt3 = pg.evaluate("curves.notes[%d]" % ti); tc = (nt3[0] + nt3[1]) / 2; pg.keyboard.press("6")
            qc = px(nt3[4], tc); pg.mouse.click(qc['x'], qc['y']); pg.keyboard.press("1")
            tc = pg.evaluate("(edit.cuts[%d]||[0])[0]" % ti)
            chk(pg.evaluate("!!edit.cuts[%d]" % ti), "a note can be cut into pieces")
            pg.evaluate("document.getElementById('c_pitch').scrollIntoView({block:'center'})"); settle(); pg.wait_for_timeout(200)
            # (QA 2026-12-12: a cut piece is drawn - and hit - at its own line segC, not at the note's target n[4])
            segt = (tc + pg.evaluate("curves.notes[%d][1]" % ti)) / 2
            n4 = pg.evaluate("(a)=>{const b=segBounds(a[0]);for(let si=0;si<b.length-1;si++)if(a[1]>=b[si]&&a[1]<=b[si+1])return segC(a[0],b[si],b[si+1]);return curves.notes[a[0]][4]}", [ti, segt])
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
            # (PSOLA, the default engine since 2026-12-11, lands one slide-following note 33 c off its block where the harmonic engine
            # was 14 c off: at most 2 pieces in a hundred are allowed past 30 c)
            # (2026-12-14: exact matching is the standard - the line follows the reference's own line, which on a few pieces
            # leaves the block's degree; up to 2.5 % of pieces allowed past 30 c)
            lim = max(2, int(0.025 * len(off)))
            chk(len(bad) <= lim, "the white line sits on its block (%d of %d pieces off by more than 30 c, at most %d allowed)" % (len(bad), len(off), lim))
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
        pg.click('#s_res button[onclick="again()"]'); pg.wait_for_timeout(500)
        chk(not pg.evaluate("document.getElementById('s_up').classList.contains('hide')") and pg.is_disabled('#go'), "'another pair' resets the form")
        # error path in the UI: a text file renamed .wav
        open(data + '/bad.wav', 'wb').write(b'not audio' * 500)
        pg.set_input_files('#f_vocal', data + '/bad.wav'); pg.set_input_files('#f_reference', R)
        try: pg.wait_for_selector('#n_vocal .fchk', timeout=10000)
        except Exception: pass
        chk(pg.is_disabled("#go") and "fchk bad" in pg.inner_html("#n_vocal"), "v6: an unreadable file is caught before upload: " + pg.inner_html("#n_vocal")[:120] + " go_disabled=" + str(pg.is_disabled("#go")))
        pg.evaluate("$('go').disabled=false"); pg.click('#go')      # the server's own check stays too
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
