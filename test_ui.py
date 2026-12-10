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
        chk('tuned.wav' in pg.evaluate("document.getElementById('au').src"), "plays the tuned file first")
        pg.click('#b_before'); pg.wait_for_timeout(800)
        chk('vocal.wav' in pg.evaluate("document.getElementById('au').src"), "Before switches to the original")
        pg.click('#b_after'); pg.wait_for_timeout(800)
        pg.click('#pp'); pg.wait_for_timeout(1500)
        t = pg.evaluate("document.getElementById('au').currentTime"); chk(t > 0.5, "playback advances (%.2f s)" % t)
        pg.click('#pp'); bb = pg.locator('#ruler').bounding_box(); pg.mouse.click(bb['x'] + bb['width'] / 2, bb['y'] + 8); pg.wait_for_timeout(500)
        chk(pg.evaluate("Object.keys(peaks).length") == 2, "both waveforms drawn")
        d = pg.evaluate("document.getElementById('au').duration"); t = pg.evaluate("document.getElementById('au').currentTime")
        chk(abs(t - d / 2) < 1.0, "seek to the middle (%.1f of %.1f)" % (t, d))
        if n: pg.click('#places div >> nth=0'); pg.wait_for_timeout(1200); chk(pg.evaluate("!document.getElementById('au').paused"), "clicking a place starts playback there")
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
