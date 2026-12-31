@echo off
rem Decompile a 32-bit PE with Ghidra headless into re\exports\<name>.c (one file, grep by "//== <VA>").
rem Usage: tools\ghidra\decomp.cmd <path-to-pe> <name>
rem Extra entry points (functions the auto-analysis missed): tools\ghidra\<name>.entries, one hex VA per line.
rem The Ghidra project is kept in re\ghidra\<name>.rep (ignored by git); delete it to re-analyze from scratch.
setlocal
set GHIDRA=D:\Tools\ghidra\ghidra_12.2_PUBLIC
rem Ghidra rejects project paths containing "..": normalize to an absolute path.
for %%I in ("%~dp0..\..") do set ROOT=%%~fI
rem Script dir without the trailing backslash (a "\" before a closing quote escapes it).
set SCRIPTS=%~dp0
set SCRIPTS=%SCRIPTS:~0,-1%
set ENTRIES=%SCRIPTS%\%2.entries
if not exist "%ROOT%\re\ghidra" mkdir "%ROOT%\re\ghidra"
if not exist "%ROOT%\re\exports" mkdir "%ROOT%\re\exports"
if exist "%ROOT%\re\ghidra\%2.rep" (
  call "%GHIDRA%\support\analyzeHeadless.bat" "%ROOT%\re\ghidra" %2 -process -noanalysis -scriptPath "%SCRIPTS%" -postScript DecompAll.java "%ROOT%\re\exports\%2.c" "%ENTRIES%"
) else (
  call "%GHIDRA%\support\analyzeHeadless.bat" "%ROOT%\re\ghidra" %2 -import "%~1" -scriptPath "%SCRIPTS%" -postScript DecompAll.java "%ROOT%\re\exports\%2.c" "%ENTRIES%"
)
endlocal
