/* test_paths.c — chemins saisis dans l'interface (boat_config.c : boat_user_path) et import
 * d'un fichier absent (import.c). Lancer : make test */
#include "libpolar.h"
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("ÉCHEC l.%d : ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const char *up(const char *in) {
    static char out[BOAT_PATH_LEN];
    if (!boat_user_path(in, out, sizeof out)) snprintf(out, sizeof out, "<refusé>");
    return out;
}

int main(void) {
    const char *home = g_get_home_dir();
    /* Même construction que boat_user_path() : sous Windows le reste du chemin garde ses « / »
     * (home\Nav/log.nmea), que Windows accepte. */
    char *want = g_build_filename(home, "Nav/log.nmea", NULL);

    /* 1. Dossier personnel : « ~ », « ~/… » ; « ~autre » et un « ~ » au milieu restent tels quels. */
    CHECK(strcmp(up("~/Nav/log.nmea"), want) == 0, "~/ : %s", up("~/Nav/log.nmea"));
    CHECK(strcmp(up("~"), home) == 0 && strcmp(up("~/"), home) == 0, "~ seul : %s", up("~"));
    CHECK(strcmp(up("~bob/x.db"), "~bob/x.db") == 0, "~bob : %s", up("~bob/x.db"));
    CHECK(strcmp(up("/data/a~b.db"), "/data/a~b.db") == 0, "~ au milieu : %s", up("/data/a~b.db"));

    /* 2. Copier-coller : blancs autour, guillemets englobants, URI file:// (espaces encodés). */
    CHECK(strcmp(up("  ~/Nav/log.nmea \t"), want) == 0, "blancs : %s", up("  ~/Nav/log.nmea \t"));
    CHECK(strcmp(up("'/data/Mon VDR.db'"), "/data/Mon VDR.db") == 0, "guillemets simples : %s", up("'/data/Mon VDR.db'"));
    CHECK(strcmp(up("\"~/Nav/log.nmea\""), want) == 0, "guillemets doubles : %s", up("\"~/Nav/log.nmea\""));
#ifdef G_OS_WIN32
    CHECK(strcmp(up("file:///C:/data/Mon%20VDR.db"), "C:\\data\\Mon VDR.db") == 0, "URI : %s", up("file:///C:/data/Mon%20VDR.db"));
#else
    CHECK(strcmp(up("file:///data/Mon%20VDR.db"), "/data/Mon VDR.db") == 0, "URI : %s", up("file:///data/Mon%20VDR.db"));
#endif
    CHECK(strcmp(up("'/data/x.db"), "'/data/x.db") == 0, "guillemet non fermé : %s", up("'/data/x.db"));

    /* 3. Vide ou trop long : refusé. */
    CHECK(strcmp(up("   "), "<refusé>") == 0 && strcmp(up("\"\""), "<refusé>") == 0, "vide accepté");
    char small[8];
    CHECK(!boat_user_path("/un/chemin/trop/long", small, sizeof small), "chemin tronqué accepté");

    /* 4. Import d'une base VDR absente : échec, et aucun fichier vide créé à sa place. */
    char *db = g_build_filename(g_get_tmp_dir(), "pd_absent_vdr.db", NULL);
    g_unlink(db);
    static polar_grid_t g; init_polar_grid(&g);
    CHECK(process_file(db, &g, NULL) < 0, "VDR absent accepté");
    CHECK(!g_file_test(db, G_FILE_TEST_EXISTS), "VDR absent : %s a été créé", db);
    g_unlink(db); g_free(db); g_free(want);

    if (fails) { printf("%d échec(s)\n", fails); return 1; }
    printf("OK : tous les tests passent\n");
    return 0;
}
