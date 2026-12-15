/* test_engine.c — moteur détecté automatiquement : phrase RPM (0183), PGN 127488 (régime)
 * et 127493 (inverseur). Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void line(char *out, size_t n, const char *body) {
    unsigned c = 0;
    for (const char *p = body; *p; p++) c ^= (unsigned char)*p;
    snprintf(out, n, "$%s*%02X", body, c);
}
static bool feed(nmea_data_t *d, const char *body) {
    char s[192];
    line(s, sizeof s, body);
    return parse_nmea_sentence(s, d);
}

/* Trame N2K (PGN diffusé, une seule trame) au format YDRAW. */
static bool frame(nmea_data_t *d, int pgn, const uint8_t *b, int n) {
    char s[128];
    unsigned id = (2u << 26) | ((unsigned)pgn << 8) | 35u;
    int o = snprintf(s, sizeof s, "12:00:00.000 R %08X", id);
    for (int i = 0; i < n; i++) o += snprintf(s + o, sizeof s - o, " %02X", b[i]);
    return parse_ydraw_line(s, d);
}

int main(void) {
    nmea_data_t d;

    /* 1. Phrase RPM : source E au-delà de 100 tr/min = moteur ; arbre (S) et état V ignorés. */
    memset(&d, 0, sizeof d);
    CHECK(!feed(&d, "ERRPM,E,0,1800,,A") && nmea_engine_running(&d), "RPM E 1800 non détecté");
    memset(&d, 0, sizeof d);
    feed(&d, "ERRPM,S,0,400,,A");
    CHECK(!nmea_engine_running(&d), "arbre qui tourne pris pour le moteur (hélice libre à la voile)");
    feed(&d, "ERRPM,E,0,1800,,V");
    CHECK(!nmea_engine_running(&d), "RPM invalide (V) accepté");
    feed(&d, "ERRPM,E,0,-1500,,A");
    CHECK(nmea_engine_running(&d) && nmea_engine_rpm(&d) > 1499, "marche arrière (régime négatif) non détectée");
    feed(&d, "ERRPM,E,0,0,,A");
    CHECK(!nmea_engine_running(&d), "moteur arrêté encore détecté");

    /* 2. N2K : régime 1800 tr/min (7200 × 0,25) ; inverseur au neutre = charge, pas de moteur. */
    memset(&d, 0, sizeof d);
    const uint8_t rpm[8] = { 0, 0x20, 0x1C, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF };   /* 0x1C20 = 7200 */
    frame(&d, 127488, rpm, 8);
    CHECK(nmea_engine_running(&d) && nmea_engine_rpm(&d) > 1799 && nmea_engine_rpm(&d) < 1801, "PGN 127488 : %.0f tr/min", nmea_engine_rpm(&d));
    const uint8_t neutral[8] = { 0, 0xFD, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0xFF };  /* bits 0-1 = 1 : neutre */
    frame(&d, 127493, neutral, 8);
    CHECK(!nmea_engine_running(&d), "inverseur au neutre : moteur pris pour embrayé");
    const uint8_t fwd[8] = { 0, 0xFC, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0xFF };      /* bits 0-1 = 0 : avant */
    frame(&d, 127493, fwd, 8);
    CHECK(nmea_engine_running(&d), "inverseur en avant : moteur non détecté");

    /* 3. Deux moteurs (catamaran) : l'un arrêté, l'autre embrayé -> moteur. */
    memset(&d, 0, sizeof d);
    feed(&d, "ERRPM,E,1,0,,A");
    feed(&d, "ERRPM,E,2,1700,,A");
    feed(&d, "ERRPM,E,1,0,,A");
    CHECK(nmea_engine_running(&d), "un des deux moteurs embrayé non détecté");

    /* 4. Info de régime qui ne vient plus : oubliée après NMEA_ENGINE_HOLD mesures du loch. */
    memset(&d, 0, sizeof d);
    feed(&d, "ERRPM,E,0,1800,,A");
    for (int i = 0; i < NMEA_ENGINE_HOLD + 1; i++) feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    CHECK(!nmea_engine_running(&d), "régime périmé encore pris en compte");

    /* 5. Log horodaté (RMC) : 10 min de voile, 3 min de moteur, 7 min de voile. Le moteur
     *    et la minute qui le suit ne comptent pas : 56 + 38 = 94 points (sans filtre : 116). */
    {
        char *p = g_build_filename(g_get_tmp_dir(), "pd_engine.nmea", NULL);
        FILE *f = fopen(p, "wb");
        char s[192], b[128];
        for (int t = 0; t < 1200; t++) {
            snprintf(b, sizeof b, "GPRMC,%02d%02d%02d.00,A,4700.000,N,00300.000,W,6.0,090.0,151226,,,A",
                     12 + t / 3600, (t / 60) % 60, t % 60);
            line(s, sizeof s, b); fprintf(f, "%s\r\n", s);
            if (t >= 600 && t < 780) { line(s, sizeof s, "ERRPM,E,0,1800,,A"); fprintf(f, "%s\r\n", s); }
            else if (t >= 780)        { line(s, sizeof s, "ERRPM,E,0,0,,A");    fprintf(f, "%s\r\n", s); }
            line(s, sizeof s, "WIMWV,090.0,T,12.0,N,A"); fprintf(f, "%s\r\n", s);
            line(s, sizeof s, "IIVHW,,T,,M,6.00,N,,K"); fprintf(f, "%s\r\n", s);
        }
        fclose(f);
        static polar_grid_t g; init_polar_grid(&g);
        int n = process_file(p, &g, NULL);
        CHECK(n == 94, "log avec 3 min de moteur : %d points (94 attendus)", n);
        free_polar_grid(&g); g_unlink(p); g_free(p);
    }

    printf(fails ? "%d échec(s)\n" : "OK : tous les tests passent\n", fails);
    return fails != 0;
}
