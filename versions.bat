@echo off
rem Choisir une ou plusieurs versions de l'interface a ouvrir, ou les comparer (outils/versions.py).
cd /d "%~dp0"
set "PATH=C:\msys64\ucrt64\bin;%PATH%"
python outils\versions.py %*
if errorlevel 1 pause
