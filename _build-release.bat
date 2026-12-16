@echo off
rem Builds the viewer in Release and gathers all it needs to run into dist\ForeverWander: forever-wander.exe,
rem wowcli.exe, the compiled shaders, the MinGW runtime DLLs they were linked against, the creature
rem spawns (data\creatures.bin, when generated) and the licence notices, then zips it into
rem dist\ForeverWander-%VERSION%-windows-x64.zip, the archive attached to a GitHub release.
rem The folder runs as it is on any Windows machine with a Vulkan driver and WoW Forever installed
rem (the game is found automatically, or given with --wow); it holds no game files.
setlocal EnableDelayedExpansion

set "ROOT=%~dp0"
set "UCRT=C:\msys64\ucrt64\bin"
set "BUILD=%ROOT%build\release"
set "DIST=%ROOT%dist\ForeverWander"
set "VERSION=1.1"
set "ZIP=%ROOT%dist\ForeverWander-%VERSION%-windows-x64.zip"

if not exist "%UCRT%\g++.exe" (
    echo MSYS2 UCRT64 is not in %UCRT%: install it, or set UCRT in this script.
    goto :failed
)
rem The compiler finds its DLLs only with UCRT64 first on the PATH.
set "PATH=%UCRT%;%PATH%"
cd /d "%ROOT%"

echo === Configuring Release
cmake --preset release || goto :failed
echo === Building Release
cmake --build --preset release --target forever-wander wowcli || goto :failed

echo === Gathering %DIST%
if exist "%DIST%" rmdir /s /q "%DIST%" || goto :failed
mkdir "%DIST%\shaders" || goto :failed
copy /y "%BUILD%\forever-wander.exe" "%DIST%\" >nul || goto :failed
copy /y "%BUILD%\wowcli.exe" "%DIST%\" >nul || goto :failed
rem The viewer looks for its shaders in a "shaders" folder next to it.
copy /y "%BUILD%\shaders\*.spv" "%DIST%\shaders\" >nul || goto :failed
copy /y "%ROOT%README.md" "%DIST%\" >nul || goto :failed
copy /y "%ROOT%LICENSE" "%DIST%\LICENSE.txt" >nul || goto :failed
copy /y "%ROOT%packaging\THIRD-PARTY-NOTICES.txt" "%DIST%\" >nul || goto :failed
xcopy /q /i /y "%ROOT%packaging\licenses" "%DIST%\licenses" >nul || goto :failed
rem Creature spawns (tools\vmangos_creatures.py), when they have been generated.
if exist "%ROOT%data\creatures.bin" (
    mkdir "%DIST%\data" || goto :failed
    copy /y "%ROOT%data\creatures.bin" "%DIST%\data\" >nul || goto :failed
) else (
    echo   WARNING: data\creatures.bin is missing, the package will have no creatures.
)

echo === Runtime DLLs
call :dependencies "%DIST%\forever-wander.exe" || goto :failed
call :dependencies "%DIST%\wowcli.exe" || goto :failed
rem The DLLs need DLLs of their own: two more passes take those too.
for %%p in (1 2) do (
    for %%f in ("%DIST%\*.dll") do call :dependencies "%%~f" || goto :failed
)

echo === Archive
if exist "%ZIP%" del /q "%ZIP%" || goto :failed
rem tar.exe ships with Windows 10 and later; -a picks the format from the .zip extension.
"%SystemRoot%\System32\tar.exe" -a -c -f "%ZIP%" -C "%ROOT%dist" ForeverWander || goto :failed

echo.
echo Done: %DIST%
echo Run:  %DIST%\forever-wander.exe
echo Zip:  %ZIP%
pause
exit /b 0

rem Copies next to the programs every DLL that %1 imports and that comes from UCRT64. The others are
rem Windows' own. vulkan-1.dll is left out although UCRT64 has one: the loader is the graphics
rem driver's, installed with it into Windows.
:dependencies
for /f "tokens=3" %%d in ('objdump -p "%~1" ^| findstr /c:"DLL Name"') do (
    if /i not "%%d"=="vulkan-1.dll" if exist "%UCRT%\%%d" if not exist "%DIST%\%%d" (
        copy /y "%UCRT%\%%d" "%DIST%\" >nul || exit /b 1
        echo   %%d
    )
)
exit /b 0

:failed
echo.
echo Build failed.
pause
exit /b 1
