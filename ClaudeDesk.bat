@echo off
rem ---------------------------------------------------------------------------
rem  Double-cliquer pour ouvrir ClaudeDesk (les mises a jour sont proposees).
rem  Tout le travail est fait par outils\lanceur.sh.
rem ---------------------------------------------------------------------------
setlocal
cd /d "%~dp0"
if not exist "C:\msys64\usr\bin\bash.exe" (
    echo [ERREUR] MSYS2 introuvable dans C:\msys64. L installer depuis https://www.msys2.org
    echo puis, dans MSYS2 UCRT64 :
    echo   pacman -S mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,sdl3,nlohmann-json,freetype}
    pause
    exit /b 1
)
rem Un seul bloc, lu en entier : la mise a jour peut remplacer ce fichier en cours de route.
(
    "C:\msys64\usr\bin\bash.exe" outils/lanceur.sh
    exit /b
)
