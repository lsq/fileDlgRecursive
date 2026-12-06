@echo off
rem 在 "x64 Native Tools Command Prompt for VS 2022" 中运行（x86 同理）
rem   build.bat         Release 构建 DLL + demo + 测试
rem   build.bat asan    带 AddressSanitizer 的调试构建
setlocal
if not exist out mkdir out

set CRT=/MT
set OPT=/O2
set DLLOPT=/O1 /Gy /Gw
if /i "%1"=="asan" (
    set CRT=/MD
    set OPT=/Od /Zi /fsanitize=address
    set DLLOPT=/Od /Zi /fsanitize=address
    echo [ASan build]
)

rem ---- 静态检查：DLL 源码里不得出现 STL / 异常关键字 ----
findstr /n /r /c:"std::" /c:"\<try\>" /c:"\<throw\>" /c:"\<catch\>" src\FileDlgRecursive.cpp src\fdr_containers.h
if not errorlevel 1 (
    echo Lint failed: STL or exception keyword found in DLL sources.
    goto fail
)

set BASE=/nologo /std:c++17 /utf-8 /W4 %CRT% /DUNICODE /D_UNICODE /DWIN32_LEAN_AND_MEAN /DNOMINMAX /Iinclude

rem ---- DLL：无异常(/EHs-c-)、无 RTTI(/GR-)、无 STL ----
cl %BASE% %DLLOPT% /EHs-c- /GR- /D_HAS_EXCEPTIONS=0 /Isrc /LD /DFDR_BUILD_DLL ^
   /Fo:out\ /Fe:out\FileDlgRecursive.dll src\FileDlgRecursive.cpp ^
   /link /OPT:REF /OPT:ICF ole32.lib shell32.lib comctl32.lib user32.lib uuid.lib
if errorlevel 1 goto fail

rem ---- demo / 测试：普通 C++（可用 STL 和异常）----
cl %BASE% %OPT% /EHsc /Fo:out\ /Fe:out\FileDlgDemo.exe demo\demo.cpp ^
   /link /SUBSYSTEM:CONSOLE out\FileDlgRecursive.lib
if errorlevel 1 goto fail

cl %BASE% %OPT% /EHsc /Fo:out\ /Fe:out\FileDlgTest.exe test\thread_test.cpp ^
   /link /SUBSYSTEM:CONSOLE out\FileDlgRecursive.lib ole32.lib
if errorlevel 1 goto fail

cl %BASE% %OPT% /EHsc /Isrc /Fo:out\ /Fe:out\ContainersTest.exe test\containers_test.cpp
if errorlevel 1 goto fail

echo.
echo ---- DLL 依赖（不应出现 MSVCP140 / VCRUNTIME140）----
dumpbin /nologo /dependents out\FileDlgRecursive.dll | findstr /i ".dll"
echo.
for %%F in (out\FileDlgRecursive.dll) do echo DLL size: %%~zF bytes
echo.
echo Build OK.
echo   out\ContainersTest.exe          容器单元测试
echo   out\FileDlgTest.exe             线程安全测试 (--interactive 追加弹窗测试)
exit /b 0
:fail
echo Build failed.
exit /b 1
