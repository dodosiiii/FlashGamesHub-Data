# Fichiers du depot FlashGamesHub-Data

Ce depot public contient le catalogue initial du Hub et le manifeste de
publication. Le Hub embarque aussi `catalog.json` pour son affichage hors
ligne.

Depot : https://github.com/dodosiiii/FlashGamesHub-Data

Liens publics utilises par le Hub :

- https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/catalog.json
- https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/catalog.json.sig
- https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/hub.json
- https://raw.githubusercontent.com/dodosiiii/FlashGamesHub-Data/main/hub.json.sig

Le Hub accepte ces manifestes seulement si leur signature détachée
ECDSA P-256/SHA-256 est valide avec `keys/manifest-signing-public.pem`.
Le workflow GitHub Actions génère les signatures après toute modification
des fichiers racine ou `data/`. La clé privée doit être enregistrée dans le
secret de dépôt `HUB_SIGNING_KEY`, jamais dans le dépôt.

Les dossiers `covers/`, `screenshots/` et `releases/` accueillent les medias
et fichiers publies. Une fiche de jeu n'est marquee `available` qu'apres
validation de son fichier et de sa compatibilite.

## Publier un jeu volumineux sans refaire une Release à chaque fois

Les gros fichiers `.3dsx` et `.cia` sont joints comme assets d'une **seule
Release permanente**, taguée `games`. Le dépôt garde le catalogue, les
signatures et les petites images. Une GitHub Action vérifie les assets toutes
les six heures et met à jour taille, URL, version et SHA-256 dans les deux
catalogues; elle signe ensuite les catalogues avec `HUB_SIGNING_KEY`.

### Première mise en place

1. Dans `dodosiiii/FlashGamesHub-Data`, ouvrir **Releases** → **Draft a new
   release**, mettre `games` comme tag et publier la Release. Il n'y aura pas
   besoin d'en créer d'autres pour les jeux.
2. Pour chaque jeu, le nom de l'asset doit suivre exactement ce format :
   `<id-du-catalogue>-<version>.<extension>`. Exemple pour la fiche
   `worlds-hardest-game-1` en version 1.0.1 :
   `worlds-hardest-game-1-1.0.1.3dsx` et
   `worlds-hardest-game-1-1.0.1.cia`.
3. Ajouter les fichiers comme assets à la Release `games`. Chaque fichier
   doit faire moins de 2 GiB. Ne pas les mettre dans Git ou Git LFS.
4. Vérifier dans **Settings → Secrets and variables → Actions** que le secret
   `HUB_SIGNING_KEY` existe et correspond à
   `keys/manifest-signing-public.pem`.

### Pour publier une mise à jour ensuite

1. Ouvrir la même Release `games` et y déposer le nouvel asset avec une
   version plus haute dans son nom, par exemple
   `worlds-hardest-game-1-1.0.2.3dsx` et
   `worlds-hardest-game-1-1.0.2.cia`.
2. C'est tout : l'Action repère les nouveaux fichiers et actualise les URL,
   les tailles, les hashes et le numéro de version. La détection programmée
   passe au plus tard dans les six heures. Pour la lancer tout de suite, ouvrir
   **Actions → Sync game catalog → Run workflow**.

Pour une fiche qui propose les deux formats, publier le `.3dsx` et le `.cia`
avec la même version. L'Action utilise le SHA-256 calculé et fourni par l'API
GitHub; elle ne télécharge pas les gros fichiers sur le serveur. Elle met à
jour les paquets des jeux déjà présents au catalogue, mais ne rend pas
automatiquement un jeu « disponible » et ne certifie pas sa compatibilité.
Les nouvelles fiches et leur statut restent à préparer comme d'habitude.

Le Hub télécharge ensuite les assets par HTTPS, reprend les fichiers partiels
après une coupure, puis vérifie la taille et le SHA-256 avant installation.
Une Release GitHub accepte jusqu'à 1000 assets, chacun inférieur à 2 GiB, sans
quota annoncé de bande passante. Git LFS Free inclut 10 GiB de stockage et
10 GiB de téléchargements par mois; pour des jeux populaires, cette limite
peut bloquer les téléchargements jusqu'au cycle suivant.

Limite actuelle : cette automatisation surveille seulement la Release `games`
de `dodosiiii/FlashGamesHub-Data`. Les fichiers publiés dans un autre dépôt
GitHub ne seront pas synchronisés automatiquement.

La fiche Age of War reste au statut `development` pendant les essais sur
console. Ses paquets sont ceux compilés localement dans
`flash3ds/dist/age-of-war/3ds/`; la synchronisation automatique utilise les
assets publiés sur la Release `games` de ce dépôt, pas une release tierce.
Les trois captures fournies pour Age of War sont incluses; le catalogue et le
Hub prennent désormais en charge jusqu'à cinq captures par jeu.
La fiche Super Smash Flash propose les builds `.3dsx` et `.cia` via Git LFS.
Le catalogue publie leurs tailles et empreintes SHA-256, mais sa compatibilité
est encore déclarée `supported` malgré le crash `0xD86007F3` signalé. Il faut
la passer à `unverified` jusqu'à correction et validation sur console réelle.

## Format du catalogue

- `schema_version` : version du format JSON.
- `catalog_version` : numero croissant a chaque publication.
- `updated_at` : date au format `AAAA-MM-JJ`.
- `games` : liste des fiches avec `id`, `name`, `description_fr`,
  `description_en`, `genre`,
  `developer`, `cover`, `screenshots`, `status`, `compatibility`, `version`,
  `size_bytes`, `download_url`, `sha256` et, si besoin, `series`.
- `cia_title_id` identifie le titre installé d'un paquet CIA pour le détecter
  dans la bibliothèque. Il reste optionnel pour les anciennes fiches.
- Les champs encore inconnus restent `null`.
- Les descriptions utilisent `description_en` pour l'anglais et
  `description_fr` pour le français. `description` reste accepte par les
  anciennes versions du Hub.
- `screenshots` est une liste de cinq chemins au maximum, relatifs au depot, par exemple
  `screenshots/mon-jeu/1.t3x`. Chaque fichier doit etre une feuille sprite
  Citro2D `.t3x` de 512 Kio maximum. La fiche permet de parcourir les captures;
  une liste vide affiche « Aucune capture publiée ».
- `cover` peut référencer une image `.t3x` préparée comme les captures. Les
  originaux JPG restent dans le dossier de publication pour faciliter les
  modifications; le Hub télécharge les `.t3x` référencés par `screenshots`.
- `compatibility` utilise `supported`, `unsupported` ou `unverified` pour
  `3ds` et `new_3ds`.
- `status` utilise `available`, `unavailable`, `coming_soon`, `development`,
  `finished` ou `discontinued`.
- `file_type` choisit le paquet principal (`3dsx` ou `cia`). Une fiche peut
  aussi proposer un paquet CIA secondaire via `cia_url`, `cia_size_bytes` et
  `cia_sha256`. Chaque paquet doit avoir son URL HTTPS, sa taille et son SHA-256.
- Les CIA sont installés sur la carte SD avec le gestionnaire de titres 3DS;
  les `.3dsx` sont rangés dans le dossier du Hub et démarrés via Rosalina.

`hub.json` reste avec `published: false` tant qu'une version CIA n'est pas
publiee avec son empreinte SHA-256.

Le catalogue de travail reference aussi les titres de la liste de priorites
et les suggestions du plan. Les entrees sans paquet verifie restent
`coming_soon` ou `unavailable`; leurs compatibilites restent `unverified`.
Les illustrations et captures ne sont renseignees qu'apres choix de ressources
adaptees et verification de leur provenance.
