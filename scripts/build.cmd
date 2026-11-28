@echo off
rem lucky-page Windows build entry. Launches build.ps1 with -ExecutionPolicy Bypass
rem (process-scope only; does not change the system execution policy).
rem Usage is identical to build.sh:  scripts\build s3 build^|flash^|appflash^|merge-bin^|monitor^|reconfigure^|clean [-p COMx]
rem This file is intentionally ASCII-only: cmd.exe reads batch files in the OEM code page.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
exit /b %ERRORLEVEL%
