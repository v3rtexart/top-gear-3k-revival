@echo off
rem Top Gear 3K Revival - open source build (original Super Nintendo UI).
rem
rem   build.bat            tg3k-revival.exe here
rem   build.bat dist       dist\TopGear3KRevival\ and its zip
rem   build.bat clean      forget the compiled objects
rem
rem This open build plays the game with its original SNES display. The enhanced interface (shader
rem menus, redrawn scenery, save-state screens, themes) is a separate closed component and is not in
rem this repository; it ships only in the official release download. See README.md.
rem
rem GCC comes from PATH, W64DEVKIT, or a w64devkit folder in tools\ here or on this drive. You bring
rem your own Top Gear 3000 (USA) ROM; none is included.
setlocal enabledelayedexpansion
cd /d "%~dp0"
set "MODE=%~1"
if /i "%MODE%"=="clean" ( if exist build rmdir /s /q build & echo cleaned & exit /b 0 )
if defined W64DEVKIT set "PATH=%W64DEVKIT%\bin;%PATH%"
if exist "%~dp0tools\w64devkit\bin\gcc.exe" set "PATH=%~dp0tools\w64devkit\bin;%PATH%"
if exist "%~d0\tools\w64devkit\bin\gcc.exe" set "PATH=%~d0\tools\w64devkit\bin;%PATH%"
where gcc >nul 2>nul || ( echo GCC not found. Unzip w64devkit into tools\w64devkit or put its bin folder on PATH. & exit /b 1 )
if not exist build mkdir build

echo [1/3] resources...
windres -I res res/app.rc -O coff -o build/app_res.o || goto :fail
echo [2/3] readable C (port\src)...
if exist build\objs.txt del build\objs.txt
for %%f in (port\src\bank_*.c) do (
  gcc -O1 -w -fno-strict-aliasing -c %%f -o build\%%~nf.o || goto :fail
  echo build/%%~nf.o>> build\objs.txt
)
echo [3/3] engine and front end...
rem the Recomp Achievements library
if not exist build\ach mkdir build\ach
if exist build\achobjs.txt del build\achobjs.txt
set "RA=third_party/rl_achievements"
for %%f in (third_party\rl_achievements\src\*.c third_party\rl_achievements\third_party\rcheevos\src\runtime\*.c third_party\rl_achievements\third_party\rcheevos\src\util\*.c) do (
  if not exist build\ach\%%~nf.o gcc -O2 -w -DRC_DISABLE_LUA -I %RA%/include -I %RA%/third_party/rcheevos/include -I %RA%/third_party/rcheevos/src -I %RA%/third_party/cjson -c %%f -o build\ach\%%~nf.o || goto :fail
  echo build/ach/%%~nf.o>> build\achobjs.txt
)
if not exist build\cJSON.o gcc -O2 -w -c third_party/cJSON.c -o build/cJSON.o || goto :fail
gcc -O2 -w -fno-strict-aliasing -mwindows -static -DTG_PUBLIC -s -I third_party -o build\tg3k-revival.exe ^
  frontend/win32_main.c frontend/zip_rom.c frontend/features.c frontend/achieve.c frontend/cheats.c frontend/cartune.c frontend/progress.c frontend/uisfx.c frontend/shortcut.c frontend/game_ui_stub.c ^
  emu/cpu.c emu/bus.c emu/apu.c emu/dsp4.c emu/ppu.c emu/sdsp.c emu/hooks.c emu/fiber.c emu/savestate.c emu/playtest.c ^
  port/tg3k_port.c port/gen/gen_rt.c port/gen/gen_none.c port/src/rd_rt.c port/src/rd_register.c ^
  build/app_res.o @build/objs.txt @build/achobjs.txt build/cJSON.o -lopengl32 -lgdi32 -lwinmm -lcomdlg32 -lshell32 -lole32 -luuid -lm || goto :fail
if /i "%MODE%"=="dist" call :package || goto :fail
echo done: build\tg3k-revival.exe
exit /b 0

:package
set "D=dist\TopGear3KRevival"
if exist dist rmdir /s /q dist
mkdir "%D%\rom" "%D%\licenses"
copy /y build\tg3k-revival.exe "%D%\" >nul
copy /y res\rom-folder.txt "%D%\rom\PUT YOUR ROM HERE.txt" >nul
copy /y LICENSE "%D%\LICENSE.txt" >nul
copy /y THIRD_PARTY.md "%D%\licenses\THIRD_PARTY.txt" >nul
copy /y third_party\rl_achievements\LICENSE "%D%\licenses\rl-achievements-LICENSE.txt" >nul
copy /y third_party\rl_achievements\third_party\rcheevos\LICENSE "%D%\licenses\rcheevos-LICENSE.txt" >nul
copy /y third_party\rl_achievements\third_party\cjson\LICENSE "%D%\licenses\cJSON-LICENSE.txt" >nul
"%SystemRoot%\System32\tar.exe" -a -c -f dist\TopGear3KRevival-win64.zip -C dist TopGear3KRevival || exit /b 1
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
