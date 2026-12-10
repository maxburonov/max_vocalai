Max Match (local)  -  ovozni original (reference) bo'yicha tozalash, brauzerda. Windows ham, Mac ham.

Ishga tushirish:
  Windows: "Run Max Match.bat" ustiga ikki marta bosing.
  Mac:     "Run Max Match.command" ustiga ikki marta bosing.
  Brauzer ochiladi: http://127.0.0.1:8765/
  Keyin: "Mening ovozim" va "Original vokal" ga ikkita ajratilgan vokal tashlang, "Boshlash".
  3.5 daqiqalik qo'shiq ~2 daqiqada tayyor. "Oldin / Keyin" bilan solishtiring, "Tinglab ko'rish kerak joylar" dan bosing.

Fayllar: WAV hamma joyda. mp3 / m4a / flac: Mac'da o'zi o'giriladi (afconvert); Windows'da ffmpeg.exe ni bin\ papkasiga qo'ying
(yoki WAV bering). Har fayl 10 daqiqagacha, 300 MB gacha. Ishlar data (yoki MM_DATA) papkasida, 24 soatdan keyin o'chadi.

Tayyor papkalar (Windows / Mac): GitHub > Actions > "Max Match (Windows + Mac)" > Max-Match-Windows / Max-Match-Mac.
Testlar: python test_e2e.py testdata/vocal_test.wav testdata/reference_test.wav (MM_WORKER=maxmatch_job yo'li)  va  test_ui.py.
