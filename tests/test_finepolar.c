/* test_finepolar.c — mise à jour : une polaire fine (au degré, au nœud) doit céder aux mesures aussi
 * vite qu'une polaire au pas de 5° / 2 nœuds. Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char *g_path;

/* Polaire plate à 8 nœuds, pas da × ds, puis `minutes` de mesures tenues à 6 nœuds en 90°/10 : valeur publiée. */
static double updated(int da, int ds, int minutes) {
    static PolarData p, out;
    static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
    static polar_grid_t g;
    init_polar_data(&p);
    p.num_speeds = 1;                                      /* sentinelle TWS 0 */
    for (int s = ds; s <= 30; s += ds) p.tws_values[p.num_speeds++] = s;
    for (int a = 0; a <= 180; a += da) {
        p.twa_values[p.num_angles] = a;
        for (int j = 1; j < p.num_speeds; j++) p.polar_data[p.num_angles][j] = a ? 8 : 0;
        p.num_angles++;
    }
    if (!save_polar_file(g_path, &p)) { printf("écriture impossible\n"); exit(1); }
    init_polar_grid(&g);
    load_existing_polar_for_update(g_path, &g);
    for (int i = 0; i < minutes * 6; i++) add_data_point_w(&g, 90, 10, 6, 10, false, 1);
    compute_polar(&g, res);
    build_output_polar(&out, &g, res, &p, NULL);
    free_polar_grid(&g);
    return interpolate_polar_bsp(&out, 90, 10);
}

int main(void) {
    char *dir = g_dir_make_tmp("pd_fine_XXXXXX", NULL);
    g_path = g_build_filename(dir, "p.pol", NULL);
    int step[][2] = { { 5, 2 }, { 1, 1 }, { 2, 1 }, { 1, 2 } };
    for (size_t i = 0; i < G_N_ELEMENTS(step); i++) {
        double v3 = updated(step[i][0], step[i][1], 3), v20 = updated(step[i][0], step[i][1], 20);
        CHECK(fabs(v3 - 8) < 0.01, "pas %d/%d : 3 min ne suffisent pas, valeur gardée (%.2f)", step[i][0], step[i][1], v3);
        CHECK(fabs(v20 - 6) < 0.01, "pas %d/%d : 20 min de mesures à 6 kn → %.2f", step[i][0], step[i][1], v20);
    }
    g_unlink(g_path); g_rmdir(dir);
    g_free(g_path); g_free(dir);
    printf(fails ? "%d ÉCHEC(S)\n" : "OK : tous les tests passent\n", fails);
    return fails != 0;
}
