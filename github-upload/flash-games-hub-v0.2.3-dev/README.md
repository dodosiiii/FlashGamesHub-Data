# Publication du Hub v0.2.3-dev

Paquets à publier avec les manifestes et le catalogue à la racine :

- CIA : `FlashGamesHub.cia`
- SHA-256 CIA : `787b47b4089a2df159e12fae57b05ebb720a8074617de4ee46f6adc1d9b772a5`
- Taille CIA : `1188800` octets
- 3DSX : `FlashGamesHub.3dsx`
- SHA-256 3DSX : `8db445277ec169bbffdc7159f5c2b1267416a7a867a3fb3c1727d5d73b3d0f49`
- Taille 3DSX : `1561384` octets
- Version minimale prise en charge : `0.2.0-dev`

Cette version utilise deux tampons alternés et un thread d'écriture SD séparé
pour chevaucher la réception HTTPS et l'écriture du paquet. Le SHA-256 est
toujours vérifié avant l'installation.

Le débit réel dépend aussi de la console, de la carte SD et du réseau Wi-Fi.
Le manifeste `hub.json` publie `0.2.3-dev` et référence l'empreinte CIA
ci-dessus.
