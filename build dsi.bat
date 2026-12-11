@echo off
setlocal EnableExtensions
REM ============================================================================
REM  OptiCraft - compilar la ROM de Nintendo DSi (OptiCraftDsi.nds) con un clic.
REM
REM  Uso:
REM    build dsi.bat          ROM para DSi            -> bin\dsi\OptiCraftDsi.nds
REM    build dsi.bat ds       ROM para DS (NTR, 4 MB) -> bin\dsi\OptiCraftDs.nds
REM    build dsi.bat clean    borra los archivos de compilacion anteriores
REM
REM  Lo unico que hay que instalar es Docker Desktop (https://www.docker.com/).
REM  Dentro de Docker se usa la misma imagen de BlocksDS que el CI del proyecto,
REM  asi que no hace falta instalar devkitARM, BlocksDS ni ninguna libreria.
REM  La primera vez descarga la imagen (es grande, tarda); las siguientes son
REM  rapidas. Usa todos los nucleos del PC (NUMBER_OF_PROCESSORS).
REM ============================================================================

cd /d "%~dp0"
set "IMAGE=skylyrac/blocksds:slim-latest"

if /i "%~1"=="clean" goto :clean

set "VARIANT=dsi"
if /i "%~1"=="ds" set "VARIANT=ds"

if "%VARIANT%"=="dsi" set "OUT=OptiCraftDsi.nds"
if "%VARIANT%"=="ds"  set "OUT=OptiCraftDs.nds"

echo.
echo === OptiCraft: compilando %OUT% ===
echo.

where docker >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Docker no esta instalado.
    echo         Instala Docker Desktop: https://www.docker.com/products/docker-desktop/
    echo         y vuelve a ejecutar este archivo.
    goto :fail
)

docker info >nul 2>&1
if errorlevel 1 (
    echo [ERROR] Docker no esta encendido.
    echo         Abre Docker Desktop, espera a que diga "Engine running" y vuelve a intentarlo.
    goto :fail
)

if not exist "external\zlib\zlib.h" (
    echo [ERROR] Falta la carpeta external\zlib. Descarga el repositorio completo
    echo         ^(no solo los archivos sueltos^) o ejecuta: git submodule update --init external/zlib
    goto :fail
)
if not exist "external\stb\stb_image.h" (
    echo [ERROR] Falta la carpeta external\stb. Descarga el repositorio completo.
    goto :fail
)

REM Quitar una ROM vieja, para que un fallo no parezca un exito.
if exist "src\dsi\%OUT%" del /q "src\dsi\%OUT%"

echo Usando %NUMBER_OF_PROCESSORS% nucleos. Los mensajes de compilacion aparecen abajo.
echo.

if "%VARIANT%"=="dsi" (
    docker run --rm -v "%CD%:/repo" -w /repo/src/dsi %IMAGE% bash -lc "make -j%NUMBER_OF_PROCESSORS% -f Makefile.game -k VERBOSE=0"
) else (
    docker run --rm -v "%CD%:/repo" -w /repo/src/dsi %IMAGE% bash -lc "make -j%NUMBER_OF_PROCESSORS% -f Makefile.game -k VARIANT_NAME=OptiCraftDs NTR_COMPAT=1 OPT=-Os EXTRA_DEFINES='-DDSI_NTR_BUILD=1 -DNO_NETWORK -DDSI_SAMPLE_PROFILER=0'"
)

if not exist "src\dsi\%OUT%" (
    echo.
    echo [ERROR] No se genero %OUT%.
    echo         Busca en los mensajes de arriba las lineas que digan "error:" y
    echo         mandale esas lineas a quien te este ayudando.
    goto :fail
)

if not exist "bin\dsi" mkdir "bin\dsi"
copy /y "src\dsi\%OUT%" "bin\dsi\%OUT%" >nul
echo.
echo ============================================================
echo  Listo: %CD%\bin\dsi\%OUT%
echo  Copiala a la tarjeta SD de la consola (o usa tu flashcart).
echo ============================================================
pause
exit /b 0

:fail
echo.
pause
exit /b 1

:clean
echo Borrando la compilacion anterior...
if exist "src\dsi\build" rmdir /s /q "src\dsi\build"
del /q "src\dsi\OptiCraft*.nds" 2>nul
echo Listo.
pause
exit /b 0
