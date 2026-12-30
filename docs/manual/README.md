# Sources des manuels

`docs/manuel-fr.pdf` et `docs/manual-en.pdf` sont produits à partir des fichiers de ce dossier.

## Refabriquer les PDF

Dépendances : `weasyprint` (Debian/Ubuntu : `sudo apt install weasyprint`).

```bash
cd docs/manual
python3 build.py manuel-fr.html ../manuel-fr.pdf fr
python3 build.py manual-en.html ../manual-en.pdf en
```

`build.py` ajoute la couverture, numérote les titres, construit le sommaire paginé
(`target-counter`) et appelle WeasyPrint. La mise en page est dans `style.css` (typographie) et
`print.css` (pages, couverture, sommaire).

## Refaire les captures d'écran

Les images attendues sont dans `docs/manual/img/`. Elles ne sont pas versionnées. Avec `geckodriver` et Firefox :

```bash
make
python3 docs/manual/captures.py      # ~2 min
```

Le script crée un bateau de démonstration temporaire (`demo-boat.cfg`, `Test/figaro3.pol`, `Test/CM50.pol`), lance ses
propres serveurs sur des ports libres, simule des instruments pour la page Enregistrer en mer, puis importe une copie
annotée de `Test/Horta-SantaCruz.db` pour les figures de comparaison. Il ne touche ni à vos bateaux ni au serveur en
service. Il refait aussi `docs/screenshot.png`.

`shotserver.py` est l'ancien harnais de capture : il ne connaît que l'interface des versions 2.8 et antérieures.
