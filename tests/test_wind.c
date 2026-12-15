/* test_wind.c — vent ramené à 10 m (boat_config.c : tws_to_ref, wind_height dans boat.cfg).
 * Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define APPROX(a, b, e) (fabs((a) - (b)) < (e))

static int vdr_bucket(const char *path, int twa) {   /* seau de vent qui reçoit les points d'un VDR */
    static polar_grid_t g; init_polar_grid(&g);
    process_file(path, &g, NULL);
    int best = -1, n = 0;
    for (int s = 0; s < PG_MAX_SPEEDS; s++) {
        int k = 0;
        for (data_point_t *p = g.points[twa][s]; p; p = p->next) k++;
        if (k > n) { n = k; best = s; }
    }
    free_polar_grid(&g);
    return best;
}

int main(void) {
    /* 1. Sans hauteur réglée : rien n'est corrigé. */
    boat_config_init(&g_boat_config);
    CHECK(tws_to_ref(20.0) == 20.0, "sans hauteur : %.3f", tws_to_ref(20.0));

    /* 2. Anémomètre à 18 m : 20 kn en tête de mât = 20 × (10/18)^0,11 ≈ 18,75 kn à 10 m. */
    g_boat_config.wind_height = 18.0;
    CHECK(APPROX(tws_to_ref(20.0), 18.748, 0.001), "18 m : %.3f (18,748 attendu)", tws_to_ref(20.0));
    g_boat_config.wind_height = 10.0;
    CHECK(APPROX(tws_to_ref(20.0), 20.0, 1e-12), "10 m : %.3f", tws_to_ref(20.0));
    g_boat_config.wind_height = 18.0; g_boat_config.wind_shear = 0.14;
    CHECK(APPROX(tws_to_ref(20.0), 20.0 * pow(10.0 / 18.0, 0.14), 1e-9), "exposant 0,14 non pris en compte");

    /* 3. boat.cfg : lecture, valeurs hors bornes ignorées, réécriture. */
    char *p = g_build_filename(g_get_tmp_dir(), "pd_wind_boat.cfg", NULL);
    FILE *f = fopen(p, "wb");
    fputs("[boat]\nname = Test\nwind_height = 17.5\nwind_shear = 0.9\n", f);
    fclose(f);
    BoatConfig c;
    boat_config_load(&c, p);
    CHECK(APPROX(c.wind_height, 17.5, 1e-9) && c.wind_shear == 0.0, "lecture : %.1f / %.3f", c.wind_height, c.wind_shear);
    boat_config_save(&c, p);
    BoatConfig c2;
    boat_config_load(&c2, p);
    CHECK(APPROX(c2.wind_height, 17.5, 1e-9), "réécriture : %.1f", c2.wind_height);
    g_unlink(p); g_free(p);

    /* 4. Import VDR : 20 kn mesurés à 150° tombent dans la case 20 kn sans correction, 18 kn
     *    avec un anémomètre à 18 m (18,75 kn). */
    char *db_path = g_build_filename(g_get_tmp_dir(), "pd_wind.db", NULL);
    g_unlink(db_path);
    sqlite3 *db;
    sqlite3_open(db_path, &db);
    sqlite3_exec(db, "CREATE TABLE VDR (TIME INTEGER PRIMARY KEY, TWA FLOAT, TWS FLOAT, STW FLOAT, SOG FLOAT)", 0, 0, 0);
    sqlite3_exec(db, "BEGIN", 0, 0, 0);
    for (int i = 0; i < 60; i++) {
        char q[128];
        snprintf(q, sizeof q, "INSERT INTO VDR VALUES (%d, 150.0, 20.0, 8.0, 8.0)", 1000 + 10 * i);
        sqlite3_exec(db, q, 0, 0, 0);
    }
    sqlite3_exec(db, "COMMIT", 0, 0, 0);
    sqlite3_close(db);
    boat_config_init(&g_boat_config);
    int b0 = vdr_bucket(db_path, 150);
    g_boat_config.wind_height = 18.0;
    int b18 = vdr_bucket(db_path, 150);
    CHECK(b0 == 20 && b18 == 18, "case de vent : %d sans correction, %d à 18 m (20 / 18 attendus)", b0, b18);
    g_unlink(db_path); g_free(db_path);

    printf(fails ? "%d échec(s)\n" : "OK : tous les tests passent\n", fails);
    return fails != 0;
}
