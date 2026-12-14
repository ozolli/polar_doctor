/* test_nmea.c — lot « fiabilité des données » (import.c) : cap HDG magnétique, paires
 * fraîches vent + vitesse, repli sur le vent fond, SOG périmée, filtre du loch.
 * Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define APPROX(a, b, e) (fabs((a) - (b)) < (e))

/* Phrase NMEA avec sa somme de contrôle, puis passage au décodeur. */
static bool feed(nmea_data_t *d, const char *body) {
    char s[128];
    unsigned c = 0;
    for (const char *p = body; *p; p++) c ^= (unsigned char)*p;
    snprintf(s, sizeof s, "$%s*%02X", body, c);
    return parse_nmea_sentence(s, d);
}

int main(void) {
    nmea_data_t d;

    /* 1. HDG = cap MAGNÉTIQUE : vrai = 45 + 0 (déviation) − 5 (déclinaison W) = 40,
     *    et MWD 100° vrai -> TWA 60. Avant : 45 pris pour vrai -> TWA 55. */
    memset(&d, 0, sizeof d);
    feed(&d, "WIMWD,100.0,T,,M,12.0,N,,M");
    feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    CHECK(feed(&d, "HCHDG,45.0,0.0,E,5.0,W"), "HDG complète le point");
    CHECK(APPROX(d.heading, 40.0, 0.01) && APPROX(d.twa, 60.0, 0.01), "cap %.2f twa %.2f (40 / 60 attendus)", d.heading, d.twa);

    /* 2. HDG sans déclinaison : prise dans la RMC précédente. */
    memset(&d, 0, sizeof d);
    feed(&d, "GPRMC,120000,A,4700.000,N,00300.000,W,6.0,040.0,150926,5.0,W,A");
    feed(&d, "WIMWD,100.0,T,,M,12.0,N,,M");
    feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    CHECK(feed(&d, "HCHDG,45.0,,,,"), "HDG + déclinaison RMC complète le point");
    CHECK(APPROX(d.twa, 60.0, 0.01), "twa %.2f (60 attendu)", d.twa);

    /* 3. HDG sans aucune déclinaison connue : ignoré (pas de TWA plutôt qu'une TWA fausse). */
    memset(&d, 0, sizeof d);
    feed(&d, "WIMWD,100.0,T,,M,12.0,N,,M");
    feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    CHECK(!feed(&d, "HCHDG,45.0,,,,") && !d.has_twa, "HDG sans déclinaison accepté");

    /* 4. Paire fraîche : un vent reçu une fois ne fait qu'un point, même si le loch continue.
     *    (Avant : chaque VHW refaisait un point avec le même vent, indéfiniment.) */
    memset(&d, 0, sizeof d);
    feed(&d, "WIMWV,045.0,T,12.0,N,A");
    int pts = 0;
    for (int i = 0; i < 10; i++) pts += feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    CHECK(pts == 1, "anémomètre muet : %d points (1 attendu)", pts);

    /* 5. Vent à 4 Hz, loch à 1 Hz : un point par seconde, pas un par phrase de vent. */
    memset(&d, 0, sizeof d);
    pts = 0;
    for (int s = 0; s < 10; s++) {
        for (int k = 0; k < 4; k++) pts += feed(&d, "WIMWV,045.0,T,12.0,N,A");
        pts += feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    }
    CHECK(pts == 10, "vent 4 Hz / loch 1 Hz sur 10 s : %d points (10 attendus)", pts);

    /* 6. Le vent eau disparaît, le vent fond continue : repli après NMEA_WTRUE_HOLD mesures
     *    de vitesse. (Avant : MWV,T vu une fois désactivait MWD jusqu'à la fin.) */
    memset(&d, 0, sizeof d);
    feed(&d, "IIHDT,040.0,T");
    feed(&d, "WIMWV,045.0,T,12.0,N,A");
    feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    pts = 0;
    for (int i = 0; i < NMEA_WTRUE_HOLD + 3; i++) {
        pts += feed(&d, "WIMWD,110.0,T,,M,14.0,N,,M");
        pts += feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    }
    CHECK(!d.has_mwv_true && pts >= 2 && APPROX(d.twa, 70.0, 0.01) && APPROX(d.tws, 14.0, 0.01),
          "repli vent fond : %d points, twa %.1f tws %.1f (70 / 14 attendus)", pts, d.twa, d.tws);

    /* 7. Tant que le vent eau est là, le vent fond est ignoré. */
    memset(&d, 0, sizeof d);
    feed(&d, "IIHDT,040.0,T");
    feed(&d, "WIMWV,045.0,T,12.0,N,A");
    feed(&d, "WIMWD,110.0,T,,M,14.0,N,,M");
    feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    CHECK(d.has_mwv_true && APPROX(d.twa, 45.0, 0.01), "vent eau écrasé par MWD : twa %.1f", d.twa);

    /* 8. SOG périmée : après NMEA_SOG_HOLD mesures de vitesse sans SOG, plus de débruitage. */
    memset(&d, 0, sizeof d);
    feed(&d, "GPVTG,040.0,T,,M,6.0,N,11.1,K,A");
    CHECK(nmea_sog_fresh(&d), "SOG fraîche");
    for (int i = 0; i < NMEA_SOG_HOLD + 1; i++) feed(&d, "IIVHW,,T,,M,6.0,N,,K");
    CHECK(!nmea_sog_fresh(&d), "SOG périmée toujours utilisée");

    /* 9. Filtre du loch : un premier point aberrant ne bloque plus tout. */
    {
        stw_sog_filter_t f; stw_sog_reset(&f);
        stw_sog_accept(&f, 0.5, 6.0);              /* roue à aube bloquée au démarrage */
        int ok = 0;
        for (int i = 0; i < 60; i++) ok += stw_sog_accept(&f, 6.1, 6.0);
        CHECK(ok >= 60 - STW_SOG_RESEED, "amorce fausse : %d points sains acceptés sur 60", ok);
    }
    /* 10. ... mais des sauts erratiques restent rejetés. */
    {
        stw_sog_filter_t f; stw_sog_reset(&f);
        stw_sog_accept(&f, 6.0, 6.0);
        int ok = 0;
        for (int i = 0; i < 60; i++) ok += stw_sog_accept(&f, (i % 2) ? 9.0 : 2.0, 6.0);
        CHECK(ok == 0, "sauts erratiques : %d acceptés (0 attendu)", ok);
    }

    printf(fails ? "%d échec(s)\n" : "OK : tous les tests passent\n", fails);
    return fails != 0;
}
