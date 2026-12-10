# Oner Studio — tashqaridan o'rganish (bizning servis uchun)

Manba: faqat **ochiq** materiallar — oner-studio.kz ochiq sahifasi (2026-12-10) va foydalanuvchining o'z kuzatuvi.
Olinmaydi (CLAUDE.md, 2026-12-10 19:16): ularning kodi, UI chizmalari, nomlari, matnlari; serverlarini tekshirish yo'q.
Bizniki o'z dvijogimizda (maxdsp/vocal), o'z ko'rinishimizda.

## 1. Ular ochiq sahifada nima deydi

Servislari (Oskemen, qozoq/rus tilida):
- **Vocal-Time** — telefonda vokal pitchini originalga moslaydi (before/after demo bor).
- **Vokal ajratish** — qo'shiqni vokal + minusga bo'ladi (bek-vokal bilan yoki b000siz).
- **Vocal-Online** — minus ustiga yozish; "Тон" (default 0) va tayming surish (oldin/keyin); ovoz musiqaga to'g'ri o'tiribdimi — tekshiruvi.
- **Vocal-Live** — mijoz vokalini originalga tortadi.
- BPM kalkulyator, studiya kundaligi (reliz kalendari), o'z AU/VST3 plaginlari (Mac/Win).
- Studiya xizmatlari: jonli yozuv, miks/master, **inson qo'li bilan** tuzatish (uy yozuvi yuborilsa 48 soatda qaytaradi).

Ish oqimi (sahifadan): qo'shiq yuklash (mp3/wav/m4a) → pitch/tayming sozlash + tekshirish → xohlasa o'z vokalini yozish → tarif tanlab yuklab olish. Fayllar 24 soatdan keyin o'chiriladi.

Narxlari (ochiq sahifa):
- Tayyor qo'shiq (tuzatilgan ovoz + musiqa birga): **4 000 ₸**
- Tuzatilmagan ovoz + minus (boshqa studiyaga yuborish uchun): **500 ₸**
- Xodim qo'li bilan tuzatish: **8 000 ₸**
- Studiyada yozuv: **20 000 ₸** dan (WhatsApp orqali)
- Hisob daqiqa bo'yicha; muvaffaqiyatsiz ishning daqiqasi qaytariladi.

> Ochiq sahifa "karandash" asbobini **yozmaydi** — u marketing sahifasida ko'rinmaydi.

## 2. Asosiy farq (foydalanuvchining kuzatuvi)

Ularda bitta narsa boshqacha: **ovozni yuklab, bir kusok (region) ustidan karandash yurgizib, qayta-qayta tuzatish.**
Ya'ni bu bir martalik avtomatik "hammasini bos" emas — **interaktiv grafik pitch-muharrir**:
foydalanuvchi joyni belgilaydi, ustiga pitch chizadi/surtadi, yoqmasa o'sha kusokni qayta ishlaydi.
Bu Melodyne/Auto-Tune Graph uslubidagi ishlash — qo'lda, bo'lak-bo'lak, takrorlanadigan.

**Xulosa (nega "bir joyda aylanib qoldik"):** biz bir martalik butun-fayl avtomatik tuzatishni mukammal qilishga urinyapmiz.
Ularning kuchi — mukammal avtomatika emas, balki **qo'l bilan, kusok ustida, qayta-qayta** ishlay olish. Chiqish yo'li shu: interaktiv muharrirni qurish.

## 3. Biz qaerdamiz (bor narsamiz)

Dvijogimizda bu muharrir uchun kerak bo'lgan asos allaqachon bor:
- Har nota alohida ajratilgan (MatchNote): markazi, originaldagi mos joyi, qarori (tuzatilgan/o'zicha/harmoniya/toza).
- curves.json: vokal/original/natija pitch chiziqlari + notalar + endi ovoz balandligi (level).
- Region qayta-render yo'li: `renderMatchRegion` (bir bo'lakni qayta chizish).
- Nota maqsadini qo'lda qo'yish: `setMatchNoteTarget` / `manualCents`.
- "Tegmaslik" — yaxshi aytilgan joy umuman tegilmaydi (yangi).

Ya'ni interaktiv muharrirni qurish uchun yangi dvijok shart emas — bor qismlarni ulash kerak.

## 4. Biz undan yaxshi qiladigan reja (o'z ko'rinishimizda)

1. **Qo'l muharriri (Melodyne-day, bizning ko'rinish):** pitch panelida notalar "tana" bo'lib turibdi; ularni:
   - sichqoncha bilan vertikal surish (balandlikni o'zgartirish),
   - cho'zish/qisqartirish, ikkiga bo'lish,
   - "o'zicha qoldir" / "originalga tort" tugmasi, undo.
   - **Karandash rejimi:** bir regionni belgilab, pitch chizig'ini qo'lda chizish (ularning asosiy farqi — bizda ham bo'lsin).
2. **Region qayta-ishlash:** faqat belgilangan bo'lak qayta render qilinadi (tez, serverga yengil) — "qayta-qayta" ishlash shu.
3. **Avtomatika + qo'l birga:** avval avtomatik tuzatadi (bizning ustunlik), keyin foydalanuvchi faqat yoqmagan joyni qo'lda tozalaydi. Oner'da avtomatika kuchsizroq; bizda avtomatika + qo'l.
4. **Natijani eshitib solishtirish:** har tuzatishdan keyin A/B (o'sha region bo'yicha).
5. **Narx:** ulardan arzon (reja); daqiqa bo'yicha, bepul preview.

## 5. Keyingi qadam (texnik)
- Tahlilni diskka saqlash (notalar + curves), muharrir ularni o'qiydi.
- Server endpoint: `POST /edit` {job, region, nota maqsadlari / chizilgan pitch} → `renderMatchRegion` → o'sha bo'lakning yangi audiosi + curves.
- Sahifada muharrir: notani surish, karandash, undo, region A/B.
- Hammasi bizning look, bizning dvijok; Oner'dan hech narsa olinmaydi.
