/* test_stale.c — vent fond + cap (MWD + HDT) : un compas muet ou un vent tombé à zéro ne doit plus
 * produire de points sur l'ancienne valeur. Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int run(nmea_data_t *d, int n, const char *hdt, const char *mwd) {
    int pts = 0;
    for (int i = 0; i < n; i++) {
        if (hdt) pts += parse_nmea_sentence(hdt, d);
        pts += parse_nmea_sentence(mwd, d);
        pts += parse_nmea_sentence("$IIVHW,,T,,M,6.0,N,,K", d);
    }
    return pts;
}

int main(void) {
    const char *mwd = "$IIMWD,090.0,T,,M,15.0,N,7.7,M", *calme = "$IIMWD,090.0,T,,M,0.0,N,0.0,M";
    nmea_data_t d;
    memset(&d, 0, sizeof d);
    int n = run(&d, 100, "$IIHDT,010.0,T", mwd);
    CHECK(n == 100 && fabs(d.twa - 80) < 0.01, "cap reçu : %d points, TWA %.1f", n, d.twa);

    n = run(&d, 600, NULL, mwd);
    CHECK(n > 0 && n <= NMEA_HEADING_HOLD + 1, "compas muet : %d points sur 600", n);
    n = run(&d, 10, "$IIHDT,050.0,T", mwd);
    CHECK(n == 10 && fabs(d.twa - 40) < 0.01, "compas revenu : %d points, TWA %.1f", n, d.twa);

    n = run(&d, 60, "$IIHDT,050.0,T", calme);
    CHECK(n == 0, "vent nul : %d points à TWS %.0f", n, d.tws);
    n = run(&d, 10, "$IIHDT,050.0,T", mwd);
    CHECK(n == 10 && d.tws == 15, "vent revenu : %d points, TWS %.0f", n, d.tws);

    printf(fails ? "%d ÉCHEC(S)\n" : "OK : tous les tests passent\n", fails);
    return fails != 0;
}
