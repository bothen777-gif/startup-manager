@echo off
rem Build StartupManager.exe with MSVC.
rem Run from "x64 Native Tools Command Prompt for VS".
setlocal
cd /d "%~dp0"
where cl >nul 2>nul || (
    echo cl.exe not found. Open "x64 Native Tools Command Prompt for VS" and run build.bat again.
    exit /b 1
)
if not exist build mkdir build
rc /nologo /fo build\app.res src\app.rc || exit /b 1
cl /nologo /O1 /MT /utf-8 /W3 /DNDEBUG /Fobuild\ src\main.c build\app.res /Fe:StartupManager.exe /link /SUBSYSTEM:WINDOWS /OPT:REF /OPT:ICF || exit /b 1
echo.
echo Done: %~dp0StartupManager.exe
