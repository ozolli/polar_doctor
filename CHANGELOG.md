# Changelog - Polar Doctor

Toutes les modifications notables du projet seront documentées dans ce fichier.

## [2.9.0] - 2026-12-30

### Modifié
- 🧭 **Interface refaite autour de ce que vous voulez faire** : *Accueil*, *Polaire*, *Enregistrer en mer*,
  *Importer*, *Bateau*, au lieu de quatre onglets et cinq cartes. Toutes les fonctions sont conservées ; les
  réglages d'expert sont repliés. Percentile et durée minimale par case passent dans la page *Bateau*.
- **Accueil** : les tâches, le dernier changement et de quoi le défaire, la mise en route ; pendant un enregistrement,
  votre vitesse et celle à viser.
- **À quelle vitesse aller ?** remplace le mode dynamique : force et angle du vent, vitesse attendue, vent
  apparent, meilleurs angles, sans rien activer. Pendant un enregistrement, il suit le vent du moment. L'angle
  se règle aussi en tournant la ligne corail du diagramme, à la souris ou au doigt ; en mer, cela ne fige que l'angle. Sans mesure à cet angle, il propose d'autres
  polaires du bateau, sans jamais en changer de lui-même. Le survol donne la vitesse partout sur le diagramme.
- **Diagramme** : bleu clair à bleu foncé selon la force du vent, inscrite sur chaque courbe, au lieu de douze
  couleurs à chercher dans une légende. Les angles peu rentables passent du **rouge au trait fin** ; plus de 25° sans mesure, en
  **pointillé**. Il s'arrête à 20 nœuds de vent au départ ; « Afficher tous les vents » montre le reste.
- **Meilleurs angles** : « non déterminé » quand les mesures s'arrêtent avant le meilleur angle, au lieu de donner
  le dernier angle mesuré comme s'il était le meilleur.
- **Comparaison** : tirets pour le vent choisi seulement (une case les remet pour tous les vents) ; valeurs aussi
  dans les meilleurs angles.
- **Vitesses plus basses que par vent plus faible** : signalées dans le Tableau seulement, et lissées case par
  case, avec la valeur proposée, au lieu de toutes d'un coup.
- **Enregistrer en mer** : une phrase dit si tout fonctionne et, sinon, quoi faire ; les voiles se choisissent
  en un clic, avec les polaires qui reçoivent les mesures ; votre vitesse et celle à viser en grand ; le
  pourcentage de la cible porte sur la moyenne de la dernière minute, et nomme la polaire utilisée.
- **Importer** : deux questions, quels fichiers et où ajouter les mesures. Un bateau à plusieurs polaires
  peut désormais en compléter **une seule**, et une nouvelle polaire se nomme dès l'import.
- Un import sans mesure exploitable ne réécrit plus le fichier, et la page en donne la cause.
- Import et enregistrement en mer refusés tant qu'aucun bateau n'est ouvert (la polaire partait dans le dossier
  courant du serveur).

### Compilation
- Windows : environnement MSYS2 **UCRT64** au lieu de MINGW64, que MSYS2 abandonne (`glib2` n'y est plus).

### Corrigé
- Une page restée ouverte sur un bateau ne peut plus écrire dans celui qu'un autre appareil vient d'ouvrir
  (`boat.cfg`, polaires) : refusé, rien n'est changé.
- Plus de vitesse à viser au moteur, ni de chiffres figés quand l'ordinateur de bord ne répond plus.
- Fin d'enregistrement : « Mesures ajoutées » seulement si une case a été calculée ; dit aussi quand l'enregistrement
  a été terminé depuis un autre appareil.

### Ajouté
- ↩️ **Annuler** : la polaire est copiée avant chaque changement (tableau, import, enregistrement en mer) dans le
  sous-dossier `versions/` du bateau. **Revenir en arrière** les liste et les rétablit ; l'Accueil
  propose de défaire le dernier changement, même des jours après.
- **Voiles indiquées à l'import** : pour un journal sans commentaires, les mêmes voiles pour tout le fichier.
- **Renommer** une polaire : le fichier et ses versions précédentes suivent.
- **Ajouter** une polaire .pol existante, **télécharger** la polaire affichée, **retirer** une polaire
  (récupérable) depuis la page.
- Avertissements avant de perdre des modifications non enregistrées.

### Interne
- La page est dans `web/ui/` au lieu de chaînes C ; `make` l'assemble dans `web/page.h`.
- `docs/manual/captures.py` refait toutes les captures des manuels.

## [2.8.0] - 2026-12-26

### Corrigé
- `--port` invalide (`abc`, `99999`) : refusé avec un message, au lieu d'écouter sur un autre port
  sans le dire. Même contrôle pour le port d'écoute UDP du live.
- YDRAW : une heure aberrante est ignorée (débordement d'entier trouvé par fuzzing).
- 💾 **Capture perdue après un échec d'écriture** : si les polaires ne pouvaient pas être écrites à l'arrêt
  (disque plein, support débranché), le Démarrer suivant effaçait les mesures. Elles sont gardées ;
  Démarrer réessaie d'abord de les écrire et ne repart que si c'est fait. Retirer ou renommer une polaire
  dont les mesures ne peuvent pas être écrites est refusé ; ouvrir un autre bateau les abandonne, et le dit.
- 🔇 **Source live muette** : une passerelle éteinte ou un Wi-Fi coupé laissait la carte Live afficher une
  capture normale et le dernier point reçu. Elle signale « aucune donnée reçue depuis N s ».
- 🔌 **Adaptateur série débranché** : la capture continue et reprend toute seule quand il est rebranché sous le
  même nom de port, au lieu de s'arrêter. Sous Linux, préférer `/dev/serial/by-id/…`, qui ne change pas.
- 🔌 **Reconnexion TCP** : quand la source TCP se ferme (redémarrage de n2k-mux, Wi-Fi coupé) ou reste
  muette 30 s, la capture continue et la connexion est rétablie toute seule, au lieu d'attendre un nouveau
  Démarrer. Les points déjà captés sont enregistrés dès la coupure.
- 🐌 **Client lent** : un appareil qui envoyait sa requête au compte-gouttes gelait la page et la
  capture live sans limite. Une requête doit être complète en 3 s (13 s avec son contenu, hors envoi de
  fichiers).
- 💾 **Percentile et durée minimale oubliés** : ces deux réglages de l'onglet Données revenaient à P90 et
  5 min à chaque redémarrage du serveur, et la capture suivante réécrivait les polaires avec. Ils
  sont conservés.
- 💾 **Live après un redémarrage** : la dernière source, son adresse et le bouton Moteur sont conservés. La
  voilure et l'état de mer sont à indiquer de nouveau : la page le signale, au lieu d'afficher l'ancienne
  voilure alors que les points n'allaient plus à ses polaires. Bouton Moteur enfoncé : la carte Live dit
  que les points sont ignorés.
- 🧭 **Compas muet, vent tombé** : quand la TWA vient du vent fond et du cap (MWD + HDT/HDG), un
  compas qui se taisait laissait calculer des TWA fausses sur le dernier cap reçu ; une MWD à 0 nœud
  gardait la force de vent précédente. Ces mesures ne donnent plus de point.
- ⚖️ **Polaires fines presque figées** : lors d'une mise à jour (import ou live), une polaire au degré
  ou au nœud pesait jusqu'à dix fois trop face aux mesures ; une case fausse ne cédait qu'après des
  heures au lieu de 8 à 19 minutes.

## [2.7.0] - 2026-12-22

### Ajouté
- 🖥️ **Écran du bord sans clavier** : `--trust-ip IP,...` (ou `WEB_TRUST_IP` dans
  l'environnement, `/etc/default/polar_doctor_web` ou `web.conf`) admet ces adresses IPv4 sans
  mot de passe, avec tous les droits, pour un traceur de cartes qui ne peut pas taper le mot de
  passe. Seulement sous un nom d'hôte local (contre le *DNS rebinding*) ; les requêtes d'un autre
  site restent refusées. Même règle que n2k-mux-web.
- 💾 **Capture live enregistrée toutes les 10 minutes** s'il y a de nouvelles mesures : une coupure
  de courant ne perd que les dernières minutes (et les cases encore sous la durée minimale). La
  carte Live affiche l'heure du dernier enregistrement ; un échec d'écriture est signalé, puis
  réessayé. Le résultat est le même qu'avec un seul enregistrement à l'arrêt.

### Corrigé
- 💾 **Capture live perdue** dans trois cas : arrêt ou redémarrage du service (et extinction du PC)
  en pleine capture, **Démarrer** pressé depuis un deuxième appareil, échec d'écriture passé sous
  silence. La capture est enregistrée avant l'arrêt et avant tout redémarrage ; la page rejoint une
  capture déjà lancée ; une écriture impossible est signalée.
- 🗂️ **Mesures écrites dans la mauvaise polaire** : ouvrir un autre bateau pendant la capture
  versait les points dans les `.pol` du même nom de ce bateau, et retirer une polaire dans l'onglet
  Bateau décalait les suivantes. La capture est enregistrée dans le bateau quitté, et chaque
  grille suit sa polaire par son nom.
- ✏️ **Enregistrer (onglet Données) écrasait** la polaire choisie entre-temps sur un autre appareil,
  ou les mesures d'une capture qui venait de finir (la page gardait l'ancienne version). La page
  se met à jour en fin de capture, enregistre la polaire qu'elle affiche, et demande confirmation
  si le fichier a changé depuis.
- 📐 **Polaires fines amputées** : un `.pol` de plus de 37 angles (pas de 1° ou 2,5°) perdait les
  suivants dès « Mettre à jour ». Tous les angles de 0 à 180° et 99 vents sont gardés.
- 📊 **`.pol` de tableur** : une case vide décalait toutes les vitesses de la ligne, et `5,2` était lu
  5. Virgule décimale acceptée aussi dans le tableau de l'onglet Données. Changer de langue n'y
  efface plus les modifications en cours.
- 💥 **Trame aberrante** : un angle `nan` plantait le serveur, une direction de vent démesurée le
  bloquait. Un vent marqué invalide (`MWV` statut `V`) est ignoré.
- 🧊 **Page et capture figées 5 s** quand le navigateur ouvre une connexion d'avance sans s'en servir.
- ⚙️ **Mot-clé « Moteur »** des commentaires VDR sans effet sur un bateau sans capteur de régime
  (qtVlm écrit alors `RPM = 0` partout) ; « Très forte » rangé en « Forte », « Très grosse » en
  « Grosse ».
- 📄 `boat.cfg` : une polaire qui cite un long inventaire (ligne de plus de 255 octets) perdait ses
  derniers critères et son percentile ; deux polaires du même nom sont refusées.
- 📡 UDP : trames envoyées sans fin de ligne reconnues.
- 🔒 HTTP Basic : même blocage de 30 s après 5 échecs que la page de connexion.
- 📥 **Import ou correction du tableau pendant une capture** : conservés à l'arrêt, sauf dans les
  cases que la capture mesure elle-même. La plage de vents choisie dans le diagramme ne se
  réinitialise plus quand la même polaire est relue.

### Interne
- Écritures (`.pol`, `boat.cfg`, bateaux récents) toutes atomiques : une coupure de courant laisse
  l'ancien fichier entier.
- Réponses JSON construites sans tampon de taille fixe ; routage et paramètres d'URL unifiés ;
  code mort retiré (`pmax`/`cmax`, `replace_file`). Nouvelle suite `tests/test_robust.c`.

## [2.6.0] - 2026-12-15

### Ajouté
- 📤 **Import depuis l'appareil qui affiche la page** : bouton « Choisir des fichiers… » (fenêtre
  de sélection du poste client, local ou distant, sélection multiple) et glisser-déposer sur le
  cadre Import ; liste et taille totale, ✕ pour vider. Envoi au moment de Créer / Mettre à jour,
  avec progression, puis lecture comme un chemin local ; les chemins tapés restent possibles et
  se combinent dans un même import. Serveur : `POST /api/upload`, écrit au fil de l'eau (jamais
  entier en mémoire) dans un dossier temporaire privé, après contrôle d'accès sur les en-têtes ;
  1 Gio par fichier ; fichiers effacés après lecture, ceux jamais importés au bout d'une heure ou
  à l'arrêt du serveur (SIGTERM/SIGINT).

- 🖼️ **Icône** : une voile au pôle de sa demi-polaire, sur fond bleu (remplace l'icône GTK).
  Onglet du navigateur (`favicon.svg`, `favicon.ico`), raccourci d'écran d'accueil sur tablette et
  téléphone (`apple-touch-icon.png`, manifeste web : ouverture plein écran), exécutable Windows.
  Servis sans authentification (page de connexion comprise). Sources et générateur dans
  `web/icons/` (`make_icons.py`).

### Corrigé
- 🌐 Message d'import en anglais : « 2 fich. » devient « 2 files ».
- 💾 **Capture live interrompue par la source** (passerelle TCP fermée, adaptateur série
  débranché) : la capture s'arrêtait sans rien enregistrer, et le Démarrer suivant effaçait les
  points. Ce qui a été capté est maintenant enregistré comme à l'arrêt, et la carte Live le dit.
- 🧊 **Source TCP injoignable** : la tentative de connexion gelait tout le serveur (page comprise)
  jusqu'à deux minutes ; elle abandonne après 3 s.
- ⚓ **Live VDR** : mêmes filtres que l'import ; les lignes à l'arrêt (STW ou vent nul) et moteur
  en marche (colonne RPM) entraient dans la polaire.
- 🗂️ **Nouveau bateau sur un dossier existant** : son `boat.cfg` (inventaire, polaires) était
  écrasé par une config vide ; le dossier est maintenant simplement ouvert.
- ✂️ **Enregistrement tronqué** : un corps de requête trop gros ou coupé en route était traité tel
  quel, et pouvait remplacer la polaire par une polaire amputée ; il est refusé (413 / 400).
- 🛡️ **Requêtes d'un autre site** (CSRF) : sans mot de passe, n'importe quelle page ouverte dans le
  navigateur pouvait écraser la polaire ou arrêter le live par une simple requête vers
  `127.0.0.1:8081`. L'API refuse les requêtes d'une autre origine (`Sec-Fetch-Site`, `Origin`) et,
  sans mot de passe, les noms d'hôte publics (DNS rebinding). Les noms de polaires, de voiles et de
  dossiers sont échappés dans la page.
- 📄 **Polaires mal formées** : une valeur `nan`, `inf` ou négative dans un `.pol` (ou `?tws=nan`)
  produisait un JSON invalide et une page vide ; deux rangées au même TWA divisaient par zéro. La
  lecture est tolérante : valeurs illisibles = case vide, rangées triées, doublons ignorés.
  L'enregistrement réécrit le fichier au format normal.
- 🏷️ **Nom de polaire** devenant un nom de fichier : `../x` ou `a/b` écrivaient hors du dossier du
  bateau ; ces noms sont refusés à l'enregistrement de l'onglet Bateau, avec un message.
- 🔤 Live : l'avertissement « l'état ne correspond pas aux critères de la polaire affichée » affichait
  le message de l'import (clé de traduction en double).
- 🪟 Windows : chemins accentués (dossier du bateau, fichiers importés) illisibles par le cœur
  (`fopen` au lieu de `g_fopen`) ; `--bind localhost` refusé.

### Documentation
- Manuels FR/EN régénérés (34 et 32 pages) : cadre Import (fenêtre de sélection), icône en
  couverture, « Ajouter à l'écran d'accueil », requêtes d'un autre site refusées, Nouveau sur un
  dossier existant, enregistrement quand la source live se coupe.

### Interne
- Code mort retiré (progression GTK, champs et globales inutilisés) ; `PolarData` passe de 36 à
  12 Ko ; ensemencement d'une mise à jour par la lecture commune `load_polar_file`.

## [2.5.0] - 2026-12-15

### Ajouté
- 🔎 **Zoom du diagramme** : molette (autour du curseur, jusqu'à ×30) ou boutons + / − ; glisser pour
  se déplacer ; double-clic ou 1:1 pour revenir au diagramme entier ; pincement à deux doigts sur
  tablette. Zoomé, cercles à 1 puis 0,5 nœud, rayons à 5°, graduations replacées dans la vue. Le
  zoom est ancré dans les données : il est conservé quand la polaire, la plage TWS, la comparaison
  ou le live redessinent. Le mode dynamique lit le bon angle sous le curseur.

### Corrigé
- 📂 **Polaires ajoutées à la main** : un `.pol` copié (ou supprimé) dans le dossier du bateau
  pendant que le service tourne n'apparaissait qu'après avoir rouvert le bateau ; la liste est
  maintenant relue à chaque chargement de la page. Si la polaire affichée a disparu, la première
  de la liste est chargée.

### Documentation
- 📖 Manuels français et anglais : zoom décrit en section 8 avec une figure (zoom ×5 en
  comparaison avec CM50) ; captures du diagramme, du mode dynamique, de l'aide, du live et de la
  comparaison refaites (boutons + / −). Aide intégrée complétée.

## [2.4.0] - 2026-12-15

### Ajouté
- 🔍 **Comparer deux polaires** : menu « Comparer avec » (carte Bateau du diagramme) pour superposer
  en tirets une autre polaire du bateau, par exemple la polaire théorique et la polaire mise à
  jour. Elle est lue aux forces de vent de la polaire affichée (interpolée si les colonnes
  diffèrent, jamais au-delà de sa TWS maximale). Mode dynamique : courbe grise et vitesse rappelée
  dans la lecture. Onglet Données : écart sous chaque case dès 0,05 nœud (vert plus rapide, rouge
  plus lent), valeur comparée au survol. API `/api/compare?i=N`, `/api/curve?tws=X&i=N`.

### Documentation
- 📖 Manuels français et anglais : nouvelle section 8.3 « Comparer deux polaires » avec deux
  figures (diagramme et écarts de l'onglet Données) ; captures du diagramme, du mode dynamique,
  de l'aide et du live refaites (menu « Comparer avec »). Aide intégrée complétée.

## [2.3.1] - 2026-12-15

### Corrigé
- 📂 **`~/` dans les chemins** : l'import de fichiers, l'ouverture et la création d'un bateau et
  la source live VDR acceptent `~/…` (dossier personnel du compte qui fait tourner le serveur),
  les chemins entre guillemets, les blancs autour et les URI `file:///…` d'un copier-coller
  depuis un gestionnaire de fichiers. Avant, `~` était pris pour un nom de dossier.
- **Fichiers illisibles signalés** : l'import indique le nombre de fichiers absents ou
  illisibles et le premier d'entre eux ; si aucun n'a pu être lu, rien n'est écrit (avant :
  fichiers ignorés sans message).
- **Plus de fichier vide créé par erreur** : importer un `.db` inexistant créait une base vide de
  0 octet à cet endroit ; les VDR sont maintenant ouverts sans création. (Une première version
  de ce correctif les ouvrait en lecture seule, ce qui laissait des fichiers `.db-shm` et
  `.db-wal` à côté de chaque VDR importé ; ils disparaissent au prochain import.)
- 🔀 **« Mettre à jour » alimente toutes les polaires du bateau** : quand la polaire sélectionnée
  est une des définitions du bateau, l'import range chaque point dans toutes les polaires dont
  les critères correspondent (voiles/mer lues dans les commentaires VDR ; un log NMEA/YDRAW
  n'alimente que les polaires sans critère), chacune repartant de son fichier et calculée à son
  percentile, comme la capture live. C'était le comportement de la version GTK (1.x), perdu en
  2.0 : seule la polaire sélectionnée était mise à jour, et une polaire typique « Croisière »
  restait vide après un import fait sur la polaire P90. Le message d'import liste chaque polaire
  mise à jour. Une polaire hors définitions (théorique, import horodaté) est mise à jour seule.
- 🌐 **Textes d'exemple traduits** : en anglais, les champs « Nom », dossier du bateau et liste
  d'import affichaient leur texte d'exemple en français.
- 📈 **Diagramme vide après un import** : un import, un changement de polaire ou une mise à jour
  live fait depuis un autre onglet redessinait le diagramme masqué à la taille 0 ; il restait
  vide au retour sur l'onglet Diagramme jusqu'au rechargement de la page. Il est maintenant
  redessiné à chaque retour sur l'onglet.

### Documentation
- 📖 Manuels français et anglais : chemins `~/` (section 6), mise à jour de toutes les polaires
  du bateau (5.3, 6.2, 6.3), captures de l'onglet Données et de la vue diagramme refaites.

## [2.3.0] - 2026-12-15

### Documentation
- 📖 Manuels français et anglais mis à jour : polaire typique (sections 5.3, 6.3, 12.5, 14.1),
  angles VMG calculés sur la courbe (8, 8.2), captures d'écran refaites.

### Ajouté
- 🧭 **Polaire typique** : chaque polaire du bateau peut avoir son propre percentile (onglet
  Bateau, `pct: 65` dans la section `[polars]` de `boat.cfg`). Une polaire « Croisière » à P65
  (la vitesse dépassée un tiers du temps, la valeur retenue par le polarrecorder d'AvNav) aux
  mêmes critères qu'une polaire P90 apprend en même temps qu'elle en live, chacune à son
  percentile et ensemencée par son propre fichier. « Mettre à jour » respecte ce percentile ; le
  sélecteur de l'onglet Données est alors verrouillé. Le réglage global va désormais de P50 à P95.

### Modifié
- 📐 **Angles VMG calculés sur la courbe tracée** : le diagramme, le tableau VMG et le mode
  dynamique partagent une seule courbe par force de vent, une interpolation cubique monotone de
  la vitesse en fonction de l'angle (PCHIP, Fritsch-Carlson). Entre deux angles du tableau, elle
  ne dépasse jamais les valeurs voisines : aucune vitesse n'est inventée. L'angle optimal n'est
  plus collé aux angles du tableau (45°, 150°…) par l'interpolation linéaire, et la limite
  rouge du diagramme tombe exactement sur le point tangent. Sur les polaires de test, l'angle
  bouge de 0 à 4° pour une VMG qui change de moins de 1 %.
- La courbe ne descend plus vers zéro entre la ligne 0° et le premier angle mesuré : l'optimum
  de près n'est plus cherché là où il n'y a pas de mesure.
- Entre deux forces de vent (mode dynamique), un angle vide dans l'une des deux colonnes n'est
  plus interpolé vers zéro : il est absent de la courbe.

### Supprimé
- Fonction `tws_palette_color()`, restée de l'interface GTK (la palette est dans la page).

## [2.2.0] - 2026-12-15

Revue de l'élaboration des polaires au regard des pratiques publiées (plugins Signal K et AvNav,
Polar Lab, Expedition, ORC) et de vrais enregistrements VDR. Les polaires produites changent :
elles décrivent la vitesse **tenue** du bateau, et non plus ses pointes.

### Documentation
- 📖 Manuels français et anglais mis à jour (29 et 27 pages), nouvelles captures d'écran.

### Ajouté
- 🟧 **Creux signalés dans l'onglet Données** : une case plus basse qu'une case de vent plus
  faible de la même ligne, avant le maximum de la ligne, est mise en orange (presque toujours
  un manque de données). **Combler les creux** les remplace par une interpolation entre les
  cases qui les encadrent, la méthode de la Junk Rig Association ; une baisse après le maximum
  (brise, toile réduite) est laissée. Rien n'est automatique ni enregistré sans « Enregistrer ».
- 🌬️ **Vent ramené à 10 m** : avec la hauteur de l'anémomètre réglée dans l'onglet Bateau
  (`wind_height` dans `boat.cfg`), le vent mesuré en tête de mât est ramené à 10 m, la hauteur
  de référence des polaires ORC et des fichiers GRIB : V10 = V × (10 / h)^a, la formule
  d'Expedition, exposant a = 0,11 par défaut (mesuré sur mer, Hsu et al. 1994 / NOAA ;
  Expedition indique 0,11 à 0,14), réglable. Appliqué aux mesures (live, VDR, NMEA, YDRAW),
  jamais aux valeurs d'une polaire existante. Désactivé par défaut (hauteur 0).
- ⚙️ **Moteur détecté automatiquement** en live et à l'import NMEA/YDRAW : phrase `RPM`
  (source moteur) en NMEA 0183, PGN 127488 (régime) en NMEA 2000. Au-delà de 100 tr/min, les
  points et la minute en cours sont écartés, sauf si l'inverseur est signalé au neutre (PGN
  127493 : moteur qui tourne pour charger les batteries). Jusqu'à 4 moteurs suivis (catamaran) ;
  le régime de l'arbre est ignoré (hélice libre à la voile). La carte Live affiche « moteur
  détecté » avec le régime ; le bouton Moteur reste disponible si le régime n'arrive pas.
- ⚖️ **Comparaison bâbord / tribord** : chaque point garde son bord ; pour chaque case qui a
  la durée minimale de mesures **des deux bords**, le P90 tribord est comparé au P90 bâbord.
  Le bilan (écart médian, cases à plus de 0,5 nœud, pire case) s'affiche après un import, et
  dans la carte Live quand l'écart médian dépasse 0,3 nœud. Un écart systématique trahit souvent
  un défaut d'étalonnage de l'angle du vent (upwash) ou un loch décentré.

### Modifié
- 🗺️ **Mise à jour sur la grille d'origine.** « Mettre à jour » et l'arrêt d'une capture live
  repartent de la polaire existante telle quelle : ses colonnes (25, 35 nœuds…), ses angles
  (52°…), sa colonne de tempête à zéro et ses valeurs sont conservés partout où il n'y a pas
  5 minutes de nouvelles mesures ; seules les cases nouvellement mesurées changent, et des
  colonnes ou lignes sont ajoutées là où la grille n'en avait pas. Avant, tout était recalé
  sur la grille de 2 nœuds × 5° (25 → 26 nœuds, 52° → 50°) et les zéros voulus étaient perdus.
- 🕳️ **Cases vides** : un trou entre deux cases connues est interpolé (le long du vent, puis
  de l'angle) au lieu d'être écrit `0.00`, que les logiciels de routage lisent comme « bateau
  arrêté ». Au-delà de la dernière case connue, rien n'est inventé. Le message d'import donne le
  bilan : cases mesurées, reprises, interpolées, vides.
- ⛔ **Ligne 0° toujours écrite, à zéro** (vent debout), pour que le routage ne prolonge pas
  la vitesse du premier angle mesuré dans le lit du vent.
- 📏 **Durée minimale par case : 5 minutes de navigation tenue** (au lieu de 3 points, qui
  pouvaient représenter 3 secondes). Réglable de 1 à 10 minutes dans l'onglet Données, à côté
  du percentile. Le percentile est désormais **pondéré par la durée** que représente chaque
  point (10 s pour un point tenu, une minute pour un VDR à une ligne par minute).
- 🔁 **Mise à jour d'une polaire** : une case existante garde sa valeur tant que les nouvelles
  mesures n'atteignent pas la durée minimale ; ensuite, si elles sont meilleures elle monte, si
  elles sont moins bonnes elle descend progressivement entre ~8 et ~19 minutes de mesures (avant :
  la valeur existante comptait pour 5 points et était oubliée en moins d'une minute de NMEA).
- 📉 **Vitesse tenue plutôt que pointes de vitesse.** Chaque point de la polaire est
  désormais la **moyenne de la dernière minute**, un toutes les 10 s, en capture live comme
  à l'import (VDR horodatés, fichiers YDRAW, logs NMEA avec `RMC`). Une mesure instantanée
  porte les vagues et les surfs, et le P90 retenait ces pointes. Sur de vrais VDR (catamaran,
  portant sous A2), la polaire baisse de **0,66 nœud en médiane**, jusqu'à 4 nœuds dans les
  cases de surf. La minute qui suit un virement, un empannage, un changement de voilure ou
  un trou de données n'est pas comptée. Au vent arrière, les bascules de la TWA autour de
  180° ne sont pas prises pour des empannages.
- Les VDR enregistrés à une ligne par minute (trop espacée pour moyenner) et les logs NMEA
  sans heure gardent l'ancien traitement.
- En live, le point courant affiché reste instantané ; la carte Live indique que le premier
  point arrive après une minute tenue.

### Corrigé
- 🐛 **Capture live depuis un VDR qtVlm : tous les points bâbord étaient perdus** (TWA
  négative rejetée). La valeur « absente » de qtVlm (-1 000 000) est aussi traitée
  explicitement, à l'import comme en live.
- 🐛 **« Mettre à jour » et l'arrêt d'une capture live remplaçaient la polaire au lieu de la
  compléter** quand elle était séparée par des points-virgules — le format que Polar Doctor
  écrit lui-même. L'ensemencement ne reconnaissait que les tabulations : la polaire existante
  était ignorée, et le fichier réécrit avec les seules nouvelles mesures.
- 🐛 **Plantage du serveur** dès que les mesures couvraient plus de ~30 nœuds de plage de vent
  (par exemple de 4 à 34 nœuds) : débordement au-delà de 16 colonnes. Une mise à jour ou un
  arrêt de capture live sur une polaire allant de 4 à 60 nœuds arrêtait le serveur, et la
  capture était perdue. Jusqu'à 40 colonnes sont désormais gérées, et l'affichage d'une
  polaire externe de plus de 16 colonnes ne perd plus les dernières.
- 🐛 Les colonnes de vent et les rangées d'angle sans aucune mesure ne sont plus écrites dans
  le `.pol` : remplies de zéros, elles faisaient croire aux logiciels de routage que le bateau
  s'arrête à ce vent ou à cet angle.
- 🐛 **Cap `HDG` pris pour un cap vrai** alors que c'est un cap magnétique : en l'absence de
  `MWV,T`, l'angle du vent était faux de la déclinaison. Il est maintenant corrigé de la
  déviation et de la déclinaison (lue dans `HDG` ou, à défaut, dans la `RMC`) ; sans
  déclinaison connue, le cap est ignoré. Même traitement pour le cap magnétique de `VHW`.
- 🐛 **Valeurs périmées** : une valeur reçue une fois restait valable indéfiniment. Un
  anémomètre en panne figeait le vent, combiné à chaque nouvelle vitesse ; un `MWV,T` vu une
  seule fois désactivait le vent fond jusqu'à la fin ; une SOG perdue restait utilisée.
  Désormais un point exige un vent **et** une vitesse surface reçus depuis le point précédent,
  le vent eau cède la place au vent fond s'il disparaît, et une SOG trop ancienne est ignorée.
  Effet secondaire : un point par mesure du loch au lieu d'un par phrase de vent ou de cap
  (sur 20 s de flux réel : 40 points au lieu de 332, polaire inchangée à 0,05 nœud près).
- 🐛 **Filtre du loch bloqué** : si la toute première mesure était aberrante (roue à aube
  bloquée), toutes les suivantes étaient rejetées. Une série de rejets cohérents entre eux
  recale maintenant le filtre ; les sauts erratiques restent rejetés.

## [2.1.4] - 2026-09-20

### Corrigé
- 📖 Manuels : le paragraphe sur les formats importables ne disait pas ce qu'il advient d'une
  passerelle Actisense (lue en direct, journaux binaires non importables).

## [2.1.3] - 2026-09-20

### Ajouté
- 📖 **Manuel PDF** en français et en anglais (`docs/manuel-fr.pdf`, `docs/manual-en.pdf`) :
  installation, réglages, prise en main, capture live, formats et dépannage, avec captures
  d'écran. Sources et harnais de capture dans `docs/manual/`.
- 📖 Les manuels sont joints aux releases et inclus dans chaque archive.

### Corrigé
- 🐛 **Capture live depuis l'interface** : l'adresse était transmise encodée (`:` → `%3A`,
  `/` → `%2F`) et n'était pas décodée par le serveur. Seules les sources UDP (port seul)
  fonctionnaient ; une adresse TCP `hôte:port`, un chemin VDR ou un port série échouaient.

## [2.1.2] - 2026-09-20

### Ajouté
- ✅ Capture live : la carte Live signale quand l'état (GV / voile d'avant / mer) ne correspond
  à aucune polaire, ou seulement à d'autres que celle affichée — le compteur restait à 0 sans
  explication.

## [2.1.1] - 2026-09-19

### Corrigé
- 🐛 Source VDR sous Windows : `vdr.db` proposé par défaut depuis le dossier `vdrs` de
  l'installation qtVlm (`%ProgramFiles%\qtVlm\vdrs`), s'il existe.

## [2.1.0] - 2026-09-19

### Ajouté
- ✅ **Lecture native du NMEA 2000** au format texte **YDRAW** (n2k-mux TCP 2700, passerelles
  et enregistreurs Yacht Devices), en capture live UDP/TCP comme en import de fichier ; le format
  (0183 ou YDRAW) est détecté ligne par ligne. PGN 130306 (vent vrai eau prioritaire, fond en
  repli, apparent ignoré), 128259 (STW), 129026 (SOG), 127250 (cap vrai, ou magnétique +
  variation).
- ✅ **Passerelle série Actisense NGX-1/NGT-1** en source live (Linux et Windows), sans canboat :
  protocole BST `0x93` (DLE STX/ETX, somme de contrôle), commande « tous les PGN » à l'ouverture
  et toutes les 20 s comme `actisense-serial`. Adresse `port[@débit]` (défaut 115200).
- ✅ Échec de démarrage du live (port absent, droits `dialout`, TCP refusé, VDR illisible) et
  perte de la source série affichés dans la carte Live.

### Corrigé
- 🐛 Source VDR : le chemin proposé était codé en dur (`/home/ozolli/…`). Il est maintenant
  `~/.qtVlm/vdrs/vdr.db` de l'utilisateur du serveur, proposé seulement si le fichier existe.
- 🐛 Windows : avertissements de compilation MinGW supprimés.

## [2.0.1] - 2026-09-19

### Ajouté
- ✅ **Fichier de réglages `web.conf`** (`WEB_AUTH`, `BIND`, `PORT`, `POLAR_DOCTOR_BOAT`) :
  `%LOCALAPPDATA%\polar_doctor\web.conf` sous Windows (modèle commenté créé au premier
  lancement), `~/.config/polar_doctor/web.conf` sous Linux (`chmod 600` exigé), ou
  `--config FICHIER`. Priorité : ligne de commande > environnement > `web.conf`.

### Corrigé
- 🐛 Zéro warning de compilation ; `/api/config` refuse un chemin de `boat.cfg` trop long au
  lieu de le tronquer.

### Documentation
- 📖 README : où mettre le mot de passe (Linux service / à la main, Windows) et section
  *Fichiers de configuration* (`web.conf`, `/etc/default`, `web_secret`, `recent_boats`,
  `boat.cfg`, `.pol`).

## [2.0.0] - 2026-09-18

Polar Doctor devient une **application web**. L'interface GTK est retirée : un serveur
(`polar_doctor_web`) tourne sur l'ordinateur de bord et s'utilise depuis n'importe quel
navigateur (PC, tablette, téléphone au cockpit).

### Ajouté
- ✅ **Interface web** : diagramme (Catmull-Rom, zones VMG, mode dynamique), tableau de
  données éditable, table VMG, export PDF par l'impression du navigateur, aide intégrée,
  français/anglais, thème clair/sombre.
- ✅ **Bateau** : ouverture et création à chaud, bateaux récents, éditeur d'inventaire et de
  polaires (critères en cases à cocher, critères orphelins signalés).
- ✅ **Capture live** : NMEA UDP / TCP et VDR qtVlm ; état du bateau en direct, routage
  multi-polaires, bouton Moteur, polaire construite en direct, enregistrement à l'arrêt.
- ✅ **Service systemd** (`make install`), réouverture du dernier bateau au démarrage.
- ✅ **Sécurité** : mot de passe obligatoire pour une écoute réseau (secret lu dans
  l'environnement, jamais sur la ligne de commande), page de connexion avec cookie
  `HttpOnly`/`SameSite=Strict` d'un an, anti-force-brute.
- ✅ Serveur **Windows** (MSYS2) en plus de Linux x64 et ARM64.

### Modifié
- 🔄 Cœur métier extrait dans `libpolar` (glib + sqlite, aucun toolkit graphique).
- 🔄 **Vent vrai rapporté à l'eau (`MWV,T`) prioritaire** sur le vent rapporté au fond
  (`MWD` + cap), faussé par le courant ; `MWD` reste le repli.
- 🔄 Percentile d'agrégation réglable dans l'onglet Données (P85–P95).

### Corrigé
- 🐛 **Bord bâbord perdu à l'import NMEA** : les angles `MWV` (0–360°) au-delà de 180°
  étaient rejetés. Les polaires construites depuis des logs NMEA avec `MWV,T` ne
  contenaient que le bord tribord : **les reconstruire**. Les polaires issues de VDR ne
  sont pas concernées.

### Retiré
- ❌ Application **GTK** et ses paquets desktop (`polar_doctor.desktop`, `build_windows.sh`).
- ❌ Build **macOS** (non vérifiable ; le navigateur reste utilisable sur Mac).

## [1.3.0] - 2026-06-12

### Ajouté
- ✅ **Mode bateau** : un bateau = un **dossier** (config + polaires). Bouton « Ouvrir ▾ »
  → menu des **bateaux récents** + « Parcourir un bateau… » ; bouton « **Nouveau bateau** ».
  Config nommée `boat.cfg` ou `<nom>.cfg` (détection automatique).
- ✅ **Inventaire du bateau** (dialogue « Bateau… ») éditable graphiquement et enregistré
  en `boat.cfg` (INI) : grand-voile, voiles d'avant, états de mer, mots-clés moteur.
- ✅ **États de mer = échelle Douglas/OMM** par défaut (Calme → Énorme), libellés FR/EN, éditable.
- ✅ **Polaires multiples par bateau** : définir N polaires et, pour chacune, les voiles
  (GV / voile d'avant) et états de mer concernés via un **pop-up à cases à cocher**. À la
  génération/mise à jour, chaque point est **routé** vers les polaires dont les critères
  correspondent (état voile/mer suivi via les commentaires) → **un `<nom>.pol` par polaire**.
- ✅ **Sélecteur de polaire** dans la barre d'outils pour basculer entre les polaires d'un bateau.
- ✅ **Capture live** (colonne à droite du diagramme) depuis 3 sources : **VDR qtVlm**
  (suivi du fichier `vdr.db` en lecture seule, WAL), **NMEA TCP** (client) et **NMEA UDP**
  (écoute). L'état voile/moteur/mer est piloté **en direct par des listes déroulantes + bouton
  Moteur** (les commentaires VDR sont ignorés en live) ; chaque point est routé vers les polaires
  du bateau. Visualisation temps réel : nuage de points bruts + point courant, échelle/plage
  qui suivent les données ; grilles ré-ensemencées depuis les `.pol` au démarrage, enregistrées à l'arrêt.
- ✅ **Refonte de l'interface** : barre latérale « Bateau » (nom + liste des polaires + actions),
  barre d'outils recentrée sur les actions.

### Modifié
- 🔄 **Import NMEA** : prise en charge du **vent vrai `MWD`** (TWA = TWD − cap, cap lu dans
  `HDT`/`HDG` ou le champ cap de `VHW`) et des unités de vent **m/s** et **km/h** —
  compatibilité avec NMEA Simulator et les passerelles ne diffusant pas `MWV,T`.
- 🔄 **Filtre moteur configurable** par bateau : mots-clés `Moteur` (exclut) / `Charge`
  (garde — hélice débrayée) ; **un tag de voile termine le mode moteur** ; sans colonne RPM,
  l'exclusion est pilotée par les commentaires.
- 🔄 Commentaires VDR **tolérants à la casse et aux accents** et aux **tags accolés**
  (« GVJ1 » = GV + J1, « 2RJ3 » = 2R + J3).
- 🔄 **Mise à jour** : suppression du filtre « 95 % » (doublon du percentile + effet cliquet).
  L'existant et les nouvelles données sont ré-agrégés au percentile → la polaire peut **monter
  ou descendre** (permet d'adapter une polaire théorique VPP, souvent trop optimiste, au bateau réel).

## [1.2.1] - 2026-06-12

### Corrigé
- 🐛 **[Windows]** Le bouton de langue affichait « FR » / « GB » au lieu des drapeaux —
  Windows (Segoe UI Emoji) ne rend pas les emojis-drapeaux. Remplacé par un petit drapeau
  dessiné en Cairo (tricolore / Union Jack), identique sur Linux, macOS et Windows.

## [1.2.0] - 2026-06-12

### Ajouté
- ✅ **Configuration du bateau** : inventaire éditable (grand-voile, voiles d'avant, états de
  mer) + mots-clés moteur, stocké dans `boat.cfg` (INI), via un éditeur graphique (bouton « Bateau… »).
  Première brique du futur routage multi-polaires par voilure / état de mer
- ✅ **Lissage glissant du STW** à l'import NMEA (moyenne mobile, anti-bruit du loch ;
  garde anti-manœuvre : pas de lissage à travers un virement/empannage)
- ✅ **Débruitage du STW par le SOG** (VDR et NMEA) : suit l'écart STW–SOG (qui ne varie
  que lentement avec le courant) et **rejette les sauts brutaux du loch** — coque déjaugée
  (pics) ou roue à aube bloquée (valeur figée/nulle) ; un courant établi est préservé
- ✅ **Lecture du SOG** dans les trames NMEA **RMC, VTG, VBW, RMA, OSD**
- ✅ **Exception « charge batteries »** au filtre moteur : le mot-clé `Charge` dans le
  commentaire d'un VDR (moteur débrayé, hélice libre) **conserve** les données — le bateau
  navigue à la voile. L'état court jusqu'au premier RPM = 0 suivant

### Modifié
- 🔄 **Filtre moteur VDR** : tout point avec **RPM > 0** est désormais exclu (au lieu du
  seuil RPM ≥ 150), sauf charge batteries (voir ci-dessus)
- 🔄 **Plages élargies** : validation TWS 0.1→70 kn, BSP/STW 0.1→50 kn ; grille TWS jusqu'à 70 kn

### Corrigé
- 🐛 **Parsing NMEA** : les champs vides des trames sont préservés (positions fixes au lieu
  d'un découpage qui fusionnait les virgules). Corrige l'interprétation des trames **VHW sans
  cap vrai** (ex. `$IIVHW,,T,25.0,M,5.9,N,…`), dont le STW était auparavant lu de travers
- 🐛 **[Windows]** L'application ne démarrait pas (abort `0x40000015` dans libglib) : le
  packaging ne copiait pas les **dépendances des loaders gdk-pixbuf** (chargés dynamiquement,
  invisibles à `ldd`). Sans `librsvg-2-2.dll` & co., GTK échouait fatalement au chargement de
  l'icône SVG du thème. La CI copie désormais ces dépendances (+ `gdbus.exe`, schémas compilés)

### Interne
- 🔧 Découpe de `polar_doctor.c` (~4600 lignes) en modules — `import.c`, `polar_data.c`,
  `diagram.c`, `gui_tabs.c`, `gui_window.c`, `export_pdf.c`, `boat_config.c`, `win32_dialogs.c`,
  `main.c` + header commun `polar_doctor.h`. Build : `gcc *.c` / `make`. Aucun changement fonctionnel

## [1.1.0] - 2026-06-11

### Ajouté
- ✅ **Mode dynamique** du diagramme (façon qtVlm) : case à cocher activant l'analyse interactive
  - Champ TWS libre (boutons ± de 1 kn, décimales saisissables au clavier, ex. 9,85)
  - Affichage de la seule **courbe interpolée** (bilinéaire) pour la TWS saisie
  - **Clic gauche maintenu / glissé** sur le diagramme : ligne bleue suivant le curseur (TWA au degré entier)
  - Lecture en direct **TWA / AWA / AWS / BS / VMG** pendant le glissé
  - Au relâchement : résumé **vitesse max de la courbe** (+ TWA) et **vitesse max absolue** de la polaire (+ TWS/TWA)
- ✅ **Coloration des zones VMG** sur les courbes (modes dynamique et multi-courbes)
  - Vert (ou couleur de la TWS) sur la plage VMG utile, **rouge** hors plage (près trop serré / portant trop bas)
  - Transition placée exactement aux angles VMG optimaux, cohérente avec le tableau VMG
- ✅ **Couleurs distinctes par TWS** + **légende colorée** en mode multi-courbes
- ✅ **Curseur de percentile** dans la barre d'outils (P85–P95) pour régler l'agrégation
- ✅ **Filtre moteur** à l'import VDR : exclusion automatique des points avec RPM moteur en route
  (détection de la colonne RPM ; sans perturbateur, contrairement à la gîte)

### Modifié
- 🔄 **Agrégation par percentile** (P90 par défaut) au lieu de la moyenne tronquée :
  une polaire vise la performance atteignable, on cesse de rejeter le haut de distribution
  (gain mesuré ~6–7 % en moyenne, jusqu'à ~20 % sur les cellules bien documentées)
- 🔄 Les polaires générées depuis des données incluent désormais toujours la colonne TWS 0 (conformité .pol/.csv)

### Corrigé
- 🐛 Index par défaut du sélecteur TWS « à » hors limites pour les polaires de ≤ 6 vitesses réelles

## [1.0.1] - 2025-10-09

### Corrigé
- 🐛 **[Windows]** Crash de l'application lors de l'ouverture des dialogues de fichiers
  - Ajout de configuration GTK spécifique Windows dans le code
  - Désactivation des portails GTK qui causaient des conflits
  - Force l'utilisation du backend win32 pour GDK
  - Ajout du script de lancement `polar_doctor_win.bat` comme solution de secours

### Ajouté
- ✅ Script `polar_doctor_win.bat` pour lancement sécurisé sur Windows
- ✅ Documentation détaillée du bug fix Windows (WINDOWS_FIX.md)
- ✅ Instructions de dépannage améliorées dans LISEZMOI.txt

## [1.0.0] - 2025-10-09

### Ajouté
- 🎉 Première version stable de Polar Doctor
- ✅ Éditeur et générateur complet de polaires de voilier
- ✅ Support des fichiers NMEA (.txt, .nmea, .log)
- ✅ Support des bases VDR SQLite (.db) de qtVlm
- ✅ Interface GTK+3 complète et moderne
- ✅ Interface multilingue (Français/English)
- ✅ Calcul automatique des angles VMG (près et portant)
- ✅ Export PDF avec mise en page professionnelle
- ✅ Édition graphique interactive du tableau de données
- ✅ Visualisation polaire en temps réel avec interpolation Catmull-Rom
- ✅ Mode mise à jour (conserve les meilleures performances)
- ✅ Icône professionnelle (SVG + PNG)
- ✅ Fichier .desktop pour intégration Linux

### Infrastructure
- ✅ GitHub Actions pour compilation automatique multi-plateformes
- ✅ Workflows pour Linux, Windows (MSYS2), macOS (Homebrew)
- ✅ Génération automatique de releases avec binaires
- ✅ Checksums SHA256 pour vérification d'intégrité
- ✅ Cache Homebrew pour builds macOS plus rapides
- ✅ Tests automatiques des binaires
- ✅ Makefile universel avec détection de plateforme

### Documentation
- ✅ README.md complet avec guide utilisateur
- ✅ BUILD.md avec instructions de compilation détaillées
- ✅ GITHUB_ACTIONS.md avec guide CI/CD
- ✅ CLAUDE.md avec documentation technique du projet
- ✅ Aide intégrée dans l'application (FR/EN)

### Fichiers de test inclus
- Horta-SantaCruz.db - Passage Açores → Canaries
- Mindelo-LeMarin.db - Traversée Cap-Vert → Martinique
- LR-Horta.db, Panama.db, Perlas-Galapagos.db, etc.
- Fichiers polaires : CM50.pol, figaro3.pol

### Fonctionnalités techniques
- Agrégation statistique avec moyenne tronquée (20%)
- Filtrage des données aberrantes
- Validation des sentences NMEA avec checksums
- Buckets TWA (5°) et TWS (2 kn)
- Support de plages TWS personnalisées pour affichage
- Format .pol compatible standard

## [Unreleased]

### À venir
- Support de formats de fichiers additionnels
- Export vers d'autres formats (CSV, JSON)
- Graphiques de performance supplémentaires
- Mode comparaison de polaires
- Intégration avec d'autres logiciels de navigation

---

## Format du changelog

Ce changelog suit les conventions de [Keep a Changelog](https://keepachangelog.com/fr/1.0.0/),
et ce projet adhère au [Semantic Versioning](https://semver.org/lang/fr/).

### Types de changements
- **Ajouté** pour les nouvelles fonctionnalités
- **Modifié** pour les changements aux fonctionnalités existantes
- **Déprécié** pour les fonctionnalités qui seront bientôt supprimées
- **Supprimé** pour les fonctionnalités supprimées
- **Corrigé** pour les corrections de bugs
- **Sécurité** pour les vulnérabilités corrigées
