/* test_sustain.c — vitesse tenue : moyenne de la minute, un point par créneau de 10 s
 * (import.c : sustain_push, horloges RMC / YDRAW / VDR). Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define APPROX(a, b, e) (fabs((a) - (b)) < (e))

static sustain_t s;   /* ~50 Ko : hors pile */

/* Pousse des mesures de t0 à t1 (pas dt) ; renvoie le nombre de points émis. */
static int run(double t0, double t1, double dt, int side, double stw, double *last) {
    int n = 0;
    double out[3];
    for (double t = t0; t <= t1 + 1e-9; t += dt)
        if (sustain_push(&s, t, side, 90.0, 12.0, stw, out)) { n++; if (last) *last = out[2]; }
    return n;
}

static double p90(double *v, int n) {
    for (int a = 0; a < n - 1; a++) for (int b = a + 1; b < n; b++) if (v[a] > v[b]) { double x = v[a]; v[a] = v[b]; v[b] = x; }
    double pos = 0.9 * (n - 1); int lo = (int)pos;
    return lo + 1 < n ? v[lo] + (v[lo + 1] - v[lo]) * (pos - lo) : v[lo];
}

static char *tmp_path(const char *name) { return g_build_filename(g_get_tmp_dir(), name, NULL); }

static void nmea_line(FILE *f, const char *body) {
    unsigned c = 0;
    for (const char *p = body; *p; p++) c ^= (unsigned char)*p;
    fprintf(f, "$%s*%02X\r\n", body, c);
}

int main(void) {
    double last = 0;

    /* 1. Cadence 10 s (VDR) : premier point quand la minute est pleine (t = 50 s), puis un par 10 s. */
    sustain_reset(&s);
    CHECK(run(0, 170, 10, 1, 7.0, &last) == 13 && APPROX(last, 7.0, 1e-9), "10 s : points émis");

    /* 2. Trou de 30 s : fenêtre vidée, rien avant une nouvelle minute pleine. */
    sustain_reset(&s);
    int a = run(0, 100, 10, 1, 7.0, NULL), b = run(130, 170, 10, 1, 7.0, NULL), c = run(180, 180, 10, 1, 7.0, NULL);
    CHECK(a == 6 && b == 0 && c == 1, "trou : %d / %d / %d points (6 / 0 / 1 attendus)", a, b, c);

    /* 3. Empannage (changement de bord) : idem, la minute qui suit ne compte pas. */
    sustain_reset(&s);
    a = run(0, 100, 10, 1, 7.0, NULL); b = run(110, 150, 10, -1, 7.0, NULL); c = run(160, 160, 10, -1, 7.0, NULL);
    CHECK(a == 6 && b == 0 && c == 1, "empannage : %d / %d / %d points (6 / 0 / 1 attendus)", a, b, c);

    /* 3 bis. Vent arrière : la TWA bascule entre +179 et -179 sans empannage. Le bord n'est
     *        pas tranché près de 180°, la fenêtre n'est donc pas vidée à chaque bascule. */
    CHECK(twa_side(179.0) == 0 && twa_side(-179.0) == 0 && twa_side(150.0) == 1 && twa_side(-150.0) == -1
          && twa_side(5.0) == 0, "twa_side");
    sustain_reset(&s);
    { int n = 0; double out[3];
      for (int t = 0; t <= 170; t += 10)
          n += sustain_push(&s, t, twa_side((t / 10) % 2 ? 179.0 : -179.0), 179.0, 12.0, 7.0, out);
      CHECK(n == 13, "vent arrière oscillant : %d points (13 attendus)", n); }

    /* 4. Cadence 60 s : aucune minute n'est jamais pleine, rien n'est émis. */
    sustain_reset(&s);
    CHECK(run(0, 1200, 60, 1, 7.0, NULL) == 0, "cadence 60 s : des points émis");

    /* 5. Loch à 2 Hz qui oscille (vagues, surfs : 8 ± 2 kn, période 7 s) : la moyenne efface
     *    les pointes. P90 des mesures brutes ≈ 9,9 kn ; P90 des points tenus ≈ 8 kn. */
    {
        sustain_reset(&s);
        static double raw[700], kept[100];
        int nr = 0, nk = 0;
        double out[3];
        for (double t = 0; t < 300; t += 0.5) {
            double v = 8.0 + 2.0 * sin(2 * M_PI * t / 7.0);
            raw[nr++] = v;
            if (sustain_push(&s, t, 1, 150.0, 20.0, v, out)) kept[nk++] = out[2];
        }
        CHECK(nk >= 24 && nk <= 27, "2 Hz sur 300 s : %d points (≈ 26 attendus, un par 10 s)", nk);
        double pr = p90(raw, nr), pk = p90(kept, nk);
        CHECK(pr > 9.7 && pk < 8.3, "P90 brut %.2f, tenu %.2f (≈ 9,9 / ≈ 8)", pr, pk);
    }

    /* 6. Log NMEA horodaté par des RMC : un point par 10 s ; sans RMC, l'ancien lissage
     *    (un point par mesure du loch). */
    for (int with_rmc = 1; with_rmc >= 0; with_rmc--) {
        char *p = tmp_path(with_rmc ? "pd_rmc.nmea" : "pd_normc.nmea");
        FILE *f = fopen(p, "wb");
        for (int t = 0; t < 120; t++) {
            char b[128];
            if (with_rmc) {
                snprintf(b, sizeof b, "GPRMC,1200%02d.00,A,4700.000,N,00300.000,W,7.0,090.0,151226,,,A", t % 60);
                if (t >= 60) snprintf(b, sizeof b, "GPRMC,1201%02d.00,A,4700.000,N,00300.000,W,7.0,090.0,151226,,,A", t % 60);
                nmea_line(f, b);
            }
            nmea_line(f, "WIMWV,090.0,T,12.0,N,A");
            nmea_line(f, "IIVHW,,T,,M,7.00,N,,K");
        }
        fclose(f);
        static polar_grid_t g; init_polar_grid(&g);
        int n = process_file(p, &g, NULL);
        if (with_rmc) CHECK(n >= 7 && n <= 8, "NMEA + RMC sur 120 s : %d points (7-8 attendus)", n);
        else          CHECK(n == 120, "NMEA sans RMC sur 120 s : %d points (120 attendus)", n);
        free_polar_grid(&g); g_unlink(p); g_free(p);
    }

    /* 7. YDRAW qui passe minuit : l'heure repart de 0 mais la fenêtre n'est pas coupée. */
    {
        nmea_data_t d; memset(&d, 0, sizeof d);
        parse_ydraw_line("23:59:55.000 R 09F50323 FF 2C 01 FF FF 00 FF FF", &d);
        double c1 = d.clock;
        parse_ydraw_line("00:00:05.000 R 09F50323 FF 2C 01 FF FF 00 FF FF", &d);
        CHECK(APPROX(d.clock - c1, 10.0, 1e-6), "minuit YDRAW : écart %.1f s (10 attendu)", d.clock - c1);
    }

    /* 8. VDR qtVlm (TIME 10 s) : valeur manquante -1e6 = trou qui coupe la fenêtre, TWA
     *    négative = bâbord (comptée, et le changement de bord vide la fenêtre). */
    {
        char *p = tmp_path("pd_vdr_test.db");
        g_unlink(p);
        sqlite3 *db;
        sqlite3_open(p, &db);
        sqlite3_exec(db, "CREATE TABLE VDR (TIME INTEGER PRIMARY KEY, TWA FLOAT, TWS FLOAT, STW FLOAT, SOG FLOAT, COMMENT TEXT)", 0, 0, 0);
        sqlite3_exec(db, "BEGIN", 0, 0, 0);
        for (int i = 0; i < 60; i++) {           /* 10 min : 0-3 min tribord, manque à 3 min 30, 3-6 min tribord, 6-10 min bâbord */
            int t = 1000 + i * 10;
            double twa = (i < 36) ? 150.0 : -150.0;
            char q[160];
            if (i == 21) snprintf(q, sizeof q, "INSERT INTO VDR VALUES (%d, -1000000, -1000000, -1000000, 7.0, NULL)", t);
            else         snprintf(q, sizeof q, "INSERT INTO VDR VALUES (%d, %.1f, 18.0, 7.0, 7.0, NULL)", t, twa);
            sqlite3_exec(db, q, 0, 0, 0);
        }
        sqlite3_exec(db, "COMMIT", 0, 0, 0);
        sqlite3_close(db);
        static polar_grid_t g; init_polar_grid(&g);
        int n = process_file(p, &g, NULL);
        /* Créneaux émis : lignes 5-20 (16), 27-35 (9) après le trou, 41-59 (19) après l'empannage. */
        CHECK(n == 44, "VDR : %d points (44 attendus)", n);
        int port = 0;
        for (data_point_t *q = g.points[150][18]; q; q = q->next) port++;
        CHECK(port == 44, "VDR : %d points en 150°/18 kn (bâbord replié compris)", port);
        free_polar_grid(&g); g_unlink(p); g_free(p);
    }

    printf(fails ? "%d échec(s)\n" : "OK : tous les tests passent\n", fails);
    return fails != 0;
}
