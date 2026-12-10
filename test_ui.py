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
        pg = b.new_page(viewport={'width': 900, 'height': 900}); errs = []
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
        pg.evaluate("au().currentTime=0; drawPitch()"); pg.wait_for_timeout(200)
        pg.click('#e_on')
        for _ in range(120):
            if pg.evaluate("edit.on"): break
            pg.wait_for_timeout(1000)
        chk(pg.evaluate("edit.on") and pg.is_visible('#e_tools'), "editor opens (ready)")
        coord = pg.evaluate("""() => { if(!PM) return null;
            let i=curves.notes.findIndex(n=>n[2]=='tuned'&&n[0]>PM.t0+0.1&&n[1]<PM.t1-0.1);
            if(i<0) i=curves.notes.findIndex(n=>n[0]>PM.t0+0.1&&n[1]<PM.t1-0.1);
            if(i<0) return null; const n=curves.notes[i], r=document.getElementById('c_pitch').getBoundingClientRect();
            const X=t=>r.left+PM.left+(t-PM.t0)/(PM.t1-PM.t0)*(PM.w-PM.left), Y=c=>r.top+PM.h-6-(c-PM.yr[0])/(PM.yr[1]-PM.yr[0])*(PM.h-12);
            const tm=(n[0]+n[1])/2; return {i:i, x:X(tm), y:Y(n[4]), y2:Y(n[4]-200), target:n[4]}; }""")
        chk(bool(coord), "a note is in the pitch window to edit")
        if coord:
            before_blob = pg.evaluate("mem.after")
            pg.mouse.move(coord['x'], coord['y']); pg.mouse.down(); pg.mouse.move(coord['x'], coord['y2'], steps=6); pg.mouse.up()
            for _ in range(40):
                if not pg.evaluate("edit.busy") and pg.evaluate("curves.notes[%d][4]" % coord['i']) != coord['target']: break
                pg.wait_for_timeout(300)
            moved = pg.evaluate("curves.notes[%d][4]" % coord['i'])
            chk(abs(moved - coord['target']) > 100, "dragging a note changes its target (%d -> %d c)" % (coord['target'], moved))
            chk(pg.evaluate("mem.after") != before_blob, "the tuned audio is rebuilt after an edit")
            pg.click('#e_tools button >> nth=1')  # undo
            for _ in range(40):
                if not pg.evaluate("edit.busy"): break
                pg.wait_for_timeout(300)
            chk(abs(pg.evaluate("curves.notes[%d][4]" % coord['i']) - coord['target']) < 5, "undo restores the note")
            pg.mouse.move(coord['x'], coord['y']); pg.mouse.down(); pg.mouse.move(coord['x'], coord['y2'], steps=6); pg.mouse.up(); pg.wait_for_timeout(2500)
            pg.screenshot(path='/tmp/mmshots/8_edit.png', full_page=True)
        pg.click('#e_on'); pg.wait_for_timeout(300); chk(not pg.evaluate("edit.on") and not pg.is_visible('#e_tools'), "editor closes")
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
print("FAILED:", fails if fails else "none"); sys.exit(1 if fails else 0)
