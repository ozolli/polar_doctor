/* SPDX-License-Identifier: MIT */
/*
 * server.c — polar_doctor_web : serveur HTTP sans dépendance (hors glib et sqlite) qui sert
 * l'interface (page unique HTML/CSS/JS embarquée, diagramme en Canvas) et une API JSON :
 * polaires et bateaux, édition, import de fichiers, capture live (TCP, UDP, VDR, Actisense).
 *
 * Un seul processus, une boucle poll() : requêtes traitées l'une après l'autre (cœur HTTP repris
 * de n2k-mux/src/web.c). Authentification par page de connexion et cookie, HTTP Basic accepté.
 *
 * Usage : polar_doctor_web [dossier-bateau | fichier.pol] [--port N] [--bind ADDR] [--config F]
 */

/* Windows : winsock2.h doit précéder windows.h, tiré par libpolar.h. */
#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0601          /* Windows 7+ : WSAPoll, inet_pton */
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#endif
#include "libpolar.h"
#include "icons.h"                     /* généré par web/icons/make_icons.py */

#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <fcntl.h>
#include <time.h>
#include <sys/stat.h>
#ifdef _WIN32
#  include <bcrypt.h>
#  define poll WSAPoll                   /* même struct pollfd / POLLIN / POLLHUP */
typedef ULONG nfds_t;
#  define sock_close closesocket
#else
#  include <poll.h>
#  include <netdb.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <termios.h>
#  define sock_close close
#endif
#ifndef O_BINARY
#  define O_BINARY 0                     /* Windows : écrire les octets tels quels */
#endif

/* ------------------------------------------------ portabilité POSIX / Windows ---
 * Les sockets sont manipulées en int : sous Windows, SOCKET est un handle noyau
 * de petite valeur (INVALID_SOCKET converti en int vaut -1, donc « fd < 0 » reste
 * valable). Les fichiers passent par GLib (g_open, g_fopen, g_unlink, g_mkdir,
 * GDir, g_file_test) : chemins UTF-8, y compris accentués, sous Windows. */
#ifdef _WIN32
static char *strcasestr(const char *h, const char *n)       /* absent de MinGW */
{
    size_t l = strlen(n);
    for (; *h; h++) if (g_ascii_strncasecmp(h, n, l) == 0) return (char *)h;
    return l ? NULL : (char *)h;
}
#endif

/* Écriture sur une socket (write() n'agit pas sur une socket Winsock). */
static void sock_write(int fd, const void *buf, size_t len)
{
    int w = (int)send(fd, (const char *)buf, (int)len, 0); (void)w;
}

static void sock_timeouts(int fd, int sec)
{
#ifdef _WIN32
    DWORD ms = (DWORD)sec * 1000;                           /* Winsock : DWORD en ms */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof ms);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char *)&ms, sizeof ms);
#else
    struct timeval tv = { .tv_sec = sec, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#endif
}

/* ------------------------------------------------------------ port série ---
 * Passerelle Actisense NGX-1/NGT-1 : 8N1, sans contrôle de flux, lecture non
 * bloquante (la boucle poll() relève le port toutes les 50 ms). Spécification
 * « périphérique[@débit] » : /dev/ttyUSB0, /dev/serial/by-id/…, COM3, COM12@230400.
 * Débit par défaut 115200 (NGX-1 en sortie d'usine). */
#ifdef _WIN32
#  define SERIAL_DEFAULT "COM3"
static HANDLE g_ser = INVALID_HANDLE_VALUE;
#else
#  define SERIAL_DEFAULT "/dev/ttyUSB0"
static int g_ser = -1;
#endif

static void serial_close(void)
{
#ifdef _WIN32
    if (g_ser != INVALID_HANDLE_VALUE) CloseHandle(g_ser);
    g_ser = INVALID_HANDLE_VALUE;
#else
    if (g_ser >= 0) close(g_ser);
    g_ser = -1;
#endif
}

/* Ouvre le port ; false + message dans err en cas d'échec. */
static bool serial_open(const char *spec, char *err, size_t errsz)
{
    char dev[160]; long baud = 115200;
    snprintf(dev, sizeof dev, "%s", spec);
    char *at = strrchr(dev, '@');
    if (at) { *at = 0; baud = strtol(at + 1, NULL, 10); }
    if (!dev[0]) { snprintf(err, errsz, "port série non précisé"); return false; }
    serial_close();
#ifdef _WIN32
    char path[180];
    if (strncmp(dev, "\\\\.\\", 4) == 0) snprintf(path, sizeof path, "%s", dev);
    else snprintf(path, sizeof path, "\\\\.\\%s", dev);        /* \\.\COM12 : obligatoire au-delà de COM9 */
    wchar_t *w = g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    g_ser = w ? CreateFileW(w, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    g_free(w);
    if (g_ser == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        snprintf(err, errsz, "%.100s : %s", dev, e == ERROR_FILE_NOT_FOUND ? "port inexistant"
                 : e == ERROR_ACCESS_DENIED ? "port déjà utilisé par un autre programme" : "ouverture impossible");
        return false;
    }
    SetupComm(g_ser, 65536, 4096);                   /* tampon d'entrée large : relevé toutes les 50 ms */
    DCB dcb = { .DCBlength = sizeof dcb };
    GetCommState(g_ser, &dcb);
    dcb.BaudRate = (DWORD)baud; dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE; dcb.fParity = FALSE; dcb.fOutxCtsFlow = FALSE; dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE; dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fOutX = FALSE; dcb.fInX = FALSE; dcb.fNull = FALSE; dcb.fAbortOnError = FALSE;
    COMMTIMEOUTS to = { .ReadIntervalTimeout = MAXDWORD, .WriteTotalTimeoutConstant = 500 };  /* lecture immédiate */
    if (!SetCommState(g_ser, &dcb) || !SetCommTimeouts(g_ser, &to)) {
        snprintf(err, errsz, "%.100s : réglage à %ld bauds refusé", dev, baud);
        serial_close(); return false;
    }
    PurgeComm(g_ser, PURGE_RXCLEAR);
#else
    speed_t sp;
    switch (baud) {
    case 38400: sp = B38400; break;
    case 57600: sp = B57600; break;
    case 115200: sp = B115200; break;
    case 230400: sp = B230400; break;
#  ifdef B460800
    case 460800: sp = B460800; break;
#  endif
    default: snprintf(err, errsz, "débit non géré : %ld (38400, 57600, 115200, 230400, 460800)", baud); return false;
    }
    g_ser = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (g_ser < 0) {
        snprintf(err, errsz, "%.100s : %s%s", dev, strerror(errno),
                 errno == EACCES ? " (ajouter l'utilisateur du serveur au groupe dialout)" : "");
        return false;
    }
    struct termios t;
    if (tcgetattr(g_ser, &t) != 0) { snprintf(err, errsz, "%.100s : pas un port série", dev); serial_close(); return false; }
    cfmakeraw(&t);
    t.c_cflag |= CLOCAL | CREAD;
    t.c_cflag &= ~(tcflag_t)(CSTOPB | PARENB | CRTSCTS);
    cfsetispeed(&t, sp); cfsetospeed(&t, sp);
    tcflush(g_ser, TCIFLUSH);
    if (tcsetattr(g_ser, TCSANOW, &t) != 0) { snprintf(err, errsz, "%.100s : réglage refusé", dev); serial_close(); return false; }
#endif
    return true;
}

/* Lecture non bloquante : >0 octets lus, 0 rien de disponible, -1 port perdu. */
static long serial_read(uint8_t *buf, size_t cap)
{
#ifdef _WIN32
    DWORD got = 0;
    if (!ReadFile(g_ser, buf, (DWORD)cap, &got, NULL)) return -1;
    return (long)got;
#else
    ssize_t r = read(g_ser, buf, cap);
    if (r > 0) return (long)r;
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
    return -1;                                      /* 0 = fin de fichier : adaptateur débranché */
#endif
}

static void serial_write(const uint8_t *buf, size_t len)
{
#ifdef _WIN32
    DWORD w = 0; WriteFile(g_ser, buf, (DWORD)len, &w, NULL);
#else
    ssize_t w = write(g_ser, buf, len); (void)w;
#endif
}

static void local_tm(time_t t, struct tm *out)
{
#ifdef _WIN32
    localtime_s(out, &t);
#else
    localtime_r(&t, out);
#endif
}

/* Octets aléatoires cryptographiques (secret de session). */
static bool rand_bytes(unsigned char *b, size_t n)
{
#ifdef _WIN32
    return BCryptGenRandom(NULL, b, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
#else
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    ssize_t r = read(fd, b, n);
    close(fd);
    return r == (ssize_t)n;
#endif
}

/* Dernier séparateur de chemin : '/' partout, '\\' aussi sous Windows. */
static char *last_sep(const char *p)
{
    const char *sep = strrchr(p, '/');
#ifdef _WIN32
    const char *bs = strrchr(p, '\\');
    if (!sep || (bs && bs > sep)) sep = bs;
#endif
    return (char *)sep;   /* l'appelant tronque son propre tampon à cet endroit */
}

#define MINCELL_MIN 60     /* durée minimale par case acceptée (s) */
#define MINCELL_MAX 1800
#define REQ_MAX   262144   /* en-têtes + corps POST (.pol édité) */

static PolarData    g_polar;
static int          g_loaded = 0;
static const char  *g_auth = NULL;     /* "user:pass" attendu (NULL = pas d'auth) */
static char         g_auth_b64[352];
#define AUTH_RAW_MAX 256                   /* longueur max acceptée de "user:pass" */
static char         g_token[65] = "";     /* cookie de session = HMAC-SHA256(secret, user:pass) */

/* Bateau = dossier de .pol + boat.cfg. */
#define MAXPOL 256
static char g_boat_name[128] = "";
static char g_boat_dir[512]  = "";   // dossier-bateau (pour re-scan après sauvegarde live)
static char g_pol_paths[MAXPOL][512];
static char g_pol_names[MAXPOL][128];
static int  g_npol = 0;
static int  g_cur  = 0;

/* Grilles et état de la capture live (déclarés tôt : utilisés par serve_select). */
static polar_grid_t g_grids[BOAT_MAX_POLARS];  /* 1, ou 1 par polaire si routage */
static int   g_ng = 1, g_routing = 0, g_disp = 0;
static long  g_gadd[BOAT_MAX_POLARS] = {0};    /* points ajoutés par grille (sauvegarde) */
static char  g_cur_main[BOAT_TERM_LEN] = "", g_cur_head[BOAT_TERM_LEN] = "", g_cur_sea[BOAT_TERM_LEN] = "";
static int def_index_for_selected(void);
static void live_link_lost(void);
static void live_save(bool only_new);
static void live_leave_boat(const char *newdir);
static bool live_save_removed(const BoatConfig *nc);
static void live_config_change(const BoatConfig *nc);
static void data_settings_save(void);
static void base_no_ext(const char *path, char *out, size_t cap);
static void rescan_boat(void);
static void load_first(void);
static int  g_live_on = 0;
static bool   g_live_unsaved = false;       /* dernière écriture échouée : grilles gardées pour réessayer */

/* Interface : PAGE (application) et LOGIN (connexion), fabriquées par le Makefile à partir des
 * fichiers de web/ui/. */
#include "page.h"

/* ------------------------------------------------------------- HTTP utils --- */
/* Chaîne tronquée : pas de caractère UTF-8 coupé en deux (le navigateur afficherait « � »). */
static void utf8_cut(char *s, size_t n)
{
    const gchar *end;
    if (!g_utf8_validate(s, (gssize)n, &end)) s[end - s] = '\0';
}

static void copy_utf8(char *dst, size_t cap, const char *src)
{
    if ((size_t)snprintf(dst, cap, "%s", src) >= cap) utf8_cut(dst, strlen(dst));
}

/* ---- Réponses JSON, construites dans une GString (pas de taille limite à prévoir). */
static void js_str(GString *o, const char *in)
{
    gchar *u = g_utf8_make_valid(in, -1);                   /* nom de fichier en Latin-1 : JSON valide quand même */
    g_string_append_c(o, '"');
    for (const char *p = u; *p; p++) {
        if (*p == '"' || *p == '\\') { g_string_append_c(o, '\\'); g_string_append_c(o, *p); }
        else if (*p == '\n') g_string_append(o, "\\n");
        else if ((unsigned char)*p >= 0x20) g_string_append_c(o, *p);
    }
    g_string_append_c(o, '"');
    g_free(u);
}

/* "clé":["…","…"] d'un tableau de n chaînes de `stride` octets. */
static void js_list(GString *o, const char *key, const void *items, size_t stride, int n)
{
    g_string_append_printf(o, "\"%s\":[", key);
    for (int i = 0; i < n; i++) { if (i) g_string_append_c(o, ','); js_str(o, (const char *)items + stride * (size_t)i); }
    g_string_append_c(o, ']');
}

static void js_ints(GString *o, const char *key, const int *v, int n)
{
    g_string_append_printf(o, "\"%s\":[", key);
    for (int i = 0; i < n; i++) g_string_append_printf(o, "%s%d", i ? "," : "", v[i]);
    g_string_append_c(o, ']');
}

static void js_sides(GString *o, const side_report_t *r)
{
    g_string_append_printf(o, "\"sides\":{\"cells\":%d,\"big\":%d,\"median\":%.2f,\"worst\":[%d,%d,%.2f]}",
                           r->cells, r->big, r->median, r->worst_twa, r->worst_tws, r->worst);
}

static int hexv(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Décode un composant d'URL (%XX et +) jusqu'à '&' ou fin. */
static void url_decode(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (size_t i = 0; in[i] && in[i] != '&' && o < cap - 1; i++) {
        if (in[i] == '%' && in[i+1] && in[i+2]) {
            int hi = hexv(in[i+1]), lo = hexv(in[i+2]);
            if (hi >= 0 && lo >= 0) { out[o++] = (char)(hi * 16 + lo); i += 2; continue; }
        }
        out[o++] = (in[i] == '+') ? ' ' : in[i];
    }
    out[o] = 0;
}

/* Chemin demandé (sans ses paramètres) == r ? */
static bool route(const char *path, const char *r)
{
    size_t n = strcspn(path, "?");
    return strlen(r) == n && strncmp(path, r, n) == 0;
}

/* Paramètre `key` d'une URL, décodé dans out ("" et false si absent). */
static bool query_str(const char *path, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    out[0] = '\0';
    for (const char *q = strchr(path, '?'); q; q = strchr(q + 1, '&'))
        if (strncmp(q + 1, key, kl) == 0 && q[1 + kl] == '=') { url_decode(q + 2 + kl, out, cap); return true; }
    return false;
}

static int query_int(const char *path, const char *key)     /* -1 si absent */
{
    char v[32];
    return query_str(path, key, v, sizeof v) ? atoi(v) : -1;
}

static const char *reason(int code)
{
    switch (code) {
    case 200: return "OK";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 411: return "Length Required";
    case 413: return "Payload Too Large";
    case 503: return "Service Unavailable";
    case 507: return "Insufficient Storage";
    default:  return "Error";
    }
}

static void send_resp(int fd, int code, const char *ctype, const char *cache, const char *body, size_t len)
{
    char hdr[256];
    int h = snprintf(hdr, sizeof hdr,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n"
        "Cache-Control: %s\r\nConnection: close\r\n\r\n", code, reason(code), ctype, len, cache);
    if (h > 0) sock_write(fd, hdr, (size_t)h);
    if (len) sock_write(fd, body, len);
}

static void send_text(int fd, int code, const char *body)
{ send_resp(fd, code, "text/plain; charset=utf-8", "no-store", body, strlen(body)); }

static void send_json(int fd, int code, const char *body)
{ send_resp(fd, code, "application/json", "no-store", body, strlen(body)); }

/* Envoie puis libère une réponse construite. */
static void send_gjson(int fd, int code, GString *o)
{ send_resp(fd, code, "application/json", "no-store", o->str, o->len); g_string_free(o, TRUE); }

static void send_ok(int fd) { send_json(fd, 200, "{\"ok\":true}"); }

static void send_err(int fd, int code, const char *err)
{
    GString *o = g_string_new("{\"ok\":false,\"err\":");
    js_str(o, err); g_string_append_c(o, '}');
    send_gjson(fd, code, o);
}

/* Icônes et manifeste : publics (page de connexion, écran d'accueil), mis en cache une semaine. */
static int serve_static(int fd, const char *path)
{
    static const char MANIFEST[] =
        "{\"name\":\"Polar Doctor\",\"short_name\":\"Polar Doctor\",\"start_url\":\"/\",\"display\":\"standalone\","
        "\"background_color\":\"#0f1216\",\"theme_color\":\"#0b3a8c\",\"icons\":["
        "{\"src\":\"/icon-192.png\",\"sizes\":\"192x192\",\"type\":\"image/png\"},"
        "{\"src\":\"/icon-512.png\",\"sizes\":\"512x512\",\"type\":\"image/png\"},"
        "{\"src\":\"/icon-maskable.png\",\"sizes\":\"512x512\",\"type\":\"image/png\",\"purpose\":\"maskable\"}]}";
    static const struct { const char *path, *ctype, *data; size_t len; } F[] = {
        { "/favicon.ico", "image/x-icon", ICON_FAVICON_ICO, sizeof ICON_FAVICON_ICO - 1 },
        { "/favicon.svg", "image/svg+xml", ICON_FAVICON_SVG, sizeof ICON_FAVICON_SVG - 1 },
        { "/apple-touch-icon.png", "image/png", ICON_APPLE_PNG, sizeof ICON_APPLE_PNG - 1 },
        { "/apple-touch-icon-precomposed.png", "image/png", ICON_APPLE_PNG, sizeof ICON_APPLE_PNG - 1 },
        { "/icon-192.png", "image/png", ICON_192_PNG, sizeof ICON_192_PNG - 1 },
        { "/icon-512.png", "image/png", ICON_512_PNG, sizeof ICON_512_PNG - 1 },
        { "/icon-maskable.png", "image/png", ICON_MASKABLE_PNG, sizeof ICON_MASKABLE_PNG - 1 },
        { "/manifest.webmanifest", "application/manifest+json", MANIFEST, sizeof MANIFEST - 1 },
    };
    size_t pl = strcspn(path, "?");
    for (size_t i = 0; i < G_N_ELEMENTS(F); i++) {
        if (strlen(F[i].path) != pl || strncmp(path, F[i].path, pl) != 0) continue;
        send_resp(fd, 200, F[i].ctype, "public, max-age=604800", F[i].data, F[i].len);
        return 1;
    }
    return 0;
}

/* --- auth HTTP Basic (repris de n2k-mux) --- */
static void b64encode(const char *in, char *out, size_t cap)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = strlen(in), i = 0, o = 0;
    while (i < n && o + 4 < cap) {
        unsigned v = (unsigned char)in[i++] << 16; int rem = 1;
        if (i < n) { v |= (unsigned char)in[i++] << 8; rem = 2; }
        if (i < n) { v |= (unsigned char)in[i++];      rem = 3; }
        out[o++] = A[(v >> 18) & 63]; out[o++] = A[(v >> 12) & 63];
        out[o++] = rem >= 2 ? A[(v >> 6) & 63] : '='; out[o++] = rem >= 3 ? A[v & 63] : '=';
    }
    out[o] = '\0';
}

static int ct_eq(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b), n = la < lb ? la : lb;
    unsigned d = (unsigned)(la ^ lb);
    for (size_t i = 0; i < n; i++) d |= (unsigned)(a[i] ^ b[i]);
    return d == 0;
}

/* 401 SANS en-tête WWW-Authenticate : c'est lui qui fait ouvrir le popup
 * d'identification du navigateur. La SPA renvoie alors vers la page de connexion. */
static void send_401(int fd)
{
    send_err(fd, 401, "auth");
}

static int authed(const char *req)
{
    if (!g_auth) return 1;
    /* Cookie de session posé par la page de connexion. */
    const char *c = strcasestr(req, "\r\nCookie:");
    if (c && g_token[0]) {
        const char *eol = strstr(c + 2, "\r\n");
        const char *t = strstr(c, "pd_auth=");
        if (t && (!eol || t < eol)) {
            t += 8; char tok[80]; size_t i = 0;
            while (t[i] && t[i] != ';' && t[i] != '\r' && t[i] != ' ' && i < sizeof tok - 1) { tok[i] = t[i]; i++; }
            tok[i] = '\0';
            if (ct_eq(tok, g_token)) return 1;
        }
    }
    /* Sinon HTTP Basic, pour curl -u et les scripts. */
    static int fails = 0;
    static time_t lock_until = 0;
    const char *h = strcasestr(req, "\r\nAuthorization:");
    const char *b = h ? strcasestr(h, "Basic ") : NULL;
    if (!b || time(NULL) < lock_until) return 0;            /* même règle que handle_login */
    b += 6;
    char tok[sizeof g_auth_b64]; size_t i = 0;
    while (b[i] && b[i] != '\r' && b[i] != '\n' && b[i] != ' ' && i < sizeof tok - 1) { tok[i] = b[i]; i++; }
    tok[i] = '\0';
    if (ct_eq(tok, g_auth_b64)) { fails = 0; return 1; }
    if (++fails >= 5) { lock_until = time(NULL) + 30; fails = 0; }
    return 0;
}

/* ----------------------------------------------------------- API /polar --- */
/* Champs d'une courbe de pd à la TWS tws (polar_curve) : angles VMG optimaux (a_up/b_up,
 * a_dn/b_dn) et nœuds "pts" [TWA, BSP, pente PCHIP]. Le navigateur trace la même courbe (hermAt) :
 * le tableau VMG et le diagramme concordent. */
static void js_curve(GString *o, const PolarData *pd, double tws)
{
    static polar_curve_t c;
    polar_vmg_t v;
    polar_curve(pd, tws, &c);
    polar_curve_vmg(&c, &v);
    g_string_append_printf(o, "\"a_up\":%.1f,\"b_up\":%.2f,\"a_dn\":%.1f,\"b_dn\":%.2f,\"pts\":[", v.a_up, v.b_up, v.a_dn, v.b_dn);
    for (int i = 0; i < c.n; i++) g_string_append_printf(o, "%s[%.1f,%.3f,%.5f]", i ? "," : "", c.twa[i], c.bsp[i], c.m[i]);
    g_string_append_c(o, ']');
}
#define CURVE_NONE "\"a_up\":0,\"b_up\":0,\"a_dn\":180,\"b_dn\":0,\"pts\":[]"

/* Colonnes affichées de pd (toutes sauf la sentinelle TWS 0) : indices dans keep. */
static int shown_cols(const PolarData *pd, int keep[MAX_SPEEDS])
{
    int nk = 0;
    for (int s = 0; s < pd->num_speeds; s++) if (pd->tws_values[s] != 0) keep[nk++] = s;
    return nk;
}

/* "tws":[...],"curves":[...] : une courbe de pd par colonne affichée de `axis` (pd elle-même, ou la
 * polaire courante pour une comparaison) ; vide au-delà de tmax. */
static void js_curves(GString *o, const PolarData *pd, const PolarData *axis, int tmax)
{
    int keep[MAX_SPEEDS], nk = shown_cols(axis, keep);
    g_string_append(o, "\"tws\":[");
    for (int k = 0; k < nk; k++) g_string_append_printf(o, "%s%d", k ? "," : "", axis->tws_values[keep[k]]);
    g_string_append(o, "],\"curves\":[");
    for (int k = 0; k < nk; k++) {
        int t = axis->tws_values[keep[k]];
        g_string_append_printf(o, "%s{\"tws\":%d,", k ? "," : "", t);
        if (t <= tmax) js_curve(o, pd, t); else g_string_append(o, CURVE_NONE);
        g_string_append_c(o, '}');
    }
    g_string_append_c(o, ']');
}

/* Empreinte de la polaire (chemin et contenu) : /api/save refuse d'écraser une version que la page
 * n'a pas vue (live, import, autre appareil). */
static gchar *polar_rev(const PolarData *pd)
{
    return g_compute_checksum_for_data(G_CHECKSUM_MD5, (const guchar *)pd,
                                       offsetof(PolarData, filename) + sizeof pd->filename);
}

/* (Re)lit la polaire courante sur le disque. */
static bool load_current(void)
{
    static PolarData t;
    if (g_cur < 0 || g_cur >= g_npol || !load_polar_file(g_pol_paths[g_cur], &t)) return false;
    g_polar = t; g_loaded = 1;
    return true;
}

static bool polar_has_speed(const PolarData *p)
{
    for (int a = 0; a < p->num_angles; a++) for (int k = 0; k < p->num_speeds; k++) if (p->polar_data[a][k] > 0) return true;
    return false;
}

/* ---- Versions précédentes. Avant chaque réécriture d'une polaire, le fichier en place est copié tel
 * quel dans <dossier du bateau>/versions/<nom>__AAAAMMJJ_HHMMSS__<cause>.pol (causes : save, import,
 * live, restore ; retire = polaire retirée de la liste, déplacée là). Rien n'y est jamais effacé :
 * quelques Ko par version. */
#define VERSIONS_DIR "versions"
#define VERSIONS_MAX 500                    /* envoyées à la page, les plus récentes */

/* Dossier des polaires : celui du bateau, sinon celui du .pol ouvert seul. */
static void polars_dir(char *out, size_t cap)
{
    g_strlcpy(out, ".", cap);
    if (g_boat_dir[0]) g_strlcpy(out, g_boat_dir, cap);
    else if (g_cur < g_npol) {
        g_strlcpy(out, g_pol_paths[g_cur], cap);
        char *sl = last_sep(out);
        if (sl) *sl = '\0'; else g_strlcpy(out, ".", cap);
    }
}

/* « nom__20261230_175500__import.pol » (ou « import-2 ») -> nom, date, cause. false si ce n'en est pas une. */
static bool version_parse(const char *file, char *name, size_t ncap, char *stamp, size_t scap, char *why, size_t wcap)
{
    if (strpbrk(file, "/\\") || !g_str_has_suffix(file, ".pol")) return false;
    gchar *b = g_strndup(file, strlen(file) - 4);
    char *w = g_strrstr(b, "__"), *t = NULL;
    if (w) { *w = '\0'; t = g_strrstr(b, "__"); }
    bool ok = w && t && t > b && strlen(t + 2) == 15 && t[10] == '_' && strspn(t + 2, "0123456789_") == 15;
    if (ok) {
        *t = '\0';
        g_strlcpy(name, b, ncap); g_strlcpy(stamp, t + 2, scap); g_strlcpy(why, w + 2, wcap);
        why[strcspn(why, "-")] = '\0';
        ok = strcmp(name, b) == 0;
    }
    g_free(b);
    return ok;
}

/* Nom libre dans versions/ pour la polaire `path` (dossier créé au besoin) : chemin complet (à libérer) et id. */
static gchar *version_new(const char *path, const char *why, char *id, size_t cap)
{
    char name[128], ts[32];
    base_no_ext(path, name, sizeof name);
    gchar *pd = g_path_get_dirname(path), *dir = g_build_filename(pd, VERSIONS_DIR, NULL), *full = NULL;
    g_free(pd);
    g_mkdir(dir, 0755);                          /* EEXIST ignoré */
    struct tm tmv; local_tm(time(NULL), &tmv);
    strftime(ts, sizeof ts, "%Y%m%d_%H%M%S", &tmv);
    for (int n = 1; n < 1000; n++) {
        char suf[16] = "";
        if (n > 1) snprintf(suf, sizeof suf, "-%d", n);
        snprintf(id, cap, "%s__%s__%s%s.pol", name, ts, why, suf);
        g_free(full); full = g_build_filename(dir, id, NULL);
        if (!g_file_test(full, G_FILE_TEST_EXISTS)) break;
    }
    g_free(dir);
    return full;
}

/* Copie le .pol en place avant de le réécrire ; id = "" s'il n'y a rien à garder (absent ou vide).
 * false : copie impossible. */
static bool polar_backup(const char *path, const char *why, char *id, size_t cap)
{
    gchar *txt = NULL; gsize len = 0;
    id[0] = '\0';
    if (!g_file_test(path, G_FILE_TEST_EXISTS)) return true;
    if (!g_file_get_contents(path, &txt, &len, NULL)) return false;
    bool ok = true;
    if (len > 0) {
        gchar *full = version_new(path, why, id, cap);
        ok = g_file_set_contents(full, txt, (gssize)len, NULL);
        if (!ok) id[0] = '\0';
        g_free(full);
    }
    g_free(txt);
    return ok;
}

/* Dernier changement (versions/last_change), pour que la page propose encore de l'annuler des jours après,
 * y compris une polaire créée, qui n'a pas de version précédente. 1re ligne : date, cause, opération ;
 * puis « copie<TAB>polaire » par polaire écrite. Une même opération (un import, une capture) s'y complète. */
static char g_change_op[40];                /* opération en cours : une par requête */
static void change_op_new(void)
{
    static unsigned seq;
    snprintf(g_change_op, sizeof g_change_op, "%lld-%u", (long long)time(NULL), ++seq);
}

static gchar *change_file(const char *pol)
{
    gchar *pd = g_path_get_dirname(pol), *dir = g_build_filename(pd, VERSIONS_DIR, NULL), *f = g_build_filename(dir, "last_change", NULL);
    g_mkdir(dir, 0755);                          /* EEXIST ignoré */
    g_free(pd); g_free(dir);
    return f;
}

static void change_note(const char *pol, const char *why, const char *bak, const char *op)
{
    char name[128];
    base_no_ext(pol, name, sizeof name);
    gchar *f = change_file(pol), *old = NULL, *nl;
    GString *s = g_string_new(NULL);
    g_string_append_printf(s, "%lld\t%s\t%s\n", (long long)time(NULL), why, op);
    if (g_file_get_contents(f, &old, NULL, NULL) && (nl = strchr(old, '\n'))) {
        *nl = '\0';
        const char *o = strrchr(old, '\t');
        if (o && strcmp(o + 1, op) == 0) g_string_append(s, nl + 1);
    }
    g_string_append_printf(s, "%s\t%s\n", bak, name);
    g_file_set_contents(f, s->str, (gssize)s->len, NULL);       /* un confort : son échec n'empêche rien */
    g_string_free(s, TRUE); g_free(old); g_free(f);
}

/* ,"last":{"t":…,"why":…,"polars":[{"name":…,"bak":…}]} ou null. */
static void js_last_change(GString *o)
{
    char dir[512];
    polars_dir(dir, sizeof dir);
    gchar *f = g_build_filename(dir, VERSIONS_DIR, "last_change", NULL), *txt = NULL;
    if (g_file_get_contents(f, &txt, NULL, NULL)) {
        gchar **l = g_strsplit(txt, "\n", -1), **h = g_strsplit(l[0] ? l[0] : "", "\t", 3);
        if (g_strv_length(h) == 3) {
            g_string_append_printf(o, ",\"last\":{\"t\":%lld,\"why\":", (long long)g_ascii_strtoll(h[0], NULL, 10));
            js_str(o, h[1]);
            g_string_append(o, ",\"polars\":[");
            for (int i = 1, n = 0; l[i]; i++) {
                char *tab = strchr(l[i], '\t');
                if (!tab) continue;
                *tab = '\0';
                g_string_append(o, n++ ? ",{\"name\":" : "{\"name\":"); js_str(o, tab + 1);
                g_string_append(o, ",\"bak\":"); js_str(o, l[i]);
                g_string_append_c(o, '}');
            }
            g_string_append(o, "]}");
        }
        g_strfreev(h); g_strfreev(l);
    }
    g_free(txt); g_free(f);
}

/* Rang de la polaire `name` dans la liste du bateau, -1 si absente. */
static int polar_index(const char *name)
{
    for (int k = 0; k < g_npol; k++) if (strcmp(g_pol_names[k], name) == 0) return k;
    return -1;
}

static gint version_cmp(gconstpointer a, gconstpointer b)        /* plus récente d'abord */
{
    char n[128], ta[32], tb[32], w[32];
    const char *fa = *(const char *const *)a, *fb = *(const char *const *)b;
    version_parse(fa, n, sizeof n, ta, sizeof ta, w, sizeof w);
    version_parse(fb, n, sizeof n, tb, sizeof tb, w, sizeof w);
    int c = strcmp(tb, ta);
    return c ? c : strcmp(fb, fa);
}

/* GET /api/versions : versions précédentes de toutes les polaires du bateau, plus récentes d'abord. */
static void serve_versions(int fd)
{
    char dir[512], n[128], t[32], w[32];
    polars_dir(dir, sizeof dir);
    gchar *vd = g_build_filename(dir, VERSIONS_DIR, NULL);
    GPtrArray *v = g_ptr_array_new_with_free_func(g_free);
    GDir *d = g_dir_open(vd, 0, NULL);
    const gchar *f;
    while (d && (f = g_dir_read_name(d)))
        if (version_parse(f, n, sizeof n, t, sizeof t, w, sizeof w)) g_ptr_array_add(v, g_strdup(f));
    if (d) g_dir_close(d);
    g_ptr_array_sort(v, version_cmp);
    GString *o = g_string_new("{\"versions\":[");
    for (guint i = 0; i < v->len && i < VERSIONS_MAX; i++) {
        const char *id = g_ptr_array_index(v, i);
        version_parse(id, n, sizeof n, t, sizeof t, w, sizeof w);
        g_string_append(o, i ? ",{\"id\":" : "{\"id\":"); js_str(o, id);
        g_string_append(o, ",\"name\":"); js_str(o, n);
        g_string_append(o, ",\"t\":"); js_str(o, t);
        g_string_append(o, ",\"why\":"); js_str(o, w);
        g_string_append_c(o, '}');
    }
    g_string_append(o, "]}");
    send_gjson(fd, 200, o);
    g_ptr_array_free(v, TRUE);
    g_free(vd);
}

static void send_ok_bak(int fd, const char *bak)
{
    GString *o = g_string_new("{\"ok\":true,\"bak\":");
    js_str(o, bak); g_string_append_c(o, '}');
    send_gjson(fd, 200, o);
}

/* POST /api/restore?id=… : remet une version en place (octet pour octet) et la sélectionne. L'actuelle
 * est copiée d'abord : une restauration s'annule comme le reste. */
static void serve_restore(int fd, const char *path)
{
    static PolarData test;
    char id[400], name[128], t[32], w[32], dir[512], bak[400];
    if (!query_str(path, "id", id, sizeof id) || !version_parse(id, name, sizeof name, t, sizeof t, w, sizeof w)) {
        send_err(fd, 400, "id"); return;
    }
    polars_dir(dir, sizeof dir);
    gchar *src = g_build_filename(dir, VERSIONS_DIR, id, NULL), *txt = NULL;
    gchar *fn = g_strconcat(name, ".pol", NULL), *dst = g_build_filename(dir, fn, NULL);
    gsize len = 0;
    const char *err = NULL;
    if (!load_polar_file(src, &test) || test.num_angles < 1 || !g_file_get_contents(src, &txt, &len, NULL)) err = "read";
    else if (!polar_backup(dst, "restore", bak, sizeof bak)) err = "backup";
    else if (!g_file_set_contents(dst, txt, (gssize)len, NULL)) err = "write";
    if (!err) change_note(dst, "restore", bak, g_change_op);
    g_free(txt); g_free(src); g_free(dst); g_free(fn);
    if (err) { send_err(fd, strcmp(err, "read") == 0 ? 400 : 500, err); return; }
    rescan_boat();
    int i = polar_index(name);
    if (i >= 0) g_cur = i;
    load_current();
    g_disp = def_index_for_selected();
    send_ok_bak(fd, bak);
}

/* POST /api/retire?name=… : retire une polaire de la liste. Le fichier est déplacé dans versions/, d'où
 * /api/restore le remet. Refusé pendant une capture, qui le recréerait. */
static void serve_retire(int fd, const char *path)
{
    char name[128], id[400];
    int i = query_str(path, "name", name, sizeof name) ? polar_index(name) : -1;
    if (i < 0) { send_err(fd, 400, "name"); return; }
    if (g_live_on) { send_err(fd, 409, "live"); return; }
    gchar *full = version_new(g_pol_paths[i], "retire", id, sizeof id);
    bool ok = g_rename(g_pol_paths[i], full) == 0;
    g_free(full);
    if (!ok) { send_err(fd, 500, "write"); return; }
    change_note(g_pol_paths[i], "retire", id, g_change_op);
    if (g_boat_dir[0]) rescan_boat();
    else { g_npol = 0; g_cur = 0; }
    g_loaded = 0;
    load_first();
    g_disp = def_index_for_selected();
    send_ok_bak(fd, id);
}

/* POST /api/rename?name=ancien&to=nouveau : renomme le fichier, ses versions précédentes et la polaire
 * prévue du même nom dans boat.cfg. Refusé pendant une capture, dont les grilles suivent les noms. */
static void serve_rename(int fd, const char *path)
{
    char old[128], to[128], dir[512], n[128], t[32], w[32];
    int i = query_str(path, "name", old, sizeof old) ? polar_index(old) : -1;
    if (i < 0 || !query_str(path, "to", to, sizeof to)) { send_err(fd, 400, "name"); return; }
    g_strstrip(to);
    if (!polar_name_ok(to) || strstr(to, "__")) { send_err(fd, 400, "name"); return; }     /* __ : séparateur des versions */
    if (strcmp(old, to) == 0) { send_ok(fd); return; }
    if (g_live_on || g_live_unsaved) { send_err(fd, 409, "live"); return; }
    BoatConfig *c = &g_boat_config;
    int def = -1;
    for (int k = 0; k < g_npol; k++) if (k != i && g_ascii_strcasecmp(g_pol_names[k], to) == 0) { send_err(fd, 409, "exists"); return; }
    for (int k = 0; k < c->n_polars; k++) {
        if (strcmp(c->polars[k].name, old) == 0) def = k;
        else if (g_ascii_strcasecmp(c->polars[k].name, to) == 0) { send_err(fd, 409, "exists"); return; }
    }
    polars_dir(dir, sizeof dir);
    gchar *fn = g_strconcat(to, ".pol", NULL), *dst = g_build_filename(dir, fn, NULL);
    /* Fichier arrivé depuis la dernière lecture du dossier : ne pas l'écraser (sauf simple changement de casse) */
    if (g_ascii_strcasecmp(old, to) != 0 && g_file_test(dst, G_FILE_TEST_EXISTS)) { g_free(fn); g_free(dst); send_err(fd, 409, "exists"); return; }
    bool ok = g_rename(g_pol_paths[i], dst) == 0;
    if (ok && def >= 0) {
        static BoatConfig nc;
        nc = *c;
        g_strlcpy(nc.polars[def].name, to, sizeof nc.polars[def].name);
        ok = strcmp(nc.polars[def].name, to) == 0 && boat_config_save(&nc, g_boat_config_path);
        if (ok) *c = nc; else g_rename(dst, g_pol_paths[i]);                /* tout ou rien */
    }
    if (!ok) { g_free(fn); g_free(dst); send_err(fd, 500, "write"); return; }
    /* Versions précédentes et dernier changement : suivent le nom (au mieux). */
    gchar *vd = g_build_filename(dir, VERSIONS_DIR, NULL), *lc = g_build_filename(vd, "last_change", NULL), *txt = NULL;
    GPtrArray *v = g_ptr_array_new_with_free_func(g_free);
    GDir *d = g_dir_open(vd, 0, NULL);
    const gchar *f;
    while (d && (f = g_dir_read_name(d)))
        if (version_parse(f, n, sizeof n, t, sizeof t, w, sizeof w) && strcmp(n, old) == 0) g_ptr_array_add(v, g_strdup(f));
    if (d) g_dir_close(d);
    for (guint k = 0; k < v->len; k++) {
        const char *id = g_ptr_array_index(v, k);
        gchar *id2 = g_strconcat(to, id + strlen(old), NULL), *a = g_build_filename(vd, id, NULL), *b = g_build_filename(vd, id2, NULL);
        if (!g_file_test(b, G_FILE_TEST_EXISTS)) g_rename(a, b);
        g_free(id2); g_free(a); g_free(b);
    }
    if (g_file_get_contents(lc, &txt, NULL, NULL)) {
        gchar **l = g_strsplit(txt, "\n", -1);
        size_t ol = strlen(old);
        for (int k = 1; l[k]; k++) {
            char *tab = strchr(l[k], '\t');
            if (!tab || strcmp(tab + 1, old) != 0) continue;
            *tab = '\0';
            gchar *nl = g_strconcat(l[k][0] ? to : "", l[k][0] ? l[k] + ol : "", "\t", to, NULL);
            g_free(l[k]); l[k] = nl;
        }
        gchar *s = g_strjoinv("\n", l);
        g_file_set_contents(lc, s, -1, NULL);
        g_free(s); g_strfreev(l);
    }
    g_ptr_array_free(v, TRUE); g_free(txt); g_free(lc); g_free(vd); g_free(fn); g_free(dst);
    rescan_boat();
    i = polar_index(to);
    if (i >= 0) g_cur = i;
    load_current();
    g_disp = def_index_for_selected();
    send_ok(fd);
}

/* GET /api/polar : la polaire courante, relue à chaque fois (elle a pu changer : live, import,
 * édition à la main). */
static void serve_polar(int fd)
{
    load_current();
    if (!g_loaded) { send_json(fd, 200, "{\"filename\":\"\",\"tws\":[],\"twa\":[],\"bsp\":[],\"curves\":[]}"); return; }
    int keep[MAX_SPEEDS], nk = shown_cols(&g_polar, keep);
    gchar *rev = polar_rev(&g_polar);
    GString *o = g_string_new("{\"filename\":");
    js_str(o, g_polar.filename);
    g_string_append(o, ",\"name\":"); js_str(o, g_cur < g_npol ? g_pol_names[g_cur] : "");
    g_string_append_printf(o, ",\"rev\":\"%s\",", rev);
    g_free(rev);
    js_ints(o, "twa", g_polar.twa_values, g_polar.num_angles);
    g_string_append(o, ",\"bsp\":[");
    for (int a = 0; a < g_polar.num_angles; a++) {
        g_string_append(o, a ? ",[" : "[");
        for (int k = 0; k < nk; k++) g_string_append_printf(o, "%s%.2f", k ? "," : "", g_polar.polar_data[a][keep[k]]);
        g_string_append_c(o, ']');
    }
    g_string_append(o, "],");
    js_curves(o, &g_polar, &g_polar, INT_MAX);
    g_string_append_c(o, '}');
    send_gjson(fd, 200, o);
}

/* --- Bateau : liste des .pol d'un dossier --- */
static void base_no_ext(const char *path, char *out, size_t cap)
{
    const char *b = last_sep(path); b = b ? b + 1 : path;
    snprintf(out, cap, "%s", b);
    char *dot = strrchr(out, '.');
    if (dot && g_ascii_strcasecmp(dot, ".pol") == 0) *dot = '\0';
}

static void scan_boat(const char *dir)
{
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) return;
    const gchar *nm;
    while ((nm = g_dir_read_name(d)) && g_npol < MAXPOL) {
        size_t l = strlen(nm);
        if (l < 4 || g_ascii_strcasecmp(nm + l - 4, ".pol") != 0) continue;
        snprintf(g_pol_paths[g_npol], sizeof g_pol_paths[0], "%s/%s", dir, nm);
        base_no_ext(nm, g_pol_names[g_npol], sizeof g_pol_names[0]);
        g_npol++;
    }
    g_dir_close(d);
    for (int i = 0; i < g_npol - 1; i++)            /* tri alphabétique */
        for (int j = i + 1; j < g_npol; j++)
            if (g_ascii_strcasecmp(g_pol_names[i], g_pol_names[j]) > 0) {
                char tp[sizeof g_pol_paths[0]], tn[sizeof g_pol_names[0]];   /* échange de lignes entières */
                memcpy(tp, g_pol_paths[i], sizeof tp); memcpy(tn, g_pol_names[i], sizeof tn);
                memcpy(g_pol_paths[i], g_pol_paths[j], sizeof tp); memcpy(g_pol_names[i], g_pol_names[j], sizeof tn);
                memcpy(g_pol_paths[j], tp, sizeof tp); memcpy(g_pol_names[j], tn, sizeof tn);
            }
}

/* Re-scanne le dossier-bateau en conservant la polaire courante (par nom). */
static void rescan_boat(void)
{
    if (!g_boat_dir[0]) return;
    char cur[128] = "";
    if (g_cur >= 0 && g_cur < g_npol) snprintf(cur, sizeof cur, "%s", g_pol_names[g_cur]);
    g_npol = 0; scan_boat(g_boat_dir);
    g_cur = 0;
    for (int i = 0; i < g_npol; i++) if (strcmp(g_pol_names[i], cur) == 0) { g_cur = i; break; }
}

/* Relit la liste des .pol avant de la donner à l'interface : un fichier copié ou supprimé à la
 * main dans le dossier du bateau apparaît (ou disparaît) sans rouvrir le bateau. Si la polaire
 * courante a disparu, la première de la liste est chargée. */
static void refresh_boat(void)
{
    if (!g_boat_dir[0]) return;
    char cur[128] = "";
    if (g_cur >= 0 && g_cur < g_npol) snprintf(cur, sizeof cur, "%s", g_pol_names[g_cur]);
    rescan_boat();
    if (g_npol > 0 && cur[0] && strcmp(g_pol_names[g_cur], cur) != 0) load_first();
}

/* Charge la polaire courante ; si son fichier est vide ou illisible, la première qui se lit. */
static void load_first(void)
{
    if (load_current() && g_polar.num_angles > 0) return;
    int cur = g_cur;
    for (g_cur = 0; g_cur < g_npol; g_cur++) if (load_current() && g_polar.num_angles > 0) return;
    g_cur = cur < g_npol ? cur : 0;
}

/* Ouvre un dossier-bateau : config + inventaire, liste des .pol, 1re polaire,
 * et mémorise le bateau dans les récents. Réutilisé au démarrage et par /api/open. */
static bool open_boat_dir(const char *folder)
{
    char dir[512]; snprintf(dir, sizeof dir, "%s", folder);
    size_t L = strlen(dir); while (L > 1 && (dir[L - 1] == '/' || dir[L - 1] == '\\')) dir[--L] = '\0';
    if (!g_file_test(dir, G_FILE_TEST_IS_DIR)) return false;

    live_leave_boat(dir);                       /* capture en cours : enregistrée dans SON bateau */
    boat_config_init(&g_boat_config);           /* repart d'un inventaire propre */
    const char *b = last_sep(dir);
    copy_utf8(g_boat_name, sizeof g_boat_name, b ? b + 1 : dir);

    char cfg[BOAT_PATH_LEN];
    if (boat_find_config(dir, cfg, sizeof cfg) && boat_config_load(&g_boat_config, cfg)) {
        snprintf(g_boat_config_path, BOAT_PATH_LEN, "%s", cfg);
        if (g_boat_config.name[0]) copy_utf8(g_boat_name, sizeof g_boat_name, g_boat_config.name);
    } else g_boat_config_path[0] = '\0';

    snprintf(g_boat_dir, sizeof g_boat_dir, "%s", dir);
    g_npol = 0; g_cur = 0; g_loaded = 0;
    scan_boat(dir);
    load_first();
    boat_recent_add(dir);
    return true;
}

/* GET /api/boats : bateaux récents + dossier courant (pour le menu « Ouvrir »). */
static void serve_boats(int fd)
{
    static char list[BOAT_RECENT_MAX][BOAT_PATH_LEN];
    int n = boat_recent_load(list, BOAT_RECENT_MAX);
    GString *o = g_string_new(NULL);
    g_string_append_printf(o, "{\"auth\":%s,\"current\":", g_auth ? "true" : "false");
    js_str(o, g_boat_dir); g_string_append_c(o, ',');
    js_list(o, "recent", list, sizeof list[0], n); g_string_append_c(o, '}');
    send_gjson(fd, 200, o);
}

/* GET /api/newboat?folder=&name= : crée le dossier + boat.cfg, puis l'ouvre. Un dossier qui a
 * déjà une config est seulement ouvert : son inventaire et ses polaires ne sont pas écrasés. */
static void serve_newboat(int fd, const char *folder, const char *name)
{
    if (folder[0]) g_mkdir(folder, 0755);        /* ignore EEXIST */
    if (!folder[0] || !g_file_test(folder, G_FILE_TEST_IS_DIR)) { send_err(fd, 400, "folder"); return; }
    char cfg[BOAT_PATH_LEN];
    bool existing = boat_find_config(folder, cfg, sizeof cfg);
    if (!existing) {
        static BoatConfig c;
        boat_config_init(&c);
        copy_utf8(c.name, sizeof c.name, name[0] ? name : "Bateau");
        char *p = g_build_filename(folder, "boat.cfg", NULL);
        bool ok = boat_config_save(&c, p);
        g_free(p);
        if (!ok) { send_err(fd, 500, "write"); return; }
    }
    if (!open_boat_dir(folder)) { send_err(fd, 500, "open"); return; }
    if (existing) send_json(fd, 200, "{\"ok\":true,\"existing\":true}"); else send_ok(fd);
}

/* GET /api/config : la configuration bateau complète en JSON (pour l'éditeur). */
static void serve_config_get(int fd)
{
    const BoatConfig *c = &g_boat_config;
    GString *o = g_string_new("{\"name\":");
    js_str(o, c->name); g_string_append_c(o, ',');
    js_list(o, "mains", c->mainsail, BOAT_TERM_LEN, c->n_mainsail); g_string_append_c(o, ',');
    js_list(o, "heads", c->headsail, BOAT_TERM_LEN, c->n_headsail); g_string_append_c(o, ',');
    js_list(o, "seas", c->seastate, BOAT_TERM_LEN, c->n_seastate);
    g_string_append(o, ",\"moteur\":"); js_str(o, c->kw_moteur);
    g_string_append(o, ",\"charge\":"); js_str(o, c->kw_charge);
    g_string_append_printf(o, ",\"wind_height\":%.1f,\"wind_shear\":%.3f,\"polars\":[", c->wind_height, c->wind_shear);
    for (int k = 0; k < c->n_polars; k++) {
        const PolarDef *p = &c->polars[k];
        g_string_append(o, k ? ",{\"name\":" : "{\"name\":"); js_str(o, p->name); g_string_append_c(o, ',');
        js_list(o, "mains", p->mains, BOAT_TERM_LEN, p->n_mains); g_string_append_c(o, ',');
        js_list(o, "heads", p->heads, BOAT_TERM_LEN, p->n_heads); g_string_append_c(o, ',');
        js_list(o, "seas", p->seas, BOAT_TERM_LEN, p->n_seas);
        g_string_append_printf(o, ",\"pct\":%d}", p->pct);
    }
    g_string_append(o, "]}");
    send_gjson(fd, 200, o);
}

/* Contrôle les noms de la section [polars] d'un texte INI, que boat_config_load ignorerait sans
 * rien dire. NULL si tout va bien, sinon la cause : "name" (inutilisable, voir polar_name_ok) ou
 * "dup" (deux polaires écriraient le même .pol, casse ignorée comme sous Windows) ; nom dans bad. */
static const char *config_names_err(const char *ini, char *bad, size_t badsz)
{
    char seen[BOAT_MAX_POLARS][sizeof ((PolarDef *)0)->name];
    int ns = 0;
    bool in_polars = false;
    for (const char *l = ini; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        size_t n = strcspn(l, "\r\n");
        char line[256]; snprintf(line, sizeof line, "%.*s", (int)MIN(n, sizeof line - 1), l);
        char *t = boat_str_trim(line);
        if (*t == '[') { in_polars = strncmp(t, "[polars]", 8) == 0; continue; }
        if (!in_polars || !*t || *t == '#' || *t == ';') continue;
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = '\0';
        t = boat_str_trim(t);
        copy_utf8(bad, badsz, t);
        if (!polar_name_ok(t)) return "name";
        for (int k = 0; k < ns; k++) if (g_ascii_strcasecmp(seen[k], t) == 0) return "dup";
        if (ns < BOAT_MAX_POLARS) g_strlcpy(seen[ns++], t, sizeof seen[0]);
    }
    return NULL;
}

/* POST /api/config : corps = texte INI du boat.cfg (généré par le formulaire).
 * Écrit un .tmp, valide en le rechargeant, puis remplace et recharge la config. */
static void serve_config_post(int fd, char *body)
{
    if (!g_boat_dir[0]) { send_err(fd, 400, "aucun bateau ouvert"); return; }
    char bad[128];
    const char *err = config_names_err(body, bad, sizeof bad);
    if (err) {
        GString *o = g_string_new(NULL);
        g_string_append_printf(o, "{\"ok\":false,\"err\":\"%s\",\"name\":", err);
        js_str(o, bad); g_string_append_c(o, '}');
        send_gjson(fd, 400, o);
        return;
    }
    char target[BOAT_PATH_LEN], tmp[BOAT_PATH_LEN + 8];
    int tl = g_boat_config_path[0] ? snprintf(target, sizeof target, "%s", g_boat_config_path)
                                   : snprintf(target, sizeof target, "%s/boat.cfg", g_boat_dir);
    if (tl < 0 || (size_t)tl >= sizeof target) { send_err(fd, 500, "chemin trop long"); return; }
    snprintf(tmp, sizeof tmp, "%s.tmp", target);

    static BoatConfig test;
    if (!g_file_set_contents(tmp, body, -1, NULL)) { send_err(fd, 500, "write"); return; }
    bool valid = boat_config_load(&test, tmp) && test.name[0];
    if (valid && !live_save_removed(&test)) { g_unlink(tmp); send_err(fd, 409, "unsaved"); return; }
    if (valid && g_rename(tmp, target) == 0) {
        live_config_change(&test);                /* avant de changer g_boat_config : grilles par nom */
        g_boat_config = test;
        g_disp = def_index_for_selected();
        snprintf(g_boat_config_path, BOAT_PATH_LEN, "%s", target);
        copy_utf8(g_boat_name, sizeof g_boat_name, test.name);
        send_ok(fd);
    } else {
        g_unlink(tmp);
        send_err(fd, 400, "config");
    }
}

/* GET /api/boat : nom du bateau + liste des polaires + index courant. */
static void serve_boat(int fd)
{
    refresh_boat();
    const BoatConfig *c = &g_boat_config;
    GString *o = g_string_new("{\"name\":");
    js_str(o, g_boat_name);
    g_string_append_printf(o, ",\"current\":%d,", g_cur);
    js_list(o, "polars", g_pol_names, sizeof g_pol_names[0], g_npol); g_string_append_c(o, ',');
    js_list(o, "mains", c->mainsail, BOAT_TERM_LEN, c->n_mainsail); g_string_append_c(o, ',');
    js_list(o, "heads", c->headsail, BOAT_TERM_LEN, c->n_headsail); g_string_append_c(o, ',');
    js_list(o, "seas", c->seastate, BOAT_TERM_LEN, c->n_seastate);
    g_string_append(o, ",\"cur_main\":"); js_str(o, g_cur_main);
    g_string_append(o, ",\"cur_head\":"); js_str(o, g_cur_head);
    g_string_append(o, ",\"cur_sea\":"); js_str(o, g_cur_sea);
    g_string_append(o, ",\"dir\":"); js_str(o, g_boat_dir);
    g_string_append(o, ",\"files\":[");                /* même ordre que polars ; size 0 = pas encore de mesures */
    static PolarData t;
    for (int i = 0; i < g_npol; i++) {
        GStatBuf st;
        bool ok = g_stat(g_pol_paths[i], &st) == 0;
        if (ok && st.st_size > 0 && load_polar_file(g_pol_paths[i], &t) && !polar_has_speed(&t)) st.st_size = 0;
        g_string_append_printf(o, "%s{\"mtime\":%lld,\"size\":%lld}", i ? "," : "",
                               ok ? (long long)st.st_mtime : 0LL, ok ? (long long)st.st_size : 0LL);
    }
    g_string_append_c(o, ']');
    js_last_change(o);
    g_string_append_c(o, '}');
    send_gjson(fd, 200, o);
}

/* GET /api/select?i=N : charge la polaire N comme polaire courante. */
static void serve_select(int fd, int i)
{
    if (i < 0 || i >= g_npol) { send_err(fd, 400, "index"); return; }
    int prev = g_cur;
    g_cur = i;
    if (!load_current()) { g_cur = prev; send_err(fd, 500, "read"); return; }
    g_disp = def_index_for_selected();   /* la polaire affichée en live suit la sélection */
    send_ok(fd);
}

/* TWS la plus forte d'une polaire (colonne non vide) : au-delà, polar_curve() recopierait la
 * dernière colonne ; une polaire comparée n'est pas tracée au-delà. */
static int polar_tws_max(const PolarData *pd)
{
    int m = 0;
    for (int s = 0; s < pd->num_speeds; s++) if (pd->tws_values[s] > m) m = pd->tws_values[s];
    return m;
}

/* Polaire visée par &name=X ou &i=N ; -1 = aucune indiquée (la courante), hors liste si le nom est inconnu.
 * La page nomme la sienne : un autre appareil a pu changer la polaire courante. */
static int query_polar(const char *path)
{
    char n[128];
    if (!query_str(path, "name", n, sizeof n)) return query_int(path, "i");
    int i = polar_index(n);
    return i < 0 ? INT_MAX : i;
}

/* GET /api/curve?tws=X[&name=P|&i=N] : une courbe interpolée pour une TWS quelconque (mode dynamique),
 * de la polaire courante ou de la polaire N du bateau (comparaison, au plus sa TWS maxi). */
static void serve_curve(int fd, double tws, int pi)
{
    static PolarData cp;
    const PolarData *pd = &g_polar;
    if (!isfinite(tws) || tws > 1000) tws = 0;          /* ?tws=nan écrirait « nan » : JSON invalide */
    if (pi >= 0) {
        if (pi >= g_npol || !load_polar_file(g_pol_paths[pi], &cp) || tws > polar_tws_max(&cp)) tws = 0;
        pd = &cp;
    }
    if (!g_loaded || tws <= 0) { send_json(fd, 200, "{\"tws\":0," CURVE_NONE "}"); return; }
    GString *o = g_string_new(NULL);
    g_string_append_printf(o, "{\"tws\":%.2f,", tws);
    js_curve(o, pd, tws);
    g_string_append_c(o, '}');
    send_gjson(fd, 200, o);
}

/* GET /api/compare?i=N : la polaire N du bateau (sans la sélectionner) évaluée aux TWS de la
 * polaire courante, pour la superposer : "curves" au format de /api/polar (vides au-delà de sa
 * TWS maxi) et "grid" = sa vitesse aux cases de la polaire courante, lue sur la même courbe que
 * le tracé (0 hors de ses nœuds). */
static void serve_compare(int fd, int pi)
{
    static PolarData cp;
    static polar_curve_t cc[MAX_SPEEDS];
    if (!g_loaded || pi < 0 || pi >= g_npol || !load_polar_file(g_pol_paths[pi], &cp)) { send_err(fd, 400, "index"); return; }
    int tmax = polar_tws_max(&cp), keep[MAX_SPEEDS], nk = shown_cols(&g_polar, keep);
    for (int k = 0; k < nk; k++) {
        cc[k].n = 0;
        if (g_polar.tws_values[keep[k]] <= tmax) polar_curve(&cp, g_polar.tws_values[keep[k]], &cc[k]);
    }
    GString *o = g_string_new("{\"ok\":true,\"name\":");
    js_str(o, g_pol_names[pi]);
    g_string_append_printf(o, ",\"tws_max\":%d,", tmax);
    js_curves(o, &cp, &g_polar, tmax); g_string_append_c(o, ',');
    js_ints(o, "twa", g_polar.twa_values, g_polar.num_angles);
    g_string_append(o, ",\"grid\":[");
    for (int a = 0; a < g_polar.num_angles; a++) {
        g_string_append(o, a ? ",[" : "[");
        for (int k = 0; k < nk; k++)
            g_string_append_printf(o, "%s%.2f", k ? "," : "", cc[k].n >= 2 ? polar_curve_bsp(&cc[k], g_polar.twa_values[a]) : 0.0);
        g_string_append_c(o, ']');
    }
    g_string_append(o, "]}");
    send_gjson(fd, 200, o);
}

/* ============================ Capture live (P1) ============================ *
 * Un seul process, intégré à la boucle poll() du serveur. Réutilise le pipeline
 * d'import.c (parse_nmea_sentence, débruitage STW/SOG, lissage, grille).
 * Sources : TCP (client) et UDP (écoute) en NMEA 0183 ou N2K YDRAW, VDR qtVlm,
 * passerelle série Actisense NGX-1/NGT-1. État exposé en polling. */

static int    g_live_src = 0, g_live_fd = -1;  /* src 1=tcp 2=udp 3=vdr 4=ngx (série) */
static char   g_live_err[200] = "";       /* cause du dernier échec de démarrage / de la perte de source */
static actisense_rx_t g_act;                /* décodeur série Actisense */
/* Source TCP ou série perdue : la capture continue et la source est rouverte. */
#define LINK_RETRY_S 5                      /* entre deux essais, et durée maximale d'un essai TCP */
static bool   g_link_down = false;          /* perdue, reconnexion en cours */
static gint64 g_link_next = 0, g_link_since = 0;   /* prochain essai ou fin de l'essai en cours ; ouverte depuis (µs) */
static time_t g_act_ping = 0;               /* dernier envoi de la commande « tous les PGN » */
static int    g_live_moteur = 0;           /* moteur embrayé -> on ignore les points */
static int    g_live_engine_auto = 0;      /* moteur détecté par RPM / PGN 127488 (hors neutre) */
static char   g_live_addr[BOAT_PATH_LEN] = "";   /* dernière source ouverte (g_live_src), gardée d'un démarrage à l'autre */
static long   g_live_count = 0;          /* mesures de la polaire affichée */
static long   g_live_total = 0;          /* mesures rangées dans au moins une polaire */
static gint64 g_live_rx = 0, g_cur_at = 0;   /* derniers octets (ou ligne VDR) reçus, dernière mesure (µs, monotone) */
static double g_cur_twa = -1, g_cur_bsp = 0, g_cur_tws = 0;
#define LIVE_PTS 1000
static float  g_lpt[LIVE_PTS][2];          /* tampon circulaire (twa,bsp) pour le nuage */
static int    g_lpt_n = 0, g_lpt_head = 0;
static nmea_data_t    g_lnmea;
static sustain_t g_lsus;                    /* vitesse tenue : moyenne de la minute, un point / 10 s */
static stw_sog_filter_t g_lfilt;
static char   g_acc[4096]; static size_t g_acclen = 0;  /* accumulateur de ligne */
static sqlite3 *g_vdr = NULL;              /* source VDR (tail) */
static sqlite3_int64 g_vdr_last = 0;
static char   g_vdr_sql[160];               /* requête du tail (colonnes SOG/RPM présentes ou non) */
static double g_vdr_rpm = 0;                /* régime de la dernière ligne du VDR */
static double g_vdr_step = 0;              /* intervalle médian du VDR suivi (s), 0 = inconnu */
static char   g_live_saved[700] = "";      /* .pol écrits au dernier enregistrement */

/* Enregistrement automatique : une coupure de courant ne perd que les dernières minutes. */
#ifndef LIVE_AUTOSAVE
#define LIVE_AUTOSAVE 600                   /* s */
#endif
static bool   g_live_bakerr = false;        /* copie de la version précédente impossible (l'écriture a eu lieu) */
static gint64 g_live_next = 0;              /* prochain enregistrement automatique (horloge monotone, µs) */
static time_t g_live_saved_at = 0;          /* heure du dernier, 0 = aucun depuis Démarrer */

/* Fichier de chaque grille. La capture est écrite plusieurs fois : chaque écriture repart de la
 * polaire du DÉPART (base), sinon les cases interpolées ou encore vides de la précédente passeraient
 * pour des valeurs existantes et ne bougeraient plus. */
typedef struct {
    char path[700];                         /* "" = nom horodaté à choisir à la première écriture */
    PolarData *base;                        /* NULL = pas de polaire au départ */
    gchar *rev;                             /* dernière version connue sur le disque (polar_rev), NULL = aucune */
    long gadd;                              /* g_gadd à la dernière écriture */
    bool fresh;                             /* fichier en place pas encore copié dans versions/ */
    bool wrote;                             /* écrit depuis Démarrer */
    bool noted;                             /* capture inscrite comme dernier changement */
    int cells;                              /* cases calculées avec ses mesures, à la dernière écriture */
    char bak[400];                          /* version d'avant la capture ("" = fichier créé par elle) */
} live_file_t;
static live_file_t g_lfile[BOAT_MAX_POLARS];
/* Dernière moyenne tenue (une minute), comparée par la page à la vitesse visée : le P90 d'une polaire
 * est celui de ces moyennes, pas des vitesses instantanées. */
static double g_mean[3];
static gint64 g_mean_at;
static char g_live_op[40];                  /* capture = une seule opération pour change_note() */

/* Index de la définition de polaire (boat.cfg) correspondant à la polaire
 * sélectionnée, par nom de fichier. 0 par défaut. */
static int def_index_for_selected(void)
{
    if (g_routing && g_cur >= 0 && g_cur < g_npol)
        for (int k = 0; k < g_boat_config.n_polars; k++)
            if (strcmp(g_boat_config.polars[k].name, g_pol_names[g_cur]) == 0) return k;
    return 0;
}

/* Percentile d'agrégation de la définition k : le sien (« pct: 65 » dans boat.cfg, polaire
 * typique), sinon le réglage global de l'onglet Données. */
static int def_pct(int k)
{
    if (k >= 0 && k < g_boat_config.n_polars && g_boat_config.polars[k].pct) return g_boat_config.polars[k].pct;
    return g_polar_percentile;
}

/* Définition de polaire (boat.cfg) portant le nom de la polaire sélectionnée, -1 si aucune
 * (CM50.pol, import_….pol : polaires hors définitions). */
static int selected_def(void)
{
    if (g_cur >= 0 && g_cur < g_npol)
        for (int k = 0; k < g_boat_config.n_polars && k < BOAT_MAX_POLARS; k++)
            if (strcmp(g_boat_config.polars[k].name, g_pol_names[g_cur]) == 0) return k;
    return -1;
}

/* Percentile propre de la polaire sélectionnée (définition du même nom), 0 si aucun :
 * « Mettre à jour » ne doit pas ramener une polaire typique au P90. */
static int selected_own_pct(void)
{
    int k = selected_def();
    return k >= 0 ? g_boat_config.polars[k].pct : 0;
}

static void live_reset(void)
{
    memset(&g_lnmea, 0, sizeof g_lnmea);
    sustain_reset(&g_lsus); stw_sog_reset(&g_lfilt);
    g_lpt_n = g_lpt_head = 0; g_live_count = g_live_total = 0; g_live_engine_auto = 0; g_mean_at = 0;
    g_strlcpy(g_live_op, g_change_op, sizeof g_live_op);
    g_cur_twa = -1; g_cur_bsp = g_cur_tws = 0; g_acclen = 0;
    g_live_saved[0] = 0; g_live_saved_at = 0; g_live_bakerr = false;
    for (int k = 0; k < BOAT_MAX_POLARS; k++) g_gadd[k] = 0;
}

/* Range un point tenu (moyenne de la minute) : routage multi-polaires si actif (toutes
 * les polaires dont les critères matchent l'état courant), sinon grille unique. Le nuage
 * et le compteur reflètent la polaire AFFICHÉE (g_disp). Ignoré si moteur embrayé. */
static void live_add(double twa, double tws, double bsp, double secs, int side)
{
    if (g_live_moteur) return;
    int disp_hit = 0, hit = !g_routing;
    if (g_routing) {
        for (int k = 0; k < g_ng; k++)
            if (polar_def_matches(&g_boat_config.polars[k], g_cur_main, g_cur_head, g_cur_sea)) {
                add_data_point_w(&g_grids[k], twa, tws, bsp, secs, false, side); g_gadd[k]++; hit = 1;
                if (k == g_disp) disp_hit = 1;
            }
    } else {
        add_data_point_w(&g_grids[0], twa, tws, bsp, secs, false, side); g_gadd[0]++; disp_hit = 1;
    }
    g_live_total += hit;
    if (hit) {                                 /* points dessinés : tous ceux de la voilure en cours, quelle que soit la polaire affichée */
        g_lpt[g_lpt_head][0] = (float)twa; g_lpt[g_lpt_head][1] = (float)bsp;
        g_lpt_head = (g_lpt_head + 1) % LIVE_PTS; if (g_lpt_n < LIVE_PTS) g_lpt_n++;
    }
    if (disp_hit) g_live_count++;
}

static void live_mean(double twa, double tws, double bsp)
{
    g_mean[0] = twa; g_mean[1] = bsp; g_mean[2] = tws; g_mean_at = g_get_monotonic_time();
}

/* Une mesure brute : le point courant affiché la suit en direct ; la polaire reçoit la
 * moyenne de la minute, un point par créneau de 10 s (sustain_push, comme les imports). */
static void live_sample(double t, int side, double twa, double tws, double stw, int sustained)
{
    if (!(twa >= 0 && twa <= 180 && tws >= 0 && tws <= 70 && stw >= 0 && stw <= 50)) return;   /* = add_data_point_w */
    g_cur_twa = twa; g_cur_bsp = stw; g_cur_tws = tws; g_cur_at = g_get_monotonic_time();
    if (g_live_moteur || g_live_engine_auto) { sustain_reset(&g_lsus); return; }   /* minute moteur : ne compte pas */
    if (!sustained) { live_mean(twa, tws, stw); live_add(twa, tws, stw, g_vdr_step > 0 ? fmin(g_vdr_step, 120.0) : SUSTAIN_STEP, side); return; }  /* VDR à une ligne par minute */
    double out[3];
    if (!sustain_push(&g_lsus, t, side, twa, tws, stw, out)) return;
    live_mean(out[0], out[1], out[2]);
    live_add(out[0], out[1], out[2], SUSTAIN_STEP, g_lsus.side);
}

/* Un point TWA+TWS+STW complet dans g_lnmea : même pipeline que process_nmea_file (lissé). */
static void live_point(void)
{
    g_live_engine_auto = nmea_engine_running(&g_lnmea);
    if (nmea_sog_fresh(&g_lnmea) && !stw_sog_accept(&g_lfilt, g_lnmea.bsp, g_lnmea.sog)) return;
    live_sample(g_get_monotonic_time() / 1e6, g_lnmea.side, g_lnmea.twa, tws_to_ref(g_lnmea.tws), g_lnmea.bsp, 1);
}

static void live_feed_sentence(const char *line)
{
    if (parse_nav_line(line, &g_lnmea)) live_point();   /* NMEA 0183 ou N2K YDRAW */
}

/* Commande « tous les PGN » à la passerelle. */
static void live_serial_hello(void)
{
    uint8_t st[32]; size_t n = actisense_startup_frame(st, sizeof st);
    serial_write(st, n); g_act_ping = time(NULL);
}

static bool live_serial_open(const char *addr, char *err, size_t errsz)
{
    if (!serial_open(addr, err, errsz)) return false;
    actisense_rx_reset(&g_act);
    live_serial_hello();
    g_link_since = g_get_monotonic_time();
    return true;
}

/* Passerelle Actisense : relève le port série, décode, et renvoie toutes les 20 s
 * la commande « tous les PGN » (comme canboat/actisense-serial). Port perdu (adaptateur
 * débranché) : rouvert dès qu'il réapparaît sous le même nom. */
static void live_serial_tick(void)
{
    if (g_link_down) {
        gint64 now = g_get_monotonic_time();
        char err[200];                              /* port encore absent : cas normal, rien à dire */
        if (now < g_link_next) return;
        g_link_next = now + LINK_RETRY_S * G_USEC_PER_SEC;
        if (!live_serial_open(g_live_addr, err, sizeof err)) return;
        g_link_down = false;
    }
    uint8_t b[4096];
    long got;
    while ((got = serial_read(b, sizeof b)) > 0) {
        g_live_rx = g_get_monotonic_time();
        for (long i = 0; i < got; i++) {
            int pgn, len; const uint8_t *data;
            if (actisense_rx_byte(&g_act, b[i], &pgn, &data, &len) && n2k_apply_frame(pgn, data, len, &g_lnmea))
                live_point();
        }
    }
    if (got < 0) {
        live_link_lost();
        return;
    }
    if (time(NULL) - g_act_ping >= 20) live_serial_hello();
}

/* Tick VDR : ingère les lignes ajoutées depuis le dernier TIME vu. Mêmes filtres que l'import
 * (process_vdr_file) : donnée absente, bateau arrêté ou vent nul, moteur qui tourne (RPM > 0). */
static void live_vdr_tick(void)
{
    if (!g_vdr) return;
    if (g_vdr_step <= 0) g_vdr_step = vdr_median_step(g_vdr);    /* VDR vide au démarrage : réessayer */
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(g_vdr, g_vdr_sql, -1, &st, NULL) != SQLITE_OK) return;
    sqlite3_bind_int64(st, 1, g_vdr_last);
    while (sqlite3_step(st) == SQLITE_ROW) {
        g_vdr_last = sqlite3_column_int64(st, 0);
        g_live_rx = g_get_monotonic_time();
        double twa = sqlite3_column_double(st, 1), tws = sqlite3_column_double(st, 2),
               stw = sqlite3_column_double(st, 3), sog = sqlite3_column_double(st, 4);
        g_vdr_rpm = sqlite3_column_double(st, 5);
        g_live_engine_auto = g_vdr_rpm > 0;
        if (g_live_engine_auto) { sustain_reset(&g_lsus); continue; }                 /* minute moteur */
        if (twa <= VDR_MISSING || tws <= VDR_MISSING || stw <= VDR_MISSING) continue;  /* donnée absente */
        if (tws < 0.1 || stw < 0.1) continue;                      /* au mouillage, capteur muet */
        tws = tws_to_ref(tws);                                     /* tête de mât -> 10 m */
        int side = twa_side(twa > 180 ? twa - 360 : twa);
        twa = (twa > 180 && twa <= 360) ? 360 - twa : fabs(twa);    /* TWA signée : bâbord négatif */
        if (sog > 0 && !stw_sog_accept(&g_lfilt, stw, sog)) continue;
        live_sample((double)g_vdr_last, side, twa, tws, stw, g_vdr_step <= 0 || g_vdr_step <= SUSTAIN_GAP);
    }
    sqlite3_finalize(st);
}

/* Ouvre le VDR et se positionne après la dernière ligne (live). Lecture-écriture sans création,
 * comme l'import : rien n'y est écrit, mais une connexion en lecture seule à une base en mode WAL
 * (qtVlm) laisserait <base>-shm et <base>-wal derrière elle. */
static int live_vdr_open(const char *path)
{
    if (sqlite3_open_v2(path, &g_vdr, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
        if (g_vdr) { sqlite3_close(g_vdr); g_vdr = NULL; }
        return -1;
    }
    snprintf(g_vdr_sql, sizeof g_vdr_sql, "SELECT TIME,TWA,TWS,STW,%s,%s FROM VDR WHERE TIME>? ORDER BY TIME",
             vdr_has_column(g_vdr, "SOG") ? "SOG" : "NULL", vdr_has_column(g_vdr, "RPM") ? "RPM" : "NULL");
    g_vdr_rpm = 0;
    g_vdr_step = vdr_median_step(g_vdr);
    g_vdr_last = 0;
    sqlite3_stmt *st;
    if (sqlite3_prepare_v2(g_vdr, "SELECT MAX(TIME) FROM VDR", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW) g_vdr_last = sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    return 0;
}

/* Découpe un flux (TCP) ou datagramme (UDP) en lignes via l'accumulateur. */
static void live_feed(const char *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char c = buf[i];
        if (c == '\n' || c == '\r') {
            if (g_acclen) { g_acc[g_acclen] = 0; live_feed_sentence(g_acc); g_acclen = 0; }
        } else if (g_acclen < sizeof g_acc - 1) g_acc[g_acclen++] = c;
    }
}

static void sock_nonblock(int fd, bool on)
{
#ifdef _WIN32
    u_long nb = on; ioctlsocket(fd, FIONBIO, &nb);
#else
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, on ? fl | O_NONBLOCK : fl & ~O_NONBLOCK);
#endif
}

/* Source TCP. L'adresse est résolue une fois, à Démarrer : une résolution de nom peut bloquer, donc
 * jamais pendant les reconnexions, qui se font sans attendre (boucle unique : page et capture gèleraient). */
#define TCP_CONNECT_MS 3000                  /* premier essai, attendu : son échec est affiché tout de suite */
#define TCP_SILENT_S   30                    /* passerelle coupée net : la connexion reste ouverte mais morte */
static struct sockaddr_in g_tcp_peer;
static int    g_tcp_fd = -1;                 /* connexion en cours d'établissement */

/* connect() sans attendre : socket, ou -1. *done : déjà connectée. */
static int tcp_connect_begin(bool *done)
{
    int fd = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sock_nonblock(fd, true);
    *done = connect(fd, (struct sockaddr *)&g_tcp_peer, sizeof g_tcp_peer) == 0;
#ifdef _WIN32
    bool wait = WSAGetLastError() == WSAEWOULDBLOCK;
#else
    bool wait = errno == EINPROGRESS;
#endif
    if (!*done && !wait) { sock_close(fd); return -1; }
    return fd;
}

/* 1 connectée, 0 pas encore, -1 échec ; attend au plus ms. */
static int tcp_connect_poll(int fd, int ms)
{
    struct pollfd p = { .fd = fd, .events = POLLOUT };
    int err = 0; socklen_t el = sizeof err;
    int r = poll(&p, 1, ms);
    if (r <= 0) return r;
    return getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&err, &el) != 0 || err ? -1 : 1;
}

static int open_tcp(const char *addr)
{
    char host[128] = "127.0.0.1", port[16] = "10110";
    const char *c = strrchr(addr, ':');
    if (c) { size_t hl = (size_t)(c - addr); if (hl && hl < sizeof host) { memcpy(host, addr, hl); host[hl] = 0; } snprintf(port, sizeof port, "%s", c + 1); }
    else snprintf(port, sizeof port, "%s", addr);
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) return -1;
    memcpy(&g_tcp_peer, res->ai_addr, sizeof g_tcp_peer);
    freeaddrinfo(res);
    bool done;
    int fd = tcp_connect_begin(&done);
    if (fd >= 0 && !done && tcp_connect_poll(fd, TCP_CONNECT_MS) != 1) { sock_close(fd); fd = -1; }
    if (fd >= 0) { sock_nonblock(fd, false); g_link_since = g_get_monotonic_time(); }
    return fd;
}

static int open_udp(const char *addr)
{
    const char *c = strrchr(addr, ':');
    int port = atoi(c ? c + 1 : addr);
    if (port < 1 || port > 65535) return -1;
    int fd = (int)socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one);
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET; a.sin_addr.s_addr = INADDR_ANY; a.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0) { sock_close(fd); return -1; }
    return fd;
}

static void live_stop(void)
{
    if (g_live_fd >= 0) sock_close(g_live_fd);
    g_live_fd = -1;
    if (g_tcp_fd >= 0) sock_close(g_tcp_fd);
    g_tcp_fd = -1; g_link_down = false;
    if (g_vdr) { sqlite3_close(g_vdr); g_vdr = NULL; }
    serial_close();
    g_live_on = 0;
}

static void live_file_clear(live_file_t *lf)
{
    g_free(lf->base); g_free(lf->rev);
    memset(lf, 0, sizeof *lf);
}

/* Le .pol du disque, s'il n'est plus la version connue (démarrage, tableau enregistré, import ou
 * édition à la main pendant la capture), devient la base et remplace les valeurs reprises dans la
 * grille ; les mesures restent. */
static void live_rebase(int k)
{
    static PolarData now;
    live_file_t *lf = &g_lfile[k];
    if (!lf->path[0] || !load_polar_file(lf->path, &now) || now.num_angles < 1) return;
    gchar *rev = polar_rev(&now);
    if (lf->rev && strcmp(lf->rev, rev) == 0) { g_free(rev); return; }
    g_free(lf->rev); lf->rev = rev; lf->fresh = true;
    if (!lf->base) lf->base = g_new(PolarData, 1);
    *lf->base = now;
    drop_seed_points(&g_grids[k]);
    load_existing_polar_for_update(lf->path, &g_grids[k]);
}

/* Grille k vide, ou ensemencée du .pol de sa définition si le bateau en a (base + live). */
static void live_seed(int k, const PolarDef *pd)
{
    init_polar_grid(&g_grids[k]);
    g_gadd[k] = 0;
    live_file_clear(&g_lfile[k]);
    if (!pd) return;
    snprintf(g_lfile[k].path, sizeof g_lfile[k].path, "%s/%s.pol", g_boat_dir, pd->name);
    live_rebase(k);
}

static void live_start(int src, const char *addr)
{
    if (g_live_on || g_live_unsaved) {   /* déjà en cours (autre appareil), ou jamais écrite : rien n'est perdu */
        live_save(false);
        if (g_live_unsaved) return;      /* message dans g_live_err ; repartir effacerait les mesures */
    }
    live_stop(); live_reset();
    /* (Re)configuration des grilles : une par polaire si le bateau en définit (routage), sinon une
     * grille unique repartant de zéro. */
    for (int k = 0; k < g_ng; k++) free_polar_grid(&g_grids[k]);
    g_routing = (g_boat_config.n_polars > 0 && g_boat_dir[0]);
    g_ng = g_routing ? g_boat_config.n_polars : 1;
    for (int k = 0; k < g_ng; k++) live_seed(k, g_routing ? &g_boat_config.polars[k] : NULL);
    g_disp = def_index_for_selected();

    int ok;
    g_live_err[0] = 0;
    if (src == 3) {
        ok = (live_vdr_open(addr) == 0);
        if (!ok) snprintf(g_live_err, sizeof g_live_err, "VDR illisible : %s", addr);
    } else if (src == 4) {
        ok = live_serial_open(addr, g_live_err, sizeof g_live_err);
    } else {
        int fd = (src == 1) ? open_tcp(addr) : open_udp(addr);
        if (fd >= 0) g_live_fd = fd;
        ok = (fd >= 0);
        if (!ok) snprintf(g_live_err, sizeof g_live_err, "%s : %s", src == 1 ? "connexion TCP impossible" : "écoute UDP impossible", addr);
    }
    g_live_next = g_get_monotonic_time() + LIVE_AUTOSAVE * G_USEC_PER_SEC;
    g_live_rx = g_get_monotonic_time();
    if (!ok) return;
    bool other = src != g_live_src || strcmp(addr, g_live_addr) != 0;
    g_live_on = 1; g_live_src = src; g_strlcpy(g_live_addr, addr, sizeof g_live_addr);
    if (other) data_settings_save();
}

/* Chemin d'une nouvelle polaire horodatée <prefix>_AAAAMMJJ_HHMMSS.pol : dossier du bateau, sinon
 * celui de la polaire courante. */
static void new_polar_path(const char *prefix, char *out, size_t cap)
{
    char dir[512], ts[32];
    polars_dir(dir, sizeof dir);
    struct tm tmv; local_tm(time(NULL), &tmv);
    strftime(ts, sizeof ts, "%Y%m%d_%H%M%S", &tmv);
    snprintf(out, cap, "%s/%s_%s.pol", dir, prefix, ts);
}

/* Agrège la grille k (base ensemencée + live) dans son .pol, si elle a reçu des points (only_new :
 * depuis la dernière écriture) ; noms écrits et échecs ajoutés à saved / failed. */
static void live_save_grid(int k, bool only_new, GString *saved, GString *failed)
{
    static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
    static PolarData lp;
    live_file_t *lf = &g_lfile[k];
    if (g_gadd[k] <= 0 || (only_new && g_gadd[k] == lf->gadd)) return;
    if (!lf->path[0]) new_polar_path("live", lf->path, sizeof lf->path);
    live_rebase(k);
    compute_polar_pct(&g_grids[k], res, g_routing ? def_pct(k) : g_polar_percentile);
    polar_build_stats_t st;
    build_output_polar(&lp, &g_grids[k], res, lf->base, &st);
    if (lf->fresh) {                            /* une copie par capture, pas une par enregistrement automatique */
        char id[sizeof lf->bak];
        if (!polar_backup(lf->path, "live", id, sizeof id)) g_live_bakerr = true;   /* les mesures passent avant */
        else if (!lf->wrote && !lf->bak[0]) g_strlcpy(lf->bak, id, sizeof lf->bak);
    }
    bool ok = save_polar_file(lf->path, &lp);
    if (ok) {
        lf->cells = st.measured;
        if (!lf->noted && (lf->cells > 0 || !lf->bak[0])) { change_note(lf->path, "live", lf->bak, g_live_op); lf->noted = true; }   /* sans case calculée, rien n'a changé */
        lf->fresh = false; lf->wrote = true;
        lf->gadd = g_gadd[k];
        if (load_polar_file(lf->path, &lp)) { g_free(lf->rev); lf->rev = polar_rev(&lp); }
    }
    GString *to = ok ? saved : failed;
    const char *sl = last_sep(lf->path);
    g_string_append_printf(to, "%s%s", to->len ? ", " : "", g_routing && sl ? sl + 1 : lf->path);
}

static void live_save_done(GString *saved, GString *failed)
{
    copy_utf8(g_live_saved, sizeof g_live_saved, saved->str);
    if (failed->len) {
        char m[sizeof g_live_err + 64]; snprintf(m, sizeof m, "écriture impossible, capture gardée : %.130s", failed->str);
        copy_utf8(g_live_err, sizeof g_live_err, m);
    }
    g_string_free(saved, TRUE); g_string_free(failed, TRUE);
}

/* Enregistre la capture : <nom>.pol de chaque définition alimentée, ou un .pol horodaté dans le
 * dossier du bateau (sinon celui de la polaire courante) s'il n'y a pas de définition. */
static void live_save(bool only_new)
{
    GString *saved = g_string_new(NULL), *failed = g_string_new(NULL);
    for (int k = 0; k < g_ng; k++) live_save_grid(k, only_new, saved, failed);
    g_live_unsaved = failed->len > 0;
    live_save_done(saved, failed);
}

/* Toutes les LIVE_AUTOSAVE secondes de capture, s'il y a de nouveaux points. */
static void live_autosave(void)
{
    gint64 now = g_get_monotonic_time();
    if (now < g_live_next) return;
    g_live_next = now + LIVE_AUTOSAVE * G_USEC_PER_SEC;
    bool any = false;
    for (int k = 0; k < g_ng; k++) if (g_gadd[k] > g_lfile[k].gadd) any = true;
    if (!any) return;
    g_live_err[0] = '\0';
    live_save(true);
    rescan_boat();                              /* un nouveau .pol a pu être créé */
    if (!g_live_err[0]) g_live_saved_at = time(NULL);
}

/* Changement de bateau : la capture en cours est enregistrée dans le bateau quitté (ses grilles
 * finiraient sinon dans les .pol du même nom du nouveau), puis tout l'état live est oublié. */
static void live_leave_boat(const char *newdir)
{
    if (g_live_on || g_live_unsaved) { g_live_err[0] = '\0'; live_save(false); live_stop(); }
    if (strcmp(newdir, g_boat_dir) == 0) return;
    if (g_live_unsaved) {                        /* abandonnée ici : ne pas laisser « capture gardée » */
        char w[sizeof g_live_err + 64];
        const char *names = strstr(g_live_err, " : ");
        snprintf(w, sizeof w, "écriture impossible, mesures du bateau quitté perdues%s", names ? names : "");
        copy_utf8(g_live_err, sizeof g_live_err, w);
    }
    for (int k = 0; k < g_ng; k++) free_polar_grid(&g_grids[k]);
    g_ng = 1; g_routing = g_disp = 0; g_live_unsaved = false;
    live_seed(0, NULL);
    g_lpt_n = g_lpt_head = 0; g_live_count = g_live_total = 0; g_cur_twa = -1;
    g_cur_main[0] = g_cur_head[0] = g_cur_sea[0] = '\0';
}

/* Avant une nouvelle configuration : les polaires retirées ou renommées sont enregistrées sous leur
 * ancien nom. false si l'une ne peut pas l'être : la configuration est refusée, les mesures restent. */
static bool live_save_removed(const BoatConfig *nc)
{
    if (!(g_live_on || g_live_unsaved) || !g_routing) return true;
    GString *saved = g_string_new(NULL), *failed = g_string_new(NULL);
    for (int k = 0; k < g_ng; k++) {
        bool kept = false;
        for (int j = 0; j < nc->n_polars; j++)
            if (strcmp(nc->polars[j].name, g_boat_config.polars[k].name) == 0) kept = true;
        if (!kept) live_save_grid(k, false, saved, failed);
    }
    bool ok = failed->len == 0;
    if (!ok) g_live_unsaved = true;
    live_save_done(saved, failed);
    return ok;
}

/* Nouvelle configuration pendant la capture : chaque grille suit sa polaire PAR SON NOM (rangées par
 * indice, elles seraient écrites dans une autre après un ajout ou un retrait). Polaire retirée ou
 * renommée : déjà enregistrée par live_save_removed(). Nouvelle : repart de son .pol. */
static void live_config_change(const BoatConfig *nc)
{
    if (!(g_live_on || g_live_unsaved) || !g_routing) return;
    int nold = g_ng;
    int from[BOAT_MAX_POLARS];                   /* définition nouvelle -> ancienne, -1 */
    bool used[BOAT_MAX_POLARS] = { false };
    for (int j = 0; j < nc->n_polars; j++) {
        from[j] = -1;
        for (int k = 0; k < nold; k++)
            if (strcmp(nc->polars[j].name, g_boat_config.polars[k].name) == 0) { from[j] = k; used[k] = true; }
    }
    for (int k = 0; k < nold; k++) if (!used[k]) { free_polar_grid(&g_grids[k]); live_file_clear(&g_lfile[k]); }
    polar_grid_t *old = g_new(polar_grid_t, nold);
    long gadd[BOAT_MAX_POLARS];
    live_file_t lfile[BOAT_MAX_POLARS];
    memcpy(old, g_grids, (size_t)nold * sizeof *old);
    memcpy(gadd, g_gadd, sizeof gadd);
    memcpy(lfile, g_lfile, sizeof lfile);
    memset(g_lfile, 0, sizeof g_lfile);          /* bases et versions : passées à lfile */
    for (int j = 0; j < nc->n_polars; j++) {
        if (from[j] < 0) { live_seed(j, &nc->polars[j]); continue; }
        g_grids[j] = old[from[j]]; g_gadd[j] = gadd[from[j]]; g_lfile[j] = lfile[from[j]];
    }
    g_free(old);
    g_ng = nc->n_polars;
    if (g_ng == 0) { g_ng = 1; g_routing = 0; live_seed(0, NULL); }
}

/* Connexion TCP fermée ou morte (passerelle redémarrée, Wi-Fi coupé), adaptateur série débranché : la
 * capture continue, ce qui est nouveau est enregistré tout de suite, et live_tcp_tick() ou
 * live_serial_tick() rouvre la source. Le port série est fermé aussitôt, sinon Linux donnerait un autre
 * nom (ttyUSB1) à l'adaptateur rebranché. L'assemblage des trames et la
 * minute en cours repartent de zéro : pas de point à cheval sur la coupure. */
static void live_link_lost(void)
{
    if (g_live_fd >= 0) sock_close(g_live_fd);
    g_live_fd = -1; g_link_down = true;
    serial_close();
    g_live_next = g_get_monotonic_time();
    g_link_next = g_link_since + LINK_RETRY_S * G_USEC_PER_SEC;    /* tout de suite, sauf passerelle qui accepte puis referme */
    memset(&g_lnmea, 0, sizeof g_lnmea); g_live_engine_auto = 0; g_acclen = 0;
    sustain_reset(&g_lsus); stw_sog_reset(&g_lfilt);
    live_autosave();
}

/* Un pas de la reconnexion, sans jamais attendre (appelé à chaque tour de boucle). */
static void live_tcp_tick(void)
{
    gint64 now = g_get_monotonic_time();
    if (g_live_fd >= 0) {
        if (now - MAX(g_live_rx, g_link_since) > TCP_SILENT_S * G_USEC_PER_SEC) live_link_lost();
        return;
    }
    bool done = false;
    if (g_tcp_fd < 0) {
        if (now < g_link_next) return;
        g_link_next = now + LINK_RETRY_S * G_USEC_PER_SEC;
        g_tcp_fd = tcp_connect_begin(&done);
        if (g_tcp_fd < 0) return;
    }
    int r = done ? 1 : tcp_connect_poll(g_tcp_fd, 0);
    if (r == 0 && now < g_link_next) return;
    if (r == 1) { g_live_fd = g_tcp_fd; sock_nonblock(g_live_fd, false); g_link_since = now; g_link_down = false; }
    else sock_close(g_tcp_fd);
    g_tcp_fd = -1;
}

/* Silence (s) au-delà duquel la source est signalée muette : une passerelle éteinte ou un Wi-Fi coupé
 * ne ferme pas toujours la connexion, la page montrait alors une capture en bonne santé. */
static double live_quiet_limit(void)
{
    return g_live_src == 3 ? fmax(30.0, 3 * g_vdr_step) : 10.0;      /* VDR : une ligne par intervalle */
}

/* GET /api/live : état + nuage de points + point courant (polling). */
static void serve_live(int fd)
{
    GString *o = g_string_new(NULL);
    g_string_append_printf(o, "{\"on\":%s,\"src\":%d,\"count\":%ld,\"total\":%ld,\"err\":", g_live_on ? "true" : "false", g_live_src, g_live_count, g_live_total);
    js_str(o, g_live_err);
    if (g_link_down) g_string_append_printf(o, ",\"down\":%.0f", (g_get_monotonic_time() - g_live_rx) / 1e6);
    g_string_append(o, ",\"addr\":"); js_str(o, g_live_addr);
    g_string_append(o, ",\"main\":"); js_str(o, g_cur_main);
    g_string_append(o, ",\"head\":"); js_str(o, g_cur_head);
    g_string_append(o, ",\"sea\":"); js_str(o, g_cur_sea);
    double quiet = (g_get_monotonic_time() - g_live_rx) / 1e6, lim = live_quiet_limit();
    g_string_append_printf(o, ",\"silent\":%.0f", g_live_on && quiet > lim ? quiet : 0.0);
    /* Routage : l'état courant (GV/voile/mer) alimente-t-il la polaire affichée, et sinon combien
     * d'autres ? Sans cela, « 0 pts » reste inexpliqué. */
    int nmatch = 0, dmatch = 0;
    for (int k = 0; g_routing && k < g_ng; k++)
        if (polar_def_matches(&g_boat_config.polars[k], g_cur_main, g_cur_head, g_cur_sea)) {
            nmatch++;
            if (k == g_disp) dmatch = 1;
        }
    g_string_append_printf(o, ",\"routing\":%s,\"ndef\":%d,\"nmatch\":%d,\"dmatch\":%s,",
                           g_routing ? "true" : "false", g_routing ? g_ng : 0, nmatch, dmatch ? "true" : "false");
    side_report_t sr;
    side_compare(&g_grids[g_disp], &sr);
    js_sides(o, &sr);

    /* VDR qtVlm proposé par défaut, seulement s'il existe : ~/.qtVlm/vdrs/vdr.db (Linux), ou le
     * dossier vdrs de l'installation qtVlm sous Windows (%ProgramFiles%\\qtVlm\\vdrs). */
    char *vd = g_build_filename(g_get_home_dir(), ".qtVlm", "vdrs", "vdr.db", NULL);
#ifdef _WIN32
    if (!g_file_test(vd, G_FILE_TEST_IS_REGULAR)) {
        const char *pf = g_getenv("ProgramFiles");
        g_free(vd);
        vd = g_build_filename(pf && pf[0] ? pf : "C:\\Program Files", "qtVlm", "vdrs", "vdr.db", NULL);
    }
#endif
    g_string_append(o, ",\"vdr_default\":");
    js_str(o, g_file_test(vd, G_FILE_TEST_IS_REGULAR) ? vd : "");
    g_free(vd);

    bool cur_ok = !g_live_on || (g_get_monotonic_time() - g_cur_at) / 1e6 <= lim;   /* point rouge : mesure récente seulement */
    if (g_cur_twa >= 0 && g_cur_bsp > 0 && cur_ok) g_string_append_printf(o, ",\"cur\":[%.1f,%.2f,%.1f]", g_cur_twa, g_cur_bsp, g_cur_tws);
    else g_string_append(o, ",\"cur\":null");
    if (g_live_on && g_mean_at && !g_live_moteur && !g_live_engine_auto && cur_ok
        && (g_get_monotonic_time() - g_mean_at) / 1e6 <= fmax(1.5 * SUSTAIN_STEP, g_live_src == 3 ? 1.5 * g_vdr_step : 0))
        g_string_append_printf(o, ",\"mean\":[%.1f,%.2f,%.1f]", g_mean[0], g_mean[1], g_mean[2]);
    if (tws_to_ref(1.0) != 1.0) g_string_append_printf(o, ",\"wf\":%.4f", tws_to_ref(1.0));   /* vent à 10 m / vent mesuré */
    g_string_append(o, ",\"pts\":[");
    int start = (g_lpt_head - g_lpt_n + LIVE_PTS) % LIVE_PTS;
    for (int k = 0; k < g_lpt_n; k++) {
        const float *q = g_lpt[(start + k) % LIVE_PTS];
        g_string_append_printf(o, "%s[%.1f,%.2f]", k ? "," : "", q[0], q[1]);
    }
    g_string_append_printf(o, "],\"moteur\":%s,\"saved\":", g_live_moteur ? "true" : "false");
    js_str(o, g_live_saved);
    g_string_append_printf(o, ",\"saved_at\":%lld,\"bakerr\":%s,\"undo\":[", (long long)g_live_saved_at, g_live_bakerr ? "true" : "false");
    for (int k = 0, n = 0; k < g_ng; k++) {             /* polaires écrites par la capture, et leur version d'avant */
        if (!g_lfile[k].wrote) continue;
        char nm[128]; base_no_ext(g_lfile[k].path, nm, sizeof nm);
        g_string_append(o, n++ ? ",{\"name\":" : "{\"name\":"); js_str(o, nm);
        g_string_append(o, ",\"bak\":"); js_str(o, g_lfile[k].bak);
        g_string_append_printf(o, ",\"cells\":%d}", g_lfile[k].cells);
    }
    g_string_append(o, "],\"serial_default\":"); js_str(o, SERIAL_DEFAULT);
    g_string_append_printf(o, ",\"engine\":{\"auto\":%s,\"rpm\":%.0f},", g_live_engine_auto ? "true" : "false",
                           g_live_src == 3 ? g_vdr_rpm : nmea_engine_rpm(&g_lnmea));

    /* Polaire vivante : grille agrégée (percentile de la polaire affichée) → courbes en cours. */
    static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
    static PolarData lp;
    compute_polar_pct(&g_grids[g_disp], res, g_routing ? def_pct(g_disp) : g_polar_percentile);
    load_polar_from_grid(&lp, &g_grids[g_disp], res);
    js_curves(o, &lp, &lp, INT_MAX);
    g_string_append_c(o, '}');
    send_gjson(fd, 200, o);
}

/* Texte .pol reçu -> pd (lecture tolérante de load_polar_file, par un .tmp à côté de path). NULL si tout
 * va bien, sinon "write" ou "polar" (dégénérée : il faut au moins une TWA et deux colonnes TWS dont la
 * sentinelle 0). */
static const char *polar_from_text(const char *path, const char *body, PolarData *pd)
{
    gchar *tmp = g_strconcat(path, ".tmp", NULL);
    const char *err = g_file_set_contents(tmp, body, -1, NULL) ? NULL : "write";
    if (!err && !(load_polar_file(tmp, pd) && pd->num_angles >= 1 && pd->num_speeds >= 2)) err = "polar";
    g_unlink(tmp);
    g_free(tmp);
    return err;
}

/* ?name= d'une polaire à créer. NULL si le nom est libre, sinon "name" (inutilisable comme nom de fichier)
 * ou "exists" (casse ignorée, comme sous Windows ; un .pol vide n'est pas une polaire : il est remplaçable). */
static const char *polar_new_name(const char *path, char *name, size_t cap)
{
    if (!query_str(path, "name", name, cap)) return "name";
    g_strstrip(name);
    if (!polar_name_ok(name)) return "name";
    rescan_boat();
    for (int k = 0; k < g_npol; k++) {
        GStatBuf st;
        if (g_ascii_strcasecmp(g_pol_names[k], name) == 0 && !(g_stat(g_pol_paths[k], &st) == 0 && st.st_size == 0)) return "exists";
    }
    return NULL;
}

/* POST /api/save[?name=X&rev=R] : corps = texte .pol (édité côté navigateur). Écrit dans un .tmp,
 * relu (lecture tolérante de load_polar_file), puis réécrit au format normal à la place de la
 * polaire. name = polaire que la page affiche (un autre appareil a pu en choisir une autre depuis),
 * rev = version qu'elle a lue : 409 "changed" si le fichier n'est plus celui-là. Sans eux (scripts) :
 * polaire courante, sans contrôle. */
static void serve_save(int fd, const char *path, const char *body)
{
    static PolarData test;
    char name[128], rev[64], bak[400];
    int i = g_cur;
    if (query_str(path, "name", name, sizeof name)) {
        i = polar_index(name);
        if (i < 0) { send_err(fd, 409, "changed"); return; }
    }
    if (i < 0 || i >= g_npol) { send_err(fd, 400, "nopolar"); return; }
    if (query_str(path, "rev", rev, sizeof rev)) {
        gchar *now = load_polar_file(g_pol_paths[i], &test) ? polar_rev(&test) : NULL;
        bool same = now && strcmp(now, rev) == 0;
        g_free(now);
        if (!same) { send_err(fd, 409, "changed"); return; }
    }
    const char *err = polar_from_text(g_pol_paths[i], body, &test);
    if (err) { send_err(fd, strcmp(err, "polar") == 0 ? 400 : 500, err); return; }
    if (!polar_backup(g_pol_paths[i], "save", bak, sizeof bak)) { send_err(fd, 500, "backup"); return; }
    if (!save_polar_file(g_pol_paths[i], &test)) { send_err(fd, 500, "write"); return; }
    change_note(g_pol_paths[i], "save", bak, g_change_op);
    g_cur = i; g_disp = def_index_for_selected();
    load_current();
    send_ok_bak(fd, bak);
}

/* POST /api/addpolar?name=X : corps = texte d'un .pol existant (constructeur, VPP, autre logiciel), ajouté
 * au bateau sous ce nom. 409 "exists" si une polaire le porte déjà. */
static void serve_addpolar(int fd, const char *path, const char *body)
{
    static PolarData test;
    char name[128], dir[512];
    if (!g_boat_dir[0]) { send_err(fd, 400, "noboat"); return; }
    const char *err = polar_new_name(path, name, sizeof name);
    if (err) { send_err(fd, strcmp(err, "exists") == 0 ? 409 : 400, err); return; }
    polars_dir(dir, sizeof dir);
    gchar *fn = g_strconcat(name, ".pol", NULL), *dst = g_build_filename(dir, fn, NULL);
    err = polar_from_text(dst, body, &test);
    if (!err) {
        double mx = 0;                           /* un fichier texte quelconque donne une grille sans vitesse */
        for (int a = 0; a < test.num_angles; a++)
            for (int k = 0; k < test.num_speeds; k++) mx = fmax(mx, test.polar_data[a][k]);
        if (mx <= 0) err = "polar";
    }
    if (!err && !save_polar_file(dst, &test)) err = "write";
    g_free(fn); g_free(dst);
    if (err) { send_err(fd, strcmp(err, "polar") == 0 ? 400 : 500, err); return; }
    rescan_boat();
    int i = polar_index(name);
    if (i >= 0) g_cur = i;
    load_current(); g_disp = def_index_for_selected();
    send_ok(fd);
}

/* Fichiers envoyés par le navigateur (POST /api/upload?name=…, corps brut = le fichier) : le poste
 * client peut être distant, la fenêtre de sélection est la sienne. Chaque fichier est écrit au fil
 * de l'eau (jamais entier en mémoire) dans un dossier temporaire privé (0700, créé au premier
 * envoi), puis désigné dans /api/import par une ligne « upload:<id> » ; l'import le supprime. Les
 * envois jamais importés (onglet fermé, envoi interrompu) sont effacés au bout d'une heure. */
#define UPLOAD_MAX_FILES 256
#define UPLOAD_MAX_BYTES (1024LL * 1024 * 1024)   /* 1 Gio par fichier */
#define UPLOAD_TTL       3600
typedef struct { int id; time_t t; char path[BOAT_PATH_LEN]; char name[256]; } upload_t;
static upload_t g_up[UPLOAD_MAX_FILES];
static int g_up_seq = 1;
static char *g_up_dir;

static void upload_drop(upload_t *u)
{
    if (!u->id) return;
    static const char *const sfx[] = { "", "-wal", "-shm", "-journal" };   /* SQLite ouvert en écriture */
    for (size_t i = 0; i < G_N_ELEMENTS(sfx); i++) {
        char f[BOAT_PATH_LEN + 16]; snprintf(f, sizeof f, "%s%s", u->path, sfx[i]); g_unlink(f);
    }
    memset(u, 0, sizeof *u);
}

static upload_t *upload_find(int id)
{
    for (int i = 0; id > 0 && i < UPLOAD_MAX_FILES; i++) if (g_up[i].id == id) return &g_up[i];
    return NULL;
}

/* Arrêt : envois non importés et dossier temporaire effacés. */
static void uploads_cleanup(void)
{
    for (int i = 0; i < UPLOAD_MAX_FILES; i++) upload_drop(&g_up[i]);
    if (g_up_dir) { g_rmdir(g_up_dir); g_free(g_up_dir); g_up_dir = NULL; }
}
/* Demande d'arrêt : la boucle principale enregistre la capture et nettoie avant de sortir. */
static volatile sig_atomic_t g_quit;
#ifdef _WIN32
static BOOL WINAPI on_ctrl(DWORD type)                      /* Ctrl-C, fenêtre fermée, session quittée */
{
    g_quit = 1;
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) Sleep(4000);   /* au retour, Windows tue le processus */
    return TRUE;
}
#else
static void on_quit(int sig) { (void)sig; g_quit = 1; }
#endif

/* Appelé avant la lecture du corps : `pre` = début du corps déjà reçu avec les en-têtes. */
static void serve_upload(int fd, const char *path, const char *hdrs, const char *pre, size_t npre)
{
    const char *cl = strcasestr(hdrs, "\r\nContent-Length:");
    long long want = cl ? strtoll(cl + 17, NULL, 10) : -1;
    if (want < 0) { send_err(fd, 411, "length"); return; }
    if (want > UPLOAD_MAX_BYTES) { send_err(fd, 413, "size"); return; }

    time_t now = time(NULL);
    upload_t *u = NULL;
    for (int i = 0; i < UPLOAD_MAX_FILES; i++) {
        if (g_up[i].id && now - g_up[i].t > UPLOAD_TTL) upload_drop(&g_up[i]);
        if (!g_up[i].id && !u) u = &g_up[i];
    }
    if (!u) { send_err(fd, 503, "full"); return; }
    if (!g_up_dir) g_up_dir = g_dir_make_tmp("polar_doctor_XXXXXX", NULL);
    if (!g_up_dir) { send_err(fd, 500, "tmp"); return; }

    char name[256];
    query_str(path, "name", name, sizeof name);
    const char *b = last_sep(name);
    if (b) memmove(name, b + 1, strlen(b + 1) + 1);            /* nom affiché seulement */
    size_t ln = strlen(name);
    int vdr = ln > 3 && g_ascii_strcasecmp(name + ln - 3, ".db") == 0;   /* process_file choisit VDR / texte par l'extension */
    int id = g_up_seq++;
    char fp[BOAT_PATH_LEN];
    snprintf(fp, sizeof fp, "%s%c%d%s", g_up_dir, G_DIR_SEPARATOR, id, vdr ? ".db" : ".txt");

    if (strcasestr(hdrs, "\r\nExpect: 100-continue")) { static const char c100[] = "HTTP/1.1 100 Continue\r\n\r\n"; sock_write(fd, c100, sizeof c100 - 1); }
    FILE *f = g_fopen(fp, "wb");
    if (!f) { send_err(fd, 500, "tmp"); return; }
    long long got = 0;
    int bad = 0;
    if (npre) { size_t k = (size_t)MIN((long long)npre, want); bad |= fwrite(pre, 1, k, f) != k; got = (long long)k; }
    static char buf[65536];
    while (got < want && !bad) {
        ssize_t r = recv(fd, buf, (size_t)MIN((long long)sizeof buf, want - got), 0);
        if (r <= 0) break;                                      /* coupure, ou 5 s sans données */
        bad |= fwrite(buf, 1, (size_t)r, f) != (size_t)r;
        got += r;
    }
    bad |= fclose(f) != 0;
    if (bad || got != want) {
        g_unlink(fp);
        send_err(fd, bad ? 507 : 400, bad ? "write" : "short");
        return;
    }
    u->id = id; u->t = now;
    g_strlcpy(u->path, fp, sizeof u->path);
    g_strlcpy(u->name, name[0] ? name : fp, sizeof u->name);
    char o[96]; snprintf(o, sizeof o, "{\"ok\":true,\"id\":%d,\"size\":%lld}", id, want);
    send_json(fd, 200, o);
}

/* POST /api/import?mode=create|update|one|boat[&name=X] : corps = chemins de fichiers NMEA/VDR
 * (un par ligne, locaux au serveur) ou « upload:<id> » (fichier envoyé par /api/upload).
 * boat&main=…&head=…&sea=… : mêmes voiles et même mer pour tous les fichiers (journal NMEA, commentaires absents).
 * create → nouvelle polaire X.pol (409 "exists" si elle existe), sinon import_<ts>.pol ;
 * one → la polaire X seule, voiles ignorées ; boat → routé comme ci-dessous quelle que soit la sélection ;
 * update → réagrège la polaire sélectionnée (ensemencée de son .pol) + les fichiers, écrit sur
 * place. Update routé (comme la 1.x GTK et comme le live) : si la polaire sélectionnée est une
 * définition du bateau, chaque point va dans toutes les définitions dont les critères
 * correspondent (état voile/mer tiré des commentaires VDR ; NMEA : définitions sans critère
 * seulement), chacune ensemencée de son <nom>.pol, agrégée à son percentile et réécrite si elle
 * a reçu des points (créée si absente). */
static void serve_import(int fd, char *body, const char *path)
{
    char mode[16] = "", name[128] = "";
    query_str(path, "mode", mode, sizeof mode);
    bool has_name = query_str(path, "name", name, sizeof name) && name[0];
    int update = strcmp(mode, "update") == 0, boat = strcmp(mode, "boat") == 0, one = strcmp(mode, "one") == 0;
    if (one) {                                   /* cette polaire seule, même si le bateau la définit */
        int i = polar_index(name);
        if (i < 0) { send_err(fd, 400, "name"); return; }
        g_cur = i; update = 1;
    } else if (!update && !boat && has_name) {   /* create : vérifié avant de lire les fichiers */
        const char *err = polar_new_name(path, name, sizeof name);
        if (err) { send_err(fd, strcmp(err, "exists") == 0 ? 409 : 400, err); return; }
    }
    int sk = ((update && !one) || boat) && g_boat_dir[0] ? selected_def() : -1;
    int routed = sk >= 0 || (boat && g_boat_dir[0] && g_boat_config.n_polars > 0);
    if (boat && !routed) { send_err(fd, 400, "nodef"); return; }
    if (!g_boat_dir[0] && g_npol == 0) { send_err(fd, 400, "noboat"); return; }   /* sinon écrit dans le dossier courant du serveur */
    int ng = routed ? MIN(g_boat_config.n_polars, BOAT_MAX_POLARS) : 1;
    polar_grid_t *grids = g_new0(polar_grid_t, ng);
    char (*paths)[700] = g_malloc0((size_t)ng * sizeof *paths);   /* .pol d'origine ("" = aucun) */
    int *seeded = g_new0(int, ng);
    for (int k = 0; k < ng; k++) {
        init_polar_grid(&grids[k]);
        if (routed) snprintf(paths[k], sizeof paths[k], "%s/%s.pol", g_boat_dir, g_boat_config.polars[k].name);
        else if (update && g_npol > 0 && g_cur >= 0 && g_cur < g_npol) snprintf(paths[k], sizeof paths[k], "%s", g_pol_paths[g_cur]);
        if (paths[k][0]) load_existing_polar_for_update(paths[k], &grids[k]);
        seeded[k] = grids[k].point_count;
    }

    static polar_grid_t sink; init_polar_grid(&sink);   /* routé : process_file range tout via le routeur */
    char fm[BOAT_TERM_LEN] = "", fh[BOAT_TERM_LEN] = "", fs[BOAT_TERM_LEN] = "";
    query_str(path, "main", fm, sizeof fm); query_str(path, "head", fh, sizeof fh); query_str(path, "sea", fs, sizeof fs);
    polar_router_t router = { grids, g_boat_config.polars, ng, fm[0] || fh[0] || fs[0], fm, fh, fs };
    if (routed) g_polar_router = &router;
    int total = 0, files = 0, unread = 0;
    char bad[BOAT_PATH_LEN] = "";                  /* premier fichier illisible, pour le message */
    char *sp = NULL;
    for (char *line = strtok_r(body, "\r\n", &sp); line; line = strtok_r(NULL, "\r\n", &sp)) {
        char fp[BOAT_PATH_LEN];
        const char *shown_as = fp;
        upload_t *up = NULL;
        if (strncmp(line, "upload:", 7) == 0) {                 /* fichier envoyé par le navigateur */
            up = upload_find(atoi(line + 7));
            if (!up) { if (!unread) g_strlcpy(bad, line, sizeof bad); unread++; continue; }
            g_strlcpy(fp, up->path, sizeof fp); shown_as = up->name;
        } else if (!boat_user_path(line, fp, sizeof fp)) continue;   /* ligne vide */
        int c = process_file(fp, routed ? &sink : &grids[0]);
        if (c >= 0) { total += c; files++; }
        else { if (!unread) g_strlcpy(bad, shown_as, sizeof bad); unread++; }
        if (up) upload_drop(up);
    }
    g_polar_router = NULL;
    free_polar_grid(&sink);

    /* Agrégation et écriture : chaque grille ayant reçu des points (toujours la grille unique
     * hors routage et « une seule polaire », même sans point : comportement d'avant). */
    static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
    static PolarData lp, orig;
    GString *list = g_string_new("");
    char saved[700] = "";
    int nsaved = 0, shown = -1, own = selected_own_pct();
    bool bakerr = false, werr = false, got = false;
    for (int k = 0; files > 0 && k < ng; k++) {
        if ((routed || one) && grids[k].point_count == seeded[k]) continue;
        got = true;
        int pct = routed ? def_pct(k) : (update && own ? own : g_polar_percentile);
        compute_polar_pct(&grids[k], res, pct);
        bool has_orig = paths[k][0] && load_polar_file(paths[k], &orig) && orig.num_angles > 0;
        polar_build_stats_t st;
        build_output_polar(&lp, &grids[k], res, has_orig ? &orig : NULL, &st);

        char path[700];
        if (paths[k][0]) snprintf(path, sizeof path, "%s", paths[k]);
        else if (has_name && !update) {
            char dir[512]; polars_dir(dir, sizeof dir);
            snprintf(path, sizeof path, "%s/%s.pol", dir, name);
        } else new_polar_path("import", path, sizeof path);
        char bak[400];
        if (!(lp.num_angles >= 1 && lp.num_speeds >= 2) || !polar_has_speed(&lp)) continue;
        if (!polar_backup(path, "import", bak, sizeof bak)) { bakerr = true; continue; }
        if (!save_polar_file(path, &lp)) { werr = true; continue; }
        if (st.measured > 0 || !bak[0]) change_note(path, "import", bak, g_change_op);

        char nm[700]; base_no_ext(path, nm, sizeof nm);
        g_string_append(list, nsaved ? ",{\"name\":" : "{\"name\":");
        js_str(list, nm);
        g_string_append(list, ",\"bak\":"); js_str(list, bak);
        g_string_append_printf(list, ",\"pct\":%d,\"measured\":%d,\"kept\":%d,\"filled\":%d,\"empty\":%d}",
                               pct, st.measured, st.kept, st.filled, st.empty);
        if (shown < 0 || k == sk) { shown = k; snprintf(saved, sizeof saved, "%s", path); }
        nsaved++;
    }

    side_report_t sides; memset(&sides, 0, sizeof sides);
    if (shown >= 0) side_compare(&grids[shown], &sides);
    if (nsaved) {
        rescan_boat();                             /* garde la sélection ; un .pol créé apparaît */
        if (!routed) for (int i = 0; i < g_npol; i++) if (strcmp(g_pol_paths[i], saved) == 0) { g_cur = i; break; }
        load_current();
    }
    for (int k = 0; k < ng; k++) free_polar_grid(&grids[k]);
    g_free(grids); g_free(paths); g_free(seeded);

    GString *o = g_string_new(NULL);
    g_string_append_printf(o, "{\"ok\":%s,\"routed\":%s,\"files\":%d,\"points\":%d,\"unread\":%d,\"saved\":",
                           nsaved ? "true" : "false", routed ? "true" : "false", files, total, unread);
    js_str(o, saved);
    g_string_append(o, ",\"bad\":"); js_str(o, bad);
    const char *why = bakerr ? "backup" : werr ? "write" : nsaved || !files ? NULL
                    : total <= 0 ? "nodata" : !got ? "nomatch" : "few";      /* few : aucune case n'atteint la durée minimale */
    if (why) g_string_append_printf(o, ",\"err\":\"%s\"", why);
    g_string_append_printf(o, ",\"polars\":[%s],", list->str);
    js_sides(o, &sides); g_string_append_c(o, '}');
    send_gjson(fd, nsaved ? 200 : 400, o);
    g_string_free(list, TRUE);
}

/* 303 vers `loc`, avec éventuellement un Set-Cookie. */
static void send_redirect(int fd, const char *loc, const char *cookie)
{
    char h[512];
    int n = snprintf(h, sizeof h,
        "HTTP/1.1 303 See Other\r\nLocation: %s\r\n%s%s%s"
        "Content-Length: 0\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
        loc, cookie ? "Set-Cookie: " : "", cookie ? cookie : "", cookie ? "\r\n" : "");
    if (n > 0) sock_write(fd, h, (size_t)n);
}

/* POST /login (formulaire user/pass). Anti-force-brute NON bloquant : après 5
 * échecs, refus pendant 30 s (un sleep gèlerait la boucle poll() et la capture). */
static void handle_login(int fd, const char *body)
{
    static int fails = 0;
    static time_t lock_until = 0;
    time_t now = time(NULL);
    if (now < lock_until) { send_redirect(fd, "/?e=2", NULL); return; }

    char u[128] = "", p[256] = "", cred[400];
    const char *pu = strstr(body, "user="), *pp = strstr(body, "pass=");
    if (pu) url_decode(pu + 5, u, sizeof u);
    if (pp) url_decode(pp + 5, p, sizeof p);
    snprintf(cred, sizeof cred, "%s:%s", u, p);

    if (g_auth && g_token[0] && ct_eq(cred, g_auth)) {
        fails = 0;
        char ck[200];
        snprintf(ck, sizeof ck, "pd_auth=%s; Path=/; Max-Age=31536000; HttpOnly; SameSite=Strict", g_token);
        send_redirect(fd, "/", ck);
    } else {
        if (++fails >= 5) { lock_until = now + 30; fails = 0; }
        send_redirect(fd, "/?e=1", NULL);
    }
}

/* Jeton de session = HMAC-SHA256(secret serveur, "user:pass"). Le secret est
 * conservé dans ~/.config/polar_doctor/web_secret (0600) : les cookies survivent
 * aux redémarrages et deviennent invalides dès que le mot de passe change.
 * Supprimer ce fichier déconnecte tous les appareils. */
static bool init_session_token(void)
{
    char secret[65] = "";
    char *dir = g_build_filename(g_get_user_config_dir(), "polar_doctor", NULL);
    char *path = g_build_filename(dir, "web_secret", NULL);
    FILE *f = g_fopen(path, "r");
    if (f) { if (!fgets(secret, sizeof secret, f)) secret[0] = 0; fclose(f); secret[strcspn(secret, "\r\n")] = 0; }
    if (strlen(secret) < 64) {
        unsigned char rnd[32];
        if (!rand_bytes(rnd, sizeof rnd)) { fprintf(stderr, "polar_doctor_web : générateur aléatoire indisponible\n"); g_free(path); g_free(dir); return false; }
        for (int i = 0; i < 32; i++) snprintf(secret + 2 * i, 3, "%02x", rnd[i]);
        g_mkdir_with_parents(dir, 0700);
        int wfd = g_open(path, O_WRONLY | O_CREAT | O_TRUNC | O_BINARY, 0600);
        if (wfd >= 0) { ssize_t w = write(wfd, secret, 64); (void)w; close(wfd); }
        else fprintf(stderr, "polar_doctor_web : secret non enregistré (%s) : reconnexion à chaque redémarrage\n", path);
    }
    gchar *h = g_compute_hmac_for_string(G_CHECKSUM_SHA256, (const guchar *)secret, strlen(secret), g_auth, -1);
    snprintf(g_token, sizeof g_token, "%s", h ? h : "");
    g_free(h); g_free(path); g_free(dir);
    return g_token[0] != 0;
}

/* Percentile et durée minimale choisis dans l'onglet Données, dernière source live, bouton Moteur (sans
 * lui, des points au moteur entreraient dans la polaire) : gardés d'un démarrage à l'autre. Pas la
 * voilure : périmée, elle fausserait une autre polaire, la page la redemande. Un
 * redémarrage du PC de bord remettait sinon P90 / 5 min, et la capture suivante réécrivait les
 * polaires avec ces valeurs-là. Fichier absent, illisible ou hors bornes : défauts. */
static char *data_settings_path(void)
{
    return g_build_filename(g_get_user_config_dir(), "polar_doctor", "data_settings", NULL);
}

static void data_settings_load(void)
{
    char *path = data_settings_path(), *txt = NULL;
    int src = 0;
    const char *addr = "";
    char **ln = g_file_get_contents(path, &txt, NULL, NULL) ? g_strsplit(txt, "\n", 32) : NULL;
    for (int i = 0; ln && ln[i]; i++) {
        char *v = strchr(ln[i], '=');
        if (!v) continue;
        *v++ = '\0';
        int n = (int)strtol(v, NULL, 10);
        if (strcmp(ln[i], "percentile") == 0) { if (n >= POLAR_PCT_MIN && n <= POLAR_PCT_MAX) g_polar_percentile = n; }
        else if (strcmp(ln[i], "min_cell") == 0) { if (n >= MINCELL_MIN && n <= MINCELL_MAX) g_min_cell_seconds = n; }
        else if (strcmp(ln[i], "engine") == 0) g_live_moteur = n == 1;
        else if (strcmp(ln[i], "live_src") == 0) src = n;
        else if (strcmp(ln[i], "live_addr") == 0) addr = v;
    }
    if (src >= 1 && src <= 4 && addr[0] && g_utf8_validate(addr, -1, NULL)) {
        g_live_src = src; g_strlcpy(g_live_addr, addr, sizeof g_live_addr);
    }
    g_strfreev(ln); g_free(txt); g_free(path);
}

static void data_settings_save(void)
{
    char *path = data_settings_path(), *dir = g_path_get_dirname(path), t[BOAT_PATH_LEN + 128];
    int n = snprintf(t, sizeof t, "percentile=%d\nmin_cell=%d\nengine=%d\n", g_polar_percentile, g_min_cell_seconds, g_live_moteur);
    if (g_live_addr[0] && !strpbrk(g_live_addr, "\r\n"))      /* une valeur par ligne */
        snprintf(t + n, sizeof t - (size_t)n, "live_src=%d\nlive_addr=%s\n", g_live_src, g_live_addr);
    g_mkdir_with_parents(dir, 0700);
    if (!g_file_set_contents(path, t, -1, NULL)) fprintf(stderr, "polar_doctor_web : réglages non enregistrés (%s)\n", path);
    g_free(dir); g_free(path);
}

/* ------------------------------------------------------------- web.conf --- */
/* Fichier de réglages du serveur, surtout pour Windows (pas de systemd ni de
 * /etc/default) : <config utilisateur>/polar_doctor/web.conf, soit
 * %LOCALAPPDATA%\polar_doctor\web.conf sous Windows et ~/.config/polar_doctor/web.conf
 * sous Linux, ou --config FICHIER. Format de /etc/default : CLÉ=valeur, # = commentaire.
 * Priorité : ligne de commande > environnement > web.conf. */
static char g_conf_auth[AUTH_RAW_MAX + 2];
static char g_conf_trust[256];
static char g_conf_bind[64];
static char g_conf_boat[BOAT_PATH_LEN];
static int  g_conf_port;

#ifdef _WIN32
static const char CONF_TEMPLATE[] =
    "# Réglages de polar_doctor_web (une ligne CLÉ=valeur, # = commentaire).\n"
    "# Priorité : ligne de commande > variables d'environnement > ce fichier.\n"
    "\n"
    "# Identifiants utilisateur:motdepasse. OBLIGATOIRES pour écouter sur le réseau.\n"
    "#WEB_AUTH=moi:MonMotDePasse\n"
    "\n"
    "# Adresses IPv4 admises SANS mot de passe, tous droits (écran du bord sans clavier),\n"
    "# séparées par des virgules. Confiance fondée sur l'adresse seule.\n"
    "#WEB_TRUST_IP=10.3.0.20\n"
    "\n"
    "# Adresse d'écoute : 127.0.0.1 = ce PC seulement, 0.0.0.0 = tout le réseau.\n"
    "#BIND=0.0.0.0\n"
    "\n"
    "# Port d'écoute (défaut 8081).\n"
    "#PORT=8081\n"
    "\n"
    "# Bateau ouvert au démarrage (défaut : le plus récent).\n"
    "#POLAR_DOCTOR_BOAT=C:\\Bateaux\\MonBateau\n";
#endif

/* Lit web.conf. false = fichier illisible ou invalide (message déjà affiché).
 * Absent : true, et sous Windows un modèle commenté est créé pour qu'on le trouve. */
static bool load_web_conf(const char *path, bool explicit_path)
{
    gchar *txt = NULL; gsize len = 0;
    if (!g_file_get_contents(path, &txt, &len, NULL)) {
        if (explicit_path) { fprintf(stderr, "polar_doctor_web : impossible de lire %s\n", path); return false; }
#ifdef _WIN32
        if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
            gchar *dir = g_path_get_dirname(path);
            g_mkdir_with_parents(dir, 0700); g_free(dir);
            if (g_file_set_contents(path, CONF_TEMPLATE, -1, NULL))
                fprintf(stderr, "polar_doctor_web : modèle de réglages créé : %s\n", path);
        }
#endif
        return true;
    }
    bool ok = true, has_auth = false;
    int ln = 0;
    for (char *line = txt, *next; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        ln++;
        g_strstrip(line);                                   /* espaces, \r (CRLF), tabulations */
        if (ln == 1 && (unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
            memmove(line, line + 3, strlen(line + 3) + 1); /* BOM UTF-8 (Bloc-notes) */
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) { fprintf(stderr, "%s:%d : ligne ignorée (CLÉ=valeur attendu)\n", path, ln); continue; }
        *eq = 0;
        char *key = g_strstrip(line), *val = g_strstrip(eq + 1);
        size_t vl = strlen(val);
        if (vl >= 2 && (val[0] == '"' || val[0] == '\'') && val[vl - 1] == val[0]) { val[vl - 1] = 0; val++; }
        if (strcmp(key, "WEB_AUTH") == 0 || strcmp(key, "POLAR_DOCTOR_WEB_AUTH") == 0) {
            if (strlen(val) > AUTH_RAW_MAX) { fprintf(stderr, "%s:%d : WEB_AUTH trop long (max %d)\n", path, ln, AUTH_RAW_MAX); ok = false; }
            else { snprintf(g_conf_auth, sizeof g_conf_auth, "%s", val); has_auth = val[0] != 0; }
        } else if (strcmp(key, "WEB_TRUST_IP") == 0 || strcmp(key, "POLAR_DOCTOR_WEB_TRUST_IP") == 0) {
            snprintf(g_conf_trust, sizeof g_conf_trust, "%s", val);
        } else if (strcmp(key, "BIND") == 0) {
            snprintf(g_conf_bind, sizeof g_conf_bind, "%s", val);
        } else if (strcmp(key, "PORT") == 0) {
            char *end; long p = strtol(val, &end, 10);
            if (!val[0] || *end || p < 1 || p > 65535) { fprintf(stderr, "%s:%d : PORT invalide : %s\n", path, ln, val); ok = false; }
            else g_conf_port = (int)p;
        } else if (strcmp(key, "POLAR_DOCTOR_BOAT") == 0) {
            snprintf(g_conf_boat, sizeof g_conf_boat, "%s", val);
        } else {
            fprintf(stderr, "%s:%d : clé inconnue ignorée : %s\n", path, ln, key);
        }
    }
    g_free(txt);
#ifndef _WIN32
    /* Le fichier porte un mot de passe : même exigence que ssh sur ses clés. */
    struct stat st;
    if (has_auth && g_stat(path, &st) == 0 && (st.st_mode & 077)) {
        fprintf(stderr, "polar_doctor_web : %s contient WEB_AUTH mais est lisible par d'autres "
                        "utilisateurs : chmod 600 %s\n", path, path);
        ok = false;
    }
#else
    (void)has_auth;
#endif
    if (ok) fprintf(stderr, "polar_doctor_web : réglages lus dans %s\n", path);
    return ok;
}

/* --------------------------------------------------------------- client --- */
/* Valeur de l'en-tête `name` dans les en-têtes [req, end), sans les blancs ; NULL si absent. */
static const char *header(const char *req, const char *end, const char *name, size_t *len)
{
    size_t nl = strlen(name);
    for (const char *p = strstr(req, "\r\n"); p && p < end; p = strstr(p + 2, "\r\n")) {
        if (g_ascii_strncasecmp(p + 2, name, nl) != 0 || p[2 + nl] != ':') continue;
        const char *v = p + 3 + nl, *e;
        while (*v == ' ' || *v == '\t') v++;
        e = strstr(v, "\r\n"); if (!e) e = v + strlen(v);
        while (e > v && (e[-1] == ' ' || e[-1] == '\t')) e--;
        *len = (size_t)(e - v);
        return v;
    }
    return NULL;
}

/* Appel de l'API venu d'un autre site (CSRF) : une page visitée par ailleurs pourrait sinon poster
 * une polaire, ou appeler /api/live/stop depuis une balise <img>. Les navigateurs récents envoient
 * Sec-Fetch-Site ; à défaut, un Origin doit désigner ce serveur. curl et les scripts n'envoient ni
 * l'un ni l'autre et passent. */
static bool same_origin(const char *req, const char *end)
{
    size_t n, hl;
    const char *v = header(req, end, "Sec-Fetch-Site", &n);
    if (v) return (n == 11 && strncmp(v, "same-origin", 11) == 0) || (n == 4 && strncmp(v, "none", 4) == 0);
    v = header(req, end, "Origin", &n);
    if (!v) return true;
    const char *h = header(req, end, "Host", &hl), *sl = g_strstr_len(v, (gssize)n, "://");
    if (!h || !sl) return false;                          /* Origin « null » : page locale, bac à sable */
    sl += 3;
    return (size_t)(v + n - sl) == hl && g_ascii_strncasecmp(sl, h, hl) == 0;
}

/* Sans mot de passe, un nom de domaine public qui se résout en 127.0.0.1 (DNS rebinding) rendrait
 * une page piégée « de même origine » que ce serveur. Seuls passent les adresses IP, localhost et
 * les noms qui ne s'achètent pas : sans point (o3nav), .local, .lan, .home.arpa, .internal. */
static bool host_local(const char *req, const char *end)
{
    size_t n;
    const char *h = header(req, end, "Host", &n);
    if (!h || n == 0) return true;                        /* HTTP/1.0 sans Host : pas un navigateur */
    if (h[0] == '[') return true;                         /* IPv6 littérale */
    char host[256]; snprintf(host, sizeof host, "%.*s", (int)MIN(n, sizeof host - 1), h);
    char *c = strchr(host, ':'); if (c) *c = '\0';
    if (host[strspn(host, "0123456789.")] == '\0' || !strchr(host, '.')) return true;
    static const char *const ok[] = { ".localhost", ".local", ".lan", ".home.arpa", ".internal" };
    if (g_ascii_strcasecmp(host, "localhost") == 0) return true;
    for (size_t i = 0; i < G_N_ELEMENTS(ok); i++) {
        size_t l = strlen(host), k = strlen(ok[i]);
        if (l > k && g_ascii_strcasecmp(host + l - k, ok[i]) == 0) return true;
    }
    return false;
}

static bool host_ok(const char *req, const char *end)
{
    if (g_auth) return true;                              /* cookie lié au vrai nom : rien à voler */
    return host_local(req, end);
}

/* --trust-ip : adresses IPv4 admises SANS mot de passe, avec tous les droits, pour un écran du
 * bord sans clavier (MFD) qui ne peut pas taper le mot de passe. La confiance repose sur l'adresse
 * SEULE : un appareil du LAN qui la prendrait aurait les mêmes droits. Nom d'hôte local exigé
 * (host_local) : sinon une page piégée ouverte dans le navigateur de l'écran hériterait de la
 * confiance (DNS rebinding). Même règle que n2k-mux-web. */
#define TRUST_MAX 8
static struct in_addr g_trust[TRUST_MAX];
static int            g_ntrust = 0;

static bool trusted(int fd, const char *req, const char *end)
{
    if (g_ntrust == 0) return false;
    struct sockaddr_in p; socklen_t l = sizeof p;
    memset(&p, 0, sizeof p);
    if (getpeername(fd, (struct sockaddr *)&p, &l) != 0 || p.sin_family != AF_INET) return false;
    for (int i = 0; i < g_ntrust; i++)
        if (p.sin_addr.s_addr == g_trust[i].s_addr) return host_local(req, end);
    return false;
}

/* Liste « a.b.c.d,e.f.g.h » (virgules ou espaces) → g_trust. Vide : aucune. */
static bool parse_trust(const char *list)
{
    gchar **v = g_strsplit_set(list, ", \t", -1);
    bool ok = true;
    for (gchar **t = v; *t && ok; t++) {
        if (!**t) continue;
        if (g_ntrust >= TRUST_MAX) { fprintf(stderr, "--trust-ip : %d adresses au plus\n", TRUST_MAX); ok = false; }
        else if (inet_pton(AF_INET, *t, &g_trust[g_ntrust]) != 1) {
            fprintf(stderr, "--trust-ip : adresse IPv4 invalide : %s\n", *t); ok = false;
        } else g_ntrust++;
    }
    g_strfreev(v);
    return ok;
}

/* recv() borné par une échéance COMMUNE à toute la requête. SO_RCVTIMEO ne borne que chaque appel :
 * un client qui envoyait un octet de temps en temps gelait page et capture sans fin. */
#define REQ_HEAD_MS 3000
#define REQ_BODY_MS 10000
static ssize_t recv_until(int fd, char *buf, size_t len, gint64 end)
{
    gint64 left = (end - g_get_monotonic_time()) / 1000;
    struct pollfd p = { .fd = fd, .events = POLLIN };
    if (left <= 0 || poll(&p, 1, (int)left) != 1) return -1;
    return recv(fd, buf, len, 0);
}

static void handle_client(int fd)
{
    static char req[REQ_MAX];
    size_t n = 0; ssize_t r;
    gint64 end = g_get_monotonic_time() + REQ_HEAD_MS * 1000;
    while (n < sizeof req - 1) {
        r = recv_until(fd, req + n, sizeof req - 1 - n, end);
        if (r <= 0) break;
        n += (size_t)r; req[n] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    if (n == 0) return;
    req[n] = '\0';

    static char path[2048];                    /* chemins encodés dans l'URL (%C3%A9 par accent) */
    char method[8] = "";
    path[0] = '\0';
    sscanf(req, "%7s %2047s", method, path);
    change_op_new();
    char op[24];                               /* « Annuler » remet plusieurs polaires en une opération */
    if (query_str(path, "op", op, sizeof op) && op[0] && strspn(op, "0123456789") == strlen(op)) g_strlcpy(g_change_op, op, sizeof g_change_op);

    char *hdr_end = strstr(req, "\r\n\r\n");
    if (!hdr_end) { send_text(fd, 400, "400\n"); return; }   /* en-têtes incomplets : adresse peut-être coupée */
    const char *hend = hdr_end;
    if (!host_ok(req, hend)) { send_text(fd, 403, "403 : nom d'hôte refusé sans mot de passe\n"); return; }
    if (strncmp(path, "/api/", 5) == 0 && !same_origin(req, hend)) {
        send_err(fd, 403, "origin"); return;
    }

    /* Envoi de fichier : corps écrit sur disque au fil de l'eau, après contrôle d'accès sur les
     * seuls en-têtes (rien n'est écrit pour un client non authentifié). */
    if (hdr_end && strcmp(method, "POST") == 0 && route(path, "/api/upload")) {
        hdr_end[2] = '\0';                                     /* req = en-têtes seuls */
        if (!authed(req) && !trusted(fd, req, hend)) { send_401(fd); return; }
        serve_upload(fd, path, req, hdr_end + 4, n - (size_t)(hdr_end + 4 - req));
        return;
    }

    /* Corps (POST) : lu en entier selon Content-Length, sinon refusé. Un corps tronqué (trop gros
     * pour le tampon, client coupé) remplacerait sinon la polaire par une polaire amputée. */
    char *body = hdr_end ? hdr_end + 4 : NULL;
    if (body && strcmp(method, "POST") == 0) {
        size_t cl_len;
        const char *cl = header(req, hdr_end, "Content-Length", &cl_len);
        if (!cl) { send_err(fd, 411, "length"); return; }
        size_t want = (size_t)strtoull(cl, NULL, 10), have = n - (size_t)(body - req);
        if (want > sizeof req - 1 - (size_t)(body - req)) {
            send_err(fd, 413, "size"); return;
        }
        end = g_get_monotonic_time() + REQ_BODY_MS * 1000;
        while (have < want) {
            r = recv_until(fd, req + n, want - have, end);
            if (r <= 0) break;
            n += (size_t)r; have += (size_t)r;
        }
        if (have < want) { send_err(fd, 400, "short"); return; }
        body[want] = '\0';
    }

    /* Accès : page de connexion / cookie de session (HTTP Basic accepté pour curl), ou adresse
     * de confiance (--trust-ip). */
    int is_page = route(path, "/");
    if (strcmp(path, "/logout") == 0) {
        send_redirect(fd, "/", "pd_auth=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
        return;
    }
    if (strcmp(method, "POST") == 0 && strcmp(path, "/login") == 0) { handle_login(fd, body ? body : ""); return; }
    if (strcmp(method, "GET") == 0 && serve_static(fd, path)) return;
    if (!authed(req) && !trusted(fd, req, hend)) {
        if (strcmp(method, "GET") == 0 && is_page)
            send_resp(fd, 200, "text/html; charset=utf-8", "no-store", LOGIN, sizeof LOGIN - 1);
        else send_401(fd);
        return;
    }

    if (strcmp(method, "POST") == 0) {
        char bd[BOAT_PATH_LEN];                /* la page dit de quel bateau elle parle : un autre appareil a pu en ouvrir un autre */
        if (query_str(path, "dir", bd, sizeof bd) && bd[0] && strcmp(bd, g_boat_dir) != 0) { send_err(fd, 409, "otherboat"); return; }
        if (!body) send_text(fd, 400, "400\n");
        else if (route(path, "/api/save")) serve_save(fd, path, body);
        else if (route(path, "/api/config")) serve_config_post(fd, body);
        else if (route(path, "/api/import")) serve_import(fd, body, path);
        else if (route(path, "/api/addpolar")) serve_addpolar(fd, path, body);
        else if (route(path, "/api/restore")) serve_restore(fd, path);
        else if (route(path, "/api/retire")) serve_retire(fd, path);
        else if (route(path, "/api/rename")) serve_rename(fd, path);
        else send_text(fd, 404, "404\n");
        return;
    }
    if (strcmp(method, "GET") != 0) { send_text(fd, 400, "400\n"); return; }

    char f[BOAT_PATH_LEN], fp[BOAT_PATH_LEN], v[128];
    if (is_page) send_resp(fd, 200, "text/html; charset=utf-8", "no-store", PAGE, sizeof PAGE - 1);
    else if (route(path, "/api/polar")) serve_polar(fd);
    else if (route(path, "/api/curve")) {
        query_str(path, "tws", v, sizeof v);
        serve_curve(fd, g_ascii_strtod(v, NULL), query_polar(path));
    }
    else if (route(path, "/api/compare")) serve_compare(fd, query_polar(path));
    else if (route(path, "/api/boat")) serve_boat(fd);
    else if (route(path, "/api/boats")) serve_boats(fd);
    else if (route(path, "/api/versions")) serve_versions(fd);
    else if (route(path, "/api/mincell")) {                 /* ?s=60..1800 : durée min. par case, sinon lit */
        int sec = query_int(path, "s");
        if (sec >= MINCELL_MIN && sec <= MINCELL_MAX && sec != g_min_cell_seconds) { g_min_cell_seconds = sec; data_settings_save(); }
        snprintf(v, sizeof v, "{\"s\":%d}", g_min_cell_seconds);
        send_json(fd, 200, v);
    }
    else if (route(path, "/api/percentile")) {              /* ?p=50..95 : règle, sinon lit ; sel = percentile propre de la polaire sélectionnée */
        int p = query_int(path, "p");
        if (p >= POLAR_PCT_MIN && p <= POLAR_PCT_MAX && p != g_polar_percentile) { g_polar_percentile = p; data_settings_save(); }
        snprintf(v, sizeof v, "{\"p\":%d,\"sel\":%d}", g_polar_percentile, selected_own_pct());
        send_json(fd, 200, v);
    }
    else if (route(path, "/api/config")) serve_config_get(fd);
    else if (route(path, "/api/open")) {
        query_str(path, "folder", f, sizeof f);
        if (boat_user_path(f, fp, sizeof fp) && open_boat_dir(fp)) serve_boat(fd);
        else send_err(fd, 400, "folder");
    }
    else if (route(path, "/api/newboat")) {
        query_str(path, "folder", f, sizeof f);
        query_str(path, "name", v, sizeof v);
        if (!boat_user_path(f, fp, sizeof fp)) fp[0] = '\0';
        serve_newboat(fd, fp, v);
    }
    else if (route(path, "/api/select")) serve_select(fd, query_int(path, "i"));
    else if (route(path, "/api/live")) serve_live(fd);
    else if (route(path, "/api/live/start")) {
        query_str(path, "src", v, sizeof v);
        int src = strcmp(v, "tcp") == 0 ? 1 : strcmp(v, "vdr") == 0 ? 3 : strcmp(v, "ngx") == 0 ? 4 : 2;
        if (!query_str(path, "addr", f, sizeof f)) g_strlcpy(f, "10110", sizeof f);
        if (src == 3 && boat_user_path(f, fp, sizeof fp)) g_strlcpy(f, fp, sizeof f);
        if (!g_boat_dir[0] && g_npol == 0) { send_err(fd, 400, "noboat"); return; }   /* nulle part où écrire */
        live_start(src, f);
        serve_live(fd);
    }
    else if (route(path, "/api/live/stop")) {               /* déjà arrêté : ne pas réécrire les polaires */
        if (g_live_on || g_live_unsaved) { g_live_err[0] = '\0'; live_save(false); live_stop(); rescan_boat(); }
        serve_live(fd);
    }
    else if (route(path, "/api/live/state")) {
        query_str(path, "main", g_cur_main, sizeof g_cur_main);
        query_str(path, "head", g_cur_head, sizeof g_cur_head);
        query_str(path, "sea", g_cur_sea, sizeof g_cur_sea);
        g_lpt_n = g_lpt_head = 0;                 /* les points dessinés étaient ceux de l'autre voilure */
        g_mean_at = 0; sustain_reset(&g_lsus);   /* autre voilure : la minute en cours n'est pas comptée */
        serve_live(fd);
    }
    else if (route(path, "/api/live/moteur")) {
        int on = query_int(path, "on") == 1;
        if (on != g_live_moteur) { g_live_moteur = on; data_settings_save(); }
        serve_live(fd);
    }
    else send_text(fd, 404, "404\n");
}

/* Lit la source réseau du live quand poll() la signale prête. */
static void live_socket_read(void)
{
    char b[65536];                                          /* un datagramme UDP entier */
    ssize_t got = recv(g_live_fd, b, sizeof b, 0);
    if (got > 0) {
        g_live_rx = g_get_monotonic_time();
        live_feed(b, (size_t)got);
        if (g_live_src == 2) live_feed("\n", 1);            /* UDP : certains émetteurs n'envoient pas de CR LF */
    } else if (g_live_src == 1) live_link_lost();
}

/* Connexions acceptées qui n'ont encore rien envoyé. Un navigateur en ouvre d'avance sans s'en
 * servir : attendre leur requête gelait tout (page et capture) pendant 5 s. */
#define WAIT_MAX 32
#define WAIT_TTL 30
static struct { int fd; time_t t; } g_wait[WAIT_MAX];
static int g_nwait = 0;

static int wait_take(int i)                                 /* retire l'entrée i, rend sa socket */
{
    int fd = g_wait[i].fd;
    memmove(&g_wait[i], &g_wait[i + 1], (size_t)(--g_nwait - i) * sizeof g_wait[0]);
    return fd;
}

int main(int argc, char **argv)
{
    int port = 0;                  /* 0 = non fixé : web.conf, sinon 8081 (8080 = n2k-mux-web) */
    const char *bind_addr = NULL;  /* NULL = non fixé : web.conf, sinon 127.0.0.1 */
    const char *pol = NULL;
    const char *conf_path = NULL;  /* --config FICHIER */
    const char *trust_s = NULL;    /* --trust-ip IP,... */
    int allow_anon = 0;   /* --allow-anonymous : écoute réseau sans auth, assumée */

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            char *end; long p = strtol(argv[++i], &end, 10);
            if (!argv[i][0] || *end || p < 1 || p > 65535) { fprintf(stderr, "--port invalide : %s\n", argv[i]); return 2; }
            port = (int)p;
        }
        else if (strcmp(argv[i], "--bind") == 0 && i + 1 < argc) bind_addr = argv[++i];
        else if (strcmp(argv[i], "--auth") == 0 && i + 1 < argc) g_auth = argv[++i];
        else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) conf_path = argv[++i];
        else if (strcmp(argv[i], "--trust-ip") == 0 && i + 1 < argc) trust_s = argv[++i];
        else if (strcmp(argv[i], "--allow-anonymous") == 0) allow_anon = 1;
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            gchar *def_conf = g_build_filename(g_get_user_config_dir(), "polar_doctor", "web.conf", NULL);
            fprintf(stderr,
                "Usage : %s [fichier.pol | dossier-bateau] [--port N] [--bind ADDR] [--config FICHIER]\n"
                "  --port N     port d'écoute (défaut 8081 ; 8080 = n2k-mux-web)\n"
                "  --bind ADDR  adresse d'écoute (défaut 127.0.0.1 ; 0.0.0.0 = LAN)\n"
                "  --auth u:p   authentification HTTP Basic (préférer l'environnement :\n"
                "               POLAR_DOCTOR_WEB_AUTH ou WEB_AUTH — argv est lisible via /proc)\n"
                "  --config F   fichier de réglages (défaut : %s)\n"
                "  --allow-anonymous  autorise l'écoute réseau SANS authentification\n"
                "  --trust-ip IP,...  adresses IPv4 admises SANS mot de passe, tous droits\n"
                "               (écran du bord sans clavier) ; nom d'hôte local exigé.\n"
                "               Ou POLAR_DOCTOR_WEB_TRUST_IP / WEB_TRUST_IP, ou web.conf\n"
                "  Sans chemin : POLAR_DOCTOR_BOAT, sinon le bateau le plus récent.\n",
                argv[0], def_conf);
            g_free(def_conf);
            return 0;
        } else if (argv[i][0] != '-') pol = argv[i];
        else { fprintf(stderr, "option inconnue : %s\n", argv[i]); return 2; }
    }

    /* Réglages : ligne de commande > environnement > web.conf > défauts. */
    {
        gchar *def_conf = g_build_filename(g_get_user_config_dir(), "polar_doctor", "web.conf", NULL);
        bool ok = load_web_conf(conf_path ? conf_path : def_conf, conf_path != NULL);
        g_free(def_conf);
        if (!ok) return 2;
    }
    if (!port) port = g_conf_port ? g_conf_port : 8081;
    if (!bind_addr) bind_addr = g_conf_bind[0] ? g_conf_bind : "127.0.0.1";
    if (strcmp(bind_addr, "localhost") == 0) bind_addr = "127.0.0.1";   /* socket IPv4 : inet_pton */

    /* Le credential peut venir de l'environnement ou de web.conf plutôt que de la
     * ligne de commande : argv est lisible par tout utilisateur local via /proc. */
    if (!g_auth) {
        const char *env = getenv("POLAR_DOCTOR_WEB_AUTH");
        if (!env || !env[0]) env = getenv("WEB_AUTH");   /* /etc/default/polar_doctor_web */
        if (env && env[0]) g_auth = env;
        else if (g_conf_auth[0]) g_auth = g_conf_auth;
    }
    if (g_auth) {
        if (!strchr(g_auth, ':')) { fprintf(stderr, "--auth attend le format user:pass\n"); return 2; }
        if (strlen(g_auth) > AUTH_RAW_MAX) {
            fprintf(stderr, "--auth : credential trop long (max %d caractères)\n", AUTH_RAW_MAX); return 2;
        }
        b64encode(g_auth, g_auth_b64, sizeof g_auth_b64);
    }

    if (!trust_s) {
        trust_s = getenv("POLAR_DOCTOR_WEB_TRUST_IP");
        if (!trust_s || !trust_s[0]) trust_s = getenv("WEB_TRUST_IP");
        if (!trust_s || !trust_s[0]) trust_s = g_conf_trust;
    }
    if (!parse_trust(trust_s)) return 2;

    /* L'interface ÉCRIT polaires et boat.cfg, crée des dossiers et lit des chemins
     * serveur (/api/import) : l'exposer hors de la boucle locale sans
     * authentification donne ce pouvoir à tout le réseau. On refuse, sauf demande
     * explicite (--allow-anonymous). Même règle que n2k-mux-web. */
    if (!g_auth && !allow_anon && strncmp(bind_addr, "127.", 4) != 0) {
        fprintf(stderr,
            "polar_doctor_web : refus d'écouter sur %s sans authentification.\n"
#ifdef _WIN32
            "  Poser WEB_AUTH=user:pass dans %%LOCALAPPDATA%%\\polar_doctor\\web.conf,\n"
#else
            "  Poser WEB_AUTH=user:pass dans /etc/default/polar_doctor_web (service)\n"
            "  ou ~/.config/polar_doctor/web.conf,\n"
#endif
            "  ou --bind 127.0.0.1, ou --allow-anonymous pour assumer le risque.\n",
            bind_addr);
        return 2;
    }

    if (g_auth && !init_session_token()) return 1;

    /* Sans chemin : POLAR_DOCTOR_BOAT, sinon le bateau le plus récent (service
     * systemd sans configuration : il rouvre le dernier bateau utilisé). */
    static char recent0[BOAT_RECENT_MAX][BOAT_PATH_LEN];
    if (!pol) {
        const char *eb = getenv("POLAR_DOCTOR_BOAT");
        if (eb && eb[0]) pol = eb;
        else if (g_conf_boat[0]) pol = g_conf_boat;
        else if (boat_recent_load(recent0, BOAT_RECENT_MAX) > 0) pol = recent0[0];
    }

    data_settings_load();
    init_polar_grid(&g_grids[0]);
    if (pol && g_file_test(pol, G_FILE_TEST_IS_DIR)) {
        /* dossier-bateau : config + inventaire + liste des .pol (cf. open_boat_dir) */
        if (!open_boat_dir(pol) || g_npol == 0)
            fprintf(stderr, "polar_doctor_web : aucune polaire chargeable dans %s\n", pol);
    } else if (pol) {
        snprintf(g_pol_paths[0], sizeof g_pol_paths[0], "%s", pol);
        base_no_ext(pol, g_pol_names[0], sizeof g_pol_names[0]);
        g_npol = 1; g_cur = 0;
        if (!load_current()) fprintf(stderr, "polar_doctor_web : impossible de charger %s\n", pol);
    }

#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { fprintf(stderr, "polar_doctor_web : WSAStartup a échoué\n"); return 1; }
    SetConsoleCtrlHandler(on_ctrl, TRUE);
#else
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_quit);                  /* poll() rend EINTR : sortie propre de la boucle */
    signal(SIGINT, on_quit);
#endif

    int ls = (int)socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) { perror("socket"); return 1; }
    int one = 1;
#ifndef _WIN32   /* sous Windows, SO_REUSEADDR permettrait à un autre processus de voler le port */
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
#else
    (void)one;
#endif
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, bind_addr, &a.sin_addr) != 1) { fprintf(stderr, "adresse invalide : %s\n", bind_addr); return 2; }
    if (bind(ls, (struct sockaddr *)&a, sizeof a) != 0) { perror("bind"); return 1; }
    if (listen(ls, 8) != 0) { perror("listen"); return 1; }

    fprintf(stderr, "polar_doctor_web : http://%s:%d/  (polaire : %s, auth : %s)\n",
            bind_addr, port, g_loaded ? g_polar.filename : "(aucune)", g_auth ? "oui" : "non");
    for (int i = 0; i < g_ntrust; i++) {
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &g_trust[i], ip, sizeof ip);
        fprintf(stderr, "polar_doctor_web : adresse de confiance, sans mot de passe : %s\n", ip);
    }

    while (!g_quit) {
        struct pollfd p[2 + WAIT_MAX];
        int live = g_live_on && g_live_fd >= 0, nw = g_nwait;
        p[0] = (struct pollfd){ .fd = ls, .events = POLLIN };
        for (int i = 0; i < nw; i++) p[1 + i] = (struct pollfd){ .fd = g_wait[i].fd, .events = POLLIN };
        if (live) p[1 + nw] = (struct pollfd){ .fd = g_live_fd, .events = POLLIN };
        int tmo = g_live_on ? (g_live_src == 4 ? 50 : 1000) : nw ? 5000 : -1;   /* série : relevé toutes les 50 ms */
#ifdef _WIN32
        if (tmo < 0 || tmo > 1000) tmo = 1000;              /* poll() n'est pas interrompu par on_ctrl */
#endif
        int r = poll(p, (nfds_t)(1 + nw + live), tmo);
        if (r < 0) { if (errno == EINTR) continue; break; }

        /* Le live d'abord : une requête peut ensuite remplacer sa socket. */
        if (live && (p[1 + nw].revents & (POLLIN | POLLHUP | POLLERR))) live_socket_read();
        if (g_live_on && g_live_src == 1) live_tcp_tick();      /* reconnexion */
        if (g_live_on && g_live_src == 3) live_vdr_tick();      /* tail VDR (~1/s) */
        if (g_live_on && g_live_src == 4) live_serial_tick();   /* passerelle Actisense */
        if (g_live_on) live_autosave();

        time_t now = time(NULL);
        for (int k = 0, i = 0; k < nw; k++) {                   /* dans l'ordre d'arrivée ; i suit les retraits */
            if (p[1 + k].revents) { int fd = wait_take(i); handle_client(fd); sock_close(fd); }
            else if (now - g_wait[i].t > WAIT_TTL) sock_close(wait_take(i));
            else i++;
        }
        if (p[0].revents & POLLIN) {
            int fd = (int)accept(ls, NULL, NULL);
            if (fd >= 0) {
                sock_timeouts(fd, 5);
                if (g_nwait == WAIT_MAX) sock_close(wait_take(0));
                g_wait[g_nwait].fd = fd; g_wait[g_nwait++].t = now;
            }
        }
    }
    if (g_live_on || g_live_unsaved) { live_save(false); live_stop(); }   /* service arrêté en navigation : rien n'est perdu */
    uploads_cleanup();
    sock_close(ls);
    return 0;
}
