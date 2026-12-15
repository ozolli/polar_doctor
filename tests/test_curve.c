/* test_curve.c — courbe d'une TWS (PCHIP) et angles VMG optimaux (polar_data.c :
 * polar_curve, polar_curve_bsp, polar_curve_vmg). Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define APPROX(a, b, e) (fabs((a) - (b)) < (e))

static bool load_text(const char *name, const char *text, PolarData *pd) {
    char *path = g_build_filename(g_get_tmp_dir(), name, NULL);
    FILE *f = fopen(path, "wb");
    fputs(text, f);
    fclose(f);
    init_polar_data(pd);
    bool ok = load_polar_file(path, pd);
    g_unlink(path); g_free(path);
    return ok;
}

static double vmg_at(const polar_curve_t *c, double a) { return polar_curve_bsp(c, a) * cos(a * M_PI / 180.0); }

/* Propriétés vérifiées sur chaque colonne d'une polaire réelle. */
static void check_polar(const char *path) {
    static PolarData pd;
    init_polar_data(&pd);
    CHECK(load_polar_file(path, &pd), "lecture %s", path);
    for (int j = 0; j < pd.num_speeds; j++) {
        double tws = pd.tws_values[j];
        if (tws <= 0) continue;
        static polar_curve_t c;
        polar_curve(&pd, tws, &c);
        if (c.n < 2) continue;
        /* 1. La courbe passe par les rangées et reste entre deux rangées voisines (monotone :
         *    aucune vitesse inventée au-dessus ou au-dessous des mesures). */
        for (int k = 0; k < c.n; k++)
            CHECK(APPROX(polar_curve_bsp(&c, c.twa[k]), c.bsp[k], 1e-9), "%s %g kn : nœud %g° non respecté", path, tws, c.twa[k]);
        for (int k = 0; k + 1 < c.n; k++) {
            double lo = fmin(c.bsp[k], c.bsp[k + 1]) - 1e-9, hi = fmax(c.bsp[k], c.bsp[k + 1]) + 1e-9;
            for (double a = c.twa[k]; a <= c.twa[k + 1]; a += 0.05) {
                double b = polar_curve_bsp(&c, a);
                CHECK(b >= lo && b <= hi, "%s %g kn : %.2f kn à %.2f° hors [%.2f, %.2f]", path, tws, b, a, lo, hi);
                if (b < lo || b > hi) break;
            }
        }
        /* 2. Optimum = maximum de BSP·cos(TWA) sur la courbe (balayage au millième de degré),
         *    jamais moins bon que la meilleure rangée. */
        polar_vmg_t v;
        polar_curve_vmg(&c, &v);
        double bu = 0, au = 0, bd = 0, ad = 180, knot_up = 0, knot_dn = 0;
        for (double a = c.twa[0]; a <= c.twa[c.n - 1]; a += 0.001) {
            double x = vmg_at(&c, a);
            if (a < 90 && x > bu) { bu = x; au = a; }
            if (a > 90 && -x > bd) { bd = -x; ad = a; }
        }
        for (int k = 0; k < c.n; k++) {
            double x = c.bsp[k] * cos(c.twa[k] * M_PI / 180.0);
            if (x > knot_up) knot_up = x;
            if (-x > knot_dn) knot_dn = -x;
        }
        double vu = v.b_up * cos(v.a_up * M_PI / 180.0), vd = -v.b_dn * cos(v.a_dn * M_PI / 180.0);
        if (bu > 1e-6) {
            CHECK(APPROX(vu, bu, 1e-6) && APPROX(v.a_up, au, 0.05), "%s %g kn près : %.2f° %.4f (balayage %.2f° %.4f)", path, tws, v.a_up, vu, au, bu);
            CHECK(vu >= knot_up - 1e-9, "%s %g kn près : VMG %.4f < meilleure rangée %.4f", path, tws, vu, knot_up);
        } else CHECK(v.b_up == 0 && v.a_up == 0, "%s %g kn : près sans courbe = %.1f°", path, tws, v.a_up);
        if (bd > 1e-6) {
            CHECK(APPROX(vd, bd, 1e-6) && APPROX(v.a_dn, ad, 0.05), "%s %g kn portant : %.2f° %.4f (balayage %.2f° %.4f)", path, tws, v.a_dn, vd, ad, bd);
            CHECK(vd >= knot_dn - 1e-9, "%s %g kn portant : VMG %.4f < meilleure rangée %.4f", path, tws, vd, knot_dn);
        } else CHECK(v.b_dn == 0 && v.a_dn == 180, "%s %g kn : portant sans courbe = %.1f°", path, tws, v.a_dn);
    }
}

int main(void) {
    check_polar("Test/figaro3.pol");
    check_polar("Test/CM50.pol");

    /* 3. Nœuds : la colonne sentinelle 0 compte comme une vraie vitesse nulle, une case vide
     *    d'une autre colonne rend la rangée inconnue entre deux colonnes. */
    static PolarData pd;
    CHECK(load_text("pd_curve_knots.pol",
                    "TWA\\TWS;0;10;12\n0;0;0;0\n45;0;5.00;5.50\n90;0;7.00;7.50\n170;0;6.00;0\n", &pd), "lecture nœuds");
    static polar_curve_t c;
    polar_curve(&pd, 10, &c);
    CHECK(c.n == 3 && c.twa[2] == 170 && c.bsp[2] == 6.0, "10 kn : %d nœuds (45, 90, 170 attendus)", c.n);
    polar_curve(&pd, 11, &c);
    CHECK(c.n == 2 && c.twa[1] == 90 && APPROX(c.bsp[1], 7.25, 1e-9), "11 kn : %d nœuds, 170° doit manquer", c.n);
    polar_curve(&pd, 12, &c);
    CHECK(c.n == 2, "12 kn : %d nœuds (170° vide)", c.n);
    polar_curve(&pd, 5, &c);
    CHECK(c.n == 3 && APPROX(c.bsp[0], 2.5, 1e-9) && APPROX(c.bsp[2], 3.0, 1e-9), "5 kn : moitié de la colonne 10 (%d nœuds, %.2f)", c.n, c.n ? c.bsp[0] : 0);
    polar_curve(&pd, 30, &c);
    CHECK(c.n == 2 && c.bsp[1] == 7.5, "30 kn : bornée à la dernière colonne (%d nœuds)", c.n);
    CHECK(polar_curve_bsp(&c, 30) == 0.0 && polar_curve_bsp(&c, 120) == 0.0, "hors des nœuds : rien n'est extrapolé");

    /* 4. L'optimum n'est pas collé à une rangée quand la courbe est lisse. */
    CHECK(load_text("pd_curve_smooth.pol", "TWA\\TWS;0;10\n0;0;0\n40;0;5.00\n50;0;6.50\n60;0;7.00\n", &pd), "lecture lisse");
    polar_curve(&pd, 10, &c);
    polar_vmg_t v;
    polar_curve_vmg(&c, &v);
    CHECK(v.a_up > 40 && v.a_up < 60 && fabs(v.a_up - 50) > 0.05, "près : %.2f° (entre deux rangées attendu)", v.a_up);
    CHECK(v.a_dn == 180 && v.b_dn == 0, "courbe sans portant : %.1f° / %.2f", v.a_dn, v.b_dn);

    /* 5. Une seule rangée : elle est l'optimum de son côté. */
    CHECK(load_text("pd_curve_one.pol", "TWA\\TWS;0;10\n0;0;0\n120;0;6.00\n", &pd), "lecture une rangée");
    polar_curve(&pd, 10, &c);
    polar_curve_vmg(&c, &v);
    CHECK(c.n == 1 && v.a_dn == 120 && v.b_dn == 6.0 && v.b_up == 0, "une rangée : %d nœud, portant %.1f°", c.n, v.a_dn);

    if (fails) { printf("%d échec(s)\n", fails); return 1; }
    printf("OK : tous les tests passent\n");
    return 0;
}
