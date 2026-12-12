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

La fiche Age of War reste au statut `development`. Sa description précise que
les tests sur console réelle restent à faire ; ses valeurs de compatibilité
`supported` dans le catalogue doivent donc être remplacées par `unverified`
avant de considérer cette compatibilité comme validée. Le workflow
`.github/workflows/sync-age-of-war.yml` vérifie toutes les six heures la dernière
release stable de `spidychoipro/Age-of-War-3DS` et synchronise ses paquets CIA
et 3DSX, leurs tailles et leurs empreintes SHA-256 dans les deux catalogues.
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
