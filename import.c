#include "libpolar.h"

/* Progression abstraite : relaie un message à l'UI si un callback est fourni. */
static void prog(ProgressContext *p, const char *msg) {
    if (p && p->update) p->update(p->ud, msg);
}

// Filtre de débruitage STW (offset STW-SOG suivi par EMA)
void stw_sog_reset(stw_sog_filter_t *f) { f->have_offset = false; f->run = 0; }

// true = STW plausible (à garder) ; false = saut anormal (à rejeter). Met à jour
// l'offset sur les points acceptés ; le premier point amorce l'offset.
// Sortie de blocage : si l'offset de référence est faux (premier point aberrant, roue à
// aube bloquée au démarrage) ou si le courant change franchement, tous les points sains
// seraient rejetés indéfiniment. Une série de STW_SOG_RESEED rejets cohérents entre eux
// (écart stable) recale donc l'offset ; des sauts erratiques, eux, restent rejetés.
bool stw_sog_accept(stw_sog_filter_t *f, double stw, double sog) {
    double inst = stw - sog;
    if (!f->have_offset) { f->offset = inst; f->have_offset = true; f->run = 0; return true; }
    if (fabs(inst - f->offset) > STW_SOG_TOL) {
        if (f->run == 0) { f->run_min = f->run_max = inst; }
        if (inst < f->run_min) f->run_min = inst;
        if (inst > f->run_max) f->run_max = inst;
        if (f->run_max - f->run_min > STW_SOG_TOL) {   // série incohérente : on repart de ce point
            f->run = 0; f->run_min = f->run_max = inst;
        }
        if (++f->run >= STW_SOG_RESEED) { f->offset = inst; f->run = 0; return true; }
        return false;
    }
    f->run = 0;
    f->offset = STW_SOG_ALPHA * inst + (1.0 - STW_SOG_ALPHA) * f->offset;
    return true;
}

// ---- Points « tenus » : moyenne glissante sur SUSTAIN_WINDOW secondes -------------------
// Une mesure instantanée porte les vagues et les surfs : sur des VDR réels (10 s), le P90
// des mesures instantanées dépassait de 0,45 kn en médiane, et jusqu'à 3 kn au portant
// dans la brise, celui des vitesses moyennées sur la minute. On publie donc la vitesse
// tenue : un point par créneau de SUSTAIN_STEP s, moyenne de la dernière minute.
// Bord du vent pour une TWA signée (-180..180, négative = bâbord). Près du vent arrière
// (ou debout), le signe bascule au gré du bruit de l'anémomètre sans qu'on empanne : le
// bord n'y est pas tranché (0), pour ne pas voir un empannage à chaque oscillation.
int twa_side(double twa_signed) {
    double a = fabs(twa_signed);
    if (a < SIDE_DEADBAND || a > 180.0 - SIDE_DEADBAND) return 0;
    return twa_signed > 0 ? 1 : -1;
}

void sustain_reset(sustain_t *s) { s->first = s->n = 0; s->side = 0; s->slot = LONG_MIN; }

bool sustain_push(sustain_t *s, double t, int side, double twa, double tws, double stw, double out[3]) {
    if (s->n > 0) {
        double last = s->buf[(s->first + s->n - 1) % SUSTAIN_MAX].t;
        // Trou de données, temps qui recule, ou changement de bord (virement, empannage) :
        // fenêtre vidée, donc rien n'est émis pendant la minute qui suit.
        if (t < last - 1.0 || t - last > SUSTAIN_GAP || (side && s->side && side != s->side)) {
            long slot = s->slot;
            sustain_reset(s);
            s->slot = slot;                    // ne pas réémettre dans le créneau déjà servi
        }
    }
    if (side) s->side = side;
    if (s->n == SUSTAIN_MAX) { s->first = (s->first + 1) % SUSTAIN_MAX; s->n--; }
    s->buf[(s->first + s->n) % SUSTAIN_MAX] = (sustain_sample_t){ t, twa, tws, stw };
    s->n++;
    while (s->n > 0 && s->buf[s->first].t <= t - SUSTAIN_WINDOW) { s->first = (s->first + 1) % SUSTAIN_MAX; s->n--; }

    long slot = (long)floor(t / SUSTAIN_STEP);
    if (slot == s->slot) return false;                         // un point par créneau
    if (t - s->buf[s->first].t < SUSTAIN_WINDOW - SUSTAIN_GAP || s->n < 3) return false;   // minute incomplète
    double a = 0, w = 0, v = 0;
    for (int i = 0; i < s->n; i++) {
        const sustain_sample_t *x = &s->buf[(s->first + i) % SUSTAIN_MAX];
        a += x->twa; w += x->tws; v += x->stw;          // un seul bord : TWA repliée moyennable
    }
    out[0] = a / s->n; out[1] = w / s->n; out[2] = v / s->n;
    s->slot = slot;
    return true;
}

void init_polar_grid(polar_grid_t *grid) {
    memset(grid, 0, sizeof(polar_grid_t));
    grid->angle_min = 180;
    grid->speed_min = 100;
    grid->cache_valid = false;
}

void free_polar_grid(polar_grid_t *grid) {
    for (int i = 0; i < PG_MAX_ANGLES; i++) {
        for (int j = 0; j < PG_MAX_SPEEDS; j++) {
            data_point_t *p = grid->points[i][j];
            while (p) {
                data_point_t *next = p->next;
                free(p);
                p = next;
            }
        }
    }
}

bool verify_checksum(const char *sentence) {
    if (sentence[0] != '$') return false;
    const char *star = strchr(sentence, '*');
    if (!star) return true;
    unsigned char calc = 0;
    for (const char *p = sentence + 1; p < star; p++) calc ^= (unsigned char)*p;
    unsigned int expected;
    if (sscanf(star + 1, "%02X", &expected) != 1)
        if (sscanf(star + 1, "%02x", &expected) != 1) return false;
    return calc == (unsigned char)expected;
}

int round_to_bucket(double value, int step) {
    return (int)(round(value / step) * step);
}

// Découpe une trame sur ',' en PRÉSERVANT les champs vides (contrairement à
// strtok qui fusionne les délimiteurs). Modifie s en place. Renvoie le nb de champs.
int nmea_split(char *s, char **out, int maxf) {
    int n = 0;
    if (maxf <= 0) return 0;
    out[n++] = s;
    for (char *q = s; *q && n < maxf; q++)
        if (*q == ',') { *q = '\0'; out[n++] = q + 1; }
    return n;
}

// Lit le champ idx comme nombre. false si index hors borne ou champ vide.
bool nmea_field_num(char **f, int nf, int idx, double *out) {
    if (idx < 0 || idx >= nf || !f[idx] || f[idx][0] == '\0') return false;
    *out = atof(f[idx]);
    return true;
}

// Extrait le SOG (nœuds) des trames qui le portent. Met à jour data->sog/has_sog.
// Découpage robuste aux champs vides (fréquents sur les trames GPS).
void parse_sog_sentence(const char *type, char **f, int nf, nmea_data_t *data) {
    double s;
    if (strstr(type, "RMC")) {                         // SOG champ 7, valide si statut(2)='A'
        if (nf > 2 && f[2] && f[2][0] == 'A' && nmea_field_num(f, nf, 7, &s)) {
            data->sog = s; data->has_sog = true; data->stw_since_sog = 0;
        }
        double hms, dmy;                               // heure champ 1 (hhmmss.ss), date champ 9 (jjmmaa)
        if (nf > 9 && nmea_field_num(f, nf, 1, &hms) && nmea_field_num(f, nf, 9, &dmy)) {
            int d = (int)dmy / 10000, m = ((int)dmy / 100) % 100, y = (int)dmy % 100;
            y += (y < 80) ? 2000 : 1900;
            // Jours depuis le 1/1/1970 (calendrier grégorien, algorithme « days from civil »).
            int yy = y - (m <= 2), era = (yy >= 0 ? yy : yy - 399) / 400, yoe = yy - era * 400;
            int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
            long days = (long)era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
            int h = (int)(hms / 10000), mi = ((int)(hms / 100)) % 100;
            double sec = hms - h * 10000 - mi * 100;
            if (m >= 1 && m <= 12 && d >= 1 && d <= 31 && h < 24 && mi < 60) {
                data->clock = days * 86400.0 + h * 3600 + mi * 60 + sec;
                data->has_clock = true;
                data->stw_since_clock = 0;
            }
        }
        double var;                                    // déclinaison champ 10, E/W champ 11
        if (nf > 2 && f[2] && f[2][0] == 'A' && nmea_field_num(f, nf, 10, &var)) {
            data->variation = (nf > 11 && f[11][0] == 'W') ? -var : var;
            data->has_variation = true;
        }
    } else if (strstr(type, "VTG")) {                  // SOG champ 5, unité(6)='N'
        if (nmea_field_num(f, nf, 5, &s) &&
            (nf <= 6 || !f[6] || f[6][0] == '\0' || f[6][0] == 'N')) {
            data->sog = s; data->has_sog = true; data->stw_since_sog = 0;
        }
    } else if (strstr(type, "VBW")) {                  // vitesse fond long. champ 4, statut(6)!='V'
        if (nmea_field_num(f, nf, 4, &s) &&
            (nf <= 6 || !f[6] || f[6][0] != 'V')) {
            data->sog = s; data->has_sog = true; data->stw_since_sog = 0;
        }
    } else if (strstr(type, "RMA")) {                  // SOG champ 8, valide si statut(1)='A'
        if (nf > 1 && f[1] && f[1][0] == 'A' && nmea_field_num(f, nf, 8, &s)) {
            data->sog = s; data->has_sog = true; data->stw_since_sog = 0;
        }
    } else if (strstr(type, "OSD")) {                  // vitesse champ 5, réf(6) sol P/B, unité(9)
        if (nmea_field_num(f, nf, 5, &s) &&
            nf > 6 && f[6] && (f[6][0] == 'P' || f[6][0] == 'B')) {
            if (nf > 9 && f[9] && f[9][0] == 'K') s /= 1.852;   // km/h -> nœuds
            data->sog = s; data->has_sog = true; data->stw_since_sog = 0;
        }
    }
}

// Vitesse de vent ramenée en nœuds selon l'unité ('N'=nœuds, 'M'=m/s, 'K'=km/h).
static double wind_to_knots(double v, char unit) {
    if (unit == 'M') return v * 1.943844;   // m/s -> nœuds
    if (unit == 'K') return v / 1.852;       // km/h -> nœuds
    return v;                                 // 'N' (ou défaut) : déjà en nœuds
}

// ---- Assemblage des points (commun NMEA 0183 et NMEA 2000) ---------------------------
// Un point n'est émis que si le vent ET la vitesse surface ont été reçus depuis le point
// précédent. Un capteur qui se tait (anémomètre en panne, loch débranché) ne produit donc
// plus de points au lieu de prolonger sa dernière valeur, et un vent à 10 Hz avec un loch
// à 1 Hz donne un point par seconde, pas dix copies de la même vitesse.

bool nmea_sog_fresh(const nmea_data_t *d) {
    return d->has_sog && d->stw_since_sog <= NMEA_SOG_HOLD;
}

bool nmea_clock_fresh(const nmea_data_t *d) {
    return d->has_clock && d->stw_since_clock <= NMEA_CLOCK_HOLD;
}

// Moteur embrayé : un moteur dont le régime récent dépasse ENGINE_RPM_MIN, sauf si son
// inverseur est connu au neutre (moteur qui tourne pour charger : le bateau est à la voile).
bool nmea_engine_running(const nmea_data_t *d) {
    for (int i = 0; i < ENGINE_MAX; i++)
        if (d->eng_age[i] <= NMEA_ENGINE_HOLD && d->eng_rpm[i] > ENGINE_RPM_MIN && d->eng_gear[i] != 1)
            return true;
    return false;
}

double nmea_engine_rpm(const nmea_data_t *d) {
    double m = 0;
    for (int i = 0; i < ENGINE_MAX; i++)
        if (d->eng_age[i] <= NMEA_ENGINE_HOLD && d->eng_rpm[i] > m) m = d->eng_rpm[i];
    return m;
}

static void nmea_set_rpm(nmea_data_t *d, int instance, double rpm) {
    int i = ((instance % ENGINE_MAX) + ENGINE_MAX) % ENGINE_MAX;
    d->eng_rpm[i] = (float)fabs(rpm);   // négatif = marche arrière (0183)
    d->eng_age[i] = 0;
}

static bool nmea_emit(nmea_data_t *d) {
    if (!(d->wind_new && d->stw_new && d->has_twa && d->has_tws && d->has_bsp)) return false;
    d->wind_new = d->stw_new = false;
    return true;
}

// TWA = direction vraie du vent − cap, ramené à [0,180]. Mis à jour dès qu'on a les deux.
static void nmea_update_twa(nmea_data_t *d) {
    if (d->has_mwv_true) return;   // vent eau prioritaire : polaire = STW vs vent sur l'eau
    if (!d->has_twd || !d->has_heading) return;
    double rel = d->twd - d->heading;
    while (rel > 180.0) rel -= 360.0;
    while (rel < -180.0) rel += 360.0;
    d->twa = fabs(rel);
    d->side = twa_side(rel);                        // vent venant de tribord : TWD > cap
    d->has_twa = true;
    if (d->twd_new) { d->twd_new = false; d->wind_new = true; }   // nouvelle mesure de vent fond
}

// Vent vrai rapporté à l'eau (MWV,T ; PGN 130306 réf. 4) : angle à l'étrave 0-360.
static void nmea_set_water_wind(nmea_data_t *d, double angle, double tws) {
    double a = fmod(angle, 360.0);
    if (a < 0) a += 360.0;
    d->twa = (a > 180.0) ? 360.0 - a : a;   // -> TWA 0-180 (le bord bâbord est replié)
    d->side = twa_side(a > 180.0 ? a - 360.0 : a);
    d->tws = tws;
    d->has_twa = d->has_tws = true;
    d->has_mwv_true = true;
    d->stw_since_wtrue = 0;
    d->wind_new = true;
}

// Direction du vent rapporté au fond (MWD ; PGN 130306 réf. 0) : sert si le vent eau manque.
static void nmea_set_ground_dir(nmea_data_t *d, double twd, double tws) {
    d->twd = twd;
    d->has_twd = true;
    if (d->has_mwv_true) return;
    if (tws > 0.1) { d->tws = tws; d->has_tws = true; }
    d->twd_new = true;
    nmea_update_twa(d);
}

static void nmea_set_heading(nmea_data_t *d, double true_heading) {
    d->heading = fmod(fmod(true_heading, 360.0) + 360.0, 360.0);
    d->has_heading = true;
    nmea_update_twa(d);
}

static void nmea_set_stw(nmea_data_t *d, double stw) {
    d->bsp = stw;
    d->has_bsp = true;
    d->stw_new = true;
    if (d->stw_since_sog < INT_MAX) d->stw_since_sog++;
    if (d->stw_since_clock < INT_MAX) d->stw_since_clock++;
    for (int i = 0; i < ENGINE_MAX; i++)
        if (d->eng_age[i] < INT_MAX) d->eng_age[i]++;
    if (d->stw_since_wtrue < INT_MAX) d->stw_since_wtrue++;
    if (d->stw_since_wtrue > NMEA_WTRUE_HOLD) d->has_mwv_true = false;   // vent eau disparu : repli
}

bool parse_nmea_sentence(const char *sentence, nmea_data_t *data) {
    char line[PG_MAX_LINE];
    strncpy(line, sentence, PG_MAX_LINE - 1);
    line[PG_MAX_LINE - 1] = 0;

    char *p = line;
    while (*p && isspace(*p)) p++;
    if (*p == 0 || *p != '$') return false;

    size_t len = strlen(p);
    while (len > 0 && isspace(p[len-1])) p[--len] = 0;

    if (!verify_checksum(p)) return false;

    char *star = strchr(p, '*');
    if (star) *star = 0;

    // Découpage à champs préservés : indispensable car les positions sont fixes et
    // les champs souvent vides (ex. VHW sans cap vrai : $IIVHW,,T,25.0,M,5.9,N,..
    // -> le STW est toujours au champ 5). strtok fusionnait les vides et décalait tout.
    char *fields[24];
    int nf = nmea_split(p + 1, fields, 24);
    if (nf < 1) return false;
    const char *type = fields[0];

    if (strstr(type, "MWV")) {                 // vent vrai : angle(1) ref(2)=T vitesse(3) unité(4)
        double angle, speed;
        if (nf > 4 && nmea_field_num(fields, nf, 1, &angle) &&
            nmea_field_num(fields, nf, 3, &speed) &&
            fields[2][0] == 'T' && speed > 0.1) {
            nmea_set_water_wind(data, angle, wind_to_knots(speed, fields[4][0]));
            return nmea_emit(data);
        }
    }
    else if (strstr(type, "MWD")) {            // dir vraie(1)=T, vitesse nœuds(5)/N ou m/s(7)/M
        double dir, speed = 0.0;
        if (nf > 2 && nmea_field_num(fields, nf, 1, &dir) && fields[2][0] == 'T') {
            if (!nmea_field_num(fields, nf, 5, &speed) || speed <= 0.1) {
                if (nmea_field_num(fields, nf, 7, &speed)) speed = wind_to_knots(speed, 'M');
                else speed = 0.0;
            }
            nmea_set_ground_dir(data, dir, speed);
            return nmea_emit(data);
        }
    }
    else if (strstr(type, "HDT")) {            // cap vrai au champ 1
        double hd;
        if (nmea_field_num(fields, nf, 1, &hd)) {
            nmea_set_heading(data, hd);
            return nmea_emit(data);
        }
    }
    else if (strstr(type, "HDG")) {            // cap MAGNÉTIQUE(1), déviation(2,3), déclinaison(4,5)
        double hd, dev = 0.0, var;
        if (nmea_field_num(fields, nf, 1, &hd)) {
            if (nmea_field_num(fields, nf, 2, &dev) && nf > 3 && fields[3][0] == 'W') dev = -dev;
            if (nmea_field_num(fields, nf, 4, &var)) {
                data->variation = (nf > 5 && fields[5][0] == 'W') ? -var : var;
                data->has_variation = true;
            }
            // Vrai = magnétique + déviation + déclinaison (est positif). Sans déclinaison connue
            // (ni ici ni dans une RMC), le cap est ignoré : mieux vaut pas de TWA qu'une TWA fausse.
            if (data->has_variation) {
                nmea_set_heading(data, hd + dev + data->variation);
                return nmea_emit(data);
            }
        }
    }
    else if (strstr(type, "RPM")) {            // source(1) E=moteur S=arbre, n°(2), régime(3), pas(4), état(5)
        // L'arbre peut tourner à la voile (hélice libre) : seule la source « moteur » compte.
        double rpm, num = 0;
        if (nf > 3 && fields[1][0] == 'E' && nmea_field_num(fields, nf, 3, &rpm) &&
            (nf <= 5 || fields[5][0] != 'V')) {
            nmea_field_num(fields, nf, 2, &num);
            nmea_set_rpm(data, (int)num, rpm);
        }
        return false;
    }
    else if (strstr(type, "VHW")) {            // cap vrai(1)/T, cap mag(3)/M, STW nœuds(5)/N
        double v;
        if (nf > 1 && fields[1][0] && nmea_field_num(fields, nf, 1, &v))
            nmea_set_heading(data, v);
        else if (nf > 3 && fields[3][0] && data->has_variation && nmea_field_num(fields, nf, 3, &v))
            nmea_set_heading(data, v + data->variation);
        if (nf > 6 && fields[6][0] == 'N' && nmea_field_num(fields, nf, 5, &v) && v > 0.1)
            nmea_set_stw(data, v);
        return nmea_emit(data);
    }
    else {
        // Trames porteuses de SOG : mettent à jour l'état SOG sans « compléter » de point.
        parse_sog_sentence(type, fields, nf, data);
    }
    return false;
}

void add_data_point(polar_grid_t *grid, double twa, double tws, double bsp) {
    add_data_point_w(grid, twa, tws, bsp, RAW_POINT_SECONDS, false, 0);
}

void add_data_point_w(polar_grid_t *grid, double twa, double tws, double bsp, double seconds, bool seed, int side) {
    if (twa < 0 || twa > 180 || tws < 0 || tws > 70 || bsp < 0 || bsp > 50 || !(seconds > 0)) return;

    int angle_bucket = round_to_bucket(twa, PG_ANGLE_STEP);
    int speed_bucket = round_to_bucket(tws, PG_SPEED_STEP);
    if (angle_bucket >= PG_MAX_ANGLES || speed_bucket >= PG_MAX_SPEEDS) return;

    data_point_t *point = malloc(sizeof(data_point_t));
    if (!point) return;

    point->bsp = bsp;
    point->w = (float)seconds;
    point->seed = seed;
    point->side = (signed char)(side > 0 ? 1 : side < 0 ? -1 : 0);
    point->next = grid->points[angle_bucket][speed_bucket];
    grid->points[angle_bucket][speed_bucket] = point;

    if (angle_bucket < grid->angle_min) grid->angle_min = angle_bucket;
    if (angle_bucket > grid->angle_max) grid->angle_max = angle_bucket;
    if (speed_bucket < grid->speed_min) grid->speed_min = speed_bucket;
    if (speed_bucket > grid->speed_max) grid->speed_max = speed_bucket;
    grid->point_count++;
}

// Agrège les BSP d'une cellule en retenant le percentile g_polar_percentile.
// Garde-fou anti-bruit : minimum 3 points, sinon 0. Le percentile élevé ignore
// naturellement le bas de distribution (faseyement, virements, ralentissements)
// sans qu'on ait à le rogner explicitement.
typedef struct { double v, w; } wpoint_t;
static int wpoint_cmp(const void *a, const void *b) {
    double x = ((const wpoint_t *)a)->v, y = ((const wpoint_t *)b)->v;
    return (x > y) - (x < y);
}

// Percentile g_polar_percentile pondéré par la durée : chaque point occupe une part de
// l'axe proportionnelle à son poids, placé au milieu de sa part ; interpolation linéaire.
static double weighted_percentile(wpoint_t *p, int n) {
    double W = 0;
    for (int i = 0; i < n; i++) W += p[i].w;
    if (n == 0 || W <= 0) return 0.0;
    qsort(p, n, sizeof *p, wpoint_cmp);
    double target = g_polar_percentile / 100.0, cum = 0, prev_x = 0, prev_v = p[0].v;
    for (int i = 0; i < n; i++) {
        double x = (cum + p[i].w / 2) / W;
        if (target <= x) {
            if (i == 0) return p[0].v;
            return prev_v + (p[i].v - prev_v) * (target - prev_x) / (x - prev_x);
        }
        cum += p[i].w; prev_x = x; prev_v = p[i].v;
    }
    return p[n - 1].v;
}

// Valeur publiée d'une case (0 = non publiée) :
//  - case nouvelle : au moins g_min_cell_seconds de mesures (5 min par défaut), sinon 0 ;
//  - case existante (valeur reprise du .pol) : sa valeur tant que les nouvelles mesures
//    n'atteignent pas g_min_cell_seconds, puis percentile pondéré de l'ensemble.
double aggregate_cell(data_point_t *head) {
    int n = 0, nseed = 0;
    double w_new = 0;
    for (data_point_t *p = head; p; p = p->next) {
        n++;
        if (p->seed) nseed++; else w_new += p->w;
    }
    bool mature = w_new >= g_min_cell_seconds;
    if (!mature && nseed == 0) return 0.0;

    wpoint_t *pts = malloc((size_t)n * sizeof *pts);
    if (!pts) return 0.0;
    int k = 0;
    for (data_point_t *p = head; p; p = p->next)
        if (mature || p->seed) pts[k++] = (wpoint_t){ p->bsp, p->w };
    double result = weighted_percentile(pts, k);
    free(pts);
    return result;
}

// Comparaison bâbord / tribord (voir libpolar.h). Un écart systématique entre les bords
// trahit souvent un défaut d'étalonnage de l'angle du vent (upwash) ou un loch décentré.
void side_compare(polar_grid_t *grid, side_report_t *r) {
    static double diffs[PG_MAX_ANGLES * PG_MAX_SPEEDS / (PG_ANGLE_STEP * PG_SPEED_STEP) + 64];
    int nd = 0;
    *r = (side_report_t){ 0, 0, 0.0, 0.0, 0, 0 };
    for (int a = 0; a < PG_MAX_ANGLES; a += PG_ANGLE_STEP)
        for (int sp = 0; sp < PG_MAX_SPEEDS; sp += PG_SPEED_STEP) {
            int n = 0;
            double w[2] = { 0, 0 };
            for (data_point_t *p = grid->points[a][sp]; p; p = p->next) {
                n++;
                if (!p->seed && p->side) w[p->side > 0] += p->w;
            }
            if (w[0] < g_min_cell_seconds || w[1] < g_min_cell_seconds) continue;
            wpoint_t *pts = malloc((size_t)n * sizeof *pts);
            if (!pts) continue;
            double p90[2];
            for (int sd = 0; sd < 2; sd++) {
                int k = 0;
                for (data_point_t *p = grid->points[a][sp]; p; p = p->next)
                    if (!p->seed && (p->side > 0) == sd && p->side) pts[k++] = (wpoint_t){ p->bsp, p->w };
                p90[sd] = weighted_percentile(pts, k);
            }
            free(pts);
            double d = p90[1] - p90[0];
            if (nd < (int)(sizeof diffs / sizeof diffs[0])) diffs[nd++] = d;
            if (fabs(d) > 0.5) r->big++;
            if (fabs(d) > fabs(r->worst)) { r->worst = d; r->worst_twa = a; r->worst_tws = sp; }
        }
    r->cells = nd;
    if (nd) {
        for (int x = 1; x < nd; x++) { double v = diffs[x]; int y = x - 1; while (y >= 0 && diffs[y] > v) { diffs[y + 1] = diffs[y]; y--; } diffs[y + 1] = v; }
        r->median = (nd % 2) ? diffs[nd / 2] : (diffs[nd / 2 - 1] + diffs[nd / 2]) / 2;
    }
}

double get_polar_value(polar_grid_t *grid, int angle, int speed) {
    if (angle < 0 || angle >= PG_MAX_ANGLES || speed < 0 || speed >= PG_MAX_SPEEDS) {
        return 0.0;
    }

    if (grid->cache_valid) {
        return grid->cached_polar[angle][speed];
    }

    return aggregate_cell(grid->points[angle][speed]);
}


/* ------------------------------------------------------------ NMEA 2000 --- */
/* Lecture native du NMEA 2000 au format texte YDRAW (Yacht Devices RAW) : une
 * trame CAN par ligne, « hh:mm:ss.ddd R 09F50303 00 1A 02 FF FF 00 FF FF ».
 * C'est ce que publient n2k-mux (TCP 2700), les passerelles Yacht Devices
 * (YDWG-02, YDEN-02…) et leurs enregistreurs. Les 4 PGN utiles tiennent chacun
 * dans une trame unique (pas de réassemblage fast-packet) :
 *   130306 Wind Data   : vitesse 0,01 m/s, angle 1e-4 rad, référence
 *                        (0 vrai/nord, 1 magnétique, 2 apparent, 3 vrai/bateau,
 *                        4 vrai/eau)
 *   128259 Speed       : STW 0,01 m/s
 *   129026 COG & SOG   : SOG 0,01 m/s
 *   127250 Heading     : cap 1e-4 rad, variation, référence (0 vrai, 1 magnétique)
 * Même contrat que parse_nmea_sentence : met à jour `data`, renvoie true quand une
 * trame vent/vitesse/cap complète un point TWA+TWS+STW. Même règle de vent : le
 * vent vrai rapporté à l'eau (réf. 4, = MWV,T) prime sur le vent fond (réf. 0 + cap,
 * = MWD) ; l'apparent est ignoré. */
#define N2K_MS_TO_KN 1.9438444924
#define N2K_RAD_TO_DEG (180.0 / M_PI)

static bool n2k_u16(const uint8_t *d, int off, int len, unsigned *out) {
    if (off + 2 > len) return false;
    unsigned v = (unsigned)d[off] | ((unsigned)d[off + 1] << 8);
    if (v >= 0xFFFD) return false;          // non disponible / hors plage / réservé
    *out = v;
    return true;
}

static double n2k_fold_angle(double deg) {  // angle à l'étrave 0-360 -> TWA 0-180
    double a = fmod(deg, 360.0);
    if (a < 0) a += 360.0;
    return (a > 180.0) ? 360.0 - a : a;
}

bool n2k_apply_frame(int pgn, const uint8_t *d, int len, nmea_data_t *data) {
    unsigned v, a;
    switch (pgn) {
    case 130306: {                              // Wind Data
        if (len < 6 || !n2k_u16(d, 1, len, &v) || !n2k_u16(d, 3, len, &a)) return false;
        double tws = v * 0.01 * N2K_MS_TO_KN, ang = a * 1e-4 * N2K_RAD_TO_DEG;
        int ref = d[5] & 0x07;
        if (tws <= 0.1) return false;
        if (ref == 4) {                         // vrai rapporté à l'eau, angle / étrave
            nmea_set_water_wind(data, ang, tws);
        } else if (data->has_mwv_true) {
            return false;                       // vent eau prioritaire : on ignore le vent fond
        } else if (ref == 3) {                  // vrai rapporté au fond, angle / étrave
            data->twa = n2k_fold_angle(ang);
            data->side = twa_side(ang > 180.0 ? ang - 360.0 : ang);
            data->tws = tws;
            data->has_twa = data->has_tws = true;
            data->wind_new = true;
        } else if (ref == 0) {                  // vrai rapporté au fond, direction / nord
            nmea_set_ground_dir(data, ang, tws);
        } else {
            return false;                       // apparent (2) ou magnétique (1)
        }
        return nmea_emit(data);
    }
    case 128259:                                // Speed, water referenced
        if (!n2k_u16(d, 1, len, &v) || v * 0.01 * N2K_MS_TO_KN <= 0.1) return false;
        nmea_set_stw(data, v * 0.01 * N2K_MS_TO_KN);
        return nmea_emit(data);
    case 127488:                                // Engine Parameters, Rapid Update : régime 0,25 tr/min
        if (len >= 3 && n2k_u16(d, 1, len, &v)) nmea_set_rpm(data, d[0], v * 0.25);
        return false;
    case 127493:                                // Transmission Parameters : inverseur (bits 0-1 de l'octet 1)
        if (len >= 2) {
            int gear = d[1] & 0x03;            // 0 avant, 1 neutre, 2 arrière, 3 inconnu
            data->eng_gear[d[0] % ENGINE_MAX] = (signed char)(gear == 3 ? 0 : gear);
        }
        return false;
    case 129026:                                // COG & SOG, rapid update : SOG seul
        if (n2k_u16(d, 4, len, &v)) {
            data->sog = v * 0.01 * N2K_MS_TO_KN; data->has_sog = true; data->stw_since_sog = 0;
        }
        return false;                           // comme les trames SOG 0183 : pas de point
    case 127250: {                              // Vessel Heading
        if (len < 8 || !n2k_u16(d, 1, len, &a)) return false;
        double hd = a * 1e-4 * N2K_RAD_TO_DEG;
        int ref = d[7] & 0x03;
        if (ref == 1) {                         // magnétique : vrai = mag + variation
            int16_t var = (int16_t)((unsigned)d[5] | ((unsigned)d[6] << 8));
            if (var == 0x7FFF) return false;    // variation inconnue : cap inutilisable
            hd += var * 1e-4 * N2K_RAD_TO_DEG;
        } else if (ref != 0) return false;
        nmea_set_heading(data, hd);
        return nmea_emit(data);
    }
    default:
        return false;
    }
}

/* PGN d'un identifiant CAN 29 bits (J1939) : PDU1 (PF < 240) = adressé, l'octet PS
 * est la destination et ne fait pas partie du PGN ; PDU2 = diffusé, PS en fait partie. */
int n2k_pgn_from_id(uint32_t id) {
    unsigned pf = (id >> 16) & 0xFF, ps = (id >> 8) & 0xFF, dp = (id >> 24) & 0x3;
    return (int)((dp << 16) | (pf << 8) | (pf < 240 ? 0 : ps));
}

bool parse_ydraw_line(const char *line, nmea_data_t *data) {
    const char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    // Horodatage hh:mm:ss.ddd
    if (!isdigit((unsigned char)p[0]) || !isdigit((unsigned char)p[1]) || p[2] != ':') return false;
    int hh, mm; double ss;
    if (sscanf(p, "%d:%d:%lf", &hh, &mm, &ss) == 3 && hh < 24 && mm < 60 && ss < 61) {
        double sod = hh * 3600 + mm * 60 + ss;
        // L'heure seule (pas de date) : un retour en arrière de plus de 12 h = minuit passé.
        if (data->has_clock && sod + data->ydraw_day * 86400.0 < data->clock - 43200) data->ydraw_day++;
        data->clock = data->ydraw_day * 86400.0 + sod;
        data->has_clock = true;
        data->stw_since_clock = 0;
    }
    while (*p && !isspace((unsigned char)*p)) p++;
    while (*p == ' ') p++;
    if (*p != 'R' && *p != 'T') return false;   // R = reçu du bus, T = émis sur le bus
    p++;
    char *end;
    unsigned long id = strtoul(p, &end, 16);
    if (end == p || id > 0x1FFFFFFFUL) return false;
    p = end;
    uint8_t d[8];
    int len = 0;
    while (len < 8) {
        while (*p == ' ') p++;
        if (!isxdigit((unsigned char)*p)) break;
        unsigned long b = strtoul(p, &end, 16);
        if (end - p != 2 || b > 0xFF) return false;
        d[len++] = (uint8_t)b;
        p = end;
    }
    if (len == 0) return false;
    return n2k_apply_frame(n2k_pgn_from_id((uint32_t)id), d, len, data);
}

/* ------------------------------------------------- passerelle Actisense --- */
/* Protocole série des passerelles Actisense NGT-1 / NGX-1 (mode Transfer), repris
 * de canboat/actisense-serial : trames DLE STX <commande> <longueur> <données>
 * <somme> DLE ETX, un DLE dans le contenu étant doublé ; la somme de tous les
 * octets de <commande> à <somme> vaut 0 (mod 256). Commande 0x93 = message N2K
 * reçu, déjà réassemblé par la passerelle : priorité, PGN (3 octets LE),
 * destination, source, horodatage (4), longueur, données. */
#define ACT_DLE 0x10
#define ACT_STX 0x02
#define ACT_ETX 0x03
#define ACT_N2K_RECEIVED 0x93
enum { ACT_START, ACT_MESSAGE, ACT_ESCAPE };

void actisense_rx_reset(actisense_rx_t *r) { r->n = 0; r->state = ACT_START; r->prev = ACT_START; }

// Commande « NGT » 0xA1 11 02 00 : vide la liste de PGN filtrés de la passerelle,
// qui émet alors tous les PGN (rétro-ingénierie canboat, renvoyée toutes les 20 s).
size_t actisense_startup_frame(uint8_t *out, size_t cap) {
    static const uint8_t body[] = { 0xA1, 3, 0x11, 0x02, 0x00 };
    uint8_t sum = 0;
    size_t o = 0;
    if (cap < 2 * (sizeof body + 1) + 4) return 0;
    out[o++] = ACT_DLE; out[o++] = ACT_STX;
    for (size_t i = 0; i <= sizeof body; i++) {
        uint8_t b = (i < sizeof body) ? body[i] : (uint8_t)(0x100 - sum);
        if (i < sizeof body) sum += b;
        if (b == ACT_DLE) out[o++] = ACT_DLE;
        out[o++] = b;
    }
    out[o++] = ACT_DLE; out[o++] = ACT_ETX;
    return o;
}

/* Un octet du flux série. true quand il termine un message N2K valide : *pgn,
 * *data (pointe dans r->buf, valable jusqu'au prochain appel) et *len. */
bool actisense_rx_byte(actisense_rx_t *r, uint8_t c, int *pgn, const uint8_t **data, int *len) {
    if (r->state == ACT_ESCAPE) {
        if (c == ACT_ETX) {
            r->state = ACT_START;
            size_t n = r->n;
            if (n < 3 || r->buf[0] != ACT_N2K_RECEIVED) return false;
            uint8_t sum = 0;
            for (size_t i = 0; i < n; i++) sum += r->buf[i];
            if (sum != 0) return false;                        // somme invalide
            size_t plen = r->buf[1];
            const uint8_t *m = r->buf + 2;
            if (plen < 11 || plen + 3 > n) return false;       // en-tête 0x93 incomplet
            size_t dlen = m[10];
            if (dlen > plen - 11) dlen = plen - 11;
            *pgn = (int)(m[1] | (m[2] << 8) | ((unsigned)m[3] << 16));
            *data = m + 11;
            *len = (int)dlen;
            return true;
        }
        if (c == ACT_STX) { r->n = 0; r->state = ACT_MESSAGE; return false; }
        if (c == ACT_DLE) {                                    // DLE doublé = octet 0x10
            if (r->prev == ACT_MESSAGE && r->n < sizeof r->buf) r->buf[r->n++] = c;
            r->state = r->prev;
            return false;
        }
        r->state = ACT_START;                                  // séquence invalide : resynchro
        return false;
    }
    if (c == ACT_DLE) { r->prev = r->state; r->state = ACT_ESCAPE; return false; }
    if (r->state == ACT_MESSAGE) {
        if (r->n < sizeof r->buf) r->buf[r->n++] = c;
        else r->state = ACT_START;                             // trop long : on abandonne
    }
    return false;
}

/* Une ligne d'un flux ou d'un fichier de navigation : NMEA 0183 ($…) ou N2K YDRAW. */
bool parse_nav_line(const char *line, nmea_data_t *data) {
    const char *p = line;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '$') return parse_nmea_sentence(p, data);
    if (isdigit((unsigned char)*p)) return parse_ydraw_line(p, data);
    return false;
}

void nmea_smoother_reset(nmea_smoother_t *s) {
    s->count = 0;
    s->head = 0;
    s->have_last = false;
}

// Ajoute un échantillon brut et renvoie la moyenne mobile (TWA/TWS/BSP). Vide la
// fenêtre sur un saut de TWA (virement/empannage) pour ne pas lisser au travers.
void nmea_smoother_push(nmea_smoother_t *s, double twa, double tws, double bsp,
                               double *out_twa, double *out_tws, double *out_bsp) {
    if (s->have_last && fabs(twa - s->last_twa) > NMEA_SMOOTH_TWA_BREAK)
        nmea_smoother_reset(s);
    s->last_twa = twa;
    s->have_last = true;

    s->twa[s->head] = twa;
    s->tws[s->head] = tws;
    s->bsp[s->head] = bsp;
    s->head = (s->head + 1) % NMEA_SMOOTH_BUFSZ;
    if (s->count < NMEA_SMOOTH_BUFSZ) s->count++;

    double sa = 0.0, sw = 0.0, sb = 0.0;
    for (int i = 0; i < s->count; i++) { sa += s->twa[i]; sw += s->tws[i]; sb += s->bsp[i]; }
    *out_twa = sa / s->count;
    *out_tws = sw / s->count;
    *out_bsp = sb / s->count;
}

int process_nmea_file(const char *filename, polar_grid_t *grid, ProgressContext *progress) {
    FILE *f = fopen(filename, "r");
    if (!f) return -1;

    char line[PG_MAX_LINE];
    int line_count = 0, data_count = 0;
    nmea_data_t current_data;
    memset(&current_data, 0, sizeof(nmea_data_t));
    nmea_smoother_t smoother;
    nmea_smoother_reset(&smoother);
    stw_sog_filter_t stwf;
    stw_sog_reset(&stwf);
    static sustain_t sus;   // ~50 Ko : hors pile
    sustain_reset(&sus);

    while (fgets(line, sizeof(line), f)) {
        line_count++;

        if (progress && line_count % 1000 == 0) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Lecture du fichier NMEA...\n%d lignes lues, %d points collectés",
                     line_count, data_count);
            prog(progress, msg);
            if (*progress->cancel_flag) {
                fclose(f);
                return -1;
            }
        }

        if (parse_nav_line(line, &current_data)) {
            if (nmea_engine_running(&current_data)) {   // moteur embrayé : point et minute écartés
                sustain_reset(&sus);
                continue;
            }
            // Débruitage du loch : rejette un STW qui saute par rapport au SOG, AVANT
            // le lissage (pour qu'un pic ne pollue pas la moyenne mobile). Inactif
            // tant qu'aucune trame SOG n'a été vue.
            if (nmea_sog_fresh(&current_data) &&
                !stw_sog_accept(&stwf, current_data.bsp, current_data.sog))
                continue;

            double twa = current_data.twa, tws = tws_to_ref(current_data.tws), bsp = current_data.bsp;
            double secs = RAW_POINT_SECONDS;
            int side = current_data.side;
            if (nmea_clock_fresh(&current_data)) {
                secs = SUSTAIN_STEP;
                // Fichier horodaté (RMC, YDRAW) : vitesse tenue sur la minute (sustain_push).
                double out[3];
                if (!sustain_push(&sus, current_data.clock, current_data.side, twa, tws, bsp, out))
                    continue;
                twa = out[0]; tws = out[1]; bsp = out[2];
                side = sus.side;                       // bord de la minute moyennée
            } else if (NMEA_SMOOTH_WINDOW > 1) {
                // Sans horloge : lissage sur les NMEA_SMOOTH_WINDOW derniers points.
                nmea_smoother_push(&smoother, current_data.twa, tws_to_ref(current_data.tws),
                                   current_data.bsp, &twa, &tws, &bsp);
            }

            if (g_polar_router) {
                // NMEA n'a pas de commentaires -> état voile/mer inconnu : le point ne
                // va que dans les polaires sans contrainte (critères « tout »).
                for (int k = 0; k < g_polar_router->n; k++)
                    if (polar_def_matches(&g_polar_router->defs[k], "", "", ""))
                        add_data_point_w(&g_polar_router->grids[k], twa, tws, bsp, secs, false, side);
                data_count++;
                continue;
            }

            add_data_point_w(grid, twa, tws, bsp, secs, false, side);
            data_count++;
        }
    }
    fclose(f);
    return data_count;
}

// Intervalle médian (s) entre les dernières lignes du VDR ; 0 si moins de 3 lignes horodatées.
// Au-delà de SUSTAIN_GAP (une ligne par minute, par exemple), aucune minute n'est jamais
// pleine : les lignes sont alors gardées telles quelles, sans moyenne.
double vdr_median_step(sqlite3 *db) {
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(db, "SELECT TIME FROM VDR WHERE TIME IS NOT NULL ORDER BY TIME DESC LIMIT 501",
                           -1, &st, NULL) != SQLITE_OK) return 0.0;
    double t[501], d[500];
    int n = 0;
    while (n < 501 && sqlite3_step(st) == SQLITE_ROW) t[n++] = sqlite3_column_double(st, 0);
    sqlite3_finalize(st);
    if (n < 3) return 0.0;
    for (int i = 0; i + 1 < n; i++) d[i] = t[i] - t[i + 1];
    int m = n - 1;
    for (int a = 1; a < m; a++) { double x = d[a]; int b = a - 1; while (b >= 0 && d[b] > x) { d[b + 1] = d[b]; b--; } d[b + 1] = x; }
    return d[m / 2];
}

// Indique si la table VDR possède une colonne donnée (le schéma varie selon l'export qtVlm)
bool vdr_has_column(sqlite3 *db, const char *col) {
    sqlite3_stmt *st;
    bool found = false;
    if (sqlite3_prepare_v2(db, "PRAGMA table_info(VDR);", -1, &st, NULL) == SQLITE_OK) {
        while (sqlite3_step(st) == SQLITE_ROW) {
            const unsigned char *name = sqlite3_column_text(st, 1);
            if (name && strcasecmp((const char *)name, col) == 0) { found = true; break; }
        }
        sqlite3_finalize(st);
    }
    return found;
}

// Normalise pour comparaison tolérante : translittère les accents en ASCII
// (é->e, ç->c…) puis passe en minuscules. À libérer avec g_free().
static char *kw_normalize(const char *s) {
    char *ascii = g_str_to_ascii(s, NULL);   // « Très forte » -> « Tres forte »
    char *down = g_ascii_strdown(ascii, -1);
    g_free(ascii);
    return down;
}

// Le commentaire contient-il le mot-clé ? Insensible à la casse ET aux accents
// (français), en sous-chaîne — ce qui gère aussi les commentaires accolés (« GVJ1 »
// contient « GV » et « J1 »).
bool comment_has_keyword(const char *comment, const char *keyword) {
    if (!comment || !keyword || !*keyword) return false;
    char *c = kw_normalize(comment);
    char *k = kw_normalize(keyword);
    bool found = (*k && strstr(c, k) != NULL);
    g_free(c);
    g_free(k);
    return found;
}

// Le commentaire mentionne-t-il une voile de l'inventaire (GV ou voile d'avant) ?
// Poser une voile signifie « reparti à la voile » -> termine le mode moteur.
static bool comment_is_sail(const BoatConfig *c, const char *comment) {
    if (!comment) return false;
    for (int i = 0; i < c->n_headsail; i++)
        if (comment_has_keyword(comment, c->headsail[i])) return true;
    for (int i = 0; i < c->n_mainsail; i++)
        if (comment_has_keyword(comment, c->mainsail[i])) return true;
    return false;
}

// État moteur déduit des commentaires (mots-clés du bateau) + RPM.
typedef enum { ENG_SAILING, ENG_CHARGING, ENG_MOTORING } engine_state_t;

int process_vdr_file(const char *filename, polar_grid_t *grid, ProgressContext *progress) {
    sqlite3 *db;
    sqlite3_stmt *stmt;
    int rc;

    rc = sqlite3_open(filename, &db);
    if (rc != SQLITE_OK) {
        sqlite3_close(db);
        return -1;
    }

    // Le filtre moteur dépend d'un état (charge batteries hélice débrayée) qui se
    // propage dans le temps -> on traite RPM/COMMENT en C, pas en SQL. On récupère
    // donc toujours les colonnes aux mêmes indices (NULL si absentes du schéma) et
    // on ordonne par TIME pour pouvoir propager l'état « charge » d'un point au suivant.
    bool has_rpm = vdr_has_column(db, "RPM");
    bool has_comment = vdr_has_column(db, "COMMENT");
    bool has_time = vdr_has_column(db, "TIME");
    bool has_sog = vdr_has_column(db, "SOG");

    char sql[512];
    snprintf(sql, sizeof(sql),
             "SELECT TWA, TWS, STW, %s, %s, %s, %s FROM VDR "
             "WHERE TWA IS NOT NULL AND TWS IS NOT NULL AND STW IS NOT NULL AND STW > 0%s;",
             has_rpm ? "RPM" : "NULL",
             has_comment ? "COMMENT" : "NULL",
             has_sog ? "SOG" : "NULL",
             has_time ? "TIME" : "0",
             has_time ? " ORDER BY TIME" : "");

    rc = sqlite3_prepare_v2(db, sql, -1, &stmt, NULL);
    if (rc != SQLITE_OK) {
        sqlite3_close(db);
        return -1;
    }

    int data_count = 0;
    engine_state_t engine = ENG_SAILING;  // forward-fill : voile / charge débrayée / moteur embrayé
    stw_sog_filter_t stwf;  // débruitage STW via SOG (offset courant suivi)
    stw_sog_reset(&stwf);
    long prev_time = 0;
    bool have_prev_time = false;
    // État courant pour le routage multi-polaires (forward-fill depuis les commentaires).
    char cur_main[BOAT_TERM_LEN] = "", cur_head[BOAT_TERM_LEN] = "", cur_sea[BOAT_TERM_LEN] = "";
    static sustain_t sus;   // vitesse tenue sur la minute (colonne TIME), ~50 Ko : hors pile
    sustain_reset(&sus);
    // Moyenne sur la minute seulement si la cadence le permet (10 s : oui ; 60 s : non).
    double step = has_time ? vdr_median_step(db) : 0.0;
    bool sustained = has_time && step <= SUSTAIN_GAP;
    // Durée représentée par un point : 10 s s'il est tenu, sinon l'intervalle entre lignes.
    double secs = sustained ? SUSTAIN_STEP : (step > 0 ? fmin(step, 120.0) : SUSTAIN_STEP);

    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
        double twa_raw = sqlite3_column_double(stmt, 0);
        double tws = sqlite3_column_double(stmt, 1);
        double stw = sqlite3_column_double(stmt, 2);
        double rpm = (sqlite3_column_type(stmt, 3) != SQLITE_NULL)
                     ? sqlite3_column_double(stmt, 3) : 0.0;
        const char *comment = (sqlite3_column_type(stmt, 4) != SQLITE_NULL)
                              ? (const char *)sqlite3_column_text(stmt, 4) : NULL;
        bool has_sog_val = (sqlite3_column_type(stmt, 5) != SQLITE_NULL);
        double sog = has_sog_val ? sqlite3_column_double(stmt, 5) : 0.0;
        long t = (long)sqlite3_column_int64(stmt, 6);

        // Machine d'état moteur (forward-fill), pilotée par les mots-clés du bateau.
        // Charge = moteur débrayé (on garde) ; Moteur = embrayé (on exclut) ; une voile
        // posée = reparti à la voile (fin du mode moteur). Sans colonne RPM, le mode
        // Moteur ne se referme QUE sur un tag voile ; avec RPM, un RPM = 0 le referme aussi.
        if (comment) {
            if (comment_has_keyword(comment, g_boat_config.kw_charge))      engine = ENG_CHARGING;
            else if (comment_has_keyword(comment, g_boat_config.kw_moteur)) engine = ENG_MOTORING;
            else if (comment_is_sail(&g_boat_config, comment))             engine = ENG_SAILING;
            // État courant voile/mer (pour le routage) : on retient le terme reconnu.
            char was[3 * BOAT_TERM_LEN + 3];
            snprintf(was, sizeof was, "%s|%s|%s", cur_main, cur_head, cur_sea);
            for (int i = 0; i < g_boat_config.n_mainsail; i++)
                if (comment_has_keyword(comment, g_boat_config.mainsail[i])) { g_strlcpy(cur_main, g_boat_config.mainsail[i], BOAT_TERM_LEN); break; }
            for (int i = 0; i < g_boat_config.n_headsail; i++)
                if (comment_has_keyword(comment, g_boat_config.headsail[i])) { g_strlcpy(cur_head, g_boat_config.headsail[i], BOAT_TERM_LEN); break; }
            for (int i = 0; i < g_boat_config.n_seastate; i++)
                if (comment_has_keyword(comment, g_boat_config.seastate[i])) { g_strlcpy(cur_sea, g_boat_config.seastate[i], BOAT_TERM_LEN); break; }
            char now[3 * BOAT_TERM_LEN + 3];
            snprintf(now, sizeof now, "%s|%s|%s", cur_main, cur_head, cur_sea);
            if (strcmp(was, now) != 0) sustain_reset(&sus);   // autre voilure : nouvelle minute
        }
        if (has_rpm && rpm <= 0.0) engine = ENG_SAILING;  // moteur coupé -> fin de session

        // Exclusion : moteur embrayé (tag Moteur), ou RPM > 0 sans annotation de charge.
        bool engine_on = has_rpm && rpm > 0.0;
        if (engine == ENG_MOTORING || (engine_on && engine != ENG_CHARGING))
            continue;

        // qtVlm écrit -1000000 quand une donnée manque : ligne ignorée (le trou de temps qui
        // en résulte coupe la fenêtre de moyenne). TWA signée : négative = bâbord ; une TWA
        // 0-360 est aussi acceptée (au-delà de 180 = bâbord).
        if (twa_raw <= VDR_MISSING || tws <= VDR_MISSING || stw <= VDR_MISSING) continue;
        tws = tws_to_ref(tws);                 // anémomètre en tête de mât -> vent à 10 m
        int side = twa_side(twa_raw > 180 ? twa_raw - 360 : twa_raw);
        double twa = (twa_raw > 180 && twa_raw <= 360) ? 360 - twa_raw : fabs(twa_raw);
        if (twa > 180 || tws < 0.1 || tws > 70 || stw < 0.1 || stw > 50) {
            continue;
        }

        // Débruitage du loch : rejette un STW qui s'écarte brutalement de l'offset
        // courant STW-SOG (pic de déjaugeage, roue à aube bloquée). Le courant lent
        // est absorbé par l'EMA. Ré-amorçage après un gros trou temporel. Inactif sans SOG.
        if (has_sog && has_sog_val) {
            if (have_prev_time && (t - prev_time) > STW_SOG_GAP_RESET) stw_sog_reset(&stwf);
            prev_time = t;
            have_prev_time = true;
            if (!stw_sog_accept(&stwf, stw, sog))
                continue;                   // saut anormal -> on jette ce STW
        }

        if (progress && data_count % 1000 == 0) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Lecture du fichier VDR...\n%d points collectés", data_count);
            prog(progress, msg);
            if (*progress->cancel_flag) {
                sqlite3_finalize(stmt);
                sqlite3_close(db);
                return -1;
            }
        }

        if (sustained) {
            // Vitesse tenue : moyenne de la dernière minute, un point par créneau de 10 s.
            double out[3];
            if (!sustain_push(&sus, (double)t, side, twa, tws, stw, out)) continue;
            twa = out[0]; tws = out[1]; stw = out[2];
            side = sus.side;
        }

        if (g_polar_router) {
            // Routage : ranger le point dans chaque polaire dont les critères matchent.
            for (int k = 0; k < g_polar_router->n; k++)
                if (polar_def_matches(&g_polar_router->defs[k], cur_main, cur_head, cur_sea))
                    add_data_point_w(&g_polar_router->grids[k], twa, tws, stw, secs, false, side);
            data_count++;
            continue;
        }

        add_data_point_w(grid, twa, tws, stw, secs, false, side);
        data_count++;
    }

    sqlite3_finalize(stmt);
    sqlite3_close(db);

    return data_count;
}

bool is_vdr_file(const char *filename) {
    size_t len = strlen(filename);
    if (len < 3) return false;
    const char *ext = filename + len - 3;
    return (strcasecmp(ext, ".db") == 0);
}

int process_file(const char *filename, polar_grid_t *grid, ProgressContext *progress) {
    if (is_vdr_file(filename)) {
        return process_vdr_file(filename, grid, progress);
    } else {
        return process_nmea_file(filename, grid, progress);
    }
}

bool load_existing_polar_for_update(const char *filename, polar_grid_t *grid, ProgressContext *progress) {
    FILE *f = fopen(filename, "r");
    if (!f) return false;

    if (progress) {
        prog(progress, "Chargement de la polaire existante...");
    }

    char line[2048];
    int speeds[PG_MAX_SPEEDS];
    int num_speeds = 0;
    bool header_read = false;

    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '!') continue;

        // Même règle que load_polar_file : ';' si la ligne en contient, sinon tabulation.
        // Polar Doctor écrit du ';' ; les polaires externes sont souvent en tabulations.
        const char *sep = strchr(line, ';') ? ";\r\n" : "\t\r\n";
        char *save = NULL;
        char *token = strtok_r(line, sep, &save);
        if (!token) continue;

        if (!header_read) {
            while ((token = strtok_r(NULL, sep, &save)) != NULL && num_speeds < PG_MAX_SPEEDS)
                speeds[num_speeds++] = atoi(token);
            header_read = true;
            continue;
        }

        int angle = atoi(token);
        for (int i = 0; i < num_speeds && (token = strtok_r(NULL, sep, &save)) != NULL; i++) {
            double bsp = atof(token);
            if (bsp > 0.1 && speeds[i] > 0)
                add_data_point_w(grid, angle, speeds[i], bsp, SEED_SECONDS, true, 0);
        }
    }

    fclose(f);
    return true;
}

void compute_polar(polar_grid_t *grid, double result[PG_MAX_ANGLES][PG_MAX_SPEEDS], ProgressContext *progress) {
    for (int angle = 0; angle < PG_MAX_ANGLES; angle++) {
        if (progress && angle % 10 == 0) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Calcul de la polaire...\n%d%% complété", (angle * 100) / PG_MAX_ANGLES);
            prog(progress, msg);
        }

        for (int speed = 0; speed < PG_MAX_SPEEDS; speed++) {
            result[angle][speed] = aggregate_cell(grid->points[angle][speed]);
            grid->cached_polar[angle][speed] = result[angle][speed];
        }
    }
    grid->cache_valid = true;
}

bool save_polar_to_file_pg(const char *filename, polar_grid_t *grid,
                            double polar[PG_MAX_ANGLES][PG_MAX_SPEEDS], ProgressContext *progress) {
    FILE *f = fopen(filename, "w");
    if (!f) return false;

    if (progress) {
        prog(progress, "Sauvegarde de la polaire...");
    }

    int real_angle_min = 180, real_angle_max = 0;
    int real_speed_min = 100, real_speed_max = 0;

    for (int angle = 0; angle < PG_MAX_ANGLES; angle += PG_ANGLE_STEP) {
        for (int speed = 0; speed < PG_MAX_SPEEDS; speed += PG_SPEED_STEP) {
            if (polar[angle][speed] > 0) {
                if (angle < real_angle_min) real_angle_min = angle;
                if (angle > real_angle_max) real_angle_max = angle;
                if (speed < real_speed_min) real_speed_min = speed;
                if (speed > real_speed_max) real_speed_max = speed;
            }
        }
    }

    fprintf(f, "TWA\\TWS");
    for (int speed = real_speed_min; speed <= real_speed_max; speed += PG_SPEED_STEP)
        fprintf(f, "\t%d", speed);
    fprintf(f, "\n");

    for (int angle = real_angle_min; angle <= real_angle_max; angle += PG_ANGLE_STEP) {
        fprintf(f, "%d", angle);
        for (int speed = real_speed_min; speed <= real_speed_max; speed += PG_SPEED_STEP) {
            fprintf(f, "\t%.2f", polar[angle][speed]);
        }
        fprintf(f, "\n");
    }
    fclose(f);

    return true;
}

//==============================================================================
// FIN FONCTIONS POLAR_GENERATOR
//==============================================================================

// Charger la polaire existante depuis les données en mémoire pour la mise à jour
