@echo off
echo Building AutoClicker GUI...
g++ -o autobutton.exe autobutton.cpp -luser32 -lcomctl32 -static-libgcc -static-libstdc++ -mwindows
if %ERRORLEVEL% EQU 0 (
    echo Build successful! autobutton.exe is ready.
    echo.
    echo Run ./autobutton.exe to start the application.
) else (
    echo Build failed! Check for compilation errors.
)
pause
