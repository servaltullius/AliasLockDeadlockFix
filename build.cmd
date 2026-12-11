@echo off
setlocal
if not "%~2"=="" goto usage
if not "%~1"=="" if /i not "%~1"=="unit" if /i not "%~1"=="test" goto usage

if not defined ALDF_BUILD_ROOT set "ALDF_BUILD_ROOT=%~dp0out"
rem Keep the user's vcpkg root when vcvars64 sets its bundled default.
set "ALDF_VCPKG_ROOT=%VCPKG_ROOT%"
if not defined ALDF_VCPKG_ROOT set "ALDF_VCPKG_ROOT=%USERPROFILE%\vcpkg"
set "ALDF_VS_INSTALL="
for /f "delims=" %%I in ('call "%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -version "[17.0,18.0)" -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set "ALDF_VS_INSTALL=%%I"
if not defined ALDF_VS_INSTALL (
    echo Visual Studio 2022 with the C++ build tools was not found. 1>&2
    exit /b 1
)
call "%ALDF_VS_INSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "VCPKG_ROOT=%ALDF_VCPKG_ROOT%"
pushd "%~dp0" || exit /b 1

if /i "%~1"=="unit" goto unit
if /i "%~1"=="test" goto test
cmake --preset vs2022-release || goto failed
cmake --build --preset vs2022-release --target package_mod || goto failed
goto success

:test
cmake --preset vs2022-test || goto failed
cmake --build --preset vs2022-test --target package_mod || goto failed
goto success

:unit
cmake --preset vs2022-unit || goto failed
cmake --build --preset vs2022-unit || goto failed
"%ALDF_BUILD_ROOT%\build\unit-msvc-%VCToolsVersion%\aldf_unit.exe" || goto failed

:success
popd
echo BUILD OK
exit /b 0

:failed
popd
exit /b 1

:usage
echo Usage: build.cmd [unit^|test] 1>&2
exit /b 2
