# Publication du Hub v0.2.2-dev

Paquets à publier avec les manifestes et le catalogue à la racine :

- CIA : `FlashGamesHub.cia`
- SHA-256 CIA : `c8fb2e3ab84885f86fd36b32fbbf485758ad14148dcf7e88288fe79c8271d5f9`
- Taille CIA : `1188800` octets
- 3DSX : `FlashGamesHub.3dsx`
- SHA-256 3DSX : `5e5e5ea4a011376d1eede688a62a7406e5593b7103eac7eabcb63db9e8e51276`
- Taille 3DSX : `1559556` octets
- Version minimale prise en charge : `0.2.0-dev`

Cette version augmente les tampons de réception HTTPS et d'écriture sur carte SD
pour les téléchargements de jeux. Elle ne peut pas garantir un débit minimal :
la vitesse dépend aussi de la console, de la carte SD et du réseau Wi-Fi.

Le manifeste `hub.json` publie `0.2.2-dev` et référence l'empreinte CIA
ci-dessus. Publier ce dossier avec `catalog.json` et `hub.json` à la racine.
