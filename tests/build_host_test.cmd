@echo off
rem Builds tests\out\host_test.exe (PobUpdater + WorkerHost without POEFixer).
setlocal
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set VSDIR=%%i
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
set T=%~dp0
if not exist "%T%out" mkdir "%T%out"
cd /d "%T%out"
cl /nologo /std:c++20 /EHsc /O2 /MD /W3 /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /I"%T%..\lib" ^
  "%T%host_test.cpp" "%T%..\Plugins\LootCompare\src\WorkerHost.cpp" "%T%..\Plugins\LootCompare\src\PobUpdater.cpp" ^
  /Tc"%T%..\lib\miniz\miniz.c" /Fe:host_test.exe winhttp.lib
