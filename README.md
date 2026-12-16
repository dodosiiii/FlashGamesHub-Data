# Flash Games Hub

Application homebrew C++ pour Nintendo 3DS et New 3DS.

## Projet

- `source/` : code de l'application.
- `include/` : en-tetes des modules du Hub.
- `data/` : clone local du dépôt public de données.
- `romfs/` : catalogue, manifeste et certificats copiés dans le `.3dsx` lors de la compilation.
- `source/catalog_network.cpp` : téléchargement HTTPS du catalogue et du manifeste, avec cache hors ligne.

Le catalogue en ligne est heberge dans le depot public
[FlashGamesHub-Data](https://github.com/dodosiiii/FlashGamesHub-Data).
Le depot contient le catalogue initial, le manifeste du Hub et la structure
des dossiers d'images et de publications. Le depot local est dans `data/`.
Le Hub lit directement les fichiers de la branche `main` : les paquets de test
sont dans [`github-upload/whg-v1.0.0-test`](https://github.com/dodosiiii/FlashGamesHub-Data/tree/main/github-upload/whg-v1.0.0-test),
le paquet précédent du Hub v0.2.3-dev est dans
[`github-upload/flash-games-hub-v0.2.3-dev`](https://github.com/dodosiiii/FlashGamesHub-Data/tree/main/github-upload/flash-games-hub-v0.2.3-dev).
Le paquet courant v0.3 est préparé dans
[`github-upload/flash-games-hub-v0.3`](https://github.com/dodosiiii/FlashGamesHub-Data/tree/main/github-upload/flash-games-hub-v0.3).
Le catalogue et le manifeste doivent être publiés à la racine sous
`catalog.json` et `hub.json`. Le Hub utilise ces fichiers pour ses mises à jour;
les fichiers `.3dsx` et `.cia` téléchargeables sont aussi joints à la GitHub
Release correspondante.
Le Hub vérifie aussi leurs signatures ECDSA P-256/SHA-256 détachées
(`catalog.json.sig` et `hub.json.sig`) avec la clé publique embarquée depuis
`keys/manifest-signing-public.pem`. Le catalogue de la racine est la source
canonique : le workflow le réplique dans `data/` et `romfs/`, régénère les six
signatures correspondantes et réessaie la publication si `main` avance pendant
la synchronisation. Il met aussi à jour le manifeste du Hub depuis la dernière
release stable et y inscrit l'URL et le SHA-256 du CIA publié.

Pour publier les jeux, lance `python flash3ds/tools/publish_game_gui.py`, remplis
la fiche et dépose les fichiers de `game-release-upload/` dans la Release
permanente taguée `games`. L'outil met aussi à jour les catalogues locaux. Le
guide est dans [data/README.md](data/README.md).

## Compilation

devkitPro, devkitARM, libctru et citro2d doivent etre installes dans
`C:\devkitPro`. Depuis PowerShell, à la racine du projet, lancer :

```powershell
.\build.ps1
```

Le script synchronise les ressources, puis produit `FlashGamesHub.3dsx` et
`FlashGamesHub.cia`. Le CIA installe l'application depuis le menu HOME avec
son icône et sa bannière. Lancer `.\build.ps1 clean` pour nettoyer les artefacts.

L'interface et les descriptions du catalogue sont disponibles en anglais et
en français. Au premier lancement, la langue suit celle de la console; elle
peut ensuite être changée dans les réglages. Le contraste élevé et le texte
agrandi sont également configurables.
Pendant un téléchargement, le Hub affiche le débit mesuré et une estimation
du temps restant; il permet aussi de confirmer la réinstallation d'une
version catalogue antérieure. Ces valeurs varient selon le Wi-Fi et la carte SD.

Pour une installation CIA, copie `FlashGamesHub.cia` sur la carte SD et
installe-le avec un gestionnaire CIA compatible. Pour Homebrew Launcher,
copie `FlashGamesHub.3dsx` dans `/3ds/FlashGamesHub/` ; le catalogue et les
certificats sont déjà inclus dans le fichier.

Le script copie le catalogue et le manifeste depuis le depot `data/` et prepare
les certificats racinaires de Windows pour verifier les connexions HTTPS. La
page Mises à jour compare la version du Hub avec le manifeste publié. La
version est définie par `HUB_VERSION` dans le Makefile (0.4.4 par défaut) et
peut être remplacée à la compilation, par exemple
`.\build.ps1 HUB_VERSION=0.4.4`. Le manifeste publié annonce encore la version
0.4.4, exige au minimum la version 0.4.4 et pointe vers le CIA de la release
`V0.4.4`; le workflow signe les manifestes après leur mise à jour.
Le catalogue
peut fournir `added_at` (horodatage Unix) et `release_notes` pour chaque jeu;
ces propriétés restent facultatives pour les catalogues existants.
La bibliothèque lit `sdmc:/3ds/FlashGamesHub/installed.json` pour comparer les
versions des jeux installés au catalogue. Le schéma v3 mémorise aussi le
dernier lancement et migre les listes plus anciennes. L'onglet Jeux propose un
raccourci tactile vers le jeu récemment lancé. Depuis la page Mises à jour, le Hub
peut télécharger une mise à jour disponible, vérifier sa taille et son SHA-256,
puis remplacer le fichier du jeu en conservant l'ancienne version en cas d'échec.
Lors de la désinstallation d'un jeu `.3dsx`, le Hub propose de conserver ou de
supprimer ses sauvegardes. Celles conservées sont archivées sous
`sdmc:/3ds/FlashGamesHub/saves/` et restaurées lors de la prochaine installation
du jeu. Les sauvegardes des jeux `.cia` restent gérées par le système.
Les paquets `.3dsx` du catalogue peuvent être téléchargés, vérifiés par taille
et SHA-256, puis ajoutés à la bibliothèque. La bibliothèque lance ces fichiers
via le service `hb:ldr` de Rosalina. Les jeux `.cia` sont installés sur la carte
SD et peuvent être lancés ou désinstallés depuis la bibliothèque. L'installation
des CIA demande un environnement 3DS qui autorise le gestionnaire de titres.
Dans le Store, toucher un jeu ou appuyer sur `A` ouvre sa fiche. La fiche
présente la description, l'état des captures fournies et le bouton de
téléchargement ou d'installation. `B` revient à la liste; `Y` change le format
quand le jeu propose `.3dsx` et `.cia`. `X` ajoute le jeu à la file de
téléchargement; les téléchargements en attente démarrent automatiquement à la
fin du paquet actif. Dans la liste, `X` ouvre la recherche,
`Y` change le genre et `Select` affiche uniquement les favoris.
Dans la bibliothèque, `A` lance le jeu sélectionné si le service Rosalina est
disponible, `X` met à jour le jeu, `Y` change son favori et `B` ouvre la
confirmation de désinstallation.
Les réglages mémorisent la vérification automatique, le format, le tri
(statut, nom, taille ou date) et les options d'accessibilité. Les nouveaux jeux
sont signalés jusqu'à ce que l'onglet Boutique soit quitté.
Le téléchargement depuis le Hub et le lancement depuis la bibliothèque sont
bloqués si le catalogue ne marque pas le modèle de console utilisé comme
compatible. Cela évite de lancer un paquet de test déclaré non vérifié.

Les tests sur emulateur et sur console seront effectues apres la fin du Hub.

Pour activer la signature automatique, ajouter le contenu du fichier de clé
privée généré localement comme secret de dépôt nommé `HUB_SIGNING_KEY` dans
**Settings → Secrets and variables → Actions**. La clé publique reste dans le
dépôt; la clé privée ne doit jamais y être commitée. Si la clé privée a été
exposée, génère une nouvelle paire et remplace aussi ce secret.
