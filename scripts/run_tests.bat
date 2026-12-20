@echo off
setlocal

:: Configures, builds and runs tests\CMakeLists.txt.
:: An optional first argument of "debug" or "release" picks the configuration; the default is release.
:: Every other argument, up to nine, goes to the test executable, e.g. a Catch2 test spec such as "[benchmark]".

set "CONFIG=Release"
:: shift /1 keeps %0, which locates this script
if /i "%~1"=="debug" (
	set "CONFIG=Debug"
	shift /1
) else if /i "%~1"=="release" (
	shift /1
)

set "BUILD_DIR=%~dp0..\build\%CONFIG%"

cmake -S "%~dp0..\tests" -B "%BUILD_DIR%" -DCMAKE_BUILD_TYPE=%CONFIG% -DOUTPUT_DIR="%BUILD_DIR%\bin" || exit /b 1
cmake --build "%BUILD_DIR%" --config %CONFIG% --parallel || exit /b 1

"%BUILD_DIR%\bin\tests.exe" %1 %2 %3 %4 %5 %6 %7 %8 %9
