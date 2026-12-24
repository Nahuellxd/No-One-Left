@echo off
if not exist "%~dp0coop.dll" goto bad
if not exist "%~dp0coop.ini" goto bad
>>"%~dp0cmd.txt" echo espejo off
if errorlevel 1 goto bad
echo Orden enviada. Vuelve al juego. Consulta espejo-estado.txt en esta carpeta.
exit /b 0
:bad
echo Error. Coloca este archivo junto a coop.dll y coop.ini en tlou2-coop y comprueba permisos.
pause
exit /b 1
