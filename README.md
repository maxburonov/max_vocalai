# Max Match

Online vocal correction toward a reference: two separated vocals in (yours + the original), your voice tuned onto the
original's notes out, with a Before / After player and a list of places to listen to. Local first (Windows + Mac), server later.

- `engine/` - our engine as a command-line job (`maxmatch_job`): pYIN tracker + note model + shifter, plain C++20.
  Third party (header only, in `engine/third_party/`): pocketfft (BSD-3), nlohmann/json (MIT).
- `server.py` + `index.html` - the local web service (Python standard library only) and its page (UZ / RU).
- `Run Max Match.bat` (Windows) / `Run Max Match.command` (Mac) - start it and open the browser.
- `test_e2e.py`, `test_ui.py`, `testdata/` - tests. GitHub Actions (`.github/workflows/max-match.yml`) builds the engine with MSVC and
  Apple clang, runs the end-to-end test on both, and packs `Max-Match-Windows` (with its own Python) and `Max-Match-Mac`.

Source of the engine: Max Studio (`maxdsp/vocal`). Owner's private project; no licence granted.
