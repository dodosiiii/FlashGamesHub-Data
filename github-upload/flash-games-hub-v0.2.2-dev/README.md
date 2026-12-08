# Publication du Hub v0.2.2-dev

Paquets à publier avec les manifestes et le catalogue à la racine :

- CIA : `FlashGamesHub.cia`
- SHA-256 CIA : `95689472ebd07a58b24ccd102e3bc3028306d1bc885f369116affa6932f66e63`
- Taille CIA : `1188800` octets
- 3DSX : `FlashGamesHub.3dsx`
- SHA-256 3DSX : `b9c10fa0e2ffd733eeade1480cf91df48df288dbb9bc08cc4db54f1039fb230b`
- Taille 3DSX : `1561416` octets
- Version minimale prise en charge : `0.2.0-dev`

Cette version utilise deux tampons alternés de 384 Ko et un thread d'écriture SD
séparé afin de chevaucher la réception HTTPS et l'écriture du paquet. Le SHA-256
est toujours vérifié avant l'installation. Le débit réel dépend aussi de la
console, de la carte SD et du réseau Wi-Fi.

Le manifeste `hub.json` publie `0.2.2-dev` et référence l'empreinte CIA
ci-dessus. Publier ce dossier avec `catalog.json` et `hub.json` à la racine.
