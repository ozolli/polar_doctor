#include "libpolar.h"

// ---- Polaire à écrire ------------------------------------------------------------------
enum { CK_UNKNOWN = 0, CK_FIXED, CK_DATA, CK_KEPT, CK_FILLED };

// Mesures nouvelles (hors valeurs reprises) suffisantes pour publier la case.
static bool bucket_new(polar_grid_t *g, int a, int s) {
    if (!g || a < 0 || a >= PG_MAX_ANGLES || s < 0 || s >= PG_MAX_SPEEDS) return false;
    double w = 0;
    for (data_point_t *p = g->points[a][s]; p; p = p->next) if (!p->seed) w += p->w;
    return w >= g_min_cell_seconds;
}

static void insert_sorted(int *v, int *n, int cap, int x) {
    for (int i = 0; i < *n; i++) if (v[i] == x) return;
    if (*n >= cap) return;
    int i = *n;
    while (i > 0 && v[i - 1] > x) { v[i] = v[i - 1]; i--; }
    v[i] = x;
    (*n)++;
}

static int find_index(const int *v, int n, int x) {
    for (int i = 0; i < n; i++) if (v[i] == x) return i;
    return -1;
}

static bool near_value(const int *v, int n, int x, int dist) {
    for (int i = 0; i < n; i++) if (abs(v[i] - x) < dist) return true;
    return false;
}

// Bilinéaire entre les seaux publiés qui encadrent (twa, tws) ; false si aucun.
static bool bucket_bilinear(double polar[PG_MAX_ANGLES][PG_MAX_SPEEDS], int twa, int tws, double *out) {
    int a0 = twa / PG_ANGLE_STEP * PG_ANGLE_STEP, s0 = tws / PG_SPEED_STEP * PG_SPEED_STEP;
    int a1 = (twa % PG_ANGLE_STEP) ? a0 + PG_ANGLE_STEP : a0, s1 = (tws % PG_SPEED_STEP) ? s0 + PG_SPEED_STEP : s0;
    if (a1 >= PG_MAX_ANGLES) a1 = a0;
    if (s1 >= PG_MAX_SPEEDS) s1 = s0;
    double fa = (a1 > a0) ? (double)(twa - a0) / (a1 - a0) : 0, fs = (s1 > s0) ? (double)(tws - s0) / (s1 - s0) : 0;
    int A[4] = { a0, a0, a1, a1 }, S[4] = { s0, s1, s0, s1 };
    double W[4] = { (1 - fa) * (1 - fs), (1 - fa) * fs, fa * (1 - fs), fa * fs }, sum = 0, wsum = 0;
    for (int k = 0; k < 4; k++)
        if (W[k] > 0 && polar[A[k]][S[k]] > 0) { sum += W[k] * polar[A[k]][S[k]]; wsum += W[k]; }
    if (wsum <= 0) return false;
    *out = sum / wsum;
    return true;
}

void build_output_polar(PolarData *out, polar_grid_t *grid, double polar[PG_MAX_ANGLES][PG_MAX_SPEEDS],
                        const PolarData *orig, polar_build_stats_t *stats) {
    if (orig && (orig->num_angles < 1 || orig->num_speeds < 2)) orig = NULL;
    init_polar_data(out);

    // Grille de sortie : colonne sentinelle 0 et ligne 0° toujours ; la grille de la polaire
    // existante telle quelle ; plus les seaux de nouvelles mesures qu'elle ne couvre pas.
    int cols[MAX_SPEEDS], nc = 0, rows[MAX_ANGLES], nr = 0;
    insert_sorted(cols, &nc, MAX_SPEEDS, 0);
    insert_sorted(rows, &nr, MAX_ANGLES, 0);
    if (orig) {
        for (int j = 0; j < orig->num_speeds; j++) insert_sorted(cols, &nc, MAX_SPEEDS, orig->tws_values[j]);
        for (int i = 0; i < orig->num_angles; i++) insert_sorted(rows, &nr, MAX_ANGLES, orig->twa_values[i]);
    }
    for (int sp = PG_SPEED_STEP; sp < PG_MAX_SPEEDS; sp += PG_SPEED_STEP) {
        bool has = false;
        for (int a = 0; a < PG_MAX_ANGLES && !has; a += PG_ANGLE_STEP)
            has = polar[a][sp] > 0 && (!orig || bucket_new(grid, a, sp));
        if (has && !(orig && near_value(orig->tws_values, orig->num_speeds, sp, PG_SPEED_STEP)))
            insert_sorted(cols, &nc, MAX_SPEEDS, sp);
    }
    for (int a = PG_ANGLE_STEP; a < PG_MAX_ANGLES; a += PG_ANGLE_STEP) {
        bool has = false;
        for (int sp = PG_SPEED_STEP; sp < PG_MAX_SPEEDS && !has; sp += PG_SPEED_STEP)
            has = polar[a][sp] > 0 && (!orig || bucket_new(grid, a, sp));
        if (has && !(orig && near_value(orig->twa_values, orig->num_angles, a, PG_ANGLE_STEP)))
            insert_sorted(rows, &nr, MAX_ANGLES, a);
    }

    static unsigned char kind[MAX_ANGLES][MAX_SPEEDS];
    static double v[MAX_ANGLES][MAX_SPEEDS];
    for (int i = 0; i < nr; i++) for (int j = 0; j < nc; j++) {
        int r = rows[i], c = cols[j];
        double x = 0;
        kind[i][j] = CK_UNKNOWN;
        if (r == 0 || c == 0) { kind[i][j] = CK_FIXED; v[i][j] = 0; continue; }
        int a0 = r / PG_ANGLE_STEP * PG_ANGLE_STEP, s0 = c / PG_SPEED_STEP * PG_SPEED_STEP;
        int a1 = (r % PG_ANGLE_STEP) ? a0 + PG_ANGLE_STEP : a0, s1 = (c % PG_SPEED_STEP) ? s0 + PG_SPEED_STEP : s0;
        bool newd = !orig || bucket_new(grid, a0, s0) || bucket_new(grid, a0, s1)
                          || bucket_new(grid, a1, s0) || bucket_new(grid, a1, s1);
        int oi = orig ? find_index(orig->twa_values, orig->num_angles, r) : -1;
        int oj = orig ? find_index(orig->tws_values, orig->num_speeds, c) : -1;
        if (oi >= 0 && oj >= 0 && !newd) {               // pas de nouvelle mesure : valeur existante exacte
            x = orig->polar_data[oi][oj]; kind[i][j] = CK_KEPT;
        } else if (newd && bucket_bilinear(polar, r, c, &x)) {
            kind[i][j] = CK_DATA;
        } else if (oi >= 0 && oj >= 0) {
            x = orig->polar_data[oi][oj]; kind[i][j] = CK_KEPT;
        } else if (orig && r >= orig->twa_values[0] && r <= orig->twa_values[orig->num_angles - 1]
                   && c <= orig->tws_values[orig->num_speeds - 1]) {
            // ligne ou colonne ajoutée : valeur lue dans la polaire existante, si elle la couvre
            x = interpolate_polar_bsp(orig, r, c); kind[i][j] = CK_KEPT;
        }
        v[i][j] = x;
    }

    // Trous intérieurs : interpolation entre deux cases connues, d'abord le long du vent (même
    // angle), puis le long de l'angle (même vent), sans s'appuyer sur la ligne 0°. Au-delà de
    // la dernière case connue, rien n'est inventé : la case reste à 0.
    #define KNOWN(i, j) (kind[i][j] == CK_DATA || kind[i][j] == CK_KEPT || kind[i][j] == CK_FILLED)
    for (int i = 1; i < nr; i++) for (int j = 1; j < nc; j++) {
        if (kind[i][j] != CK_UNKNOWN) continue;
        int jl = j - 1, jr = j + 1;
        while (jl >= 1 && !KNOWN(i, jl)) jl--;
        while (jr < nc && !KNOWN(i, jr)) jr++;
        if (jl >= 1 && jr < nc) {
            double f = (double)(cols[j] - cols[jl]) / (cols[jr] - cols[jl]);
            v[i][j] = v[i][jl] + (v[i][jr] - v[i][jl]) * f; kind[i][j] = CK_FILLED;
        }
    }
    for (int j = 1; j < nc; j++) for (int i = 1; i < nr; i++) {
        if (kind[i][j] != CK_UNKNOWN) continue;
        int il = i - 1, ih = i + 1;
        while (il >= 1 && !KNOWN(il, j)) il--;
        while (ih < nr && !KNOWN(ih, j)) ih++;
        if (il >= 1 && ih < nr) {
            double f = (double)(rows[i] - rows[il]) / (rows[ih] - rows[il]);
            v[i][j] = v[il][j] + (v[ih][j] - v[il][j]) * f; kind[i][j] = CK_FILLED;
        }
    }
    #undef KNOWN

    polar_build_stats_t st = { 0, 0, 0, 0 };
    out->num_speeds = nc;
    for (int j = 0; j < nc; j++) out->tws_values[j] = cols[j];
    out->num_angles = nr;
    for (int i = 0; i < nr; i++) {
        out->twa_values[i] = rows[i];
        for (int j = 0; j < nc; j++) {
            out->polar_data[i][j] = v[i][j];
            if (i == 0 || j == 0) continue;
            switch (kind[i][j]) {
            case CK_DATA: st.measured++; break;
            case CK_KEPT: st.kept++; break;
            case CK_FILLED: st.filled++; break;
            default: st.empty++; break;
            }
        }
    }
    if (stats) *stats = st;
}

void load_polar_from_grid(PolarData *data, polar_grid_t *grid, double polar[PG_MAX_ANGLES][PG_MAX_SPEEDS]) {
    build_output_polar(data, grid, polar, NULL, NULL);
}

void init_polar_data(PolarData *data) {
    memset(data, 0, sizeof *data);
}

// Champ suivant d'une ligne, champs vides CONSERVÉS (strtok les fusionnerait et décalerait les
// vitesses d'une colonne). NULL en fin de ligne.
static char *next_field(char **p, char sep) {
    char *f = *p;
    if (!f) return NULL;
    char *e = strchr(f, sep);
    if (e) *e++ = '\0';
    *p = e;
    return f;
}

// Nombre d'un champ, virgule décimale acceptée (tableur en français). false si ce n'en est pas un.
static bool field_num(char *f, double *v) {
    char *comma = strchr(f, ','), *end;
    if (comma) *comma = '.';
    *v = g_ascii_strtod(f, &end);
    return end != f && isfinite(*v);
}

// Charger un fichier .pol (voir libpolar.h). FALSE si le fichier ne s'ouvre pas.
gboolean load_polar_file(const char *filename, PolarData *data) {
    FILE *f = g_fopen(filename, "r");
    if (!f) return FALSE;
    init_polar_data(data);

    char line[8192];
    int col_of[MAX_SPEEDS * 4];   // colonne du fichier -> colonne gardée (-1 = ignorée)
    int ncols = 0;
    gboolean header_read = FALSE;
    while (fgets(line, sizeof line, f)) {
        if (!strchr(line, '\n') && !feof(f)) {     // ligne trop longue : la fin est sautée
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
        }
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '!' || !line[0]) continue;
        char sep = strchr(line, ';') ? ';' : '\t', *p = line, *tok = next_field(&p, sep);
        double v;

        if (!header_read) {                        // TWA\TWS;0;4;6;…
            header_read = TRUE;
            while (ncols < (int)G_N_ELEMENTS(col_of) && (tok = next_field(&p, sep))) {
                int n = data->num_speeds, tws = field_num(tok, &v) && v >= 0 && v < 1000 ? (int)lround(v) : -1;
                bool keep = tws >= 0 && n < MAX_SPEEDS && (n == 0 || tws > data->tws_values[n - 1]);
                col_of[ncols++] = keep ? n : -1;
                if (keep) data->tws_values[data->num_speeds++] = tws;
            }
            continue;
        }

        if (!field_num(tok, &v) || v < 0 || v > 180) continue;
        int angle = (int)lround(v), r = 0;         // rangée insérée à sa place (TWA croissants)
        while (r < data->num_angles && data->twa_values[r] < angle) r++;
        if ((r < data->num_angles && data->twa_values[r] == angle) || data->num_angles >= MAX_ANGLES) continue;
        memmove(&data->twa_values[r + 1], &data->twa_values[r], (size_t)(data->num_angles - r) * sizeof data->twa_values[0]);
        memmove(&data->polar_data[r + 1], &data->polar_data[r], (size_t)(data->num_angles - r) * sizeof data->polar_data[0]);
        memset(&data->polar_data[r], 0, sizeof data->polar_data[0]);
        data->twa_values[r] = angle;
        data->num_angles++;
        for (int i = 0; i < ncols && (tok = next_field(&p, sep)); i++)
            if (col_of[i] >= 0 && field_num(tok, &v) && v > 0) data->polar_data[r][col_of[i]] = v;
    }
    fclose(f);
    g_strlcpy(data->filename, filename, sizeof data->filename);
    return TRUE;
}

// Sauvegarder un fichier .pol (point-virgule, deux décimales). Écrit à côté puis renommé : une
// coupure de courant ou un disque plein laisse l'ancienne polaire entière.
gboolean save_polar_file(const char *filename, const PolarData *data) {
    GString *s = g_string_new("TWA\\TWS");
    for (int i = 0; i < data->num_speeds; i++) g_string_append_printf(s, ";%d", data->tws_values[i]);
    g_string_append_c(s, '\n');
    for (int a = 0; a < data->num_angles; a++) {
        g_string_append_printf(s, "%d", data->twa_values[a]);
        for (int i = 0; i < data->num_speeds; i++) g_string_append_printf(s, ";%.2f", data->polar_data[a][i]);
        g_string_append_c(s, '\n');
    }
    gboolean ok = g_file_set_contents(filename, s->str, (gssize)s->len, NULL);
    g_string_free(s, TRUE);
    return ok;
}

// Indices des valeurs de v (croissantes) qui encadrent x, bornés aux extrémités ; renvoie la
// position de x entre les deux (0 à 1). n >= 1.
static double bracket(const int *v, int n, double x, int *lo, int *hi) {
    int h = 0;
    while (h < n - 1 && v[h] < x) h++;
    int l = (h > 0 && v[h] > x) ? h - 1 : h;
    *lo = l; *hi = h;
    return (h > l) ? (x - v[l]) / (v[h] - v[l]) : 0.0;
}

// Interpolation bilinéaire de la BSP dans une PolarData (grille TWA x TWS irrégulière, valeurs
// croissantes) ; bornée hors limites.
double interpolate_polar_bsp(const PolarData *data, double twa, double tws) {
    if (data->num_angles < 1 || data->num_speeds < 1) return 0.0;
    int r0, r1, c0, c1;
    double fa = bracket(data->twa_values, data->num_angles, twa, &r0, &r1);
    double fs = bracket(data->tws_values, data->num_speeds, tws, &c0, &c1);
    double lo = data->polar_data[r0][c0] * (1.0 - fs) + data->polar_data[r0][c1] * fs;
    double hi = data->polar_data[r1][c0] * (1.0 - fs) + data->polar_data[r1][c1] * fs;
    return lo * (1.0 - fa) + hi * fa;
}

// Courbe d'une TWS, commune au diagramme, au mode dynamique et au tableau VMG.
// Nœuds : rangées présentes dont la BSP est connue (> 0). Entre deux colonnes, BSP interpolée
// linéairement ; une case vide (0) d'une des deux colonnes rend la rangée inconnue, sauf dans
// la colonne sentinelle TWS 0 où 0 est une vraie vitesse nulle.
// Entre nœuds : interpolation cubique monotone de la BSP en fonction du TWA (PCHIP,
// Fritsch-Carlson, pentes comme scipy.interpolate.PchipInterpolator) : courbe lisse, jamais
// au-dessus ni au-dessous des rangées voisines (aucune vitesse inventée), arc de cercle
// conservé à vitesse constante. Les pentes m (nœuds/degré) sont envoyées au navigateur.
void polar_curve(const PolarData *data, double tws, polar_curve_t *c) {
    c->n = 0;
    if (data->num_speeds < 1) return;
    int c_lo, c_hi;
    double f = bracket(data->tws_values, data->num_speeds, tws, &c_lo, &c_hi);
    int n = 0;
    for (int i = 0; i < data->num_angles && n < MAX_ANGLES; i++) {
        double lo = data->polar_data[i][c_lo], hi = data->polar_data[i][c_hi];
        if ((lo < 0.01 && data->tws_values[c_lo] > 0 && f < 1.0) ||
            (hi < 0.01 && data->tws_values[c_hi] > 0 && f > 0.0)) continue;
        double v = lo * (1.0 - f) + hi * f;
        if (v < 0.01 || (n && data->twa_values[i] <= c->twa[n - 1])) continue;   // TWA croissants (h > 0)
        c->twa[n] = data->twa_values[i]; c->bsp[n] = v; n++;
    }
    c->n = n;
    if (n < 2) { if (n) c->m[0] = 0.0; return; }
    double h[MAX_ANGLES], d[MAX_ANGLES];
    for (int k = 0; k < n - 1; k++) { h[k] = c->twa[k + 1] - c->twa[k]; d[k] = (c->bsp[k + 1] - c->bsp[k]) / h[k]; }
    if (n == 2) { c->m[0] = c->m[1] = d[0]; return; }
    for (int k = 1; k < n - 1; k++) {
        if (d[k - 1] * d[k] <= 0) c->m[k] = 0.0;           // extremum local : tangente horizontale
        else {
            double w1 = 2 * h[k] + h[k - 1], w2 = h[k] + 2 * h[k - 1];
            c->m[k] = (w1 + w2) / (w1 / d[k - 1] + w2 / d[k]);
        }
    }
    for (int e = 0; e < 2; e++) {                          // extrémités : formule à trois points bornée
        double h0 = e ? h[n - 2] : h[0], h1 = e ? h[n - 3] : h[1];
        double d0 = e ? d[n - 2] : d[0], d1 = e ? d[n - 3] : d[1];
        double m = ((2 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
        if (m * d0 <= 0) m = 0.0;
        else if (d0 * d1 <= 0 && fabs(m) > 3 * fabs(d0)) m = 3 * d0;
        c->m[e ? n - 1 : 0] = m;
    }
}

// BSP de la courbe sous l'angle a ; 0 hors des nœuds (rien n'est extrapolé).
double polar_curve_bsp(const polar_curve_t *c, double a) {
    if (c->n < 1 || a < c->twa[0] || a > c->twa[c->n - 1]) return 0.0;
    if (c->n == 1) return c->bsp[0];
    int k = 0;
    while (k < c->n - 2 && a > c->twa[k + 1]) k++;
    double h = c->twa[k + 1] - c->twa[k], t = (a - c->twa[k]) / h, t2 = t * t, t3 = t2 * t;
    return (2 * t3 - 3 * t2 + 1) * c->bsp[k] + (t3 - 2 * t2 + t) * h * c->m[k]
         + (-2 * t3 + 3 * t2) * c->bsp[k + 1] + (t3 - t2) * h * c->m[k + 1];
}

// Maximum de sens·BSP·cos(TWA) sur [lo, hi] : balayage au dixième de degré puis section dorée
// autour du meilleur pas.
static double vmg_best(const polar_curve_t *c, double lo, double hi, int sens, double *best_a) {
    double best = -1e9, ba = lo;
    int steps = (int)ceil((hi - lo) / 0.1);
    for (int i = 0; i <= steps; i++) {
        double x = steps ? lo + (hi - lo) * i / steps : lo;
        double v = sens * polar_curve_bsp(c, x) * cos(x * M_PI / 180.0);
        if (v > best) { best = v; ba = x; }
    }
    double l = fmax(lo, ba - 0.1), r = fmin(hi, ba + 0.1);
    const double g = 0.6180339887498949;
    for (int it = 0; it < 40; it++) {
        double m1 = r - g * (r - l), m2 = l + g * (r - l);
        double v1 = sens * polar_curve_bsp(c, m1) * cos(m1 * M_PI / 180.0);
        double v2 = sens * polar_curve_bsp(c, m2) * cos(m2 * M_PI / 180.0);
        if (v1 < v2) l = m1; else r = m2;
    }
    double a = (l + r) / 2, v = sens * polar_curve_bsp(c, a) * cos(a * M_PI / 180.0);
    if (v > best) { best = v; ba = a; }
    *best_a = ba;
    return best;
}

// Angles VMG optimaux de la courbe : meilleur BSP·cos(TWA) au près (TWA < 90°) et au portant
// (TWA > 90°). Au-delà de la courbe, rien n'est inventé : l'optimum peut tomber sur la première
// ou la dernière rangée mesurée ; une courbe qui ne va pas au près garde a_up 0 / b_up 0.
void polar_curve_vmg(const polar_curve_t *c, polar_vmg_t *v) {
    *v = (polar_vmg_t){ 0.0, 0.0, 180.0, 0.0 };
    if (c->n < 1) return;
    double lo = c->twa[0], hi = c->twa[c->n - 1], a;
    if (lo < 90.0 && vmg_best(c, lo, fmin(hi, 90.0), 1, &a) > 1e-6) { v->a_up = a; v->b_up = polar_curve_bsp(c, a); }
    if (hi > 90.0 && vmg_best(c, fmax(lo, 90.0), hi, -1, &a) > 1e-6) { v->a_dn = a; v->b_dn = polar_curve_bsp(c, a); }
}
