@echo off
rem Builds and runs tests\out\guard_test.exe (Guard.cpp alone): a throw is logged and swallowed, a fault logged.
setlocal
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set VSDIR=%%i
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
set T=%~dp0
if not exist "%T%out" mkdir "%T%out"
cd /d "%T%"
cl /nologo /std:c++20 /EHsc /O2 /MD /W3 /DWIN32_LEAN_AND_MEAN /DNOMINMAX /I"%T%..\lib" /Fo"%T%out\\" ^
  "%T%guard_test.cpp" "%T%..\Plugins\LootCompare\src\Guard.cpp" /Fe:"%T%out\guard_test.exe" || exit /b 1
"%T%out\guard_test.exe"
type "%T%out\guard_test.log"
