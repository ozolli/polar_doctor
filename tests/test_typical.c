/* test_typical.c — polaire typique : percentile propre à une définition de polaire
 * (import.c : aggregate_cell_pct, compute_polar_pct ; boat_config.c : « pct: » dans [polars]).
 * Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define APPROX(a, b, e) (fabs((a) - (b)) < (e))

int main(void) {
    /* 1. Même case, deux percentiles : 10 minutes de points tenus de 5,0 à 9,5 kn (une vitesse
     *    par minute, 6 points de 10 s chacune). Chaque point au milieu de sa part : le P65
     *    (390 s sur 600) tombe dans la 7e minute (8,0) ; le P90 (540 s) entre 9,0 et 9,5 = 9,25. */
    static polar_grid_t g; init_polar_grid(&g);
    for (int k = 0; k < 10; k++)
        for (int r = 0; r < 6; r++) add_data_point_w(&g, 90, 12, 5.0 + 0.5 * k, SUSTAIN_STEP, false, 0);
    double p65 = aggregate_cell_pct(g.points[90][12], 65), p90 = aggregate_cell_pct(g.points[90][12], 90);
    CHECK(APPROX(p65, 8.0, 1e-9), "P65 = %.3f (8,00 attendu)", p65);
    CHECK(APPROX(p90, 9.25, 1e-9), "P90 = %.3f (9,25 attendu)", p90);
    int saved = g_polar_percentile;
    g_polar_percentile = 90;
    CHECK(aggregate_cell(g.points[90][12]) == p90, "aggregate_cell suit le réglage global");
    static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
    compute_polar_pct(&g, res, 65, NULL);
    CHECK(res[90][12] == p65, "compute_polar_pct(65) : %.3f", res[90][12]);
    CHECK(g_polar_percentile == 90, "le réglage global n'est pas modifié");
    g_polar_percentile = saved;
    free_polar_grid(&g);

    /* 2. boat.cfg : « pct: 65 » lu et réécrit ; hors bornes ou absent = réglage global (0). */
    char *p = g_build_filename(g_get_tmp_dir(), "pd_typical_boat.cfg", NULL);
    FILE *f = fopen(p, "wb");
    fputs("[boat]\nname = Test\n\n[polars]\n"
          "Course = mains: * ; heads: * ; seas: *\n"
          "Croisiere = mains: * ; heads: * ; seas: * ; pct: 65\n"
          "Bizarre = mains: * ; heads: * ; seas: * ; pct: 20\n", f);
    fclose(f);
    BoatConfig c;
    CHECK(boat_config_load(&c, p), "lecture boat.cfg");
    CHECK(c.n_polars == 3 && c.polars[0].pct == 0 && c.polars[1].pct == 65 && c.polars[2].pct == 0,
          "pct lus : %d, %d, %d", c.polars[0].pct, c.polars[1].pct, c.polars[2].pct);
    CHECK(boat_config_save(&c, p), "écriture boat.cfg");
    BoatConfig d;
    CHECK(boat_config_load(&d, p), "relecture boat.cfg");
    CHECK(d.n_polars == 3 && d.polars[1].pct == 65 && d.polars[0].pct == 0 && strcmp(d.polars[1].name, "Croisiere") == 0,
          "aller-retour : %d polaires, pct %d", d.n_polars, d.polars[1].pct);
    g_unlink(p); g_free(p);

    if (fails) { printf("%d échec(s)\n", fails); return 1; }
    printf("OK : tous les tests passent\n");
    return 0;
}
