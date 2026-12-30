/*
 * libpolar.h
 * Cœur métier de polar_doctor, INDÉPENDANT de l'UI : types, constantes, globals
 * et prototypes du modèle de polaire, de l'import (NMEA/VDR) et de la config bateau.
 *
 * Ne dépend que de glib (gboolean, g_*) et sqlite3 : aucun toolkit graphique.
 * L'interface est le serveur web (web/server.c), qui se lie à ce cœur.
 */
#ifndef LIBPOLAR_H
#define LIBPOLAR_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <locale.h>
#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <limits.h>
#include <sqlite3.h>
#include <glib.h>
#include <glib/gstdio.h>

#ifdef _WIN32
#include <windows.h>
#endif

// Polaire chargée : toutes les rangées entières de 0 à 180° et 99 colonnes TWS + la sentinelle 0. Un
// fichier plus fin que la grille de mesure (au degré…) serait sinon amputé, puis réécrit amputé.
#define MAX_ANGLES 181
#define MAX_SPEEDS 100

// Constantes pour polar_generator
#define PG_MAX_LINE 512
#define PG_MAX_SPEEDS 100
#define PG_MAX_ANGLES 181
#define PG_ANGLE_STEP 5
#define PG_SPEED_STEP 2

// Agrégation : percentile de la BSP retenu par cellule (90 = P90 par défaut).
#define DEFAULT_POLAR_PERCENTILE 90
#define POLAR_PCT_MIN 50    // bornes acceptées (réglage global et percentile propre à une polaire)
#define POLAR_PCT_MAX 95
extern int g_polar_percentile;
extern int g_min_cell_seconds;   // durée minimale de mesures pour publier une case (défaut MIN_CELL_SECONDS)

// Lissage glissant à l'import NMEA (moyenne mobile sur N points complets).
#define NMEA_SMOOTH_WINDOW 10
#define NMEA_SMOOTH_BUFSZ (NMEA_SMOOTH_WINDOW > 1 ? NMEA_SMOOTH_WINDOW : 1)
#define NMEA_SMOOTH_TWA_BREAK 40.0

// Débruitage du loch (STW) par comparaison à la vitesse fond (SOG).
#define STW_SOG_TOL 1.5
#define STW_SOG_ALPHA 0.1
#define STW_SOG_GAP_RESET 1800
#define STW_SOG_RESEED 20      // rejets consécutifs cohérents avant de se recaler sur un nouvel écart STW-SOG
#define NMEA_WTRUE_HOLD 5      // mesures de vitesse surface sans vent eau avant le repli sur le vent fond
#define NMEA_SOG_HOLD 5        // mesures de vitesse surface sans SOG avant de la tenir pour périmée
#define NMEA_HEADING_HOLD 20   // mesures de vitesse surface sans cap avant de le tenir pour perdu
#define NMEA_CLOCK_HOLD 20     // mesures de vitesse surface sans RMC avant de tenir l'horloge pour perdue
#define ENGINE_MAX 4           // moteurs suivis (numéros d'instance modulo ENGINE_MAX)
#define WIND_REF_HEIGHT 10.0   // hauteur de référence du vent (m) : polaires ORC, GRIB
#define WIND_SHEAR_DEFAULT 0.11 // loi de puissance sur mer, conditions neutres (Hsu et al. 1994, NOAA NDBC)
#define ENGINE_RPM_MIN 100.0   // régime au-delà duquel le moteur tourne
#define NMEA_ENGINE_HOLD 60    // mesures de vitesse surface sans info de régime avant de l'oublier

// ---- Configuration du bateau (inventaire voiles / états de mer + mots-clés moteur) ----
#define BOAT_MAX_ITEMS 32
#define BOAT_TERM_LEN  48
#define BOAT_MAX_POLARS 16
#define BOAT_PATH_LEN 512   // longueur max d'un chemin de bateau/config
#define BOAT_RECENT_MAX 8   // nb de bateaux récents conservés

typedef struct {
    char name[64];
    char mains[BOAT_MAX_ITEMS][BOAT_TERM_LEN]; int n_mains;
    char heads[BOAT_MAX_ITEMS][BOAT_TERM_LEN]; int n_heads;
    char seas[BOAT_MAX_ITEMS][BOAT_TERM_LEN];  int n_seas;
    int pct;   // percentile propre (« pct: 65 » = polaire typique), 0 = réglage global
} PolarDef;

typedef struct {
    char name[128];
    char mainsail[BOAT_MAX_ITEMS][BOAT_TERM_LEN]; int n_mainsail;
    char headsail[BOAT_MAX_ITEMS][BOAT_TERM_LEN]; int n_headsail;
    char seastate[BOAT_MAX_ITEMS][BOAT_TERM_LEN]; int n_seastate;
    char kw_moteur[BOAT_TERM_LEN];
    char kw_charge[BOAT_TERM_LEN];
    double wind_height;   // hauteur de l'anémomètre au-dessus de l'eau (m) ; 0 = pas de correction
    double wind_shear;    // exposant de la loi de puissance ; 0 = WIND_SHEAR_DEFAULT
    PolarDef polars[BOAT_MAX_POLARS]; int n_polars;
} BoatConfig;

extern BoatConfig g_boat_config;
extern char g_boat_config_path[];

typedef struct {
    double tws, twa, bsp;
    bool has_tws, has_twa, has_bsp;
    double sog;
    bool has_sog;
    double twd;       // direction vraie du vent (MWD) ; TWA = TWD - cap
    bool has_twd;
    double heading;   // cap vrai (HDT/HDG/VHW)
    bool has_heading;
    bool has_mwv_true;   // vent eau (MWV,T, PGN 130306 réf. 4) reçu récemment : prioritaire sur le vent fond
    // Fraîcheur : un point n'est émis que si le vent ET la vitesse surface ont été reçus depuis
    // le point précédent (wind_new, stw_new). Les compteurs vieillissent au rythme du loch.
    bool wind_new, stw_new, twd_new;
    int stw_since_wtrue, stw_since_sog;  // mesures de vitesse surface depuis le dernier vent eau / la dernière SOG
    int stw_since_heading;               // idem depuis le dernier cap
    double variation;    // déclinaison magnétique (RMC, HDG), est positive
    bool has_variation;
    int side;            // bord du vent de la dernière mesure : +1 tribord, -1 bâbord, 0 inconnu
    // Horloge des données d'un fichier (s) : date + heure des RMC, ou heure de chaque ligne YDRAW.
    double clock;
    bool has_clock;
    int stw_since_clock; // mesures de vitesse surface depuis la dernière mise à l'heure
    int ydraw_day;       // YDRAW : jours écoulés (l'heure repasse par 0 à minuit)
    // Moteurs (RPM 0183 source E, PGN 127488 régime, 127493 inverseur), par numéro d'instance.
    float eng_rpm[ENGINE_MAX];
    signed char eng_gear[ENGINE_MAX];   // inverseur : 0 avant, 1 neutre, 2 arrière (0 si inconnu)
    int eng_age[ENGINE_MAX];            // mesures de vitesse surface depuis la dernière info de régime
} nmea_data_t;

// Points « tenus » : un point par créneau de SUSTAIN_STEP s, moyenne des mesures des
// SUSTAIN_WINDOW dernières secondes. La fenêtre est vidée sur un trou de données, un
// changement de bord ou de voilure : rien n'est émis pendant la minute qui suit.
#define SUSTAIN_WINDOW 60.0
#define SUSTAIN_STEP   10.0
#define SUSTAIN_GAP    15.0   // trou de données (s) qui coupe la fenêtre
#define SUSTAIN_MAX    1024   // mesures gardées dans la fenêtre (loch jusqu'à ~15 Hz)
typedef struct { double t, twa, tws, stw; } sustain_sample_t;
typedef struct {
    sustain_sample_t buf[SUSTAIN_MAX];
    int first, n;        // tampon circulaire
    int side;            // bord des mesures de la fenêtre (0 = inconnu)
    long slot;           // dernier créneau émis
} sustain_t;
void sustain_reset(sustain_t *s);
bool sustain_push(sustain_t *s, double t, int side, double twa, double tws, double stw, double out[3]);
#define VDR_MISSING -999999.0   // qtVlm écrit -1000000 dans TWA/TWS/STW quand la donnée manque
#define SIDE_DEADBAND 15.0      // à moins de 15° du vent debout ou arrière, le bord n'est pas tranché
int twa_side(double twa_signed); // +1 tribord, -1 bâbord, 0 indécis ; TWA de -180 à 180

typedef struct {
    double offset;
    bool have_offset;
    int run;                    // rejets consécutifs cohérents entre eux (voir stw_sog_accept)
    double run_min, run_max;
} stw_sog_filter_t;

typedef struct {
    double twa[NMEA_SMOOTH_BUFSZ];
    double tws[NMEA_SMOOTH_BUFSZ];
    double bsp[NMEA_SMOOTH_BUFSZ];
    int count;
    int head;
    double last_twa;
    bool have_last;
} nmea_smoother_t;
void nmea_smoother_reset(nmea_smoother_t *s);
void nmea_smoother_push(nmea_smoother_t *s, double twa, double tws, double bsp,
                        double *out_twa, double *out_tws, double *out_bsp);

typedef struct data_point {
    double bsp;
    float w;          // durée de navigation représentée (s) : 10 s pour un point tenu
    bool seed;        // valeur reprise de la polaire existante (mise à jour)
    signed char side; // bord : +1 tribord, -1 bâbord, 0 inconnu (comparaison des bords)
    struct data_point *next;
} data_point_t;

// Durée minimale de mesures pour publier une case, et poids d'une valeur de la polaire
// existante. Une case nouvelle exige MIN_CELL_SECONDS ; une case existante garde sa valeur
// tant que les nouvelles mesures n'atteignent pas MIN_CELL_SECONDS, puis le percentile est
// pondéré par la durée : une valeur existante plus haute que les nouvelles mesures cède
// progressivement entre ~4 et ~9 × SEED_SECONDS de mesures tenues (8 à 19 min).
#define MIN_CELL_SECONDS 300.0
#define SEED_SECONDS     120.0
#define RAW_POINT_SECONDS 1.0   // log NMEA sans heure : un point ≈ une mesure du loch

typedef struct {
    data_point_t *points[PG_MAX_ANGLES][PG_MAX_SPEEDS];
    int angle_min, angle_max, speed_min, speed_max, point_count;
} polar_grid_t;

typedef struct {
    polar_grid_t *grids;
    const PolarDef *defs;
    int n;
    bool fixed;                        // voiles et mer indiquées à l'import : valent pour tous les points
    const char *main, *head, *sea;
} polar_router_t;

extern polar_router_t *g_polar_router;

// Polaire chargée : num_angles rangées TWA × num_speeds colonnes TWS (colonne 0 = sentinelle).
typedef struct {
    double polar_data[MAX_ANGLES][MAX_SPEEDS];
    int tws_values[MAX_SPEEDS];
    int num_speeds;
    int twa_values[MAX_ANGLES];
    int num_angles;
    char filename[256];
} PolarData;

// ---- Prototypes cœur ----

// boat_config.c
void boat_config_init(BoatConfig *c);
char *boat_str_trim(char *s);
void boat_list_add(char list[][BOAT_TERM_LEN], int *n, const char *term);
bool boat_config_load(BoatConfig *c, const char *path);
bool boat_config_save(const BoatConfig *c, const char *path);
bool boat_find_config(const char *folder, char *out, size_t outsz);
bool boat_user_path(const char *in, char *out, size_t outsz);   // ~, guillemets, file://
int boat_recent_load(char list[][BOAT_PATH_LEN], int max);
void boat_recent_add(const char *boat_folder);
bool polar_def_matches(const PolarDef *pd, const char *cur_main,
                       const char *cur_head, const char *cur_sea);
bool polar_name_ok(const char *name);   // nom de polaire utilisable comme nom de fichier <nom>.pol

// import.c
void stw_sog_reset(stw_sog_filter_t *f);
bool stw_sog_accept(stw_sog_filter_t *f, double stw, double sog);
void init_polar_grid(polar_grid_t *grid);
void free_polar_grid(polar_grid_t *grid);
bool verify_checksum(const char *sentence);
int round_to_bucket(double value, int step);
int nmea_split(char *s, char **out, int maxf);
bool nmea_field_num(char **f, int nf, int idx, double *out);
void parse_sog_sentence(const char *type, char **f, int nf, nmea_data_t *data);
bool parse_nmea_sentence(const char *sentence, nmea_data_t *data);
bool nmea_sog_fresh(const nmea_data_t *d);   // SOG récente : utilisable pour le débruitage du loch
bool nmea_clock_fresh(const nmea_data_t *d); // horloge de fichier (RMC, YDRAW) à jour
bool nmea_engine_running(const nmea_data_t *d); // moteur embrayé détecté (régime récent, hors neutre)
double tws_to_ref(double tws);   // vent mesuré en tête de mât ramené à 10 m (bateau ouvert)
double nmea_engine_rpm(const nmea_data_t *d);   // régime le plus élevé parmi les infos récentes
// NMEA 2000 (texte YDRAW) : même contrat que parse_nmea_sentence
bool n2k_apply_frame(int pgn, const uint8_t *d, int len, nmea_data_t *data);
int n2k_pgn_from_id(uint32_t id);
bool parse_ydraw_line(const char *line, nmea_data_t *data);
bool parse_nav_line(const char *line, nmea_data_t *data);   // 0183 ou YDRAW, détecté
// Passerelle série Actisense NGT-1 / NGX-1 (mode Transfer)
typedef struct { uint8_t buf[512]; size_t n; int state, prev; } actisense_rx_t;
void actisense_rx_reset(actisense_rx_t *r);
bool actisense_rx_byte(actisense_rx_t *r, uint8_t c, int *pgn, const uint8_t **data, int *len);
size_t actisense_startup_frame(uint8_t *out, size_t cap);
void add_data_point_w(polar_grid_t *grid, double twa, double tws, double bsp, double seconds, bool seed, int side);
// Comparaison bâbord / tribord : P90 de chaque bord, case par case, là où chaque bord a au
// moins g_min_cell_seconds de mesures. diff = tribord − bâbord (nœuds).
typedef struct { int cells, big; double median, worst; int worst_twa, worst_tws; } side_report_t;
void side_compare(polar_grid_t *grid, side_report_t *r);
double aggregate_cell(data_point_t *head);
double aggregate_cell_pct(data_point_t *head, int pct);
int process_nmea_file(const char *filename, polar_grid_t *grid);
bool vdr_has_column(sqlite3 *db, const char *col);
double vdr_median_step(sqlite3 *db);   // intervalle médian entre lignes (s), 0 si inconnu
bool comment_has_keyword(const char *comment, const char *keyword);
int process_vdr_file(const char *filename, polar_grid_t *grid);
bool is_vdr_file(const char *filename);
int process_file(const char *filename, polar_grid_t *grid);   // nb de points, -1 si illisible
bool load_existing_polar_for_update(const char *filename, polar_grid_t *grid);
void drop_seed_points(polar_grid_t *grid);   // retire les valeurs reprises d'une polaire, garde les mesures
void compute_polar(polar_grid_t *grid, double result[PG_MAX_ANGLES][PG_MAX_SPEEDS]);
void compute_polar_pct(polar_grid_t *grid, double result[PG_MAX_ANGLES][PG_MAX_SPEEDS], int pct);

// polar_data.c
typedef struct { int measured, kept, filled, empty; } polar_build_stats_t;
// Polaire à écrire depuis la grille agrégée. orig = polaire existante (mise à jour) ou NULL :
// sa grille (colonnes impaires, colonne de tempête à zéro…) et ses valeurs sont conservées là où
// il n'y a pas de nouvelles mesures. Ligne 0° toujours à zéro ; trous intérieurs interpolés.
void build_output_polar(PolarData *out, polar_grid_t *grid, double polar[PG_MAX_ANGLES][PG_MAX_SPEEDS],
                        const PolarData *orig, polar_build_stats_t *stats);
void load_polar_from_grid(PolarData *data, polar_grid_t *grid, double polar[PG_MAX_ANGLES][PG_MAX_SPEEDS]);
void init_polar_data(PolarData *data);
// Lecture tolérante : ';' ou tabulation, virgule décimale acceptée, valeurs absentes, non finies ou
// négatives lues comme 0 (case vide), rangées triées par TWA (doublon ou TWA hors 0-180 ignoré),
// colonne TWS qui ne croît pas ignorée : la courbe et l'interpolation supposent des TWA et des TWS
// strictement croissants. TWA et TWS arrondies au degré et au nœud. Écriture atomique.
gboolean load_polar_file(const char *filename, PolarData *data);
gboolean save_polar_file(const char *filename, const PolarData *data);
double interpolate_polar_bsp(const PolarData *data, double twa, double tws);
// Courbe d'une TWS (polar_data.c) : nœuds = rangées connues, interpolation cubique monotone
// (PCHIP) de la BSP en TWA, pentes m en nœuds/degré. Commune au diagramme, au mode dynamique et
// au tableau VMG. polar_vmg_t : angle et BSP du meilleur VMG au près (0/0 si la courbe n'y va
// pas) et au portant (180/0 si la courbe n'y va pas).
typedef struct { int n; double twa[MAX_ANGLES], bsp[MAX_ANGLES], m[MAX_ANGLES]; } polar_curve_t;
typedef struct { double a_up, b_up, a_dn, b_dn; } polar_vmg_t;
void polar_curve(const PolarData *data, double tws, polar_curve_t *c);
double polar_curve_bsp(const polar_curve_t *c, double twa);
void polar_curve_vmg(const polar_curve_t *c, polar_vmg_t *v);

#endif // LIBPOLAR_H
