#include "libpolar.h"

// État de la mer : échelle normalisée OMM / Douglas (degrés 0 à 9), pré-remplie
// pour chaque bateau (reste éditable ; un [seastates] dans le boat.cfg la remplace).
static const char *const SEA_STATES_FR[] = {
    "Calme", "Ridée", "Belle", "Peu agitée", "Agitée",
    "Forte", "Très forte", "Grosse", "Très grosse", "Énorme"
};
#define SEA_STATES_N ((int)(sizeof(SEA_STATES_FR) / sizeof(SEA_STATES_FR[0])))

void boat_config_init(BoatConfig *c) {
    memset(c, 0, sizeof(*c));
    snprintf(c->kw_moteur, BOAT_TERM_LEN, "Moteur");
    snprintf(c->kw_charge, BOAT_TERM_LEN, "Charge");
    for (int i = 0; i < SEA_STATES_N && i < BOAT_MAX_ITEMS; i++)
        boat_list_add(c->seastate, &c->n_seastate, SEA_STATES_FR[i]);
}

// Rogne les espaces de début/fin, en place.
char *boat_str_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    if (*s == 0) return s;
    char *end = s + strlen(s) - 1;
    while (end > s && isspace((unsigned char)*end)) *end-- = 0;
    return s;
}

void boat_list_add(char list[][BOAT_TERM_LEN], int *n, const char *term) {
    if (*n >= BOAT_MAX_ITEMS || !term || !*term) return;
    snprintf(list[*n], BOAT_TERM_LEN, "%s", term);
    (*n)++;
}

// Découpe une CSV en liste (trim, ignore vide et « * » qui signifie « tout »).
static void boat_csv_to_list(const char *csv, char list[][BOAT_TERM_LEN], int *n) {
    *n = 0;
    char buf[BOAT_MAX_ITEMS * (BOAT_TERM_LEN + 2)];
    g_strlcpy(buf, csv ? csv : "", sizeof(buf));
    char *sp = NULL;
    for (char *tok = strtok_r(buf, ",", &sp); tok; tok = strtok_r(NULL, ",", &sp)) {
        char *t = boat_str_trim(tok);
        if (*t && strcmp(t, "*") != 0) boat_list_add(list, n, t);
    }
}

// Ajoute une liste en CSV, ou « * » si vide.
static void append_csv(GString *s, const char *key, const char list[][BOAT_TERM_LEN], int n) {
    g_string_append(s, key);
    if (n <= 0) g_string_append_c(s, '*');
    for (int i = 0; i < n; i++) g_string_append_printf(s, "%s%s", i ? ", " : "", list[i]);
}

static void append_lines(GString *s, const char *title, const char list[][BOAT_TERM_LEN], int n) {
    g_string_append(s, title);
    for (int i = 0; i < n; i++) g_string_append_printf(s, "%s\n", list[i]);
}

static bool boat_in_list(const char list[][BOAT_TERM_LEN], int n, const char *val) {
    if (n == 0) return true;            // dimension non contrainte = tout
    if (!val || !*val) return false;    // contrainte mais valeur courante inconnue
    for (int i = 0; i < n; i++)
        if (g_ascii_strcasecmp(list[i], val) == 0) return true;
    return false;
}

bool polar_def_matches(const PolarDef *pd, const char *cur_main,
                       const char *cur_head, const char *cur_sea) {
    return boat_in_list(pd->mains, pd->n_mains, cur_main)
        && boat_in_list(pd->heads, pd->n_heads, cur_head)
        && boat_in_list(pd->seas,  pd->n_seas,  cur_sea);
}

// Le nom d'une polaire devient le fichier <nom>.pol du dossier du bateau : pas de séparateur de
// chemin ni de caractère interdit sous Windows, pas de point initial (« .. », fichier caché), et
// rien qui casserait la ligne « nom = critères » du boat.cfg.
bool polar_name_ok(const char *name) {
    if (!name || !*name || *name == '.' || strlen(name) >= sizeof ((PolarDef *)0)->name) return false;
    for (const unsigned char *p = (const unsigned char *)name; *p; p++)
        if (*p < 0x20 || strchr("/\\:*?\"<>|=;#", *p)) return false;
    return true;
}

// Charge un boat.cfg (format INI). true si le fichier a pu être lu. Une définition de polaire au
// nom inutilisable comme nom de fichier (voir polar_name_ok), ou déjà pris, est ignorée : deux
// définitions du même nom écriraient le même .pol l'une après l'autre.
bool boat_config_load(BoatConfig *c, const char *path) {
    FILE *f = g_fopen(path, "r");
    if (!f) return false;
    boat_config_init(c);
    char line[8192], section[32] = "";   // une polaire peut citer tout l'inventaire sur sa ligne
    bool seastates_from_file = false;  // un [seastates] du fichier remplace le défaut Douglas
    while (fgets(line, sizeof(line), f)) {
        char *p = boat_str_trim(line);
        if (*p == 0 || *p == '#' || *p == ';') continue;
        if (*p == '[') {
            char *end = strchr(p, ']');
            if (end) { *end = 0; snprintf(section, sizeof(section), "%s", p + 1); }
            continue;
        }
        if (strcmp(section, "boat") == 0 || strcmp(section, "engine") == 0) {
            char *eq = strchr(p, '=');
            if (!eq) continue;
            *eq = 0;
            char *k = boat_str_trim(p), *v = boat_str_trim(eq + 1);
            if (strcmp(section, "boat") == 0 && strcmp(k, "name") == 0)
                snprintf(c->name, sizeof(c->name), "%s", v);
            else if (strcmp(section, "boat") == 0 && strcmp(k, "wind_height") == 0) {
                double h = atof(v);
                c->wind_height = (h >= 1.0 && h <= 80.0) ? h : 0.0;
            }
            else if (strcmp(section, "boat") == 0 && strcmp(k, "wind_shear") == 0) {
                double a = atof(v);
                c->wind_shear = (a > 0.0 && a <= 0.5) ? a : 0.0;
            }
            else if (strcmp(k, "moteur") == 0) snprintf(c->kw_moteur, BOAT_TERM_LEN, "%s", v);
            else if (strcmp(k, "charge") == 0) snprintf(c->kw_charge, BOAT_TERM_LEN, "%s", v);
        } else if (strcmp(section, "mainsail") == 0) {
            boat_list_add(c->mainsail, &c->n_mainsail, p);
        } else if (strcmp(section, "headsails") == 0) {
            boat_list_add(c->headsail, &c->n_headsail, p);
        } else if (strcmp(section, "seastates") == 0) {
            if (!seastates_from_file) { c->n_seastate = 0; seastates_from_file = true; }
            boat_list_add(c->seastate, &c->n_seastate, p);
        } else if (strcmp(section, "polars") == 0) {
            char *eq = strchr(p, '=');
            if (!eq || c->n_polars >= BOAT_MAX_POLARS) continue;
            *eq = 0;
            PolarDef *pd = &c->polars[c->n_polars];
            memset(pd, 0, sizeof(*pd));
            const char *nm = boat_str_trim(p);
            bool dup = false;
            for (int k = 0; k < c->n_polars; k++) dup |= strcmp(c->polars[k].name, nm) == 0;
            if (dup || !polar_name_ok(nm)) continue;
            g_strlcpy(pd->name, nm, sizeof(pd->name));
            char *sp = NULL;                       // segments « clé: csv » séparés par ';'
            for (char *seg = strtok_r(eq + 1, ";", &sp); seg; seg = strtok_r(NULL, ";", &sp)) {
                char *colon = strchr(seg, ':');
                if (!colon) continue;
                *colon = 0;
                char *key = boat_str_trim(seg);
                char *csv = colon + 1;
                if (strcmp(key, "mains") == 0)      boat_csv_to_list(csv, pd->mains, &pd->n_mains);
                else if (strcmp(key, "heads") == 0) boat_csv_to_list(csv, pd->heads, &pd->n_heads);
                else if (strcmp(key, "seas") == 0)  boat_csv_to_list(csv, pd->seas,  &pd->n_seas);
                else if (strcmp(key, "pct") == 0) {
                    int v = atoi(csv);
                    pd->pct = (v >= POLAR_PCT_MIN && v <= POLAR_PCT_MAX) ? v : 0;
                }
            }
            c->n_polars++;
        }
    }
    fclose(f);
    return true;
}

bool boat_config_save(const BoatConfig *c, const char *path) {
    GString *s = g_string_new(NULL);
    g_string_append_printf(s, "[boat]\nname = %s\n", c->name);
    if (c->wind_height > 0)
        g_string_append_printf(s, "wind_height = %.1f       ; anémomètre au-dessus de l'eau (m) : vent ramené à 10 m\n", c->wind_height);
    if (c->wind_shear > 0) g_string_append_printf(s, "wind_shear = %.3f\n", c->wind_shear);
    append_lines(s, "\n[mainsail]            ; états de grand-voile (un terme par ligne)\n", c->mainsail, c->n_mainsail);
    append_lines(s, "\n[headsails]           ; voiles d'avant\n", c->headsail, c->n_headsail);
    append_lines(s, "\n[seastates]           ; états de mer\n", c->seastate, c->n_seastate);
    g_string_append_printf(s, "\n[engine]\nmoteur = %s\ncharge = %s\n", c->kw_moteur, c->kw_charge);
    if (c->n_polars > 0)
        g_string_append(s, "\n[polars]              ; nom = mains: … ; heads: … ; seas: … [; pct: 65]  (* = tout)\n");
    for (int i = 0; i < c->n_polars; i++) {
        const PolarDef *pd = &c->polars[i];
        g_string_append(s, pd->name);
        append_csv(s, " = mains: ", pd->mains, pd->n_mains);
        append_csv(s, " ; heads: ", pd->heads, pd->n_heads);
        append_csv(s, " ; seas: ", pd->seas, pd->n_seas);
        if (pd->pct) g_string_append_printf(s, " ; pct: %d", pd->pct);
        g_string_append_c(s, '\n');
    }
    bool ok = g_file_set_contents(path, s->str, (gssize)s->len, NULL);
    g_string_free(s, TRUE);
    return ok;
}

// Chemin saisi dans l'interface → chemin sur le serveur : blancs et guillemets englobants
// retirés, URI file:// décodée (copier-coller depuis un gestionnaire de fichiers), « ~ » et
// « ~/… » remplacés par le dossier personnel de l'utilisateur du serveur (pas de « ~autre »).
// false si le résultat est vide ou ne tient pas dans out.
bool boat_user_path(const char *in, char *out, size_t outsz) {
    while (*in == ' ' || *in == '\t') in++;
    size_t n = strlen(in);
    while (n && (in[n - 1] == ' ' || in[n - 1] == '\t' || in[n - 1] == '\r' || in[n - 1] == '\n')) n--;
    if (n >= 2 && (in[0] == '"' || in[0] == '\'') && in[n - 1] == in[0]) { in++; n -= 2; }
    char *s = g_strndup(in, n), *res;
    if (g_str_has_prefix(s, "file://")) res = g_filename_from_uri(s, NULL, NULL);
    else if (s[0] == '~' && (s[1] == 0 || s[1] == '/' || s[1] == '\\'))
        res = g_build_filename(g_get_home_dir(), s[1] ? s + 2 : "", NULL);
    else res = g_strdup(s);
    g_free(s);
    bool ok = res && res[0] && strlen(res) < outsz;
    if (ok) g_strlcpy(out, res, outsz);
    g_free(res);
    return ok;
}

// Trouve le fichier de config d'un dossier-bateau : boat.cfg, sinon <nom>.cfg,
// sinon le premier *.cfg. Renvoie true et remplit out (chemin complet).
bool boat_find_config(const char *folder, char *out, size_t outsz) {
    char *p = g_build_filename(folder, "boat.cfg", NULL);          // 1) boat.cfg
    if (g_file_test(p, G_FILE_TEST_IS_REGULAR)) {
        g_strlcpy(out, p, outsz); g_free(p); return true;
    }
    g_free(p);

    char *base = g_path_get_basename(folder);                       // 2) <nom>.cfg
    char *named = g_strdup_printf("%s.cfg", base);
    p = g_build_filename(folder, named, NULL);
    bool ok = g_file_test(p, G_FILE_TEST_IS_REGULAR);
    if (ok) g_strlcpy(out, p, outsz);
    g_free(p); g_free(named); g_free(base);
    if (ok) return true;

    GDir *d = g_dir_open(folder, 0, NULL);                          // 3) premier *.cfg
    if (d) {
        const char *name;
        while ((name = g_dir_read_name(d))) {
            if (g_str_has_suffix(name, ".cfg")) {
                char *q = g_build_filename(folder, name, NULL);
                g_strlcpy(out, q, outsz); g_free(q);
                g_dir_close(d); return true;
            }
        }
        g_dir_close(d);
    }
    return false;
}

// Chemin du fichier des bateaux récents (~/.config/polar_doctor/recent_boats),
// crée le dossier au besoin. À libérer avec g_free().
static char *boat_recent_path(void) {
    char *dir = g_build_filename(g_get_user_config_dir(), "polar_doctor", NULL);
    g_mkdir_with_parents(dir, 0755);
    char *p = g_build_filename(dir, "recent_boats", NULL);
    g_free(dir);
    return p;
}

int boat_recent_load(char list[][BOAT_PATH_LEN], int max) {
    char *path = boat_recent_path();
    FILE *f = g_fopen(path, "r");
    g_free(path);
    if (!f) return 0;
    int n = 0;
    char line[BOAT_PATH_LEN + 2];
    while (n < max && fgets(line, sizeof(line), f)) {
        char *t = boat_str_trim(line);
        if (*t) { g_strlcpy(list[n], t, BOAT_PATH_LEN); n++; }
    }
    fclose(f);
    return n;
}

// Place boat_folder en tête de la liste des récents (dédoublonné, plafonné).
void boat_recent_add(const char *boat_folder) {
    char list[BOAT_RECENT_MAX + 1][BOAT_PATH_LEN];
    int n = boat_recent_load(list, BOAT_RECENT_MAX + 1);
    GString *s = g_string_new(NULL);
    g_string_append_printf(s, "%s\n", boat_folder);
    for (int i = 0, written = 1; i < n && written < BOAT_RECENT_MAX; i++)
        if (strcmp(list[i], boat_folder) != 0) { g_string_append_printf(s, "%s\n", list[i]); written++; }
    char *path = boat_recent_path();
    g_file_set_contents(path, s->str, (gssize)s->len, NULL);
    g_free(path);
    g_string_free(s, TRUE);
}

// Vent mesuré ramené à la hauteur de référence (10 m) par la loi de puissance
// V10 = Vh × (10 / h)^α, α = 0,11 sur mer (Hsu et al. 1994, repris par la NOAA). Les polaires
// ORC et les vents des fichiers GRIB sont donnés à 10 m ; un anémomètre en tête de mât lit plus
// fort. Sans hauteur réglée pour le bateau ouvert, la valeur est rendue telle quelle.
double tws_to_ref(double tws) {
    const BoatConfig *c = &g_boat_config;
    if (!(c->wind_height > 0)) return tws;
    double a = (c->wind_shear > 0) ? c->wind_shear : WIND_SHEAR_DEFAULT;
    return tws * pow(WIND_REF_HEIGHT / c->wind_height, a);
}
