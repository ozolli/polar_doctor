/*
 * libpolar.c — définitions des variables globales du cœur métier.
 * Isolées du serveur pour que tout programme puisse
 * se lier au cœur (polar_data + import + boat_config).
 */
#include "libpolar.h"

int g_polar_percentile = DEFAULT_POLAR_PERCENTILE;
int g_min_cell_seconds = (int)MIN_CELL_SECONDS;
BoatConfig g_boat_config;
char g_boat_config_path[BOAT_PATH_LEN] = "";
polar_router_t *g_polar_router = NULL;
polar_grid_t *g_live_grid = NULL;
double g_live_cur_twa = 0.0, g_live_cur_bsp = 0.0;
