@echo off
rem Max Match (local), Windows. Double-click. Opens http://127.0.0.1:8790/ in the browser (8765 is Max Release's).
rem In the downloaded folder it uses its own python\ and bin\maxmatch_job.exe. In the source tree it uses Python from the system.
setlocal
cd /d "%~dp0"
if not defined MM_PORT set MM_PORT=8790
set PY=
if exist "python\python.exe" set PY=python\python.exe
if not defined PY where python >nul 2>nul && set PY=python
if not defined PY where py >nul 2>nul && set PY=py -3
if not defined PY (
  echo Python topilmadi. Max-Match-Windows papkasini to'liq oching yoki Python o'rnating.
  pause & exit /b 1
)
if not exist "bin\maxmatch_job.exe" if not exist "engine\build-win\Release\maxmatch_job.exe" (
  echo maxmatch_job.exe topilmadi. GitHub Actions'dagi Max-Match-Windows papkasidan ishga tushiring.
  pause & exit /b 1
)
rem RMVPE: with rmvpe.onnx in this folder the voices are heard by RMVPE; its package (rmvpe-onnx, MIT) is installed once
if exist "rmvpe.onnx" (
  %PY% -c "import rmvpe_onnx" >nul 2>nul || (echo == RMVPE paketi o'rnatilyapti, bir marta == & %PY% -m pip install --user --quiet rmvpe-onnx)
)
start "" /min cmd /c "timeout /t 2 >nul & start http://127.0.0.1:%MM_PORT%/"
echo == Max Match: http://127.0.0.1:%MM_PORT%/   (to'xtatish: shu oynani yoping) ==
%PY% server.py
pause
