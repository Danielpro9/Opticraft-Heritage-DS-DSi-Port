@echo off
setlocal EnableExtensions
REM ============================================================================
REM  OptiCraft - compilar las ROMs de Nintendo DSi y de Nintendo DS con un clic.
REM
REM  Doble clic: compila las DOS ROMs:
REM     bin\OptiCraftDsi.nds   (DSi / 3DS en modo DSi, TWiLight Menu++)
REM     bin\OptiCraftDs.nds    (DS original / modo NTR, 4 MB, sin red: mas RAM libre)
REM     bin\OptiCraftDsNet.nds (DS original / modo NTR con Wi-Fi: LAN y Multijugador)
REM
REM  Desde una ventana de comandos, dentro de esta carpeta:
REM     "COMPILAR OPTICRAFT.bat" dsi     solo la ROM de DSi
REM     "COMPILAR OPTICRAFT.bat" ds      solo las 2 ROMs de DS (NTR: sin red y con red)
REM     "COMPILAR OPTICRAFT.bat" clean   borra la compilacion anterior
REM
REM  Lo unico que necesita el PC es Docker Desktop. Si no esta instalado, este
REM  archivo intenta instalarlo con winget (el instalador de Windows 10/11).
REM  Dentro de Docker se usa la imagen oficial de BlocksDS (compilador ARM,
REM  libnds, DSWiFi, ndstool), asi que no hay que instalar devkitARM ni nada mas.
REM
REM  DATOS DEL JUEGO (texturas y sonidos): OptiCraft NO incluye ningun archivo
REM  de Minecraft. Se generan en tu PC a partir de TU PROPIA copia (comprada)
REM  de Minecraft Java Edition 1.2.5. Ponla en la carpeta de la raiz del proyecto:
REM
REM     Java_DS_DSi\  (se crea sola la primera vez)
REM        1.2.5.jar     el .jar de Minecraft 1.2.5
REM                      (.minecraft\versions\1.2.5\1.2.5.jar, o minecraft.jar
REM                      de una instalacion 1.2.5). Cualquier nombre .jar sirve.
REM        resources\    la carpeta resources de esa instalacion (sound,
REM                      newsound, music, newmusic, streaming). Sus .ogg se
REM                      convierten al formato que lee la DS/DSi.
REM        extras\       OPCIONAL: archivos propios de OptiCraft (UI legacy,
REM                      mundo tutorial...) con la forma de data\ (assets\...).
REM
REM  Si estan, el .bat convierte todo y deja, junto a las ROMs:
REM     bin\OptiCraft\assets.pak   (copia la carpeta OptiCraft a la raiz de la SD)
REM  Si no estan, compila solo las ROMs (sin assets.pak).
REM  Las ROMs (DS y DSi) leen siempre OptiCraft\assets.pak de la tarjeta.
REM
REM     "COMPILAR OPTICRAFT.bat" datos     solo genera bin\OptiCraft\assets.pak
REM ============================================================================

cd /d "%~dp0"
set "IMAGE=skylyrac/blocksds:slim-latest"
set "MIRROR=mirror.gcr.io/skylyrac/blocksds:slim-latest"
set "NTR_ARGS=VARIANT_NAME=OptiCraftDs NTR_COMPAT=1 OPT=-Os EXTRA_DEFINES='-DDSI_NTR_BUILD=1 -DNO_NETWORK -DDSI_SAMPLE_PROFILER=0'"
set "NTR_NET_ARGS=VARIANT_NAME=OptiCraftDsNet NTR_COMPAT=1 NTR_NET=1 OPT=-Os EXTRA_DEFINES='-DDSI_NTR_BUILD=1 -DDSI_SAMPLE_PROFILER=0'"
set "BUILD_DSI=1"
set "BUILD_DS=1"
set "EMBED="
set "NO_DATA="
set "ONLY_DATA="
set "FAILED="
set "INPUT=Java_DS_DSi"
if not exist "Java_DS_DSi\" if exist "MIS_ARCHIVOS\*.jar" set "INPUT=MIS_ARCHIVOS"
set "PAK=bin\OptiCraft\assets.pak"
set "ASSET_IMAGE=opticraft-assets:2"

if /i "%~1"=="clean" goto :clean
for %%A in (%*) do (
    if /i "%%~A"=="dsi" set "BUILD_DS="
    if /i "%%~A"=="ds" set "BUILD_DSI="
    if /i "%%~A"=="embed" set "EMBED=1"
    if /i "%%~A"=="datos" set "ONLY_DATA=1"
)

echo.
echo ============================================================
echo   OptiCraft - compilador de ROMs (DSi y DS)
echo ============================================================
echo.

call :ensure_docker
if errorlevel 1 goto :fail
call :ensure_image
if errorlevel 1 goto :fail
call :check_sources
if errorlevel 1 goto :fail

if not exist "bin" mkdir "bin"
call :build_data
if errorlevel 1 goto :fail
if defined ONLY_DATA goto :done
echo Usando %NUMBER_OF_PROCESSORS% nucleos del procesador.

if defined BUILD_DSI call :build_dsi
if defined BUILD_DS call :build_ds

echo.
echo ============================================================
if defined FAILED (
    echo  Hubo errores. Busca arriba las lineas que digan "error:".
    echo ============================================================
    goto :fail
)
echo  Listo. Las ROMs estan en: %CD%\bin
if defined NO_DATA (
    echo  Sin assets.pak: pon tu .jar y resources de Minecraft 1.2.5 en %INPUT%\
) else (
    echo  Datos del juego: %CD%\bin\OptiCraft\assets.pak
    echo  Copia la carpeta bin\OptiCraft a la raiz de tu tarjeta SD.
)
echo ============================================================
pause
exit /b 0

:done
echo.
echo ============================================================
echo  Listo: %CD%\bin\OptiCraft\assets.pak
echo  Copia la carpeta bin\OptiCraft a la raiz de tu tarjeta SD.
echo ============================================================
pause
exit /b 0

REM ---------------------------------------------------------------------------
REM  assets.pak desde el .jar 1.2.5 (y resources) del propio usuario.
:build_data
if not exist "%INPUT%" mkdir "%INPUT%"
if not exist "%INPUT%\LEEME.txt" call :write_readme
set "JAR="
for %%J in ("%INPUT%\*.jar") do set "JAR=%%~nxJ"
if not defined JAR (
    echo.
    echo [SIN DATOS] No hay ningun .jar en %CD%\%INPUT%\
    echo   Se compilan las ROMs, pero NO se genera assets.pak.
    echo   Para generarlo pon tu Minecraft 1.2.5 ^(.jar^) y su carpeta "resources" en:
    echo     %CD%\%INPUT%\
    echo   El .jar suele estar en %%APPDATA%%\.minecraft\versions\1.2.5\1.2.5.jar
    echo   OptiCraft no incluye archivos de Minecraft: se usan los tuyos.
    set "NO_DATA=1"
    set "EMBED="
    if defined ONLY_DATA exit /b 1
    exit /b 0
)
echo.
echo === Generando assets.pak desde %INPUT%\%JAR% ===
docker image inspect %ASSET_IMAGE% >nul 2>&1
if errorlevel 1 (
    echo Preparando el convertidor de datos ^(solo la primera vez^)...
    docker build -t %ASSET_IMAGE% tools\assets
    if errorlevel 1 (
        echo [ERROR] No se pudo preparar el convertidor. Revisa tu conexion.
        exit /b 1
    )
)
set "RES_ARG="
if exist "%INPUT%\resources\" set "RES_ARG=--resources /repo/%INPUT%/resources"
if not defined RES_ARG echo [AVISO] Sin %INPUT%\resources: el juego no tendra sonido ni musica.
set "EXTRA_ARG="
if exist "%INPUT%\extras\" set "EXTRA_ARG=--extras /repo/%INPUT%/extras"
if not exist "bin\OptiCraft" mkdir "bin\OptiCraft"
if exist "%PAK%" del /q "%PAK%"
docker run --rm -v "%CD%:/repo" -w /repo -e "JAR_NAME=%JAR%" %ASSET_IMAGE% bash -c "python scripts/build_assets.py --jar \"/repo/%INPUT%/$JAR_NAME\" %RES_ARG% %EXTRA_ARG% --work /repo/build_assets --out /repo/bin/OptiCraft/assets.pak"
if not exist "%PAK%" (
    echo [ERROR] No se pudo generar assets.pak. Revisa los mensajes de arriba.
    exit /b 1
)
echo [OK] %PAK%
exit /b 0

:write_readme
(
echo Pon aqui TU copia ^(comprada^) de Minecraft Java Edition 1.2.5:
echo.
echo   1.2.5.jar   el .jar ^(cualquier nombre .jar^)
echo               Windows: %%APPDATA%%\.minecraft\versions\1.2.5\1.2.5.jar
echo   resources\  la carpeta resources de esa instalacion:
echo               sound, newsound, music, newmusic, streaming ^(.ogg^)
echo               ^(sin ella el juego no tiene sonido ni musica^)
echo   extras\     ^(opcional^) archivos propios de OptiCraft con la forma de
echo               data\ ^(assets\legacy\..., etc.^)
echo.
echo Luego ejecuta "COMPILAR OPTICRAFT.bat": genera bin\OptiCraft\assets.pak
echo junto a las ROMs. OptiCraft no trae ni reparte ningun archivo de
echo Minecraft: los datos salen de tu propia copia.
) > "%INPUT%\LEEME.txt"
exit /b 0

REM ---------------------------------------------------------------------------
:build_dsi
echo.
echo === Compilando la ROM de DSi (OptiCraftDsi.nds) ===
if exist "src\dsi\OptiCraftDsi.nds" del /q "src\dsi\OptiCraftDsi.nds"
docker run --rm -v "%CD%:/repo" -w /repo/src/dsi %IMAGE% bash -lc "make -j%NUMBER_OF_PROCESSORS% -f Makefile.game"
if not exist "src\dsi\OptiCraftDsi.nds" (
    echo [ERROR] No se genero OptiCraftDsi.nds.
    set "FAILED=1"
    exit /b 1
)
if not defined EMBED (
    copy /y "src\dsi\OptiCraftDsi.nds" "bin\OptiCraftDsi.nds" >nul
    echo [OK] bin\OptiCraftDsi.nds ^(lee sd:\OptiCraft\assets.pak^)
    exit /b 0
)
echo Metiendo assets.pak dentro de OptiCraftDsi.nds...
if exist "bin\OptiCraftDsi.nds" del /q "bin\OptiCraftDsi.nds"
docker run --rm -v "%CD%:/repo" -w /repo %IMAGE% perl scripts/pack_ds_rom.pl src/dsi/OptiCraftDsi.nds bin/OptiCraft/assets.pak bin/OptiCraftDsi.nds
if not exist "bin\OptiCraftDsi.nds" (
    echo [ERROR] No se pudo meter assets.pak en OptiCraftDsi.nds.
    set "FAILED=1"
    exit /b 1
)
echo [OK] bin\OptiCraftDsi.nds ^(con texturas y sonidos dentro^)
exit /b 0

REM ---------------------------------------------------------------------------
:build_ds
echo.
echo === Compilando la ROM de DS original SIN red (OptiCraftDs.nds, modo NTR) ===
call :build_one_ds OptiCraftDs "%NTR_ARGS%"
echo.
echo === Compilando la ROM de DS original CON red (OptiCraftDsNet.nds: LAN / Multijugador) ===
call :build_one_ds OptiCraftDsNet "%NTR_NET_ARGS%"
exit /b 0

:build_one_ds
set "DSNAME=%~1"
if exist "src\dsi\%DSNAME%.nds" del /q "src\dsi\%DSNAME%.nds"
docker run --rm -v "%CD%:/repo" -w /repo/src/dsi %IMAGE% bash -lc "make -j%NUMBER_OF_PROCESSORS% -f Makefile.game %~2"
if not exist "src\dsi\%DSNAME%.nds" (
    echo [ERROR] No se genero %DSNAME%.nds.
    set "FAILED=1"
    exit /b 1
)
if defined EMBED goto :pack_ds
copy /y "src\dsi\%DSNAME%.nds" "bin\%DSNAME%.nds" >nul
echo [OK] bin\%DSNAME%.nds ^(sin datos dentro: lee OptiCraft\assets.pak de la tarjeta^)
exit /b 0
:pack_ds
echo Metiendo assets.pak dentro de %DSNAME%.nds...
if exist "bin\%DSNAME%.nds" del /q "bin\%DSNAME%.nds"
docker run --rm -v "%CD%:/repo" -w /repo %IMAGE% perl scripts/pack_ds_rom.pl src/dsi/%DSNAME%.nds bin/OptiCraft/assets.pak bin/%DSNAME%.nds
if not exist "bin\%DSNAME%.nds" (
    echo [ERROR] No se pudo meter assets.pak en %DSNAME%.nds.
    set "FAILED=1"
    exit /b 1
)
echo [OK] bin\%DSNAME%.nds (con texturas y sonidos)
exit /b 0

REM ---------------------------------------------------------------------------
:ensure_docker
where docker >nul 2>&1
if not errorlevel 1 goto :docker_running
echo Docker no esta instalado. Intentando instalar Docker Desktop con winget...
where winget >nul 2>&1
if errorlevel 1 goto :docker_manual
winget install -e --id Docker.DockerDesktop --accept-package-agreements --accept-source-agreements
echo.
echo Docker Desktop se instalo (o se intento instalar).
echo  1. Reinicia el PC si el instalador lo pide.
echo  2. Abre Docker Desktop y acepta sus terminos (la primera vez puede pedir WSL).
echo  3. Cuando diga "Engine running", vuelve a ejecutar este archivo.
exit /b 1
:docker_manual
echo [ERROR] No se encontro winget. Instala Docker Desktop a mano:
echo         https://www.docker.com/products/docker-desktop/
echo         y vuelve a ejecutar este archivo.
exit /b 1

:docker_running
docker info >nul 2>&1
if not errorlevel 1 exit /b 0
echo Docker no esta encendido. Intentando abrir Docker Desktop...
if exist "%ProgramFiles%\Docker\Docker\Docker Desktop.exe" start "" "%ProgramFiles%\Docker\Docker\Docker Desktop.exe"
set /a WAITED=0
:docker_wait
timeout /t 5 /nobreak >nul
docker info >nul 2>&1
if not errorlevel 1 (
    echo Docker esta listo.
    exit /b 0
)
set /a WAITED+=5
if %WAITED% LSS 180 goto :docker_wait
echo [ERROR] Docker no arranco. Abre Docker Desktop, espera a "Engine running"
echo         y vuelve a ejecutar este archivo.
exit /b 1

REM ---------------------------------------------------------------------------
:ensure_image
docker image inspect %IMAGE% >nul 2>&1
if not errorlevel 1 exit /b 0
echo Descargando la imagen de compilacion (solo la primera vez, es grande)...
docker pull %IMAGE%
if not errorlevel 1 exit /b 0
echo Docker Hub no respondio (limite de descargas). Probando el espejo de Google...
docker pull %MIRROR%
if errorlevel 1 (
    echo [ERROR] No se pudo descargar la imagen de compilacion. Revisa tu conexion.
    exit /b 1
)
docker tag %MIRROR% %IMAGE%
exit /b 0

REM ---------------------------------------------------------------------------
:check_sources
if not exist "external\zlib\zlib.h" (
    echo [ERROR] Falta la carpeta external\zlib ^(libreria de compresion^).
    echo         Descomprime el proyecto completo o ejecuta:
    echo         git submodule update --init external/zlib external/stb
    exit /b 1
)
if not exist "external\stb\stb_image.h" (
    echo [ERROR] Falta la carpeta external\stb ^(lector de imagenes^).
    echo         Descomprime el proyecto completo o ejecuta:
    echo         git submodule update --init external/zlib external/stb
    exit /b 1
)
exit /b 0

REM ---------------------------------------------------------------------------
:clean
echo Borrando la compilacion anterior...
if exist "src\dsi\build" rmdir /s /q "src\dsi\build"
if exist "src\dsi\arm7\build" rmdir /s /q "src\dsi\arm7\build"
del /q "src\dsi\OptiCraft*.nds" 2>nul
echo Listo.
pause
exit /b 0

:fail
echo.
pause
exit /b 1
