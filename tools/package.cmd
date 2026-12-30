@echo off
rem Packs the built plugin into x64\Release\LootCompare.zip (run build.cmd first). See package.ps1.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0package.ps1"
