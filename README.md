# <img src="web/icons/icon.svg" alt="" width="56" align="absmiddle"> Polar Doctor

[![Build Status](https://github.com/ozolli/polar_doctor/workflows/Build%20Polar%20Doctor/badge.svg)](https://github.com/ozolli/polar_doctor/actions)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Platform](https://img.shields.io/badge/serveur-Linux%20%7C%20Windows-blue)](https://github.com/ozolli/polar_doctor)

**Polar Doctor** fabrique, édite et analyse les polaires de performance d'un voilier à
partir de vos **données de navigation réelles** (logs NMEA0183, bases VDR de qtVlm, ou
capture en direct).

Depuis la version 2.0, c'est une **application web** : un petit serveur (`polar_doctor_web`)
tourne sur l'ordinateur de bord, et s'utilise depuis **n'importe quel navigateur** — à la
table à carte, sur un portable, une tablette ou un téléphone au cockpit. Aucun logiciel à
installer sur les appareils clients.

![Polar Doctor — diagramme polaire dans le navigateur](docs/screenshot.png)

## 📖 Manuel

Manuel complet (installation, utilisation, formats, dépannage), avec captures d'écran :
**[Français](docs/manuel-fr.pdf)** · **[English](docs/manual-en.pdf)**.
Sources et procédure de fabrication : [`docs/manual/`](docs/manual/).

## ⚓ C'est quoi une polaire (et à quoi sert ce programme) ?

La **polaire** d'un voilier est un tableau — et un diagramme — qui donne la vitesse
du bateau pour chaque combinaison d'**angle** et de **force** du vent. C'est la carte
d'identité de performance du bateau, utilisée par les logiciels de routage et pour
comparer/régler vos navigations.

Polar Doctor fabrique cette polaire à partir de vos données **réelles** : fichiers de
log NMEA0183, bases VDR de qtVlm, ou **en direct** pendant que vous naviguez. Plus vous
accumulez de données dans des conditions variées, plus la polaire est fidèle.

**Le vocabulaire en 30 secondes :**

| Sigle | Signification |
|-------|---------------|
| **TWA** | *True Wind Angle* — angle du vent réel par rapport à l'axe du bateau, de 0° (vent debout) à 180° (vent arrière) |
| **TWS** | *True Wind Speed* — force du vent réel (nœuds) |
| **STW / BSP** | *Speed Through Water* — vitesse du bateau dans l'eau (loch) ; c'est ce que la polaire représente |
| **SOG** | *Speed Over Ground* — vitesse par rapport au fond (GPS) ; sert à fiabiliser le STW |
| **VMG** | *Velocity Made Good* — composante de la vitesse dans l'axe du vent ; efficacité au près et au portant |
| **AWA / AWS** | vent **apparent** ressenti à bord (vent réel combiné à la vitesse du bateau) |

**Prise en main :** ① page *Bateau* : ouvrir ou créer le vôtre → ② *Enregistrer en mer* ou *Importer*
une navigation passée (ou *Ajouter une polaire .pol* existante) → ③ page *Polaire* : lire la vitesse à
viser et les meilleurs angles, corriger, télécharger. L'*Accueil* rappelle ces étapes et signale ce qui
demande votre attention.

## 🌟 Fonctionnalités

### Construire une polaire
- ✅ Import de logs **NMEA0183** et **NMEA2000 YDRAW** (.nmea, .log, .txt) et de bases **VDR SQLite**
  (.db) de qtVlm, **choisis sur l'appareil qui affiche la page** (fenêtre de sélection ou
  glisser-déposer, envoyés puis effacés du serveur) ou donnés par leur chemin sur le serveur
- ✅ Destination au choix : **les polaires du bateau, selon les voiles** (lues dans les commentaires
  VDR), **une seule polaire**, ou **une nouvelle polaire** que vous nommez. Une polaire complétée garde sa
  grille et ses valeurs là où il n'y a pas de nouvelles mesures ; les cases mesurées peuvent monter **ou**
  baisser (utile pour ramener une polaire théorique VPP à la réalité du bateau)
- ✅ **Voiles** lues dans les commentaires qtVlm, ou **indiquées à l'import** pour tout le fichier
- ✅ **Revenir en arrière** : la polaire est copiée avant chaque changement (tableau, import, enregistrement
  en mer) ; toutes les **versions précédentes** restent récupérables dans le dossier `versions/` du bateau
- ✅ Polaire écrite **sans faux zéros** : ligne 0° à zéro, trous intérieurs interpolés
- ✅ **Comparaison bâbord / tribord** case par case, pour repérer un défaut d'étalonnage du vent
  ou du loch
- ✅ **Vent ramené à 10 m** (hauteur de l'anémomètre réglable) : polaire à la même hauteur de
  référence que les polaires ORC et les fichiers GRIB, formule d'Expedition
- ✅ Agrégation par **percentile** (P50–P95, défaut P90) pondéré par la durée, sur des cases de
  5° × 2 nœuds : on vise la performance *atteignable*, pas la moyenne. Une case n'est publiée
  qu'après **5 minutes de navigation tenue** (réglable de 1 à 10 min) ; à la mise à jour, une
  case existante garde sa valeur tant que les nouvelles mesures n'atteignent pas cette durée
- ✅ **Vitesse tenue** : chaque point est la moyenne de la dernière minute, un toutes les 10 s
  (live, VDR, YDRAW, NMEA avec `RMC`) — les vagues et les surfs ne gonflent pas la polaire ; la
  minute qui suit un virement, un empannage ou un changement de voilure n'est pas comptée
- ✅ **Débruitage par le SOG** (les sauts du
  loch sont rejetés, un courant lent est préservé)
- ✅ **Filtre moteur** : points moteur exclus — régime moteur lu automatiquement (phrase `RPM` en
  NMEA 0183, PGN 127488 en NMEA 2000, colonne `RPM` des VDR), sauf inverseur au neutre (PGN 127493)
  ou mot-clé `Charge` dans le commentaire VDR ; case **Le moteur tourne** si le régime n'arrive pas
- ✅ **Vent vrai rapporté à l'eau** (`MWV,T`) prioritaire ; `MWD` + cap en repli

### Le bateau
- ✅ Un **bateau = un dossier** (`boat.cfg` + ses polaires `.pol`) ; bateaux **récents**,
  ouverture et création à chaud
- ✅ **Inventaire** : états de grand-voile, voiles d'avant, états de mer (échelle **Douglas**),
  mots-clés moteur
- ✅ **Polaires multiples** : chaque polaire a ses critères (voiles × états de mer) en cases à
  cocher ; un critère absent de l'inventaire est signalé
- ✅ **Polaire typique** : un percentile propre à chaque polaire — par exemple une « Croisière »
  à P65 (vitesse dépassée un tiers du temps) qui apprend en même temps que la polaire P90, en live
  comme à l'import

### Enregistrer en mer
- ✅ Sources **UDP**, **TCP**, **VDR qtVlm** (suivi de `vdr.db`) ou passerelle série **Actisense
  NGX-1/NGT-1** (NMEA 2000 lu directement, Linux et Windows). En UDP/TCP, le format est
  reconnu ligne par ligne : **NMEA 0183** ou **NMEA 2000** au format texte **YDRAW** — directement
  depuis [n2k-mux](https://github.com/ozolli/n2k-mux) (port TCP **2700**) — qui lit lui-même un
  adaptateur CAN (socketcan) ou une passerelle **Actisense NGX-1/NGT-1** — ou depuis une
  passerelle réseau Yacht Devices (YDWG-02…). Une connexion TCP perdue ou un
  adaptateur série débranché est repris automatiquement
- ✅ **État du bateau en direct** (grand-voile, voile d'avant, mer) : chaque point est routé vers
  **toutes** les polaires dont les critères correspondent ; case **Le moteur tourne**
- ✅ **État en une phrase** : tout fonctionne, ou ce qu'il faut faire (voiles à indiquer, source
  muette, moteur détecté…) ; vitesse en pourcentage de la cible, polaire qui se construit en direct
- ✅ Chaque polaire alimentée est **enregistrée** toutes les 10 minutes et à l'arrêt : une coupure de
  courant ne perd que les dernières minutes

### Lire et corriger
- ✅ **À quelle vitesse aller ?** Donnez la force et l'angle du vent : vitesse attendue, gain au vent, vent
  apparent, meilleurs angles de près et de portant
- ✅ **Diagramme** : courbes lissées (interpolation monotone PCHIP en fonction de l'angle : aucune
  vitesse inventée entre deux angles), du bleu clair au bleu foncé selon la force du vent, **angles peu
  rentables en trait fin**, zones sans mesure en pointillé, plage de vents réglable, **zoom** (molette, glisser, pincement)
- ✅ **Tableau** modifiable, ajout et retrait d'angles et de vents ; les vitesses **plus basses que par
  vent plus faible** (avant le maximum de la ligne) sont signalées, et lissées une par une si vous le voulez
- ✅ **Comparer deux polaires** : une autre polaire du bateau superposée en tirets, écart affiché sous
  chaque case du tableau
- ✅ **Meilleurs angles** au près et au portant par force de vent, calculés sur la courbe tracée
- ✅ **Impression et PDF** par le navigateur
- ✅ Français / anglais, thème clair / sombre, **aide intégrée**
- ✅ **Icône** dans l'onglet du navigateur ; sur tablette ou téléphone, « Ajouter à l'écran
  d'accueil » crée un raccourci qui s'ouvre en plein écran, sans barre d'adresse

## 📦 Installation

### Binaires pré-compilés

Sur la page [Releases](https://github.com/ozolli/polar_doctor/releases) :
- 🐧 **Linux x86_64** et **Linux ARM64** (Raspberry Pi)
- 🪟 **Windows x64** (exécutable + DLL, rien à installer)

### Depuis les sources (Linux)

```bash
sudo apt install build-essential pkg-config libglib2.0-dev libsqlite3-dev
git clone https://github.com/ozolli/polar_doctor.git && cd polar_doctor
make
./polar_doctor_web ~/MonBateau          # puis http://localhost:8081
```

Windows (MSYS2) et autres distributions : voir **[BUILD.md](BUILD.md)**.

### En service (démarrage automatique, accès depuis le réseau)

```bash
make                                      # en utilisateur normal
sudo make install                         # binaire + service systemd pour cet utilisateur
sudo nano /etc/default/polar_doctor_web   # WEB_AUTH=utilisateur:motdepasse
sudo systemctl enable --now polar_doctor_web
```

Puis `http://<ordinateur-de-bord>:8081` depuis n'importe quel appareil du réseau. Le service
rouvre automatiquement le dernier bateau utilisé.

## 🚀 Lancer à la main

```
polar_doctor_web [dossier-bateau | fichier.pol] [--port N] [--bind ADDR] [--config FICHIER] [--allow-anonymous] [--trust-ip IP,...]
```

| Option | Rôle |
|--------|------|
| *dossier-bateau* | bateau ouvert au démarrage (sinon `POLAR_DOCTOR_BOAT`, sinon le plus récent) |
| `--port N` | port d'écoute (défaut **8081**) |
| `--bind ADDR` | adresse d'écoute (défaut `127.0.0.1` ; `0.0.0.0` = accessible depuis le réseau) |
| `--config FICHIER` | fichier de réglages (défaut `web.conf`, voir [Où mettre le mot de passe ?](#où-mettre-le-mot-de-passe-)) |
| `--allow-anonymous` | autorise l'écoute réseau **sans** mot de passe (déconseillé) |
| `--trust-ip IP,...` | adresses IPv4 admises **sans** mot de passe, avec tous les droits (écran du bord sans clavier, voir ci-dessous) |

## 🔐 Accès et sécurité

L'interface **écrit** des fichiers (polaires, `boat.cfg`), crée des dossiers, lit des fichiers
du serveur et en reçoit (import depuis le navigateur : dossier temporaire privé, 1 Gio par
fichier, effacés après lecture ; rien n'est écrit avant contrôle d'accès). Donc :
- en local (`127.0.0.1`, le défaut), pas de mot de passe ;
- sur le réseau (`--bind 0.0.0.0`), **mot de passe obligatoire** : le serveur refuse de démarrer
  sans lui (sauf `--allow-anonymous`) ;
- connexion par **page web** (pas de popup) : un cookie `HttpOnly`, `SameSite=Strict`, valable
  1 an par appareil. Changer le mot de passe déconnecte tous les appareils ;
- `curl -u utilisateur:motdepasse` reste accepté pour les scripts ;
- l'API refuse les requêtes venues d'un **autre site** ouvert dans le navigateur (CSRF : en-têtes
  `Sec-Fetch-Site` / `Origin`) ; sans mot de passe, elle n'accepte que les adresses IP,
  `localhost` et les noms locaux (sans point, `.local`, `.lan`, `.home.arpa`, `.internal`), contre
  le *DNS rebinding*. Derrière un proxy inverse avec un nom de domaine public, poser un mot de passe ;
- **écran sans clavier** (traceur de cartes du bord, par exemple) : `WEB_TRUST_IP=10.3.0.20`
  (plusieurs adresses séparées par des virgules) l'admet **sans mot de passe, avec tous les
  droits**. La confiance repose sur l'adresse seule : à réserver à un appareil à adresse fixe
  (bail DHCP statique) sur un réseau maîtrisé. Seuls les noms d'hôte locaux sont acceptés
  (contre le *DNS rebinding*), et les requêtes venues d'un autre site restent refusées.

### Où mettre le mot de passe ?

Toujours sous la forme `WEB_AUTH=utilisateur:motdepasse`, **jamais sur la ligne de commande**.

**Windows** — dans le fichier **`%LOCALAPPDATA%\polar_doctor\web.conf`**. Au premier lancement,
le serveur le crée, tout commenté, et affiche son chemin. Pour l'ouvrir : touche Windows + R,
`notepad %LOCALAPPDATA%\polar_doctor\web.conf`, puis enlever le `#` des lignes utiles :

```ini
WEB_AUTH=moi:MonMotDePasse
BIND=0.0.0.0
```

Relancer `polar_doctor_web.exe` : il écoute sur le réseau avec ce mot de passe. Le dossier
`%LOCALAPPDATA%` n'est accessible qu'à votre compte (et aux administrateurs). Au premier lancement réseau, le
pare-feu Windows demande d'autoriser le programme.

**Linux, en service systemd** — dans **`/etc/default/polar_doctor_web`** (créé par
`sudo make install`, ou copié depuis `polar_doctor_web.default` de l'archive), lisible par root
seul. Le service écoute déjà sur le réseau :

```bash
sudo nano /etc/default/polar_doctor_web     # WEB_AUTH=moi:MonMotDePasse
sudo systemctl restart polar_doctor_web
```

**Linux, lancé à la main** — dans **`~/.config/polar_doctor/web.conf`** (même format que sous
Windows, à créer, `chmod 600` exigé : le serveur refuse un fichier lisible par d'autres).

Autres possibilités, sur les deux systèmes : `--config FICHIER` pour un autre emplacement, ou la
variable d'environnement `WEB_AUTH`. En cas de réglages multiples, l'ordre de priorité est
**ligne de commande > variable d'environnement > `web.conf`**.

| Clé de `web.conf` | Rôle | Défaut |
|-------------------|------|--------|
| `WEB_AUTH` | `utilisateur:motdepasse` (obligatoire hors `127.0.0.1`) | — |
| `BIND` | adresse d'écoute (`0.0.0.0` = réseau) | `127.0.0.1` |
| `PORT` | port d'écoute | `8081` |
| `POLAR_DOCTOR_BOAT` | bateau ouvert au démarrage | le plus récent |
| `WEB_TRUST_IP` | adresses IPv4 admises sans mot de passe, séparées par des virgules | — |

## ⚙️ Fichiers de configuration

| Fichier | Emplacement | Rôle |
|---------|-------------|------|
| `web.conf` | Linux : `~/.config/polar_doctor/web.conf`<br>Windows : `%LOCALAPPDATA%\polar_doctor\web.conf` | réglages du serveur : mot de passe, adresse, port, bateau (voir ci-dessus). Créé commenté au premier lancement sous Windows ; à créer sous Linux (`chmod 600`) |
| `polar_doctor_web` | Linux : `/etc/default/polar_doctor_web` | réglages du **service systemd** (mêmes clés), root 0600. Créé par `sudo make install` |
| `web_secret` | même dossier que `web.conf` | clé des cookies de connexion, créée automatiquement. **Le supprimer déconnecte tous les appareils** |
| `recent_boats` | même dossier que `web.conf` | les 8 derniers bateaux ouverts, un chemin par ligne. Le premier est rouvert au démarrage |
| `boat.cfg` | dans le **dossier du bateau** | nom, inventaire des voiles, états de mer, mots-clés moteur, polaires et leurs critères. Édité par la page **Bateau** |
| `*.pol` | dans le **dossier du bateau** | les polaires (format ci-dessous) ; `<nom>.pol` pour chaque polaire définie dans `boat.cfg` |
| `versions/` | dans le **dossier du bateau** | copies des polaires avant chaque changement (`<nom>__<date>_<heure>__<cause>.pol`), jamais effacées par le programme |

Le service systemd tourne sous votre utilisateur : ses `web_secret` et `recent_boats` sont
donc dans votre `~/.config/polar_doctor/`. S'il existe aussi un `web.conf`, les valeurs de
`/etc/default/polar_doctor_web` passent devant (variables d'environnement et ligne de commande
du service).

### `boat.cfg`

Format INI, écrit par la page *Bateau* mais modifiable à la main (les lignes `#` ou `;` sont
des commentaires, perdus si on enregistre ensuite depuis la page) :

```ini
[boat]
name = O3

[mainsail]
GV
1R
2R

[headsails]
J1
J3
Code0

[seastates]
Calme
Belle
Agitée

[engine]
moteur = Moteur
charge = Charge

[polars]
Pres = mains: GV, 1R, 2R ; heads: J1, J3 ; seas: *
Portant = mains: GV, 1R ; heads: Code0 ; seas: *
Croisiere = mains: * ; heads: * ; seas: * ; pct: 65
```

- `[mainsail]`, `[headsails]`, `[seastates]` : un terme par ligne. Sans `[seastates]`,
  l'échelle **Douglas** est utilisée.
- `[engine]` : mots-clés cherchés dans le **commentaire VDR** — `moteur` exclut les points,
  `charge` (moteur débrayé) les garde. Sans capteur de régime, le mode moteur dure jusqu'au
  prochain commentaire qui cite une voile ou `charge`.
- `[polars]` : `<nom> = mains: … ; heads: … ; seas: …`, `*` = tous. Chaque polaire est le
  fichier `<nom>.pol` du dossier. `pct: 65` (facultatif, 50 à 95) donne à la polaire son propre
  percentile ; sans lui, c'est le réglage général (en bas de la page Bateau).

En mer, chaque mesure alimente **toutes** les polaires dont les critères correspondent à
l'état courant (grand-voile, voile d'avant, mer), sans distinction de majuscules.

## 📊 Format des fichiers

### Fichiers NMEA

| Phrase | Rôle |
|--------|------|
| **MWV** (réf. `T`) | vent vrai, rapporté à l'eau — *prioritaire*. Le vent **apparent** (réf. `R`) est ignoré |
| **MWD** + **HDT / HDG** | vent vrai rapporté au fond + cap : TWA = TWD − cap (repli si pas de `MWV,T`). `HDG` est un cap magnétique, corrigé de la déclinaison (lue dans `HDG` ou `RMC`) |
| **VHW** | vitesse surface (STW) — *requise* |
| **RMC, VTG, VBW, RMA, OSD** | vitesse fond (SOG), lue si présente pour débruiter le STW |

Les angles `MWV` (0–360° depuis l'étrave) sont repliés sur 0–180° : les deux bords comptent.
Unités de vent reconnues : **nœuds (`N`)**, **m/s (`M`)**, **km/h (`K`)**.

```
$IIMWV,315.0,T,12.3,N,A*XX        vent vrai 45° bâbord, 12,3 nœuds
$IIVHW,,T,,M,5.8,N,,K*XX          STW 5,8 nœuds
$GPRMC,123519,A,4807.038,N,01131.000,E,5.9,084.4,230394,,,A*XX
```

### Fichiers et flux NMEA 2000 (YDRAW)

Une trame CAN par ligne, au format texte Yacht Devices : `hh:mm:ss.ddd R <ID 29 bits> <octets>`.
C'est ce que publient n2k-mux (TCP 2700) et les passerelles/enregistreurs Yacht Devices.

| PGN | Rôle |
|-----|------|
| **130306** Wind Data | vent vrai **rapporté à l'eau** (réf. 4) prioritaire ; vent vrai fond (réf. 3, ou réf. 0 + cap) en repli ; apparent ignoré |
| **128259** Speed | vitesse surface (STW) — *requise* |
| **129026** COG & SOG | vitesse fond (SOG), pour débruiter le STW |
| **127250** Vessel Heading | cap vrai (ou magnétique + variation), pour la réf. 0 |

```
09:30:59.677 R 09FD0205 FF 73 04 B8 BD FC FF FF     vent vrai/eau 11,4 m/s, 278°
09:30:59.677 R 09F50305 FF A6 03 FF FF 00 FF FF     STW 9,34 m/s
```

### Passerelle série Actisense NGX-1 / NGT-1

Source live **Actisense NGX-1 (série)** : polar_doctor lit la passerelle directement, sans
canboat ni n2k-mux, avec le même protocole que `actisense-serial` de canboat (messages N2K
`0x93`, commande « tous les PGN » envoyée à l'ouverture puis toutes les 20 s).

- La passerelle doit être en mode **Transfer** (N2K brut), pas Convert — réglage par Actisense
  Toolkit.
- Adresse : le port série, suivi de `@débit` si besoin (défaut **115200**, sortie d'usine ;
  230400 conseillé sur un bus chargé) :
  - Linux : `/dev/ttyUSB0`, ou mieux `/dev/serial/by-id/usb-Actisense_…` (nom stable). L'utilisateur
    du serveur doit être dans le groupe **`dialout`** (`sudo usermod -aG dialout $USER`, puis
    se reconnecter / redémarrer le service) ;
  - Windows : `COM3` (voir le Gestionnaire de périphériques).
- Un port série ne s'ouvre qu'une fois : si **n2k-mux** utilise déjà la passerelle, lire plutôt son
  port **2700** (YDRAW). n2k-mux arbitre en plus les sources en double sur le bus, ce que
  polar_doctor ne fait pas.

### Fichiers VDR (qtVlm)

Base SQLite, table `VDR` : `TWA`, `TWS`, `STW` ; optionnellement `SOG` (débruitage), `RPM` (filtre
moteur) et `COMMENT` (mot-clé `Charge` = moteur débrayé, données conservées).

### Fichiers polaires (.pol)

Tableau à point-virgule. La première colonne après `TWA\TWS` est une **colonne sentinelle TWS 0**
(toujours présente, jamais affichée) :

```
TWA\TWS;0;6;8;10;12
45;0.00;4.80;5.90;6.70;7.10
60;0.00;5.20;6.40;7.30;7.80
90;0.00;5.60;6.90;7.80;8.40
```

## 🔧 Architecture

```
libpolar.h / libpolar.c   cœur métier : types, constantes, globals (glib + sqlite, sans UI)
import.c                  NMEA / VDR, lissage, débruitage STW/SOG, filtre moteur, agrégation
polar_data.c              modèle de polaire : .pol, interpolation, VMG
boat_config.c             bateau : inventaire, polaires, boat.cfg (INI), bateaux récents
web/server.c              serveur HTTP (mono-processus, boucle poll()), API JSON, capture live,
                          versions des polaires, authentification
web/ui/                   interface (HTML, CSS, JS, textes FR/EN, aide), embarquée dans le binaire :
                          `make` l'assemble dans web/page.h
web/polar_doctor_web.*    service systemd et réglages (/etc/default)
web/icons/                icône (SVG source, PNG, .ico) ; make_icons.py régénère tout, y compris
                          web/icons.h (icônes embarquées) — Firefox, Pillow et numpy requis
```

Aucune dépendance graphique : **glib** et **sqlite3** seulement.

## 🧪 Données de test

Le dossier `Test/` contient des bases VDR de traversées (`Horta-SantaCruz.db`,
`SantaCruz-Mindelo.db`), `Comments.db` (colonnes `COMMENT`/`RPM`), un log NMEA réel
(`Hakefjord.nmea`) et un enregistrement NMEA 2000 YDRAW du simulateur n2k-mux
(`n2k-mux-sim.ydraw`). `make test` lance les tests unitaires.

## 🐛 Signalement de bugs

Ouvrir une issue sur GitHub avec le système, les étapes pour reproduire, les messages
d'erreur et, si possible, un fichier de données.

## 📄 Licence

MIT — voir le fichier [LICENSE](LICENSE).

## 🙏 Remerciements

- **GLib** et **SQLite**
- **qtVlm** — format VDR
- Tous les navigateurs qui ont contribué des données de test

---

**Bon vent ! ⛵**
