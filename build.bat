@echo off
setlocal
cd /d "%~dp0"
if not exist build mkdir build
if not defined CC set "CC=gcc"
%CC% -std=c11 -Wall -Wextra -Werror -O2 -g0 -municode -Wl,--subsystem,windows src\win32.c src\zip.c src\cli.c src\vim_mode.c src\terminal.c src\term_text.c src\term_io.c src\paths.c src\search.c -lcomdlg32 -luser32 -lgdi32 -lshell32 -o build\zedit.exe
if errorlevel 1 exit /b 1
echo Built build\zedit.exe
