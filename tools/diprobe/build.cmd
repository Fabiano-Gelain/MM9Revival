@echo off
rem Builds tools\diprobe\diprobe.c as 32-bit into build\tools\diprobe.exe (VS 2022 BuildTools).
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat" >nul || exit /b 1
set ROOT=%~dp0..\..
if not exist "%ROOT%\build\tools" mkdir "%ROOT%\build\tools"
cl /nologo /W4 /O2 /Fo"%ROOT%\build\tools\\" /Fe"%ROOT%\build\tools\diprobe.exe" "%~dp0diprobe.c" user32.lib || exit /b 1
