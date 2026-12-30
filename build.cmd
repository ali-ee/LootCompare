@echo off
rem Builds Loot Compare (Release x64) and assembles the deploy folder x64\Release\Plugins\LootCompare:
rem   LootCompare.dll, worker\ (luajit.exe, lua51.dll, worker.lua, lib\, test\), THIRD_PARTY_NOTICES.md, LICENSE.txt.
rem Path of Building itself is not bundled: the plugin's "Update PoB" button installs it into pob\.
rem LuaJIT must be built first: tools\build_luajit.cmd (once).
setlocal
set ROOT=%~dp0
set OUT=%ROOT%x64\Release\Plugins\LootCompare
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.Component.MSBuild -find MSBuild\**\Bin\MSBuild.exe`) do set MSBUILD=%%i
if not defined MSBUILD (echo MSBuild not found & exit /b 1)
if not exist "%ROOT%third_party\LuaJIT\src\luajit.exe" (echo LuaJIT is not built: run tools\build_luajit.cmd & exit /b 1)

"%MSBUILD%" "%ROOT%Plugins\LootCompare\LootCompare.vcxproj" /p:Configuration=Release /p:Platform=x64 /p:SolutionDir=%ROOT% /m /v:m /nologo
if errorlevel 1 exit /b 1

if not exist "%OUT%\worker\lib" mkdir "%OUT%\worker\lib"
if not exist "%OUT%\worker\test" mkdir "%OUT%\worker\test"
copy /y "%ROOT%third_party\LuaJIT\src\luajit.exe" "%OUT%\worker\" >nul
copy /y "%ROOT%third_party\LuaJIT\src\lua51.dll" "%OUT%\worker\" >nul
copy /y "%ROOT%Plugins\LootCompare\worker\worker.lua" "%OUT%\worker\" >nul
copy /y "%ROOT%Plugins\LootCompare\worker\lib\*.lua" "%OUT%\worker\lib\" >nul
copy /y "%ROOT%Plugins\LootCompare\worker\test\*.xml" "%OUT%\worker\test\" >nul
copy /y "%ROOT%THIRD_PARTY_NOTICES.md" "%OUT%\" >nul
copy /y "%ROOT%LICENSE" "%OUT%\LICENSE.txt" >nul
echo Built: %OUT%
