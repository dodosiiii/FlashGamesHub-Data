.DEFAULT_GOAL := help

PYTHON ?= python
POWERSHELL ?= powershell
GAME ?=

.PHONY: help new-game convert analyze-controls analyze-all-controls host 3dsx cia package test clean

help:
	@echo "Flash3DS v0.12 - runtime 2D / AVM1 expérimental"
	@echo "  make new-game GAME=nom"
	@echo "  make convert GAME=nom SWF=chemin/jeu.swf (analyse et applique les commandes)"
	@echo "  make package GAME=nom SWF=chemin/jeu.swf (exporte le SWF sur PC et fusionne PC + 3DS hors ligne)"
	@echo "  make analyze-controls GAME=nom SWF=chemin/jeu.swf"
	@echo "      (optionnel : APPLY=1 met à jour game.ini)"
	@echo "  make analyze-all-controls SWF_DIR=\"../game swf\""
	@echo "  make host GAME=nom       (fenetre de test Windows)"
	@echo "  make 3dsx GAME=nom      (devkitPro/devkitARM)"
	@echo "  make cia GAME=nom       (3DSX et CIA installable)"
	@echo "  make test                (tests du convertisseur et du runtime)"
	@echo "  make host GAME=test-rectangle (demo de verification)"
	@echo "Couverture : rectangles, audio PCM/MP3 et sous-ensemble AVM1 de timeline."

new-game:
ifeq ($(strip $(GAME)),)
	@echo "Erreur : préciser GAME=nom"
	@exit 1
else
	$(PYTHON) tools/new_game.py "$(GAME)"
endif

convert:
ifeq ($(strip $(GAME)),)
	@echo "Erreur : préciser GAME=nom"
	@exit 1
else ifeq ($(strip $(SWF)),)
	@echo "Erreur : préciser SWF=chemin/jeu.swf"
	@exit 1
else
	$(PYTHON) tools/swf2f3d.py "$(SWF)" "games/$(GAME)/romfs" --font-dir "games/$(GAME)/romfs/fonts"
	$(PYTHON) -m tools.analyze_controls "$(GAME)" "$(SWF)" --apply
endif

analyze-controls:
ifeq ($(strip $(GAME)),)
	@echo "Erreur : préciser GAME=nom"
	@exit 1
else ifeq ($(strip $(SWF)),)
	@echo "Erreur : préciser SWF=chemin/jeu.swf"
	@exit 1
else
ifeq ($(APPLY),1)
	$(PYTHON) -m tools.analyze_controls "$(GAME)" "$(SWF)" --apply
else
	$(PYTHON) -m tools.analyze_controls "$(GAME)" "$(SWF)"
endif
endif

analyze-all-controls:
ifeq ($(strip $(SWF_DIR)),)
	@echo "Erreur : préciser SWF_DIR=chemin/du/dossier"
	@exit 1
else
	$(PYTHON) -m tools.analyze_controls --batch "$(SWF_DIR)" --output-dir controls-reports
endif

host:
ifeq ($(strip $(GAME)),)
	@echo "Erreur : préciser GAME=nom"
	@exit 1
else
	$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tools/build_host.ps1 -Game "$(GAME)"
endif

3dsx:
ifeq ($(strip $(GAME)),)
	@echo "Erreur : préciser GAME=nom"
	@exit 1
else
	$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tools/build_3ds.ps1 -Game "$(GAME)"
endif

cia:
ifeq ($(strip $(GAME)),)
	@echo "Erreur : préciser GAME=nom"
	@exit 1
else
	$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tools/build_3ds.ps1 -Game "$(GAME)" -BuildCIA
endif

package:
ifeq ($(strip $(GAME)),)
	@echo "Erreur : préciser GAME=nom"
	@exit 1
else ifeq ($(strip $(SWF)),)
	$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tools/package_offline.ps1 -Game "$(GAME)"
else
	$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tools/package_offline.ps1 -Game "$(GAME)" -Swf "$(SWF)"
endif

test:
	$(PYTHON) -m unittest discover -s tests -v
	$(POWERSHELL) -NoProfile -ExecutionPolicy Bypass -File tools/test_runtime.ps1

clean:
	rm -rf build
