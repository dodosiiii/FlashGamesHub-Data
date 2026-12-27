@echo off
setlocal
cd /d "%~dp0"
echo Verification de tous les fichiers SWF sans limite de temps.
echo Le rapport sera actualise apres chaque jeu dans build\all-game-checks\summary.json
python -u -m tools.test_all_games --no-timeout --resume
echo.
if errorlevel 1 (
  echo Le lot est termine avec des erreurs ou des conversions incompletes. Consultez le rapport.
) else (
  echo Toutes les conversions ont reussi. Consultez le rapport.
)
echo Vous pouvez fermer cette fenetre apres la fin du lot.
pause
