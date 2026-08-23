@echo off
rem Build xhisper.exe (native x64) with the MSVC toolchain.
setlocal enabledelayedexpansion
cd /d "%~dp0"

set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
  for %%E in (Enterprise Professional Community BuildTools) do (
    if exist "C:\Program Files\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat" (
      set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\%%E\VC\Auxiliary\Build\vcvars64.bat"
    )
  )
)
if not exist "%VCVARS%" ( echo [build] vcvars64.bat not found & exit /b 1 )

call "%VCVARS%" >nul
if errorlevel 1 ( echo [build] vcvars failed & exit /b 1 )

echo [build] compiling resources...
rc /nologo /fo xhisper.res xhisper.rc
if errorlevel 1 ( echo [build] rc failed & exit /b 1 )

echo [build] compiling xhisper.exe...
cl /nologo /O2 /W3 /MT /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS ^
   main.c config.c system.c guids.c audio.c transcribe.c typing.c ui.c xhisper.res ^
   /Fe:xhisper.exe ^
   /link /SUBSYSTEM:WINDOWS ^
   user32.lib gdi32.lib shell32.lib ole32.lib oleaut32.lib propsys.lib ^
   winhttp.lib advapi32.lib uuid.lib
if errorlevel 1 ( echo [build] compile/link failed & exit /b 1 )

del /q *.obj xhisper.res 2>nul
echo [build] done: %cd%\xhisper.exe
