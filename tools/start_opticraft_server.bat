@echo off
rem OptiCraft test server (Minecraft 1.2.5) -- double-click to start. Needs Python 3 (python.org).
cd /d "%~dp0"
python opticraft_server.py --world mundo.json %*
if errorlevel 1 python3 opticraft_server.py --world mundo.json %*
pause
