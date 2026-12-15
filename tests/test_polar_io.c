/* test_polar_io.c — ensemencement d'une polaire existante et conversion grille -> .pol
 * (import.c, polar_data.c). Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define APPROX(a, b, e) (fabs((a) - (b)) < (e))
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char *write_tmp(const char *name, const char *text) {
    char *path = g_build_filename(g_get_tmp_dir(), name, NULL);
    FILE *f = fopen(path, "wb");
    fputs(text, f);
    fclose(f);
    return path;
}

/* Case (angle, vent) remplie de 5 minutes de points tenus (30 x 10 s) à la vitesse donnée. */
static void fill(polar_grid_t *g, int twa, int tws, double bsp) {
    for (int k = 0; k < 30; k++) add_data_point_w(g, twa, tws, bsp, SUSTAIN_STEP, false, 0);
}

static int col_of(PolarData *p, int tws) {
    for (int j = 0; j < p->num_speeds; j++) if (p->tws_values[j] == tws) return j;
    return -1;
}

int main(void) {
    /* 1. Ensemencement : le format écrit par Polar Doctor (';'), les tabulations et le
     *    CRLF donnent le même résultat (4 cases, une valeur reprise chacune). */
    const char *variants[][2] = {
        { "pd_seed_semicolon.pol", "TWA\\TWS;0;6;10\n45;0.00;5.00;6.00\n90;0.00;6.50;7.50\n" },
        { "pd_seed_tab.pol",       "TWA\\TWS\t0\t6\t10\n45\t0.00\t5.00\t6.00\n90\t0.00\t6.50\t7.50\n" },
        { "pd_seed_crlf.pol",      "TWA\\TWS;0;6;10\r\n45;0.00;5.00;6.00\r\n90;0.00;6.50;7.50\r\n" },
    };
    for (int v = 0; v < 3; v++) {
        static polar_grid_t g; init_polar_grid(&g);
        char *p = write_tmp(variants[v][0], variants[v][1]);
        CHECK(load_existing_polar_for_update(p, &g), "%s : lecture", variants[v][0]);
        CHECK(g.point_count == 4, "%s : %d points ensemencés (4 attendus)", variants[v][0], g.point_count);
        CHECK(aggregate_cell(g.points[90][10]) > 7.49 && aggregate_cell(g.points[90][10]) < 7.51,
              "%s : case 90°/10 kn = %.2f", variants[v][0], aggregate_cell(g.points[90][10]));
        free_polar_grid(&g); g_unlink(p); g_free(p);
    }

    /* 2. Plage de vent de 2 à 70 kn (35 colonnes) : pas de débordement, sentinelle en tête,
     *    et l'aller-retour .pol conserve tout. */
    {
        static polar_grid_t g; init_polar_grid(&g);
        for (int tws = 2; tws <= 70; tws += 2)
            for (int twa = 30; twa <= 180; twa += 5) fill(&g, twa, tws, 3.0 + tws * 0.1);
        static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
        static PolarData pd;
        compute_polar(&g, res);
        load_polar_from_grid(&pd, &g, res);
        CHECK(pd.num_speeds == 36 && pd.num_speeds <= MAX_SPEEDS, "colonnes : %d (36 attendues)", pd.num_speeds);
        CHECK(pd.tws_values[0] == 0 && pd.tws_values[1] == 2 && pd.tws_values[35] == 70,
              "en-tête : %d, %d … %d", pd.tws_values[0], pd.tws_values[1], pd.tws_values[35]);
        CHECK(pd.num_angles == 32 && pd.twa_values[0] == 0, "rangées : %d (32 attendues : 0°, puis 30° à 180°)", pd.num_angles);

        char *p = g_build_filename(g_get_tmp_dir(), "pd_wide.pol", NULL);
        CHECK(save_polar_file(p, &pd), "écriture %s", p);
        static PolarData back;
        init_polar_data(&back);
        CHECK(load_polar_file(p, &back), "relecture");
        CHECK(back.num_speeds == 36, "relecture : %d colonnes", back.num_speeds);
        int c70 = col_of(&back, 70);
        CHECK(c70 > 0 && back.polar_data[back.num_angles - 1][c70] > 9.99, "case 180°/70 kn perdue");

        /* 3. Mise à jour : on repart de ce fichier ';' et on ajoute une mesure — les 35
         *    colonnes d'origine doivent être conservées (avant : polaire remplacée). */
        static polar_grid_t u; init_polar_grid(&u);
        load_existing_polar_for_update(p, &u);
        fill(&u, 90, 12, 9.0);
        compute_polar(&u, res);
        static PolarData up;
        load_polar_from_grid(&up, &u, res);
        CHECK(up.num_speeds == 36, "mise à jour : %d colonnes (36 attendues)", up.num_speeds);
        free_polar_grid(&u);
        free_polar_grid(&g); g_unlink(p); g_free(p);
    }

    /* 4. Les colonnes et rangées sans aucune mesure ne sont pas écrites (elles vaudraient 0). */
    {
        static polar_grid_t g; init_polar_grid(&g);
        fill(&g, 60, 8, 5.0); fill(&g, 60, 12, 6.0);
        fill(&g, 90, 8, 5.5); fill(&g, 90, 12, 6.5);
        static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
        static PolarData pd;
        compute_polar(&g, res);
        load_polar_from_grid(&pd, &g, res);
        CHECK(pd.num_speeds == 3 && pd.tws_values[1] == 8 && pd.tws_values[2] == 12,
              "colonnes : %d (0, 8, 12 attendues)", pd.num_speeds);
        CHECK(pd.num_angles == 3 && pd.twa_values[0] == 0 && pd.twa_values[1] == 60 && pd.twa_values[2] == 90,
              "rangées : %d (0, 60, 90 attendues)", pd.num_angles);
        free_polar_grid(&g);
    }

    /* 5. Durée minimale : une case nouvelle n'est publiée qu'à 5 minutes de mesures. */
    {
        static polar_grid_t g; init_polar_grid(&g);
        for (int k = 0; k < 29; k++) add_data_point_w(&g, 90, 12, 7.0, SUSTAIN_STEP, false, 0);
        CHECK(aggregate_cell(g.points[90][12]) == 0.0, "case de 290 s publiée");
        add_data_point_w(&g, 90, 12, 7.0, SUSTAIN_STEP, false, 0);
        CHECK(APPROX(aggregate_cell(g.points[90][12]), 7.0, 1e-9), "case de 300 s non publiée");
        free_polar_grid(&g);
    }

    /* 6. Case existante (8 kn) et nouvelles mesures moins bonnes (6 kn) : inchangée avant
     *    5 min, puis cède progressivement, et disparaît vers 19 min (P90 pondéré). */
    {
        double got[4]; int mins[4] = { 3, 7, 10, 20 };
        for (int m = 0; m < 4; m++) {
            static polar_grid_t g; init_polar_grid(&g);
            add_data_point_w(&g, 90, 12, 8.0, SEED_SECONDS, true, 0);
            for (int k = 0; k < mins[m] * 6; k++) add_data_point_w(&g, 90, 12, 6.0, SUSTAIN_STEP, false, 0);
            got[m] = aggregate_cell(g.points[90][12]);
            free_polar_grid(&g);
        }
        CHECK(APPROX(got[0], 8.0, 1e-9), "3 min : %.2f (8,00 attendu, mesures trop courtes)", got[0]);
        CHECK(APPROX(got[1], 8.0, 1e-9), "7 min : %.2f (8,00 attendu, valeur existante encore dominante)", got[1]);
        CHECK(got[2] > 6.0 && got[2] < 8.0, "10 min : %.2f (entre 6 et 8 attendu)", got[2]);
        CHECK(APPROX(got[3], 6.0, 1e-9), "20 min : %.2f (6,00 attendu)", got[3]);
    }

    /* 7. Case existante (8 kn) et nouvelles mesures meilleures (9 kn) : monte dès 5 min. */
    {
        static polar_grid_t g; init_polar_grid(&g);
        add_data_point_w(&g, 90, 12, 8.0, SEED_SECONDS, true, 0);
        for (int k = 0; k < 30; k++) add_data_point_w(&g, 90, 12, 9.0, SUSTAIN_STEP, false, 0);
        CHECK(APPROX(aggregate_cell(g.points[90][12]), 9.0, 1e-9), "5 min meilleures : %.2f (9,00 attendu)",
              aggregate_cell(g.points[90][12]));
        free_polar_grid(&g);
    }

    /* 8. Percentile pondéré, poids égaux : 1..10 kn -> P90 = 9,5 (milieu entre 9 et 10). */
    {
        static polar_grid_t g; init_polar_grid(&g);
        for (int k = 1; k <= 10; k++) add_data_point_w(&g, 90, 12, k, 30.0, false, 0);
        CHECK(APPROX(aggregate_cell(g.points[90][12]), 9.5, 1e-9), "P90 pondéré : %.2f (9,50 attendu)",
              aggregate_cell(g.points[90][12]));
        free_polar_grid(&g);
    }

    /* 9. Mise à jour sur la grille d'origine : colonnes impaires (25 kn), angle hors grille de
     *    5° (52°) et colonne de tempête à zéro (60 kn) conservés tels quels ; seule la case
     *    qui a reçu 5 min de nouvelles mesures change. (Avant : 25 -> 26, 52 -> 50, 60 perdue.) */
    {
        char *p = write_tmp("pd_orig.pol",
            "TWA\\TWS;0;10;25;60\n0;0.00;0.00;0.00;0.00\n52;0.00;5.00;7.50;0.00\n90;0.00;7.00;9.50;0.00\n");
        static polar_grid_t g; init_polar_grid(&g);
        load_existing_polar_for_update(p, &g);
        fill(&g, 90, 10, 9.0);                       /* 5 min meilleures à 90°/10 kn */
        static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
        compute_polar(&g, res);
        static PolarData orig, out;
        init_polar_data(&orig);
        load_polar_file(p, &orig);
        polar_build_stats_t st;
        build_output_polar(&out, &g, res, &orig, &st);
        CHECK(out.num_speeds == 4 && out.tws_values[2] == 25 && out.tws_values[3] == 60, "colonnes 0/10/25/60 conservées");
        CHECK(out.num_angles == 3 && out.twa_values[1] == 52, "lignes 0/52/90 conservées");
        int r52 = 1, r90 = 2, c10 = 1, c25 = 2, c60 = 3;
        CHECK(APPROX(out.polar_data[r52][c25], 7.5, 1e-9) && APPROX(out.polar_data[r90][c25], 9.5, 1e-9),
              "valeurs d'origine modifiées : %.2f / %.2f", out.polar_data[r52][c25], out.polar_data[r90][c25]);
        CHECK(out.polar_data[r90][c60] == 0.0 && out.polar_data[r52][c60] == 0.0, "colonne de tempête perdue");
        CHECK(APPROX(out.polar_data[r90][c10], 9.0, 1e-9), "case mise à jour : %.2f (9,00 attendu)", out.polar_data[r90][c10]);
        CHECK(st.measured == 1 && st.kept == 5, "bilan : %d mesurées / %d reprises", st.measured, st.kept);
        free_polar_grid(&g); g_unlink(p); g_free(p);
    }

    /* 10. Création : trou intérieur interpolé, trou extérieur laissé à 0, ligne 0° à zéro. */
    {
        static polar_grid_t g; init_polar_grid(&g);
        fill(&g, 90, 8, 6.0); fill(&g, 90, 12, 8.0);   /* 90° : 8 et 12 kn, pas 10 */
        fill(&g, 60, 10, 6.5);                          /* la colonne 10 kn existe par 60° */
        fill(&g, 120, 14, 9.0);                         /* 120°/14 kn : colonne 14 */
        static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
        compute_polar(&g, res);
        static PolarData out;
        polar_build_stats_t st;
        build_output_polar(&out, &g, res, NULL, &st);
        int c8 = col_of(&out, 8), c10 = col_of(&out, 10), c14 = col_of(&out, 14), r90 = 2, r60 = 1;
        CHECK(out.twa_values[0] == 0 && out.polar_data[0][c10] == 0.0, "ligne 0° absente ou non nulle");
        CHECK(APPROX(out.polar_data[r90][c10], 7.0, 1e-9), "90°/10 kn interpolé : %.2f (7,00 attendu)", out.polar_data[r90][c10]);
        CHECK(out.polar_data[r60][c14] == 0.0 && out.polar_data[r60][c8] == 0.0,
              "60° hors des mesures (8 et 14 kn) : %.2f / %.2f, 0 attendu", out.polar_data[r60][c8], out.polar_data[r60][c14]);
        CHECK(st.filled >= 1 && st.empty >= 2, "bilan : %d interpolées, %d vides", st.filled, st.empty);
        free_polar_grid(&g);
    }

    /* 11. Bâbord / tribord : 5 min de chaque bord dans la même case, tribord 0,6 kn plus rapide. */
    {
        static polar_grid_t g; init_polar_grid(&g);
        for (int k = 0; k < 30; k++) add_data_point_w(&g, 90, 12, 7.0, SUSTAIN_STEP, false, -1);
        for (int k = 0; k < 30; k++) add_data_point_w(&g, 90, 12, 7.6, SUSTAIN_STEP, false, 1);
        for (int k = 0; k < 20; k++) add_data_point_w(&g, 60, 12, 6.0, SUSTAIN_STEP, false, -1);  /* un seul bord */
        for (int k = 0; k < 40; k++) add_data_point_w(&g, 60, 12, 6.0, SUSTAIN_STEP, false, 1);
        side_report_t r;
        side_compare(&g, &r);
        CHECK(r.cells == 1 && r.big == 1 && APPROX(r.median, 0.6, 1e-9) && r.worst_twa == 90 && r.worst_tws == 12,
              "bords : %d cases, médiane %+.2f, pire %d°/%d", r.cells, r.median, r.worst_twa, r.worst_tws);
        free_polar_grid(&g);
    }

    /* 12. Lecture tolérante : nan/inf/négatif = case vide, rangées remises dans l'ordre, doublon de
     *     TWA et colonne TWS qui ne croît pas ignorés ; la courbe n'a alors ni NaN ni pas nul. */
    {
        char *p = write_tmp("pd_messy.pol",
            "TWA\\TWS;0;6;10;8;12\n"
            "90;0;6.5;nan;9.9;-1\n"
            "45;0;5.0;6.0;9.9;inf\n"
            "90;0;1.0;1.0;1.0;1.0\n"
            "60;0;5.5;6.5;9.9;7.0\n");
        static PolarData pd;
        CHECK(load_polar_file(p, &pd), "lecture du .pol désordonné");
        CHECK(pd.num_speeds == 4 && pd.tws_values[3] == 12, "colonnes : %d, dernière %d (0, 6, 10, 12 attendues)",
              pd.num_speeds, pd.tws_values[pd.num_speeds - 1]);
        CHECK(pd.num_angles == 3 && pd.twa_values[0] == 45 && pd.twa_values[1] == 60 && pd.twa_values[2] == 90,
              "rangées : %d (45, 60, 90 attendues)", pd.num_angles);
        CHECK(pd.polar_data[2][1] == 6.5 && pd.polar_data[2][2] == 0.0 && pd.polar_data[2][3] == 0.0,
              "90° : %.2f / %.2f / %.2f (6,5 puis vides : premier 90° gardé, nan et -1 vides)",
              pd.polar_data[2][1], pd.polar_data[2][2], pd.polar_data[2][3]);
        CHECK(pd.polar_data[0][3] == 0.0 && pd.polar_data[1][3] == 7.0, "inf vide, 60°/12 kn = %.2f", pd.polar_data[1][3]);
        polar_curve_t c;
        polar_curve(&pd, 6, &c);
        bool finite = c.n == 3;
        for (int k = 0; k < c.n; k++) finite = finite && isfinite(c.bsp[k]) && isfinite(c.m[k]);
        CHECK(finite, "courbe 6 kn : %d nœuds, valeurs finies attendues", c.n);
        g_unlink(p); g_free(p);
    }

    /* 13. Noms de polaires : <nom>.pol dans le dossier du bateau, rien d'autre. */
    {
        const char *good[] = { "Pres", "Croisière P65", "GV 1 ris + J2" };
        const char *bad[] = { "", "../x", "a/b", "a\\b", ".cache", "C:x", "a=b", "a;b", "x?", "<p>" };
        for (size_t i = 0; i < G_N_ELEMENTS(good); i++) CHECK(polar_name_ok(good[i]), "nom refusé : %s", good[i]);
        for (size_t i = 0; i < G_N_ELEMENTS(bad); i++) CHECK(!polar_name_ok(bad[i]), "nom accepté : %s", bad[i]);
    }

    printf(fails ? "%d échec(s)\n" : "OK : tous les tests passent\n", fails);
    return fails != 0;
}
