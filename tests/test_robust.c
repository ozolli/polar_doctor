/* test_robust.c — entrées abîmées ou inhabituelles : trames NMEA aberrantes, .pol de tableur ou au
 * degré, mots-clés de commentaires VDR, boat.cfg à lignes longues. Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char *g_dir;
static const char *put(const char *name, const char *txt) {
    static char p[700];
    snprintf(p, sizeof p, "%s/%s", g_dir, name);
    if (!g_file_set_contents(p, txt, -1, NULL)) { printf("écriture impossible : %s\n", p); exit(1); }
    return p;
}

static void sql(const char *path, const char *q) {
    sqlite3 *db;
    char *e = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK || sqlite3_exec(db, q, NULL, NULL, &e) != SQLITE_OK) { printf("sqlite : %s\n", e ? e : "?"); exit(1); }
    sqlite3_close(db);
}

/* VDR d'une ligne par minute (30 lignes à TWA 90, TWS 10, STW 8), commentaire sur la première. */
static const char *vdr(const char *name, const char *comment, double rpm, double sog) {
    static char p[700];
    snprintf(p, sizeof p, "%s/%s", g_dir, name);
    char *q = g_strdup_printf("CREATE TABLE VDR(TIME INT,TWA REAL,TWS REAL,STW REAL,SOG REAL,RPM REAL,COMMENT TEXT);"
        "WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i+1 FROM n WHERE i<29) "
        "INSERT INTO VDR SELECT 1000+60*i,90,10,8,CASE WHEN i%%2 THEN 8 ELSE %f END,CASE WHEN i=29 THEN %f ELSE 0 END,"
        "CASE WHEN i=0 THEN '%s' END FROM n;", sog, rpm, comment);
    sql(p, q);
    g_free(q);
    return p;
}

int main(void) {
    static polar_grid_t g;
    static PolarData pd;
    nmea_data_t d;
    g_dir = g_dir_make_tmp("pd_test_XXXXXX", NULL);

    /* 1. Trames aberrantes : ni plantage, ni boucle sans fin, ni point. */
    memset(&d, 0, sizeof d);
    bool r = parse_nmea_sentence("$IIMWV,nan,T,10,N,A", &d);
    r |= parse_nmea_sentence("$IIVHW,,T,,M,6.0,N,,K", &d);
    CHECK(!r, "un angle « nan » produit un point (TWA %f)", d.twa);
    parse_nmea_sentence("$IIHDT,10,T", &d);
    parse_nmea_sentence("$IIMWD,1e300,T,,M,10,N,5,M", &d);
    CHECK(!d.has_twa, "direction de vent 1e300 acceptée");
    memset(&d, 0, sizeof d);
    r = parse_nmea_sentence("$IIMWV,90,T,10,N,V", &d);
    r |= parse_nmea_sentence("$IIVHW,,T,,M,6.0,N,,K", &d);
    CHECK(!r, "vent marqué invalide (statut V) accepté");
    r = parse_nmea_sentence("$IIMWV,270,T,10,N,A", &d);
    CHECK(r && d.twa == 90 && d.side == -1, "MWV 270° : TWA %.0f bord %d", d.twa, d.side);
    memset(&d, 0, sizeof d);
    parse_ydraw_line("12:-2000000000:01 R 09FD0203 00 1A 02 10 10 04 FF FF", &d);
    CHECK(!d.has_clock, "heure YDRAW aberrante acceptée : %f", d.clock);
    parse_ydraw_line("12:30:01.5 R 09FD0203 00 1A 02 10 10 04 FF FF", &d);
    CHECK(d.has_clock && d.clock == 45001.5, "heure YDRAW : %f", d.clock);
    init_polar_grid(&g);
    add_data_point_w(&g, NAN, 10, 6, 10, false, 0);
    add_data_point_w(&g, 90, NAN, 6, 10, false, 0);
    CHECK(g.point_count == 0, "NaN rangé dans la grille");

    /* 2. .pol de tableur : cases vides à leur place, virgule décimale, rangées hors 0-180 ignorées. */
    CHECK(load_polar_file(put("a.pol", "TWA\\TWS;0;6;10;14\n-5;0;1;1;1\n40;0;;5,2;6\ntotal;1;2;3;4\n52.6;0;6;7;\n200;0;1;1;1\n"), &pd), "lecture");
    CHECK(pd.num_angles == 2 && pd.twa_values[0] == 40 && pd.twa_values[1] == 53, "%d rangées, %d° et %d°", pd.num_angles, pd.twa_values[0], pd.twa_values[1]);
    CHECK(pd.polar_data[0][1] == 0 && pd.polar_data[0][2] == 5.2 && pd.polar_data[0][3] == 6, "40° : %g %g %g", pd.polar_data[0][1], pd.polar_data[0][2], pd.polar_data[0][3]);
    CHECK(pd.polar_data[1][2] == 7 && pd.polar_data[1][3] == 0, "53° : %g %g", pd.polar_data[1][2], pd.polar_data[1][3]);

    /* 3. Polaire au degré : aucune rangée perdue, lecture-écriture stable. */
    GString *s = g_string_new("TWA\\TWS;0;10;20\n");
    for (int a = 0; a <= 180; a++) g_string_append_printf(s, "%d;0;%d;%d\n", a, a ? 5 : 0, a ? 6 : 0);
    char fine[700], copy[700];
    g_strlcpy(fine, put("fine.pol", s->str), sizeof fine);
    g_string_free(s, TRUE);
    CHECK(load_polar_file(fine, &pd) && pd.num_angles == 181 && pd.num_speeds == 3, "au degré : %d rangées", pd.num_angles);
    snprintf(copy, sizeof copy, "%s/copy.pol", g_dir);
    CHECK(save_polar_file(copy, &pd) && load_polar_file(copy, &pd) && pd.num_angles == 181 && pd.polar_data[180][2] == 6, "réécriture");
    CHECK(!save_polar_file("/dossier/absent/x.pol", &pd), "échec d'écriture non signalé");

    /* 4. Commentaires VDR : le terme le plus long l'emporte ; tag Moteur avec RPM = 0 partout
     *    (pas de capteur) ; SOG manquante (-1000000) ignorée par le débruitage. */
    static polar_grid_t gr[2];
    PolarDef defs[2];
    memset(defs, 0, sizeof defs);
    boat_config_init(&g_boat_config);
    boat_list_add(defs[0].seas, &defs[0].n_seas, "Forte");
    boat_list_add(defs[1].seas, &defs[1].n_seas, "Très forte");
    init_polar_grid(&gr[0]); init_polar_grid(&gr[1]); init_polar_grid(&g);
    polar_router_t router = { gr, defs, 2 };
    g_polar_router = &router;
    int n = process_file(vdr("mer.db", "Très forte", 0, 8), &g);
    polar_router_t fixe = { gr, defs, 2, true, "", "", "Forte" };   /* mer indiquée à l'import : prime sur le commentaire */
    g_polar_router = &fixe;
    process_file(vdr("fixe.db", "Très forte", 0, 8), &g);
    CHECK(gr[0].point_count == 30 && gr[1].point_count == 30, "mer indiquée : %d points en Forte, %d en Très forte", gr[0].point_count, gr[1].point_count);
    free_polar_grid(&gr[0]); init_polar_grid(&gr[0]);
    g_polar_router = NULL;
    CHECK(n == 30 && gr[0].point_count == 0 && gr[1].point_count == 30, "« Très forte » : %d points en Forte, %d en Très forte", gr[0].point_count, gr[1].point_count);
    CHECK(process_file(vdr("moteur.db", "Moteur", 0, 8), &g) == 0, "tag Moteur ignoré sans capteur de régime");
    CHECK(process_file(vdr("regime.db", "Moteur", 1500, 8), &g) == 29, "avec capteur, RPM = 0 doit clore le mode moteur");
    CHECK(process_file(vdr("sog.db", "", 0, -1000000), &g) == 30, "SOG manquante : points sains rejetés");
    CHECK(process_file(put("faux.db", "pas une base SQLite, juste du texte"), &g) == -1, "base illisible non signalée");

    /* 5. boat.cfg : polaire citant un long inventaire sur sa ligne, nom en double ignoré, relecture
     *    identique après écriture. */
    s = g_string_new("[boat]\nname = x\n\n[polars]\nA = mains: ");
    for (int i = 0; i < 20; i++) g_string_append_printf(s, "%sGrand-voile ris numéro %02d", i ? ", " : "", i);
    g_string_append(s, " ; heads: J1 ; seas: Belle ; pct: 65\nA = mains: *\nB = mains: *\n");
    static BoatConfig c, c2;
    char cfg[700];
    g_strlcpy(cfg, put("boat.cfg", s->str), sizeof cfg);
    g_string_free(s, TRUE);
    CHECK(boat_config_load(&c, cfg) && c.n_polars == 2, "%d polaires (2 attendues)", c.n_polars);
    CHECK(c.polars[0].n_mains == 20 && c.polars[0].n_heads == 1 && c.polars[0].n_seas == 1 && c.polars[0].pct == 65,
          "ligne longue : %d GV, %d VA, %d mers, pct %d", c.polars[0].n_mains, c.polars[0].n_heads, c.polars[0].n_seas, c.polars[0].pct);
    CHECK(boat_config_save(&c, cfg) && boat_config_load(&c2, cfg) && memcmp(&c, &c2, sizeof c) == 0, "config modifiée par écriture-relecture");

    /* 6. Valeurs reprises retirées de la grille (polaire changée pendant une capture) : les mesures
     *    restent, où qu'elles soient dans la liste. */
    free_polar_grid(&g); init_polar_grid(&g);
    add_data_point_w(&g, 90, 10, 5, SEED_SECONDS, true, 0);
    add_data_point_w(&g, 90, 10, 8, 600, false, 1);
    add_data_point_w(&g, 90, 10, 5, SEED_SECONDS, true, 0);
    add_data_point_w(&g, 40, 10, 5, SEED_SECONDS, true, 0);
    drop_seed_points(&g);
    data_point_t *left = g.points[90][10];
    CHECK(g.point_count == 1 && !g.points[40][10] && left && !left->seed && !left->next && left->bsp == 8,
          "drop_seed_points : %d points restants", g.point_count);

    free_polar_grid(&g); free_polar_grid(&gr[0]); free_polar_grid(&gr[1]);
    GDir *dir = g_dir_open(g_dir, 0, NULL);
    for (const char *nm; dir && (nm = g_dir_read_name(dir));) { char *p = g_build_filename(g_dir, nm, NULL); g_unlink(p); g_free(p); }
    if (dir) g_dir_close(dir);
    g_rmdir(g_dir); g_free(g_dir);
    printf(fails ? "%d ÉCHEC(S)\n" : "OK : tous les tests passent\n", fails);
    return fails != 0;
}
