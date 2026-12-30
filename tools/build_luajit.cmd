@echo off
rem Builds LuaJIT (third_party\LuaJIT, official source: https://github.com/LuaJIT/LuaJIT, branch v2.1) with MSVC:
rem luajit.exe + lua51.dll in third_party\LuaJIT\src. Clone it first if the folder is missing:
rem   git clone --branch v2.1 https://github.com/LuaJIT/LuaJIT third_party\LuaJIT
setlocal
rem msvcbuild.bat runs tools from the current folder; some shells forbid that.
set NoDefaultCurrentDirectoryInExePath=
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath`) do set VSDIR=%%i
if not defined VSDIR (echo Visual Studio not found & exit /b 1)
call "%VSDIR%\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d %~dp0..\third_party\LuaJIT\src
rem msvcbuild always links with /DEBUG: embed only the .pdb file name, not the folder it was built in.
set "LINK=/PDBALTPATH:%%_PDB%%"
call .\msvcbuild.bat
