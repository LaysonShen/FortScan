@echo off
setlocal

rem FortScan 1.0.1 - build from a VS2017 Native Tools Command Prompt.
rem The release archive contains no prebuilt executable.

where cl >nul 2>nul
if errorlevel 1 (
  echo [error] cl.exe was not found.
  echo Open "x64 Native Tools Command Prompt for VS 2017" or
  echo "x86 Native Tools Command Prompt for VS 2017" and run this script.
  exit /b 1
)

if not exist build mkdir build

cl /nologo /EHsc /MT /O2 /W4 ^
   /DUNICODE /D_UNICODE /D_CRT_SECURE_NO_WARNINGS ^
   /D_WIN32_WINNT=0x0601 /DWINVER=0x0601 ^
   /Fe:build\forscan.exe /Fo:build\ src\forscan.cpp ^
   /link /ENTRY:wmainCRTStartup

if errorlevel 1 exit /b 1

echo.
echo Built build\forscan.exe
echo Run: build\forscan.exe --input ^<project^> --entry main.f90 --output ^<report^>
endlocal
