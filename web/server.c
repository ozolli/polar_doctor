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

/* ------------------------------------------------------------------ SPA --- */
static const char PAGE[] =
"<!DOCTYPE html><html lang='fr'><head><meta charset='utf-8'>\n"
"<meta name='viewport' content='width=device-width,initial-scale=1'>\n"
"<title>Polar Doctor</title>\n"
"<link rel='icon' href='/favicon.ico' sizes='32x32'><link rel='icon' href='/favicon.svg' type='image/svg+xml'><link rel='apple-touch-icon' href='/apple-touch-icon.png'><link rel='manifest' href='/manifest.webmanifest'><meta name='theme-color' content='#0b3a8c'>\n"
"<style>\n"
":root{--bg:#0f1216;--fg:#d8dee5;--panel:#161b22;--border:#2a313a;--muted:#8b949e;--accent:#58a6ff;--btn:#21262d;--active:#1f6feb;--inbg:#0b0e12}\n"
"body.light{--bg:#fff;--fg:#1b2430;--panel:#f3f5f8;--border:#cfd8e3;--muted:#5b6675;--accent:#0b62d6;--btn:#e6ebf2;--active:#1f6feb;--inbg:#fff}\n"
"*{box-sizing:border-box}body{margin:0;font:16px/1.45 system-ui,sans-serif;background:var(--bg);color:var(--fg)}\n"
"header{background:var(--panel);padding:.6em 1em;border-bottom:1px solid var(--border);display:flex;gap:1em;align-items:center}\n"
"header b{color:var(--accent)}\n"
".hbtn{background:var(--btn);color:var(--fg);border:1px solid var(--border);padding:.25em .6em;border-radius:6px;cursor:pointer;font-size:.85em}\n"
"main{padding:1em;display:flex;gap:1em;flex-wrap:wrap}\n"
"#wrap{flex:1 1 480px;min-width:320px}\n"
"#cv{width:100%;height:84vh;background:var(--panel);border:1px solid var(--border);border-radius:8px;touch-action:pan-y}\n"
"#cv.zoomed{cursor:grab;touch-action:none}#cv.zoomed:active{cursor:grabbing}\n"
"#wrap{position:relative}#zbar{position:absolute;top:10px;right:10px;display:flex;gap:4px}#zbar .hbtn{min-width:2.2em;font-size:.95em}\n"
"aside{flex:0 0 220px}\n"
".card{background:var(--panel);border:1px solid var(--border);border-radius:8px;padding:.6em .9em;margin-bottom:.8em}\n"
".card h3{margin:.2em 0 .5em;font-size:.9em;color:var(--accent)}\n"
"label{display:block;font-size:.85em;margin:.3em 0}\n"
"select{width:100%;background:var(--inbg);color:var(--fg);border:1px solid var(--border);border-radius:4px;padding:.2em}\n"
".dlt{font-size:.72em;line-height:1.1;text-align:right;padding-right:.35em;color:var(--muted)}.dlt.up{color:#2da44e}.dlt.dn{color:#e5534b}\n"
".lg{font-size:.85em}.lg div{display:flex;align-items:center;gap:.5em;margin:.15em 0}\n"
".sw{width:14px;height:14px;border-radius:3px;flex:0 0 auto}\n"
"small{color:var(--muted)}\n"
"header nav{display:flex;gap:.3em;margin-left:1em}\n"
"header nav button{background:var(--btn);color:var(--fg);border:1px solid var(--border);padding:.25em .7em;border-radius:6px;cursor:pointer}\n"
"header nav button.on{background:var(--active);color:#fff;border-color:var(--active)}\n"
".dt{border-collapse:collapse;font-size:.85em}.dt th,.dt td{border:1px solid var(--border);padding:2px 5px;text-align:center}\n"
".dt input.dc.dip{background:rgba(255,150,0,.28);border-color:#d98a00}\n"
".dt input.dc{width:4.4em;background:var(--inbg);color:var(--fg);border:1px solid var(--border);border-radius:3px;text-align:right;font-variant-numeric:tabular-nums}\n"
".delx{background:none;border:0;color:var(--muted);cursor:pointer;font-size:.75em;padding:0}\n"
".sl{display:inline-block;font-size:.82em;white-space:nowrap;margin:0 .6em .15em 0}\n"
".sl select{width:auto}\n"
"#impbox.drop{border-color:var(--accent);background:rgba(31,111,235,.08)}#implist button{background:none;border:0;color:var(--muted);cursor:pointer}\n"
"select:disabled{opacity:.55;cursor:not-allowed}\n"
".orph{color:#d4880f;font-style:italic}\n"
"#cfgform input[type=text],#cfgform input:not([type]){background:var(--inbg);color:var(--fg);border:1px solid var(--border);border-radius:4px;padding:.15em .3em}\n"
"@media print{header nav,#prt,#help,#logout,#lang,#theme,aside,#hmodal,#zbar{display:none!important}#wrap{flex:1 1 100%}}\n"
"#hbody{font-size:.93em;line-height:1.5}#hbody h2{margin:.2em 0 .6em}#hbody h3{color:var(--accent);margin:1em 0 .3em;font-size:1em}\n"
"#hbody li{margin:.15em 0}#hbody ul,#hbody ol{margin:.2em 0 .2em 1.2em;padding:0}\n"
"</style></head><body>\n"
"<header><b>Polar Doctor</b><small id='fn'></small>\n"
"<nav><button data-v='diag' class='on' data-i18n='tabdiag'>Diagramme</button><button data-v='data' data-i18n='tabdata'>Données</button><button data-v='vmg' data-i18n='tabvmg'>VMG</button><button data-v='cfg' data-i18n='tabcfg'>Bateau</button></nav>\n"
"<span style='margin-left:auto;display:flex;gap:.5em'>"
"<button id='logout' class='hbtn' title='Déconnexion' style='display:none'>⏻</button>"
"<button id='help' class='hbtn' title='Aide'>?</button>"
"<button id='prt' class='hbtn' title='Imprimer / PDF'>⎙</button>"
"<button id='lang' class='hbtn'></button><button id='theme' class='hbtn'></button></span></header>\n"
"<main id='mdiag'>\n"
"<div id='wrap'><canvas id='cv'></canvas><div id='zbar'><button class='hbtn' id='zin' data-i18n-ti='zin'>+</button><button class='hbtn' id='zout' data-i18n-ti='zout'>−</button><button class='hbtn' id='zrst' data-i18n-ti='zrst'>1:1</button></div></div>\n"
"<aside>\n"
"<div class='card'><h3 data-i18n='boat'>Bateau</h3>\n"
"<div id='bname' style='font-size:.9em;margin-bottom:.3em'></div>\n"
"<select id='polsel'></select>\n"
"<label id='cmpbox' style='margin-top:.4em;display:none'><span data-i18n='cmpwith'>Comparer avec</span> <select id='cmpsel'></select></label>\n"
"<label style='margin-top:.4em'><span data-i18n='recent'>Récents</span> <select id='recsel'></select></label>\n"
"<input id='bfolder' data-i18n-ph='phfolder' placeholder='~/chemin/dossier' style='width:100%;margin-top:.3em;background:var(--inbg);color:var(--fg);border:1px solid var(--border);border-radius:4px;padding:.15em .3em'>\n"
"<div style='margin-top:.3em;display:flex;gap:.3em;align-items:center'>"
"<button class='hbtn' id='btnOpen' data-i18n='open1'>Ouvrir</button>"
"<input id='bnewname' data-i18n-ph='phname' placeholder='Nom' style='width:6em;background:var(--inbg);color:var(--fg);border:1px solid var(--border);border-radius:4px;padding:.15em .3em'>"
"<button class='hbtn' id='btnNew' data-i18n='new1'>Nouveau</button></div>\n"
"<div id='bmsg' style='font-size:.8em;color:var(--muted);margin-top:.2em'></div></div>\n"
"<div class='card'><h3 data-i18n='range'>Plage TWS</h3>\n"
"<label><span data-i18n='from'>De</span> <select id='from'></select></label>\n"
"<label><span data-i18n='to'>à</span> <select id='to'></select></label></div>\n"
"<div class='card'><h3 data-i18n='dyn'>Mode dynamique</h3>\n"
"<label><input type=checkbox id='dyn'> <span data-i18n='dyn_on'>Activer</span></label>\n"
"<label><span data-i18n='tws1'>TWS</span> <input type=number id='dtws' value='10' min='0' step='0.5' style='width:5em'> <span data-i18n='kn'>nœuds</span></label>\n"
"<div id='read' style='font-size:.85em;margin-top:.4em'></div></div>\n"
"<div class='card'><h3 data-i18n='live'>Live</h3>\n"
"<label><span data-i18n='source'>Source</span> <select id='lvsrc'><option value='udp'>UDP (0183 / N2K)</option><option value='tcp'>TCP (0183 / N2K)</option><option value='vdr'>VDR qtVlm</option><option value='ngx'>Actisense NGX-1 (série)</option></select></label>\n"
"<label><input id='lvaddr' value='10110' style='width:9em' title='UDP: port · TCP: hôte:port · VDR: chemin .db · NGX-1: port série[@débit]'></label>\n"
"<button class='hbtn' id='lvbtn' data-i18n='start'>Démarrer</button> <button class='hbtn' id='lvmot' data-i18n='moteur'>Moteur</button>\n"
"<div id='lvstate' style='margin-top:.4em;display:none'>\n"
"<label><span data-i18n='main1'>GV</span> <select id='lvmain'></select></label>\n"
"<label><span data-i18n='head1'>Voile av.</span> <select id='lvhead'></select></label>\n"
"<label><span data-i18n='sea1'>Mer</span> <select id='lvsea'></select></label></div>\n"
"<div id='lvinfo' style='font-size:.85em;margin-top:.3em'></div></div>\n"
"<div class='card'><h3 data-i18n='legend'>Légende (TWS)</h3><div id='leg' class='lg'></div></div>\n"
"<div class='card'><small id='info'></small></div>\n"
"</aside></main>\n"
"<div id='mdata' style='display:none;padding:1em'>\n"
"<div style='margin-bottom:.6em'><button class='hbtn' id='btnSave' data-i18n='save1'>Enregistrer</button> "
"<button class='hbtn' id='btnAddTwa' data-i18n='addtwa'>+ TWA</button> "
"<button class='hbtn' id='btnAddTws' data-i18n='addtws'>+ TWS</button> "
"<button class='hbtn' id='btnFair' data-i18n='fair1'>Combler les creux</button> <span id='dipmsg' style='font-size:.85em;color:#d98a00'></span> "
"<span id='dmsg' style='font-size:.85em;color:var(--muted)'></span> <span id='cmpnote' style='font-size:.85em;color:var(--muted)'></span></div>\n"
"<div id='impbox' style='margin:.2em 0 .8em;padding:.5em;border:1px solid var(--border);border-radius:6px'>\n"
"<b data-i18n='import'>Import fichiers</b><br>\n"
"<label class='hbtn' style='display:inline-block;margin:.3em 0'><input type=file id='impfiles' multiple style='display:none'><span data-i18n='pick'>Choisir des fichiers…</span></label> <span id='imphint' data-i18n='dropfiles' style='font-size:.85em;color:var(--muted)'>ou déposez-les ici</span><span id='implist' style='font-size:.85em;color:var(--muted)'></span>\n"
"<textarea id='imppaths' rows='2' data-i18n-ph='phpaths' placeholder='~/chemin/nav.nmea (un par ligne)' style='width:100%;background:var(--inbg);color:var(--fg);border:1px solid var(--border);border-radius:4px'></textarea>\n"
"<button class='hbtn' id='btnCreate' data-i18n='create1'>Créer</button> <button class='hbtn' id='btnUpdate' data-i18n='update1'>Mettre à jour</button> <label class=sl style='margin-left:.6em'>Percentile <select id='pctsel'></select></label> <label class=sl style='margin-left:.6em'><span data-i18n='mincell'>Durée min. par case</span> <select id='minsel'></select></label> <span id='impmsg' style='font-size:.85em;color:var(--muted)'></span></div>\n"
"<div id='dtable' style='overflow:auto'></div></div>\n"
"<div id='mvmg' style='display:none;padding:1em'><div id='vmgtable' style='overflow:auto'></div></div>\n"
"<div id='mcfg' style='display:none;padding:1em;max-width:900px'>\n"
"<div style='margin-bottom:.6em'><button class='hbtn' id='btnCfgSave' data-i18n='save1'>Enregistrer</button> "
"<button class='hbtn' id='btnAddPolar' data-i18n='addpolar'>+ Polaire</button> "
"<span id='cfgmsg' style='font-size:.85em;color:var(--muted)'></span></div>\n"
"<div id='cfgform'></div></div>\n"
"<div id='hmodal' style='display:none;position:fixed;inset:0;background:rgba(0,0,0,.55);z-index:20'>\n"
"<div style='max-width:820px;margin:3vh auto;background:var(--panel);border:1px solid var(--border);border-radius:10px;padding:1em 1.4em;max-height:94vh;overflow:auto'>\n"
"<button class='hbtn' id='hclose' style='float:right'>✕</button><div id='hbody'></div></div></div>\n"
"<script>\n"
"const _fetch=window.fetch;window.fetch=async(...a)=>{const r=await _fetch(...a);if(r.status===401)location.href='/';return r;};\n"  /* session expirée -> connexion */
"let lang=localStorage.getItem('lang')||((navigator.language||'fr').toLowerCase().startsWith('fr')?'fr':'en');\n"
"let theme=localStorage.getItem('theme')||((window.matchMedia&&matchMedia('(prefers-color-scheme: light)').matches)?'light':'dark');\n"
"const L={fr:{down:'connexion perdue, reconnexion automatique en cours (%s s)',engman:'bouton Moteur enfoncé : points ignorés',asksail:'GV / voile d’avant / mer à indiquer',cfgunsaved:'mesures d’une polaire retirée ou renommée impossibles à écrire, configuration inchangée',silent:'aucune donnée reçue depuis %s s',conflict:'La polaire %n a changé depuis son affichage (capture live, import ou autre appareil). L’écraser avec ce tableau ?',dupname:'deux polaires portent le même nom',zin:'Zoom avant (molette, pincement)',zout:'Zoom arrière',zrst:'Diagramme entier (double-clic)',zoom:'zoom',boat:'Bateau',range:'Plage TWS',from:'De',to:'à',legend:'Légende (TWS)',kn:'nœuds',empty:'Aucune polaire chargée.',max:'Vitesse max',dyn:'Mode dynamique',dyn_on:'Activer',tws1:'TWS',live:'Live',source:'Source',start:'Démarrer',stop:'Arrêter',moteur:'Moteur',main1:'GV',head1:'Voile av.',sea1:'Mer',tabdiag:'Diagramme',tabdata:'Données',save1:'Enregistrer',addtwa:'+ TWA',addtws:'+ TWS',import:'Import fichiers',create1:'Créer',update1:'Mettre à jour',tabvmg:'VMG',vmgup:'Près',vmgdn:'Portant',recent:'Récents',open1:'Ouvrir',new1:'Nouveau',tabcfg:'Bateau',addpolar:'+ Polaire',cfgname:'Nom',charge1:'Charge',polars1:'Polaires',orphan:'Absent de l’inventaire — décochez pour le retirer',orphhint:'⚠ En orange : critères absents de l’inventaire. Décochez-les pour les retirer, ou ajoutez-les à l’inventaire.',nomatch:'l’état (GV / voile d’avant / mer) ne correspond pas aux critères de la polaire affichée',nmatch1:'— les points vont dans %n autre(s) polaire(s)',firstmin:'premier point après une minute tenue',mincell:'Durée min. par case',fair1:'Combler les creux',dips:'%n creux (en orange)',fairdone:'%n creux comblés — vérifiez puis Enregistrer',engauto:'moteur détecté (%r tr/min) : points ignorés',anemo:'Anémomètre',windh:'Hauteur au-dessus de l’eau',windexp:'exposant',windhint:'0 = pas de correction. Sinon, le vent mesuré est ramené à 10 m, la hauteur de référence des polaires ORC et des fichiers GRIB : V10 = V × (10 / h)^a, la formule d’Expedition. L’exposant a vaut 0,11 par défaut (mesuré sur mer, NOAA) ; Expedition indique 0,11 à 0,14. À laisser à 0 si vos instruments donnent déjà le vent à 10 m, ou si la polaire a été apprise sans correction.',cellsum:'cases : %m mesurées, %k reprises, %f interpolées, %e vides',sides:'tribord − bâbord : %m nœud en médiane sur %n cases comparables (%b à plus de 0,5 nœud ; pire : %w)',typical:'typique',unread:'%n fichier(s) illisible(s) ou absent(s)',phfolder:'~/chemin/dossier',phname:'Nom',phpaths:'ou chemins sur le serveur, un par ligne : ~/nav/log.nmea',nfich:'fich.',pick:'Choisir des fichiers…',files:'%n fichier(s), %s : ',sending:'Envoi %i/%n : %f',upfail:'envoi impossible',upbig:'plus de 1 Gio',dropfiles:'ou déposez-les ici',cmpwith:'Comparer avec',cmpleg:'trait plein : %a · tirets : %b',cmpnote:'Sous les cases : écart avec %b à partir de 0,05 nœud (vert : %a plus rapide, rouge : plus lent).',nomatchimp:'aucune polaire du bateau ne correspond aux voiles/mer des fichiers',badname:'nom de polaire inutilisable comme nom de fichier',exists:'dossier existant ouvert, sa config est conservée',pctown:'Percentile propre à cette polaire (onglet Bateau)',pctglobal:'celui de l’onglet Données',pcthint:'Percentile : P90 = la vitesse atteignable, bien réglé ; P65 = polaire typique, la vitesse dépassée un tiers du temps, plus proche d’une croisière ordinaire pour un routage. Deux polaires aux mêmes critères apprennent ensemble en live, chacune à son percentile.'},\n"
"en:{down:'connection lost, reconnecting automatically (%s s)',engman:'Engine button on: points ignored',asksail:'main / headsail / sea to be set',cfgunsaved:'measurements of a removed or renamed polar cannot be written, configuration unchanged',silent:'no data received for %s s',conflict:'Polar %n has changed since it was displayed (live capture, import or another device). Overwrite it with this table?',dupname:'two polars have the same name',zin:'Zoom in (mouse wheel, pinch)',zout:'Zoom out',zrst:'Whole diagram (double-click)',zoom:'zoom',boat:'Boat',range:'TWS range',from:'From',to:'to',legend:'Legend (TWS)',kn:'knots',empty:'No polar loaded.',max:'Max speed',dyn:'Dynamic mode',dyn_on:'Enable',tws1:'TWS',live:'Live',source:'Source',start:'Start',stop:'Stop',moteur:'Engine',main1:'Main',head1:'Headsail',sea1:'Sea',tabdiag:'Diagram',tabdata:'Data',save1:'Save',addtwa:'+ TWA',addtws:'+ TWS',import:'Import files',create1:'Create',update1:'Update',tabvmg:'VMG',vmgup:'Upwind',vmgdn:'Downwind',recent:'Recent',open1:'Open',new1:'New',tabcfg:'Boat',addpolar:'+ Polar',cfgname:'Name',charge1:'Charge',polars1:'Polars',orphan:'Not in the inventory — uncheck to remove it',orphhint:'⚠ In orange: criteria not in the inventory. Uncheck them to remove them, or add them to the inventory.',nomatch:'the state (main / headsail / sea) does not match the displayed polar’s criteria',nmatch1:'— points go to %n other polar(s)',firstmin:'first point after one steady minute',mincell:'Min. time per cell',fair1:'Fill dips',dips:'%n dips (orange)',fairdone:'%n dips filled — check, then Save',engauto:'engine detected (%r rpm): points ignored',anemo:'Anemometer',windh:'Height above water',windexp:'exponent',windhint:'0 = no correction. Otherwise measured wind is brought down to 10 m, the reference height of ORC polars and GRIB files: V10 = V × (10 / h)^a, the Expedition formula. The exponent a defaults to 0.11 (measured over the sea, NOAA); Expedition gives 0.11 to 0.14. Leave at 0 if your instruments already output 10 m wind, or if the polar was learned without correction.',cellsum:'cells: %m measured, %k kept, %f interpolated, %e empty',sides:'starboard − port: %m kn median over %n comparable cells (%b above 0.5 kn; worst: %w)',typical:'typical',unread:'%n unreadable or missing file(s)',phfolder:'~/path/folder',phname:'Name',phpaths:'or paths on the server, one per line: ~/nav/log.nmea',nfich:'files',pick:'Choose files…',files:'%n file(s), %s: ',sending:'Uploading %i/%n: %f',upfail:'upload failed',upbig:'over 1 GiB',dropfiles:'or drop them here',cmpwith:'Compare with',cmpleg:'solid: %a · dashed: %b',cmpnote:'Under the cells: difference with %b from 0.05 knot (green: %a faster, red: slower).',nomatchimp:'no boat polar matches the sails/sea of these files',badname:'polar name not usable as a file name',exists:'existing folder opened, its config is kept',pctown:'This polar’s own percentile (Boat tab)',pctglobal:'the Data tab one',pcthint:'Percentile: P90 = achievable speed, well trimmed; P65 = typical polar, the speed exceeded a third of the time, closer to everyday cruising for routing. Two polars with the same criteria learn together in live mode, each at its own percentile.'}};\n"
"const T=k=>(L[lang]&&L[lang][k]!=null)?L[lang][k]:k;\n"
"function i18n(){document.querySelectorAll('[data-i18n]').forEach(e=>e.textContent=T(e.dataset.i18n));document.querySelectorAll('[data-i18n-ph]').forEach(e=>e.placeholder=T(e.dataset.i18nPh));document.querySelectorAll('[data-i18n-ti]').forEach(e=>e.title=T(e.dataset.i18nTi));document.documentElement.lang=lang;}\n"
"const $=s=>document.querySelector(s);\n"
"const num=v=>Math.max(0,parseFloat(String(v).replace(',','.'))||0);\n"  /* « 5,8 » accepté */
"let P=null,DIRTY=false;\n"
"const PAL=['rgb(51,102,255)','rgb(0,204,0)','rgb(230,217,0)','rgb(255,0,255)','rgb(255,128,102)','rgb(166,166,166)','rgb(255,140,0)','rgb(102,153,255)','rgb(255,102,179)','rgb(153,153,51)','rgb(102,255,128)','rgb(0,204,204)'];\n"  /* palette GTK tws_palette_color */
"function col(i){return PAL[((i%12)+12)%12];}\n"
"function hermAt(P,k,a){const h=P[k+1][0]-P[k][0],t=(a-P[k][0])/h,t2=t*t,t3=t2*t;\n"  /* = polar_curve_bsp (polar_data.c) : Hermite cubique, nœuds [TWA, BSP, pente PCHIP] */
" return (2*t3-3*t2+1)*P[k][1]+(t3-2*t2+t)*h*P[k][2]+(-2*t3+3*t2)*P[k+1][1]+(t3-t2)*h*P[k+1][2];}\n"
"function drawCurve(x,c,px,base){const P=c.pts,A=[];\n"  /* pas ≤ 1°, a_up/a_dn insérés : couleur TWS sur la plage VMG utile, rouge au-delà */
" for(let k=0;k<P.length-1;k++){const a0=P[k][0],a1=P[k+1][0],N=Math.max(2,Math.ceil(a1-a0));for(let i=0;i<N;i++)A.push([a0+(a1-a0)*i/N,k]);}\n"
" A.push([P[P.length-1][0],P.length-2]);\n"
" [c.a_up,c.a_dn].forEach(a=>{for(let i=0;i<A.length-1;i++)if(a>A[i][0]&&a<A[i+1][0]){A.splice(i+1,0,[a,A[i][1]]);break;}});\n"
" let cur=null;for(let i=0;i<A.length-1;i++){const a0=A[i][0],a1=A[i+1][0],m=(a0+a1)/2,col=(m>=c.a_up&&m<=c.a_dn)?base:'#e00';\n"
"  if(col!==cur){if(cur)x.stroke();x.strokeStyle=cur=col;x.beginPath();const q=px(a0,hermAt(P,A[i][1],a0));x.moveTo(q[0],q[1]);}\n"
"  const q=px(a1,hermAt(P,A[i+1][1],a1));x.lineTo(q[0],q[1]);}\n"
" if(cur)x.stroke();}\n"
"function opt(sel,arr,val){sel.innerHTML=arr.map((v,i)=>'<option value='+i+(i===val?' selected':'')+'>'+v+' '+T('kn')+'</option>').join('');}\n"
"function shownIdx(){let a=+$('#from').value,b=+$('#to').value;if(a>b){const t=a;a=b;b=t;}const r=[];for(let i=a;i<=b;i++)r.push(i);return r;}\n"
"let DYN=null,CUR=null,LIVE=null,liveTimer=null,G={cx:0,cy:0,R:0,top:1};\n"
"let Z={k:1,x:0,y:0};\n"  /* zoom ×k ; (x, y) = point (en nœuds, repère du pôle) placé à la position du pôle sans zoom : ancré dans les données */
"let BOATP=[],BOATCUR=-1,CMPN='',CMP=null,CMPD=null;\n"  /* comparaison : polaire du bateau superposée en tirets */
"function cmpCurve(t){return CMP&&CMP.curves.find(c=>c.tws===t);}\n"
"function cmpVal(a,t){if(!CMP)return 0;const i=CMP.twa.indexOf(a),k=CMP.tws.indexOf(t);return i>=0&&k>=0?CMP.grid[i][k]:0;}\n"
"function drawPlain(x,c,px,color){const P=c.pts;x.strokeStyle=color;x.beginPath();let f=1;\n"
" for(let k=0;k<P.length-1;k++){const a0=P[k][0],a1=P[k+1][0],N=Math.max(2,Math.ceil(a1-a0));for(let i=(k?1:0);i<=N;i++){const a=a0+(a1-a0)*i/N,q=px(a,hermAt(P,k,a));f?x.moveTo(q[0],q[1]):x.lineTo(q[0],q[1]);f=0;}}\n"
" x.stroke();}\n"
"function fillCmp(){const o=BOATP.map((p,i)=>i===BOATCUR?'':'<option value=\"'+esc(p)+'\"'+(p===CMPN?' selected':'')+'>'+esc(p)+'</option>').join('');\n"
" if(CMPN&&(BOATP.indexOf(CMPN)<0||BOATP.indexOf(CMPN)===BOATCUR))CMPN='';\n"
" $('#cmpsel').innerHTML='<option value=\"\">—</option>'+o;$('#cmpsel').value=CMPN;$('#cmpbox').style.display=BOATP.length>1?'':'none';}\n"
"async function loadCmp(){CMP=null;CMPD=null;const i=BOATP.indexOf(CMPN);\n"
" if(CMPN&&i>=0&&i!==BOATCUR){try{const d=await fetch('/api/compare?i='+i).then(r=>r.json());if(d.ok)CMP=d;}catch(e){}}\n"
" if(CMP&&$('#dyn').checked)await loadDynCmp();}\n"
"async function loadDynCmp(){CMPD=null;const i=BOATP.indexOf(CMPN),v=parseFloat($('#dtws').value)||0;\n"
" if(CMP&&i>=0){try{CMPD=await fetch('/api/curve?tws='+v+'&i='+i).then(r=>r.json());}catch(e){}}}\n"
"function curveAt(c,twa){const P=c.pts;if(!P||!P.length||twa<P[0][0]||twa>P[P.length-1][0])return 0;if(P.length===1)return P[0][1];\n"  /* BSP de la courbe tracée sous l'angle twa, 0 hors des nœuds (= polar_curve_bsp) */
" for(let k=0;k<P.length-1;k++)if(twa<=P[k+1][0])return hermAt(P,k,twa);return 0;}\n"
"function draw(){const c=$('#cv'),x=c.getContext('2d');const W=c.width=c.clientWidth,H=c.height=c.clientHeight;\n"
" const cs=getComputedStyle(document.body),bd=cs.getPropertyValue('--border'),mu=cs.getPropertyValue('--muted');\n"
" x.clearRect(0,0,W,H);if(!P||!P.tws.length){x.fillStyle=mu;x.fillText(T('empty'),20,30);return;}\n"
" const dyn=$('#dyn').checked&&DYN;\n"
" const liveOn=LIVE&&LIVE.on&&LIVE.curves&&LIVE.curves.length;\n"
" let items;\n"
" if(dyn)items=[{c:DYN,color:'rgb(0,204,0)',tws:DYN.tws}];\n"
" else if(liveOn)items=LIVE.curves.map((c,i)=>({c:c,color:col(i),tws:LIVE.tws[i]}));\n"
" else items=shownIdx().map(s=>({c:P.curves[s],color:col(s),tws:P.tws[s]})).filter(o=>o.c);\n"
" const cmps=liveOn?[]:dyn?(CMPD&&CMPD.pts&&CMPD.pts.length>1?[{c:CMPD,color:mu}]:[]):items.map(it=>({c:cmpCurve(it.tws),color:it.color})).filter(o=>o.c&&o.c.pts.length>1);\n"
" let mx=0;for(const it of items.concat(cmps))for(const q of it.c.pts)mx=Math.max(mx,q[1]);\n"
" if(LIVE&&LIVE.pts){for(const q of LIVE.pts)mx=Math.max(mx,q[1]);if(LIVE.cur)mx=Math.max(mx,LIVE.cur[1]);}if(mx<=0)mx=1;\n"
" const ring=2;const top=Math.max(ring,Math.ceil(mx/ring)*ring);\n"  /* cercles tous les 2 nœuds */
" const bx=W*0.14,by=H*0.5,R=Math.min(H*0.46,W*0.82),s0=R/top,s=s0*Z.k,cx=bx-s*Z.x,cy=by+s*Z.y;\n"  /* (cx, cy) = pôle à l'écran */
" G={cx:cx,cy:cy,R:R,top:top,s:s,s0:s0,bx:bx,by:by,W:W,H:H};const zm=Z.k>1;c.classList.toggle('zoomed',zm);$('#zrst').style.display=zm?'':'none';\n"
" const px=(twa,bsp)=>[cx+s*bsp*Math.sin(twa*Math.PI/180),cy-s*bsp*Math.cos(twa*Math.PI/180)];\n"
" x.strokeStyle=bd;x.fillStyle=mu;x.font='12px system-ui';x.textAlign='left';\n"
" let rs=ring;if(zm)for(const r of [0.5,1])if(s*r>=40){rs=r;break;}\n"  /* zoomé : cercles plus serrés (≥ 40 px) */
" const la=zm?Math.max(0,Math.min(180,Math.atan2(W/2-cx,cy-H/2)*180/Math.PI)):0;\n"  /* zoomé : graduations le long du rayon qui passe par le centre de la vue */
" for(let r=rs;r<=top+0.001;r+=rs){x.beginPath();for(let t=0;t<=180;t+=zm?0.5:2){const p=px(t,r);t===0?x.moveTo(p[0],p[1]):x.lineTo(p[0],p[1]);}x.stroke();const lp=px(la,r);x.fillText(Number.isInteger(r)?r:r.toFixed(1),lp[0]+3,lp[1]+3);}\n"
" const edge=t=>{const d=[Math.sin(t*Math.PI/180),-Math.cos(t*Math.PI/180)],o=[cx,cy],lim=[W,H];let lo=0,hi=s*top*1.06;\n"  /* zoomé : étiquette d'angle au bord de la vue */
"  for(let i=0;i<2;i++){if(Math.abs(d[i])<1e-9){if(o[i]<16||o[i]>lim[i]-16)return null;continue;}let a=(16-o[i])/d[i],b=(lim[i]-16-o[i])/d[i];if(a>b){const q=a;a=b;b=q;}lo=Math.max(lo,a);hi=Math.min(hi,b);}\n"
"  return lo<=hi?[o[0]+d[0]*hi,o[1]+d[1]*hi]:null;};\n"
" const lab=[];\n"  /* zoomé : pas d'étiquette sous les boutons ni à moins de 34 px d'une autre (rayons qui convergent vers le pôle) */
" for(let t=0;t<=180;t+=Z.k>=3?5:15){x.beginPath();x.moveTo(cx,cy);const p=px(t,top);x.lineTo(p[0],p[1]);x.stroke();const lp=zm?edge(t):px(t,top*1.06);\n"
"  if(lp&&(!zm||(!(lp[0]>W-150&&lp[1]<60)&&lab.every(q=>Math.hypot(q[0]-lp[0],q[1]-lp[1])>34)))){x.fillText(t+'°',lp[0]-6,lp[1]);lab.push(lp);}}\n"
" x.lineWidth=1.6;x.setLineDash([7,5]);cmps.forEach(o=>drawPlain(x,o.c,px,o.color));x.setLineDash([]);\n"
" x.lineWidth=2;items.forEach(it=>{if(it.c.pts.length<2)return;drawCurve(x,it.c,px,it.color);});x.lineWidth=1;\n"
" if(LIVE&&LIVE.pts){x.fillStyle='rgba(140,140,140,.55)';for(const q of LIVE.pts){const p=px(q[0],q[1]);x.beginPath();x.arc(p[0],p[1],2,0,7);x.fill();}\n"
"  if(LIVE.cur&&LIVE.cur[1]>0){const p=px(LIVE.cur[0],LIVE.cur[1]);x.fillStyle='#e00';x.beginPath();x.arc(p[0],p[1],4.5,0,7);x.fill();}}\n"
" if(dyn&&CUR){const bs=CUR.bs,tr=CUR.twa*Math.PI/180,tws=DYN.tws;\n"
"  const aws=Math.sqrt(bs*bs+tws*tws+2*bs*tws*Math.cos(tr)),awa=Math.atan2(tws*Math.sin(tr),bs+tws*Math.cos(tr))*180/Math.PI,vmg=bs*Math.cos(tr);\n"
"  const p=px(CUR.twa,bs);x.strokeStyle='#1f6feb';x.lineWidth=1.5;x.beginPath();x.moveTo(cx,cy);x.lineTo(p[0],p[1]);x.stroke();x.fillStyle='#1f6feb';x.beginPath();x.arc(p[0],p[1],3,0,7);x.fill();x.lineWidth=1;\n"
"  $('#read').innerHTML='TWA <b>'+CUR.twa+'°</b> · AWA '+awa.toFixed(0)+'° · AWS '+aws.toFixed(1)+' · BS <b>'+bs.toFixed(2)+'</b>'+(CMPD&&CMPD.pts&&CMPD.pts.length>1?' ('+esc(CMP.name)+' '+curveAt(CMPD,CUR.twa).toFixed(2)+')':'')+' · VMG '+vmg.toFixed(2);}\n"
" else if(dyn)$('#read').textContent='';\n"
" $('#leg').innerHTML=items.map(it=>'<div><span class=sw style=\"background:'+it.color+'\"></span>'+it.tws+' '+T('kn')+'</div>').join('')\n"
"  +(cmps.length?'<div style=\"margin-top:.4em\">'+esc(T('cmpleg').replace('%a',BOATP[BOATCUR]||'').replace('%b',CMP.name))+'</div>':'');\n"
" $('#info').textContent=T('max')+' : '+mx.toFixed(2)+' '+T('kn')+(zm?' · '+T('zoom')+' ×'+(Z.k<10?Z.k.toFixed(1):Math.round(Z.k)):'');\n"
"}\n"
"async function load(){const o=P,oi=+$('#from').value,oj=+$('#to').value;try{const r=await fetch('/api/polar');P=await r.json();}catch(e){P=null;}DIRTY=false;loadPct();await loadCmp();\n"
" $('#fn').textContent=P&&P.filename?(' — '+P.filename):'';\n"
" if(P&&P.tws.length){let a=0,b=P.tws.length-1;\n"
"  if(o&&o.tws&&o.name===P.name){const i=P.tws.indexOf(o.tws[oi]),j=P.tws.indexOf(o.tws[oj]);if(oi>0&&i>=0)a=i;if(oj<o.tws.length-1&&j>=0)b=j;}\n"  /* même polaire relue : plage de vents choisie gardée */
"  opt($('#from'),P.tws,a);opt($('#to'),P.tws,b);}if($('#dyn').checked)await loadDyn();else draw();}\n"
"$('#from').onchange=draw;$('#to').onchange=draw;addEventListener('resize',draw);\n"
"async function loadBoat(){try{const b=await fetch('/api/boat').then(r=>r.json());\n"
" $('#bname').textContent=b.name||'';\n"
" $('#polsel').innerHTML=(b.polars||[]).map((p,i)=>'<option value='+i+(i===b.current?' selected':'')+'>'+esc(p)+'</option>').join('');\n"
" $('#polsel').style.display=(b.polars&&b.polars.length>1)?'':'none';\n"
" BOATP=b.polars||[];BOATCUR=b.current;fillCmp();\n"
" const inv=(b.mains&&b.mains.length)||(b.heads&&b.heads.length)||(b.seas&&b.seas.length);\n"
" $('#lvstate').style.display=inv?'':'none';\n"
" const fillSel=(id,arr,cur)=>{$(id).innerHTML='<option value=\"\">—</option>'+(arr||[]).map(v=>'<option'+(v===cur?' selected':'')+'>'+esc(v)+'</option>').join('');};\n"
" if(inv){fillSel('#lvmain',b.mains,b.cur_main);fillSel('#lvhead',b.heads,b.cur_head);fillSel('#lvsea',b.seas,b.cur_sea);}\n"
" }catch(e){}}\n"
"async function loadBoats(){try{const b=await fetch('/api/boats').then(r=>r.json());const rec=b.recent||[];\n"
" $('#recsel').innerHTML='<option value=\"\">—</option>'+rec.map(p=>'<option value=\"'+esc(p)+'\"'+(p===b.current?' selected':'')+'>'+esc(p.split(/[\\\\/]/).filter(Boolean).pop()||p)+'</option>').join('');\n"
" if(b.current)$('#bfolder').value=b.current;$('#logout').style.display=b.auth?'':'none';}catch(e){}}\n"
"async function openBoat(f){if(!f)return;$('#bmsg').textContent='…';\n"
" const r=await fetch('/api/open?folder='+encodeURIComponent(f));\n"
" if(r.ok){$('#bmsg').textContent='';await loadBoats();await loadBoat();await load();renderTable();}else $('#bmsg').textContent='✗';}\n"
"$('#recsel').onchange=e=>{if(e.target.value)openBoat(e.target.value);};\n"
"$('#btnOpen').onclick=()=>openBoat($('#bfolder').value.trim());\n"
"$('#btnNew').onclick=async()=>{const f=$('#bfolder').value.trim(),nm=$('#bnewname').value.trim();if(!f)return;$('#bmsg').textContent='…';\n"
" const r=await fetch('/api/newboat?folder='+encodeURIComponent(f)+'&name='+encodeURIComponent(nm));const d=await r.json().catch(()=>({}));\n"
" if(d.ok){$('#bmsg').textContent='✓'+(d.existing?' '+T('exists'):'');await loadBoats();await loadBoat();await load();renderTable();}else $('#bmsg').textContent='✗';};\n"
"$('#cmpsel').onchange=async()=>{CMPN=$('#cmpsel').value;await loadCmp();draw();};\n"
"$('#polsel').onchange=async e=>{await fetch('/api/select?i='+e.target.value);BOATCUR=+e.target.value;fillCmp();await load();if($('#lvbtn').dataset.on==='1')pollLive();};\n"
"async function loadDyn(){const v=parseFloat($('#dtws').value)||0;try{const r=await fetch('/api/curve?tws='+v);DYN=await r.json();}catch(e){DYN=null;}await loadDynCmp();CUR=null;draw();}\n"
"$('#dyn').onchange=()=>{if($('#dyn').checked)loadDyn();else{DYN=null;CUR=null;draw();}};\n"
"$('#dtws').onchange=()=>{if($('#dyn').checked)loadDyn();};\n"
"$('#cv').addEventListener('mousemove',e=>{if(!($('#dyn').checked&&DYN))return;const r=e.target.getBoundingClientRect();\n"
" const dx=(e.clientX-r.left)-G.cx,dy=G.cy-(e.clientY-r.top);let twa=Math.atan2(dx,dy)*180/Math.PI;twa=Math.max(0,Math.min(180,Math.round(twa)));\n"
" CUR={twa:twa,bs:curveAt(DYN,twa)};draw();});\n"
"$('#cv').addEventListener('mouseleave',()=>{if(CUR){CUR=null;draw();}});\n"
"function zClamp(){if(Z.k<=1.0001){Z={k:1,x:0,y:0};return;}const t=G.top,s=G.s0*Z.k;\n"  /* le centre de la vue reste sur la polaire */
" const xc=Math.max(-0.2*t,Math.min(1.2*t,Z.x+(G.W/2-G.bx)/s)),yc=Math.max(-1.2*t,Math.min(1.2*t,Z.y+(G.by-G.H/2)/s));Z.x=xc-(G.W/2-G.bx)/s;Z.y=yc-(G.by-G.H/2)/s;}\n"
"function zoomAt(mx,my,f){if(!G.s0)return;const k=Math.max(1,Math.min(30,Z.k*f)),dx=(mx-G.cx)/G.s,dy=(G.cy-my)/G.s,s2=G.s0*k;\n"  /* le point sous le curseur ne bouge pas */
" Z={k:k,x:dx-(mx-G.bx)/s2,y:dy+(my-G.by)/s2};zClamp();draw();}\n"
"function zPan(ddx,ddy){if(Z.k<=1||!G.s)return;Z.x-=ddx/G.s;Z.y+=ddy/G.s;zClamp();draw();}\n"
"$('#cv').addEventListener('wheel',e=>{e.preventDefault();const r=e.target.getBoundingClientRect();zoomAt(e.clientX-r.left,e.clientY-r.top,Math.exp(-e.deltaY*(e.deltaMode?0.05:0.0015)));},{passive:false});\n"
"$('#cv').addEventListener('dblclick',()=>{Z={k:1,x:0,y:0};draw();});\n"
"$('#zin').onclick=()=>zoomAt(G.W/2,G.H/2,1.5);$('#zout').onclick=()=>zoomAt(G.W/2,G.H/2,1/1.5);$('#zrst').onclick=()=>{Z={k:1,x:0,y:0};draw();};\n"
"const PTR=new Map();let PIN=null;\n"  /* glisser (souris, 1 doigt) = déplacer ; 2 doigts = pincer */
"$('#cv').addEventListener('pointerdown',e=>{if(e.pointerType==='mouse'&&e.button!==0)return;PTR.set(e.pointerId,[e.clientX,e.clientY]);\n"
" if(PTR.size===2){const [a,b]=[...PTR.values()];PIN={d:Math.hypot(a[0]-b[0],a[1]-b[1]),m:[(a[0]+b[0])/2,(a[1]+b[1])/2]};}\n"
" if(Z.k>1||PTR.size===2)try{e.target.setPointerCapture(e.pointerId);}catch(_){}});\n"
"$('#cv').addEventListener('pointermove',e=>{const pv=PTR.get(e.pointerId);if(!pv)return;if(e.pointerType==='mouse'&&!e.buttons){PTR.delete(e.pointerId);return;}const cu=[e.clientX,e.clientY];PTR.set(e.pointerId,cu);\n"
" if(PTR.size===1){zPan(cu[0]-pv[0],cu[1]-pv[1]);return;}\n"
" if(PTR.size===2&&PIN){const [a,b]=[...PTR.values()],d=Math.hypot(a[0]-b[0],a[1]-b[1]),m=[(a[0]+b[0])/2,(a[1]+b[1])/2],r=e.target.getBoundingClientRect();\n"
"  zPan(m[0]-PIN.m[0],m[1]-PIN.m[1]);if(PIN.d>0&&d>0)zoomAt(m[0]-r.left,m[1]-r.top,d/PIN.d);PIN={d:d,m:m};}});\n"
"const ptrUp=e=>{PTR.delete(e.pointerId);PIN=null;};\n"
"$('#cv').addEventListener('pointerup',ptrUp);$('#cv').addEventListener('pointercancel',ptrUp);\n"
"function startPoll(){if(!liveTimer)liveTimer=setInterval(pollLive,1000);}\n"
"function stopPoll(){if(liveTimer){clearInterval(liveTimer);liveTimer=null;}}\n"
"let STQ=0;\n"  /* numéro de la dernière voilure envoyée : une réponse plus ancienne ne la remplace pas */
"async function pollLive(){const was=LIVE&&LIVE.on,at=LIVE?LIVE.saved_at:0,q=STQ;try{LIVE=await fetch('/api/live').then(r=>r.json());}catch(e){LIVE=null;}\n"
"if(LIVE&&q===STQ)[['#lvmain',LIVE.main],['#lvhead',LIVE.head],['#lvsea',LIVE.sea]].forEach(([s,v])=>{if($(s).value!==v)$(s).value=v;});\n"  /* voilure du serveur : vide après un redémarrage, ou changée sur un autre appareil */
"if(was&&LIVE&&(!LIVE.on||LIVE.saved_at!==at)&&!DIRTY){await loadBoat();await load();renderTable();}\n"  /* enregistrement automatique ou fin de capture (ici, ailleurs, source perdue) : la polaire a changé sur le disque */
" if(LIVE&&LIVE.on){let t='● live · '+LIVE.count+' pts'+(LIVE.saved_at?' · 💾 '+new Date(LIVE.saved_at*1000).toLocaleTimeString([],{hour:'2-digit',minute:'2-digit'}):'')+(LIVE.err?' · ⚠ '+LIVE.err:'')+(LIVE.cur?(' · TWA '+Math.round(LIVE.cur[0])+'° · BS '+LIVE.cur[1].toFixed(2)):'');\n"
"  if(LIVE.down!=null)t+=' · ⚠ '+T('down').replace('%s',LIVE.down);\n"
"  else if(LIVE.silent)t+=' · ⚠ '+T('silent').replace('%s',LIVE.silent);\n"
"  if(LIVE.moteur)t+=' · ⚙ '+T('engman');\n"
"  else if(LIVE.engine&&LIVE.engine.auto)t+=' · ⚙ '+T('engauto').replace('%r',Math.round(LIVE.engine.rpm));\n"
"  else if(!LIVE.count)t+=' · '+T('firstmin');\n"
"  if(LIVE.sides&&LIVE.sides.cells&&Math.abs(LIVE.sides.median)>=0.3)t+=' · ⚠ '+sidesText(LIVE.sides);\n"
"  if(LIVE.routing&&!LIVE.main&&!LIVE.head&&!LIVE.sea&&LIVE.nmatch<LIVE.ndef)t+=' · ⚠ '+T('asksail');\n"
"  else if(LIVE.routing&&!LIVE.dmatch)t+=' · ⚠ '+T('nomatch')+(LIVE.nmatch?(' '+T('nmatch1').replace('%n',LIVE.nmatch)):'');\n"
"  $('#lvinfo').textContent=t;}\n"
" else $('#lvinfo').textContent=(LIVE&&LIVE.err)?('⚠ '+LIVE.err):(LIVE&&LIVE.saved)?('✓ '+LIVE.saved.split(/[\\\\/]/).pop()):'';\n"
" const on=!!(LIVE&&LIVE.on);$('#lvbtn').textContent=on?T('stop'):T('start');$('#lvbtn').dataset.on=on?'1':'';\n"
" const mot=!!(LIVE&&LIVE.moteur);$('#lvmot').dataset.on=mot?'1':'';$('#lvmot').style.background=mot?'var(--active)':'';$('#lvmot').style.color=mot?'#fff':'';\n"
" draw();}\n"
"$('#lvbtn').onclick=async()=>{if($('#lvbtn').dataset.on==='1'){await fetch('/api/live/stop');stopPoll();await pollLive();}\n"
" else{await pollLive();if(LIVE&&LIVE.on){startPoll();return;}\n"  /* déjà lancé depuis un autre appareil : on le rejoint */
"  await fetch('/api/live/start?src='+$('#lvsrc').value+'&addr='+encodeURIComponent($('#lvaddr').value));startPoll();await pollLive();}};\n"
"$('#lvmot').onclick=async()=>{const on=$('#lvmot').dataset.on==='1'?0:1;await fetch('/api/live/moteur?on='+on);await pollLive();};\n"
"$('#lvsrc').onchange=async()=>{const v=$('#lvsrc').value,a=$('#lvaddr');a.placeholder=v==='vdr'?'…/vdrs/vdr.db':'';\n"
" if(v==='vdr'){let d='';try{d=(await fetch('/api/live').then(r=>r.json())).vdr_default||'';}catch(e){}a.value=d;}\n"
" else a.value=v==='ngx'?'" SERIAL_DEFAULT "':'10110';};\n"
"function sendState(){STQ++;fetch('/api/live/state?main='+encodeURIComponent($('#lvmain').value)+'&head='+encodeURIComponent($('#lvhead').value)+'&sea='+encodeURIComponent($('#lvsea').value)).then(()=>{STQ++;pollLive();});}\n"
"$('#lvmain').onchange=sendState;$('#lvhead').onchange=sendState;$('#lvsea').onchange=sendState;\n"
"function renderTable(){if(!P||!P.twa){$('#dtable').innerHTML='';return;}\n"
" let h='<table class=dt><tr><th></th>';\n"
" P.tws.forEach((t,k)=>h+='<th>'+t+'<br><button class=delx data-c='+k+'>✕</button></th>');h+='</tr>';\n"
" P.twa.forEach((a,ai)=>{h+='<tr><th>'+a+'°<br><button class=delx data-r='+ai+'>✕</button></th>';\n"
"  P.tws.forEach((t,k)=>{const v=(P.bsp[ai]&&P.bsp[ai][k]!=null)?+P.bsp[ai][k]:0;h+='<td><input class=dc data-r='+ai+' data-c='+k+' value=\"'+v.toFixed(2)+'\">'+(CMP?'<div class=dlt></div>':'')+'</td>';});h+='</tr>';});\n"
" $('#dtable').innerHTML=h+'</table>';markDips();markCmp();}\n"
"function markCmp(){$('#cmpnote').textContent=CMP?T('cmpnote').replace('%a',BOATP[BOATCUR]||'').replace('%b',CMP.name):'';if(!CMP)return;\n"
" document.querySelectorAll('#dtable input.dc').forEach(e=>{const d=e.nextElementSibling;if(!d)return;const v=num(e.value),c=cmpVal(P.twa[+e.dataset.r],P.tws[+e.dataset.c]);\n"
"  if(v>0&&c>0&&Math.abs(v-c)>=0.05){const x=v-c;d.textContent=(x>0?'+':'')+x.toFixed(2);d.className='dlt'+(x>0?' up':' dn');d.title=CMP.name+' : '+c.toFixed(2);}else{d.textContent='';d.title='';}});}\n"
"/* Creux : case plus basse (de plus de 0,05 kn) qu'une case de vent plus faible de la même ligne,\n"
"   AVANT le maximum de la ligne. Une baisse après le maximum (brise, toile réduite) est normale. */\n"
"function rowScan(r,tw,fix){let n=0,m=-1,L=-1,pend=[],pk=0;r.forEach((v,k)=>{if(+v>+r[pk])pk=k;});\n"
" for(let k=0;k<=pk;k++){const v=+r[k];if(!(v>0))continue;\n"
"  if(m>=0&&v<m-0.05){pend.push(k);continue;}\n"
"  pend.forEach(j=>{n++;if(fix)r[j]=+(+r[L]+(v-r[L])*(tw[j]-tw[L])/(tw[k]-tw[L])).toFixed(2);else r.dips.push(j);});pend=[];\n"
"  L=k;if(v>m)m=v;}\n"
" return n;}\n"
"function markDips(){if(!P||!P.twa)return;let n=0;\n"
" P.twa.forEach((a,ai)=>{const r=(P.bsp[ai]||[]).slice();r.dips=[];rowScan(r,P.tws,false);n+=r.dips.length;\n"
"  P.tws.forEach((t,k)=>{const e=document.querySelector('#dtable input.dc[data-r=\"'+ai+'\"][data-c=\"'+k+'\"]');if(e)e.classList.toggle('dip',r.dips.includes(k));});});\n"
" $('#dipmsg').textContent=n?T('dips').replace('%n',n):'';$('#btnFair').disabled=!n;}\n"
"$('#btnFair').onclick=()=>{if(!P||!P.twa)return;let n=0;P.twa.forEach((a,ai)=>{if(P.bsp[ai])n+=rowScan(P.bsp[ai],P.tws,true);});\n"
" DIRTY=true;renderTable();$('#dmsg').textContent=n?T('fairdone').replace('%n',n):'';};\n"
"$('#dtable').addEventListener('change',e=>{if(e.target.classList.contains('dc')){e.target.value=num(e.target.value).toFixed(2);markDips();markCmp();}});\n"
"$('#dtable').addEventListener('input',e=>{if(!e.target.classList.contains('dc'))return;P.bsp[+e.target.dataset.r][+e.target.dataset.c]=num(e.target.value);DIRTY=true;});\n"
"$('#dtable').addEventListener('click',e=>{const t=e.target;if(!t.classList.contains('delx'))return;\n"
" if(t.dataset.c!==undefined){const c=+t.dataset.c;P.tws.splice(c,1);P.bsp.forEach(r=>r.splice(c,1));}\n"
" else if(t.dataset.r!==undefined){const r=+t.dataset.r;P.twa.splice(r,1);P.bsp.splice(r,1);}DIRTY=true;renderTable();});\n"
"$('#btnAddTwa').onclick=()=>{const v=parseInt(prompt('TWA (0-180)'),10);if(isNaN(v)||v<0||v>180||P.twa.includes(v))return;let i=0;while(i<P.twa.length&&P.twa[i]<v)i++;P.twa.splice(i,0,v);P.bsp.splice(i,0,P.tws.map(()=>0));DIRTY=true;renderTable();};\n"
"$('#btnAddTws').onclick=()=>{const v=parseInt(prompt('TWS (kn)'),10);if(isNaN(v)||v<=0||P.tws.includes(v))return;let i=0;while(i<P.tws.length&&P.tws[i]<v)i++;P.tws.splice(i,0,v);P.bsp.forEach(r=>r.splice(i,0,0));DIRTY=true;renderTable();};\n"
"function buildPol(){let s='TWA\\\\TWS;0;'+P.tws.join(';')+'\\n';P.twa.forEach((a,ai)=>{s+=a+';0.00';P.tws.forEach((t,k)=>{s+=';'+((P.bsp[ai]&&P.bsp[ai][k]!=null)?+P.bsp[ai][k]:0).toFixed(2);});s+='\\n';});return s;}\n"
"async function savePol(force){const r=await fetch('/api/save?name='+encodeURIComponent(P.name)+(force?'':'&rev='+P.rev),{method:'POST',body:buildPol()});return r.json().catch(()=>({}));}\n"
"$('#btnSave').onclick=async()=>{if(!P||!P.tws||!P.tws.length)return;let d=await savePol(false);if(d.err==='changed'&&confirm(T('conflict').replace('%n',P.name)))d=await savePol(true);if(d.ok){await loadBoat();await load();renderTable();$('#dmsg').textContent='✓';}else $('#dmsg').textContent='✗';};\n"
"function sidesText(x){if(!x||!x.cells)return '';const f=v=>(v>0?'+':'')+v.toFixed(2).replace('.',lang==='fr'?',':'.');\n"
" return T('sides').replace('%n',x.cells).replace('%m',f(x.median)).replace('%b',x.big).replace('%w',x.worst[0]+'°/'+x.worst[1]+' '+T('kn')+' '+f(x.worst[2]));}\n"
"let FILES=[];\n"  /* fichiers du poste client (fenêtre de sélection ou glisser-déposer), envoyés à l'import */
"function fmtSize(b){return b<1e6?Math.max(1,Math.round(b/1e3))+' ko':(b/1e6).toFixed(1).replace('.',lang==='fr'?',':'.')+' Mo';}\n"
"function showFiles(){const l=$('#implist');$('#imphint').style.display=FILES.length?'none':'';if(!FILES.length){l.textContent='';return;}\n"
" l.innerHTML=esc(T('files').replace('%n',FILES.length).replace('%s',fmtSize(FILES.reduce((a,f)=>a+f.size,0))))+esc(FILES.map(f=>f.name).join(', '))+' <button id=impclr>✕</button>';\n"
" $('#impclr').onclick=()=>{FILES=[];showFiles();};}\n"
"function addFiles(list){for(const f of list)if(!FILES.some(g=>g.name===f.name&&g.size===f.size&&g.lastModified===f.lastModified))FILES.push(f);showFiles();}\n"
"$('#impfiles').onchange=e=>{addFiles(e.target.files);e.target.value='';};\n"
"const IB=$('#impbox');\n"
"['dragenter','dragover'].forEach(t=>IB.addEventListener(t,e=>{if(e.dataTransfer&&[...e.dataTransfer.types].includes('Files')){e.preventDefault();IB.classList.add('drop');}}));\n"
"IB.addEventListener('dragleave',e=>{if(!IB.contains(e.relatedTarget))IB.classList.remove('drop');});\n"
"IB.addEventListener('drop',e=>{e.preventDefault();IB.classList.remove('drop');if(e.dataTransfer)addFiles(e.dataTransfer.files);});\n"
"function upOne(f,i,n){return new Promise((ok,ko)=>{const x=new XMLHttpRequest();x.open('POST','/api/upload?name='+encodeURIComponent(f.name));\n"  /* XHR : progression de l'envoi */
" const lbl=T('sending').replace('%i',i+1).replace('%n',n).replace('%f',f.name);$('#impmsg').textContent=lbl;\n"
" x.upload.onprogress=e=>{if(e.lengthComputable&&e.total)$('#impmsg').textContent=lbl+' · '+Math.round(100*e.loaded/e.total)+' %';};\n"
" x.onload=()=>{let d={};try{d=JSON.parse(x.responseText);}catch(e){}if(x.status===200&&d.ok)ok(d.id);else ko(x.status);};x.onerror=()=>ko(0);x.send(f);});}\n"
"async function doImport(upd){const paths=$('#imppaths').value.trim();if(!paths&&!FILES.length)return;$('#impmsg').textContent='…';\n"
" const lines=paths?[paths]:[];\n"
" for(let i=0;i<FILES.length;i++){try{lines.push('upload:'+await upOne(FILES[i],i,FILES.length));}\n"
"  catch(st){$('#impmsg').textContent='✗ '+FILES[i].name+' : '+(st===413?T('upbig'):T('upfail')+(st?' ('+st+')':''));return;}}\n"
" $('#impmsg').textContent='…';\n"
" const r=await fetch('/api/import?mode='+(upd?'update':'create'),{method:'POST',body:lines.join('\\n')});const d=await r.json().catch(()=>({}));\n"
" if(d.ok)FILES=[];showFiles();\n"
" if(d.ok){$('#impmsg').textContent='✓ '+d.files+' '+T('nfich')+', '+d.points+' pts → '+(d.polars||[]).map(p=>p.name+'.pol (P'+p.pct+') · '+T('cellsum').replace('%m',p.measured).replace('%k',p.kept).replace('%f',p.filled).replace('%e',p.empty)).join(' ; ')+(d.sides&&d.sides.cells?' · '+sidesText(d.sides):'')+unreadText(d);await loadBoat();await load();renderTable();}else $('#impmsg').textContent='✗'+(d.routed&&d.files?' '+T('nomatchimp'):'')+unreadText(d);}\n"
"function unreadText(d){return d&&d.unread?' · ⚠ '+T('unread').replace('%n',d.unread)+' : '+d.bad:'';}\n"
"$('#btnCreate').onclick=()=>doImport(false);$('#btnUpdate').onclick=()=>doImport(true);\n"
"const PCTS=[50,65,75,80,85,86,87,88,89,90,91,92,93,94,95],pctOpts=v=>(v&&PCTS.indexOf(+v)<0?PCTS.concat(+v).sort((a,b)=>a-b):PCTS).map(p=>'<option value='+p+'>P'+p+(p===65?' — '+T('typical'):'')+'</option>').join('');\n"
"async function loadPct(){const s=$('#pctsel');\n"  /* une polaire à percentile propre (onglet Bateau) l'impose : sélecteur verrouillé */
" try{const d=await fetch('/api/percentile').then(r=>r.json());s.innerHTML=pctOpts(d.sel||d.p);s.value=d.sel||d.p;s.disabled=!!d.sel;s.title=d.sel?T('pctown'):'';}catch(e){}}\n"
"$('#pctsel').onchange=e=>fetch('/api/percentile?p='+e.target.value);\n"
"$('#minsel').innerHTML=[1,2,5,10].map(m=>'<option value='+(m*60)+'>'+m+' min</option>').join('');\n"
"fetch('/api/mincell').then(r=>r.json()).then(d=>{$('#minsel').value=d.s;}).catch(()=>{});\n"
"$('#minsel').onchange=e=>fetch('/api/mincell?s='+e.target.value);\n"
"let CFG=null;\n"
"const esc=s=>String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/\"/g,'&quot;');\n"
"async function loadCfg(){try{CFG=await fetch('/api/config').then(r=>r.json());}catch(e){CFG=null;}renderCfg();}\n"
"const ci=(a,v)=>(a||[]).findIndex(x=>String(x).toLowerCase()===String(v).toLowerCase());\n"  /* = g_ascii_strcasecmp de boat_in_list */
"const orphOf=(all,sel)=>(sel||[]).filter(v=>ci(all,v)<0);\n"
"function cfgGrp(dim,i,all,sel){const lbl=dim==='mains'?T('main1'):dim==='heads'?T('head1'):T('sea1');\n"
" const box=(v,orph)=>'<label class=\"sl'+(orph?' orph':'')+'\"'+(orph?' title=\"'+esc(T('orphan'))+'\"':'')+'><input type=checkbox class=pcb data-i='+i+' data-d='+dim+' value=\"'+esc(v)+'\"'+(orph||ci(sel,v)>=0?' checked':'')+'> '+esc(v)+(orph?' ⚠':'')+'</label>';\n"
" return '<div style=\"margin-top:.3em\"><small>'+lbl+'</small><br>'+(all||[]).map(v=>box(v,false)).join('')+orphOf(all,sel).map(v=>box(v,true)).join('')+'</div>';}\n"
"function renderCfg(){if(!CFG){$('#cfgform').innerHTML='';return;}\n"
" const ta=(id,label,arr)=>'<div class=card><h3>'+label+'</h3><textarea id='+id+' rows=5 style=\"width:100%;background:var(--inbg);color:var(--fg);border:1px solid var(--border);border-radius:4px\">'+esc((arr||[]).join('\\n'))+'</textarea></div>';\n"
" let h='<div class=card><label>'+T('cfgname')+' <input id=cfgname value=\"'+esc(CFG.name||'')+'\"></label></div>';\n"
" h+=ta('cfgmains',T('main1'),CFG.mains)+ta('cfgheads',T('head1'),CFG.heads)+ta('cfgseas',T('sea1'),CFG.seas);\n"
" h+='<div class=card><h3>'+T('moteur')+'</h3><label>'+T('moteur')+' <input id=cfgmot value=\"'+esc(CFG.moteur||'')+'\"></label> <label>'+T('charge1')+' <input id=cfgchg value=\"'+esc(CFG.charge||'')+'\"></label></div>';\n"
" h+='<div class=card><h3>'+T('anemo')+'</h3><label>'+T('windh')+' <input id=cfgwh type=number min=0 max=80 step=0.5 style=\"width:6em\" value=\"'+(CFG.wind_height||0)+'\"> m</label> <label>'+T('windexp')+' <input id=cfgwa type=number min=0.05 max=0.3 step=0.01 style=\"width:5em\" value=\"'+(CFG.wind_shear||0.11)+'\"></label><p style=\"font-size:.85em;color:var(--muted)\">'+T('windhint')+'</p></div>';\n"
" h+='<div class=card><h3>'+T('polars1')+'</h3>';\n"
" if((CFG.polars||[]).some(p=>orphOf(CFG.mains,p.mains).length||orphOf(CFG.heads,p.heads).length||orphOf(CFG.seas,p.seas).length))h+='<p class=orph style=\"font-size:.85em\">'+T('orphhint')+'</p>';\n"
" (CFG.polars||[]).forEach((p,i)=>{h+='<div class=card><label>'+T('cfgname')+' <input class=pname data-i='+i+' value=\"'+esc(p.name||'')+'\"></label> <button class=delx data-p='+i+'>✕</button>'+cfgGrp('mains',i,CFG.mains,p.mains)+cfgGrp('heads',i,CFG.heads,p.heads)+cfgGrp('seas',i,CFG.seas,p.seas)+'<div style=\"margin-top:.3em\"><label class=sl>Percentile <select class=ppct data-i='+i+'><option value=0>'+T('pctglobal')+'</option>'+pctOpts(p.pct)+'</select></label></div></div>';});\n"
" $('#cfgform').innerHTML=h+'<p style=\"font-size:.85em;color:var(--muted)\">'+T('pcthint')+'</p></div>';(CFG.polars||[]).forEach((p,i)=>{const e=document.querySelector('.ppct[data-i=\"'+i+'\"]');if(e)e.value=p.pct||0;});}\n"
"$('#cfgform').addEventListener('change',e=>{const t=e.target;if(!CFG)return;const lines=v=>v.split('\\n').map(s=>s.replace(/[,;]/g,' ').replace(/^[\\s\\[#]+/,'').trim()).filter(Boolean);\n"  /* , ; [ # : séparateurs du boat.cfg */
" if(t.id==='cfgname')CFG.name=t.value.trim();\n"
" else if(t.id==='cfgmot')CFG.moteur=t.value.trim();\n"
" else if(t.id==='cfgchg')CFG.charge=t.value.trim();\n"
" else if(t.id==='cfgwh'){const h=parseFloat(t.value);CFG.wind_height=(h>=1&&h<=80)?h:0;}\n"
" else if(t.id==='cfgwa'){const a=parseFloat(t.value);CFG.wind_shear=(a>0&&a<=0.3&&Math.abs(a-0.11)>1e-9)?a:0;}\n"
" else if(t.id==='cfgmains'){CFG.mains=lines(t.value);renderCfg();}\n"
" else if(t.id==='cfgheads'){CFG.heads=lines(t.value);renderCfg();}\n"
" else if(t.id==='cfgseas'){CFG.seas=lines(t.value);renderCfg();}\n"
" else if(t.classList.contains('pname'))CFG.polars[+t.dataset.i].name=t.value.trim();\n"
" else if(t.classList.contains('ppct'))CFG.polars[+t.dataset.i].pct=+t.value||0;\n"
" else if(t.classList.contains('pcb')){const p=CFG.polars[+t.dataset.i],d=t.dataset.d,a=p[d]||(p[d]=[]);const j=ci(a,t.value);\n"
"  if(t.checked){if(j<0)a.push(t.value);}else if(j>=0)a.splice(j,1);}});\n"
"$('#cfgform').addEventListener('click',e=>{if(!e.target.classList.contains('delx'))return;const i=+e.target.dataset.p;if(isNaN(i))return;CFG.polars.splice(i,1);renderCfg();});\n"
"$('#btnAddPolar').onclick=()=>{if(!CFG)return;(CFG.polars=CFG.polars||[]).push({name:'Polaire'+((CFG.polars||[]).length+1),mains:[],heads:[],seas:[]});renderCfg();};\n"
"function genCfg(){let s='[boat]\\nname = '+CFG.name+'\\n'+(CFG.wind_height>0?'wind_height = '+CFG.wind_height+'\\n':'')+(CFG.wind_shear>0?'wind_shear = '+CFG.wind_shear+'\\n':'')+'\\n[mainsail]\\n'+(CFG.mains||[]).join('\\n')+'\\n\\n[headsails]\\n'+(CFG.heads||[]).join('\\n')+'\\n\\n[seastates]\\n'+(CFG.seas||[]).join('\\n')+'\\n\\n[engine]\\nmoteur = '+(CFG.moteur||'')+'\\ncharge = '+(CFG.charge||'')+'\\n\\n[polars]\\n';\n"
" (CFG.polars||[]).forEach(p=>{s+=p.name+' = mains: '+(p.mains&&p.mains.length?p.mains.join(', '):'*')+' ; heads: '+(p.heads&&p.heads.length?p.heads.join(', '):'*')+' ; seas: '+(p.seas&&p.seas.length?p.seas.join(', '):'*')+(p.pct?' ; pct: '+p.pct:'')+'\\n';});return s;}\n"
"$('#btnCfgSave').onclick=async()=>{if(!CFG)return;$('#cfgmsg').textContent='…';\n"
" const r=await fetch('/api/config',{method:'POST',body:genCfg()});const d=await r.json().catch(()=>({}));\n"
" if(d.ok){$('#cfgmsg').textContent='✓';await loadCfg();await loadBoat();loadPct();}else $('#cfgmsg').textContent='✗'+(d.err==='name'?' '+T('badname')+' : '+d.name:d.err==='dup'?' '+T('dupname')+' : '+d.name:d.err==='unsaved'?' '+T('cfgunsaved'):'');};\n"
"document.querySelectorAll('header nav button').forEach(b=>b.onclick=()=>{const v=b.dataset.v;$('#mdiag').style.display=v==='diag'?'':'none';$('#mdata').style.display=v==='data'?'':'none';$('#mvmg').style.display=v==='vmg'?'':'none';$('#mcfg').style.display=v==='cfg'?'':'none';document.querySelectorAll('header nav button').forEach(x=>x.classList.toggle('on',x===b));if(v==='diag')draw();if(v==='data')renderTable();if(v==='vmg')renderVmg();if(v==='cfg')loadCfg();});\n"  /* draw() masqué = canevas 0×0 (import, polaire changée, live depuis un autre onglet) : on redessine au retour */
"$('#prt').onclick=()=>window.print();\n"
"const HELP={fr:`\n"
"<h2>Polar Doctor — Guide</h2>\n"
"<h3>À quoi sert ce programme ?</h3>\n"
"<p>Il construit la <b>polaire</b> de votre voilier : un tableau et un diagramme donnant la vitesse du bateau pour chaque combinaison d'angle et de force du vent. C'est la carte d'identité de performance du bateau, utilisée par les logiciels de routage et pour comparer vos navigations.</p>\n"
"<p>Elle est fabriquée à partir de vos données <b>réelles</b> : fichiers NMEA0183, bases VDR de qtVlm, ou <b>capture en direct</b> pendant que vous naviguez. Plus vous accumulez de données dans des conditions variées, plus elle est fidèle.</p>\n"
"<h3>Le vocabulaire en 30 secondes</h3>\n"
"<ul>\n"
"<li><b>TWA</b> — angle du vent réel par rapport à l'axe du bateau, de 0° (vent debout) à 180° (vent arrière)</li>\n"
"<li><b>TWS</b> — force du vent réel, en nœuds</li>\n"
"<li><b>STW / BSP</b> — vitesse du bateau dans l'eau (loch) : c'est ce que la polaire représente</li>\n"
"<li><b>SOG</b> — vitesse par rapport au fond (GPS) ; sert à fiabiliser le STW</li>\n"
"<li><b>VMG</b> — composante de la vitesse dans l'axe du vent : l'efficacité au près et au portant</li>\n"
"<li><b>AWA / AWS</b> — le vent apparent, ressenti à bord</li>\n"
"</ul>\n"
"<h3>Prise en main</h3>\n"
"<ol>\n"
"<li>Carte <b>Bateau</b> : choisissez un bateau <b>récent</b>, ou saisissez un dossier et <b>Ouvrir</b>, ou créez-en un avec <b>Nouveau</b>. Un bateau = un dossier contenant sa config et ses polaires.</li>\n"
"<li>Onglet <b>Bateau</b> : renseignez l'inventaire (grand-voile, voiles d'avant, états de mer) et définissez vos <b>polaires</b> avec leurs critères.</li>\n"
"<li>Alimentez-la : onglet <b>Données</b> → <b>Import fichiers</b> (Créer / Mettre à jour), ou carte <b>Live</b> en navigation.</li>\n"
"<li>Lisez le résultat (<b>Diagramme</b>, <b>VMG</b>), corrigez dans <b>Données</b>, imprimez en PDF avec ⎙.</li>\n"
"</ol>\n"
"<h3>Les onglets</h3>\n"
"<ul>\n"
"<li><b>Diagramme</b> — une courbe par TWS (plage réglable). La couleur marque la plage <b>VMG utile</b>, le <b>rouge</b> le VMG dégradé (près trop serré, portant trop bas) ; la limite est le point de la courbe tangent à une perpendiculaire au vent. <b>Mode dynamique</b> : saisissez une TWS quelconque et survolez le diagramme pour lire TWA / AWA / AWS / BS / VMG. <b>Comparer avec</b> : superpose en tirets une autre polaire du bateau (par exemple la polaire de départ et la polaire mise à jour) ; l’onglet Données affiche alors l’écart sous chaque case. <b>Zoom</b> : molette ou boutons + / −, glisser pour se déplacer, double-clic ou <b>1:1</b> pour revenir au diagramme entier ; sur tablette, pincer à deux doigts.</li>\n"
"<li><b>Données</b> — tableau éditable : une ligne par TWA, une colonne par TWS. Modifiez les cellules, ajoutez ou supprimez lignes et colonnes, puis <b>Enregistrer</b>. Les cases en <b>orange</b> sont des creux : plus basses qu’une case de vent plus faible de la même ligne, avant le maximum de la ligne — presque toujours un manque de données. <b>Combler les creux</b> les remplace par une interpolation entre les cases qui les encadrent (méthode de la Junk Rig Association) ; une baisse après le maximum (brise, toile réduite) est laissée telle quelle. Rien n’est enregistré sans <b>Enregistrer</b>.</li>\n"
"<li><b>VMG</b> — meilleurs angles au près et au portant pour chaque TWS.</li>\n"
"<li><b>Bateau</b> — inventaire et polaires. Pour chaque polaire, ses critères en cases à cocher ; <b>ne rien cocher = tout</b>.</li>\n"
"</ul>\n"
"<h3>Capture live</h3>\n"
"<p>Carte <b>Live</b> : choisissez la source — <b>UDP</b> (port d'écoute), <b>TCP</b> (hôte:port) ou <b>VDR qtVlm</b> (chemin du .db) ou <b>Actisense NGX-1</b> (port série : <code>/dev/ttyUSB0</code>, <code>COM3</code>, <code>@230400</code> pour changer de débit ; passerelle en mode Transfer) — puis <b>Démarrer</b>. En UDP/TCP, le format est reconnu tout seul : <b>NMEA 0183</b> ou <b>NMEA 2000</b> au format texte YDRAW (n2k-mux port 2700, passerelles Yacht Devices). Une connexion TCP perdue ou un adaptateur série débranché puis rebranché est repris tout seul, la capture continue.</p>\n"
"<p>Réglez en direct l'état du bateau (grand-voile, voile d'avant, état de mer) : chaque point est routé vers <b>toutes</b> les polaires dont les critères correspondent. Si l'état ne correspond à <b>aucune</b> polaire, rien n'est enregistré — le compteur reste à 0 et la carte Live l'indique. Le compteur et le nuage ne montrent que la polaire <b>affichée</b>. Chaque point est la <b>moyenne de la dernière minute</b>, un toutes les 10 s : les vagues et les surfs ne gonflent pas la polaire. La minute qui suit un virement, un empannage, un changement de voilure ou un trou de données n'est pas comptée. Quand une case a 5 minutes de mesures <b>de chaque bord</b>, la carte compare tribord et bâbord : un écart systématique trahit souvent un défaut d'étalonnage de l'angle du vent (upwash) ou un loch décentré, mais peut aussi venir d'un courant ou d'une mer différents d'un bord à l'autre. Le bouton <b>Moteur</b> suspend l'enregistrement quand l'hélice est embrayée. Si le régime moteur arrive par le réseau (phrase <code>RPM</code> en NMEA 0183, PGN 127488 en NMEA 2000), c'est automatique : au-delà de 100 tr/min, les points sont ignorés, sauf si l'inverseur est signalé au neutre (PGN 127493 : charge des batteries).</p>\n"
"<p>Le nuage gris montre les points bruts, le point rouge la mesure courante, et la courbe se construit sous vos yeux. À l'<b>arrêt</b>, chaque polaire alimentée est enregistrée.</p>\n"
"<h3>Comment c'est calculé</h3>\n"
"<ul>\n"
"<li>chaque point est la <b>moyenne de la dernière minute</b> (un toutes les 10 s) : vagues et surfs ne gonflent pas la polaire ; la minute qui suit un virement, un empannage ou un trou de données n’est pas comptée</li>\n"
"<li>les points sont groupés par cases de 5° (TWA) et 2 nœuds (TWS) ; une case n’est publiée qu’après <b>5 minutes de navigation tenue</b> (réglable de 1 à 10 min dans l’onglet <b>Données</b>). Une case déjà présente dans la polaire garde sa valeur tant que les nouvelles mesures n’atteignent pas cette durée</li>\n"
"<li>on retient un <b>percentile élevé</b> (P90 par défaut, réglable dans l’onglet <b>Données</b>) : la performance <i>atteignable</i>, pas la moyenne. Une polaire <b>typique</b> (P65) se règle par polaire dans l’onglet <b>Bateau</b></li>\n"
"<li>le STW est lissé puis débruité par comparaison au SOG (les sauts du loch sont rejetés)</li>\n"
"<li>les points sous moteur sont exclus</li>\n"
"</ul>\n"
"<h3>Formats de fichiers</h3>\n"
"<ul>\n"
"<li><b>NMEA</b> (.nmea, .log, .txt) — vent MWV ou MWD, vitesse surface VHW, cap HDT/HDG ; SOG lu s'il est présent</li>\n<li><b>NMEA 2000</b> (journal texte YDRAW) — vent 130306, vitesse surface 128259, SOG 129026, cap 127250</li>\n"
"<li><b>VDR</b> (.db) — base SQLite de qtVlm</li>\n"
"<li><b>Polaire</b> (.pol) — tableau à point-virgule</li>\n"
"</ul>\n"
"<p><b>Choisir des fichiers…</b> (ou glisser-déposer sur le cadre Import) envoie les fichiers de l’appareil qui affiche la page, même distant : ordinateur, tablette, téléphone. Les chemins tapés dessous sont ceux du serveur (<code>~/</code> = dossier personnel de son compte). Les deux se combinent dans un même import.</p>\n"
"<h3>Conseils</h3>\n"
"<ul>\n"
"<li>Combinez plusieurs sorties, dans des conditions variées.</li>\n"
"<li>Une case vide signifie simplement : pas encore assez de données.</li>\n"
"<li><b>Mettre à jour</b> ré-agrège l'existant avec les nouvelles données : la polaire peut monter <i>ou</i> baisser — pratique pour ramener une polaire théorique VPP au réel. Si la polaire sélectionnée est une polaire du bateau, toutes celles dont les critères correspondent sont mises à jour (voiles/mer lues dans les commentaires VDR).</li>\n"
"</ul>\n"
"`,en:`\n"
"<h2>Polar Doctor — Guide</h2>\n"
"<h3>What is this program for?</h3>\n"
"<p>It builds your sailboat <b>polar</b>: a table and a diagram giving the boat speed for every combination of wind angle and wind strength. It is the boat performance fingerprint, used by routing software and to compare your sailing.</p>\n"
"<p>It is built from your <b>real</b> data: NMEA0183 files, qtVlm VDR databases, or <b>live capture</b> while sailing. The more data you gather in varied conditions, the more accurate it gets.</p>\n"
"<h3>Vocabulary in 30 seconds</h3>\n"
"<ul>\n"
"<li><b>TWA</b> — true wind angle relative to the boat axis, 0° (head to wind) to 180° (dead downwind)</li>\n"
"<li><b>TWS</b> — true wind speed, in knots</li>\n"
"<li><b>STW / BSP</b> — boat speed through the water (log): what the polar represents</li>\n"
"<li><b>SOG</b> — speed over ground (GPS); used to make STW more reliable</li>\n"
"<li><b>VMG</b> — speed component along the wind axis: upwind and downwind efficiency</li>\n"
"<li><b>AWA / AWS</b> — apparent wind, as felt aboard</li>\n"
"</ul>\n"
"<h3>Getting started</h3>\n"
"<ol>\n"
"<li><b>Boat</b> card: pick a <b>recent</b> boat, or type a folder and <b>Open</b>, or create one with <b>New</b>. A boat = a folder holding its config and its polars.</li>\n"
"<li><b>Boat</b> tab: fill the inventory (mainsail, headsails, sea states) and define your <b>polars</b> with their criteria.</li>\n"
"<li>Feed it: <b>Data</b> tab → <b>Import files</b> (Create / Update), or the <b>Live</b> card while sailing.</li>\n"
"<li>Read the result (<b>Diagram</b>, <b>VMG</b>), fix values in <b>Data</b>, print to PDF with ⎙.</li>\n"
"</ol>\n"
"<h3>The tabs</h3>\n"
"<ul>\n"
"<li><b>Diagram</b> — one curve per TWS (range selectable). Colour marks the <b>useful VMG</b> range, <b>red</b> the degraded VMG (too tight upwind, too low downwind); the limit is where the curve is tangent to a line square to the wind. <b>Dynamic mode</b>: enter any TWS and hover the diagram to read TWA / AWA / AWS / BS / VMG. <b>Compare with</b>: overlays another polar of the boat, dashed (for instance the starting polar and the updated one); the Data tab then shows the difference under each cell. <b>Zoom</b>: mouse wheel or the + / − buttons, drag to move around, double-click or <b>1:1</b> for the whole diagram; on a tablet, pinch with two fingers.</li>\n"
"<li><b>Data</b> — editable table: one row per TWA, one column per TWS. Edit cells, add or delete rows and columns, then <b>Save</b>. <b>Orange</b> cells are dips: lower than a lighter-wind cell of the same row, before the row’s maximum — almost always missing data. <b>Fill dips</b> replaces them by interpolating between the surrounding cells (the Junk Rig Association method); a drop after the maximum (strong wind, reduced sail) is left alone. Nothing is saved until <b>Save</b>.</li>\n"
"<li><b>VMG</b> — best upwind and downwind angles for each TWS.</li>\n"
"<li><b>Boat</b> — inventory and polars. For each polar, its criteria as checkboxes; <b>checking nothing = everything</b>.</li>\n"
"</ul>\n"
"<h3>Live capture</h3>\n"
"<p><b>Live</b> card: choose the source — <b>UDP</b> (listening port), <b>TCP</b> (host:port) or <b>qtVlm VDR</b> (path to the .db) or <b>Actisense NGX-1</b> (serial port: <code>/dev/ttyUSB0</code>, <code>COM3</code>, <code>@230400</code> to change the baud rate; gateway in Transfer mode) — then <b>Start</b>. Over UDP/TCP the format is detected automatically: <b>NMEA 0183</b> or <b>NMEA 2000</b> as YDRAW text (n2k-mux port 2700, Yacht Devices gateways). A lost TCP connection, or a serial adapter unplugged then plugged back in, is picked up again by itself and the capture goes on.</p>\n"
"<p>Set the boat state live (mainsail, headsail, sea state): every point is routed to <b>all</b> the polars whose criteria match. If the state matches <b>no</b> polar, nothing is recorded — the counter stays at 0 and the Live card says so. Counter and scatter only show the <b>displayed</b> polar. Each point is the <b>average of the last minute</b>, one every 10 s, so waves and surfing do not inflate the polar. The minute after a tack, a gybe, a sail change or a data gap is not counted. When a cell has 5 minutes of data <b>on each tack</b>, the card compares starboard and port: a systematic difference often betrays a wind-angle calibration error (upwash) or an off-centre log, but may also come from different current or sea state on each tack. The <b>Engine</b> button suspends recording while the propeller is engaged. If the engine speed comes over the network (<code>RPM</code> sentence in NMEA 0183, PGN 127488 in NMEA 2000), this is automatic: above 100 rpm points are ignored, unless the gearbox reports neutral (PGN 127493: battery charging).</p>\n"
"<p>The grey cloud shows raw points, the red dot the current measurement, and the curve builds up as you sail. On <b>Stop</b>, every polar that received data is saved.</p>\n"
"<h3>How it is computed</h3>\n"
"<ul>\n"
"<li>each point is the <b>average of the last minute</b> (one every 10 s): waves and surfing do not inflate the polar; the minute after a tack, a gybe or a data gap is not counted</li>\n"
"<li>points are grouped into 5° (TWA) and 2 kn (TWS) buckets; a bucket is published only after <b>5 minutes of steady sailing</b> (adjustable from 1 to 10 min in the <b>Data</b> tab). A bucket already in the polar keeps its value until the new measurements reach that duration</li>\n"
"<li>a <b>high percentile</b> is kept (P90 by default, adjustable in the <b>Data</b> tab): <i>achievable</i> performance, not the average. A <b>typical</b> polar (P65) is set per polar in the <b>Boat</b> tab</li>\n"
"<li>STW is smoothed then denoised against SOG (log spikes are rejected)</li>\n"
"<li>points under engine are excluded</li>\n"
"</ul>\n"
"<h3>File formats</h3>\n"
"<ul>\n"
"<li><b>NMEA</b> (.nmea, .log, .txt) — wind MWV or MWD, speed through water VHW, heading HDT/HDG; SOG read when present</li>\n<li><b>NMEA 2000</b> (YDRAW text log) — wind 130306, speed through water 128259, SOG 129026, heading 127250</li>\n"
"<li><b>VDR</b> (.db) — qtVlm SQLite database</li>\n"
"<li><b>Polar</b> (.pol) — semicolon-separated table</li>\n"
"</ul>\n"
"<p><b>Choose files…</b> (or drag and drop onto the Import box) uploads files from the device showing the page, even a remote one: computer, tablet, phone. The paths typed below are on the server (<code>~/</code> = home folder of its account). Both can be combined in one import.</p>\n"
"<h3>Tips</h3>\n"
"<ul>\n"
"<li>Combine several outings, in varied conditions.</li>\n"
"<li>An empty cell simply means: not enough data yet.</li>\n"
"<li><b>Update</b> re-aggregates existing and new data: the polar can rise <i>or</i> fall — handy to bring a theoretical VPP polar back to reality. If the selected polar is one of the boat's polars, every polar whose criteria match is updated (sails/sea read from the VDR comments).</li>\n"
"</ul>\n"
"`};\n"
"$('#help').onclick=()=>{$('#hbody').innerHTML=HELP[lang]||HELP.fr;$('#hmodal').style.display='block';};\n"
"$('#logout').onclick=()=>{location.href='/logout';};\n"
"$('#hclose').onclick=()=>{$('#hmodal').style.display='none';};\n"
"$('#hmodal').onclick=e=>{if(e.target.id==='hmodal')$('#hmodal').style.display='none';};\n"
"addEventListener('keydown',e=>{if(e.key==='Escape')$('#hmodal').style.display='none';});\n"
"function renderVmg(){if(!P||!P.curves||!P.curves.length){$('#vmgtable').innerHTML='';return;}\n"
" let h='<table class=dt><tr><th>TWS</th><th>'+T('vmgup')+' °</th><th>BS</th><th>VMG</th><th>'+T('vmgdn')+' °</th><th>BS</th><th>VMG</th></tr>';\n"
" const f=(a,b)=>b>0?'<td>'+a.toFixed(0)+'</td><td>'+b.toFixed(2)+'</td><td>'+Math.abs(b*Math.cos(a*Math.PI/180)).toFixed(2)+'</td>':'<td>—</td><td>—</td><td>—</td>';\n"  /* angle et BSP au point de tangence de la courbe lissée (serveur) */
" P.curves.forEach((c,k)=>{h+='<tr><td>'+P.tws[k]+'</td>'+f(c.a_up,c.b_up)+f(c.a_dn,c.b_dn)+'</tr>';});\n"
"  $('#vmgtable').innerHTML=h+'</table>';}\n"
"function relang(){const a=$('#from').value,b=$('#to').value;i18n();loadPct();\n"  /* sans recharger la polaire : les modifications en cours du tableau restent */
" if(P&&P.tws.length){opt($('#from'),P.tws,+a);opt($('#to'),P.tws,+b);}showFiles();markDips();markCmp();renderVmg();if($('#mcfg').style.display!=='none')renderCfg();if(LIVE&&LIVE.on)pollLive();else draw();}\n"
"function applyTheme(){document.body.classList.toggle('light',theme==='light');$('#theme').textContent=theme==='dark'?'☀':'🌙';}\n"
"$('#lang').onclick=()=>{lang=lang==='fr'?'en':'fr';localStorage.setItem('lang',lang);$('#lang').textContent=lang==='fr'?'EN':'FR';relang();};\n"
"$('#theme').onclick=()=>{theme=theme==='dark'?'light':'dark';localStorage.setItem('theme',theme);applyTheme();draw();};\n"
"applyTheme();$('#lang').textContent=lang==='fr'?'EN':'FR';i18n();loadBoats();loadBoat();load();\n"
"pollLive().then(()=>{if(LIVE&&LIVE.addr){$('#lvsrc').value=['','tcp','udp','vdr','ngx'][LIVE.src];$('#lvaddr').value=LIVE.addr;}if(LIVE&&LIVE.on)startPoll();});\n"  /* dernière source utilisée */
"</script></body></html>\n";

/* Page de connexion : remplace le popup HTTP Basic. Langue et thème repris du
 * localStorage de la SPA (même origine). Erreur signalée par ?e=1 / ?e=2. */
static const char LOGIN[] =
"<!DOCTYPE html><html lang='fr'><head><meta charset='utf-8'>\n"
"<meta name='viewport' content='width=device-width,initial-scale=1'>\n"
"<title>Polar Doctor</title>\n"
"<link rel='icon' href='/favicon.ico' sizes='32x32'><link rel='icon' href='/favicon.svg' type='image/svg+xml'><link rel='apple-touch-icon' href='/apple-touch-icon.png'><link rel='manifest' href='/manifest.webmanifest'><meta name='theme-color' content='#0b3a8c'>\n"
"<style>\n"
":root{--bg:#0f1216;--fg:#d8dee5;--panel:#161b22;--border:#2a313a;--muted:#8b949e;--accent:#58a6ff;--inbg:#0b0e12;--active:#1f6feb}\n"
"body.light{--bg:#fff;--fg:#1b2430;--panel:#f3f5f8;--border:#cfd8e3;--muted:#5b6675;--accent:#0b62d6;--inbg:#fff}\n"
"*{box-sizing:border-box}body{margin:0;font:16px/1.45 system-ui,sans-serif;background:var(--bg);color:var(--fg);display:flex;min-height:100vh;align-items:center;justify-content:center}\n"
"form{background:var(--panel);border:1px solid var(--border);border-radius:10px;padding:1.6em 1.8em;width:min(92vw,340px)}\n"
"h1{margin:0 0 .8em;font-size:1.25em;color:var(--accent)}\n"
"label{display:block;font-size:.85em;color:var(--muted);margin:.7em 0 .25em}\n"
"input{width:100%;padding:.5em .6em;background:var(--inbg);color:var(--fg);border:1px solid var(--border);border-radius:6px;font-size:1em}\n"
"button{margin-top:1.2em;width:100%;padding:.6em;background:var(--active);color:#fff;border:0;border-radius:6px;font-size:1em;cursor:pointer}\n"
"#err{color:#ff7b72;font-size:.85em;margin-top:.8em;min-height:1.2em}\n"
"</style></head><body>\n"
"<form method='post' action='/login'>\n"
"<h1>Polar Doctor</h1>\n"
"<label for='u' id='lu'>Utilisateur</label><input id='u' name='user' autocomplete='username' autofocus required>\n"
"<label for='p' id='lp'>Mot de passe</label><input id='p' name='pass' type='password' autocomplete='current-password' required>\n"
"<button id='bt'>Se connecter</button><div id='err'></div></form>\n"
"<script>\n"
"const g=id=>document.getElementById(id);\n"
"const lang=localStorage.getItem('lang')||((navigator.language||'fr').toLowerCase().startsWith('fr')?'fr':'en');\n"
"const theme=localStorage.getItem('theme')||((window.matchMedia&&matchMedia('(prefers-color-scheme: light)').matches)?'light':'dark');\n"
"document.body.classList.toggle('light',theme==='light');document.documentElement.lang=lang;\n"
"const E={fr:{u:'Utilisateur',p:'Mot de passe',b:'Se connecter',e1:'Identifiants incorrects.',e2:'Trop de tentatives : réessayez dans 30 s.'},\n"
"en:{u:'User',p:'Password',b:'Sign in',e1:'Wrong credentials.',e2:'Too many attempts: retry in 30 s.'}}[lang];\n"
"g('lu').textContent=E.u;g('lp').textContent=E.p;g('bt').textContent=E.b;\n"
"const q=new URLSearchParams(location.search).get('e');if(q)g('err').textContent=q==='2'?E.e2:E.e1;\n"
"</script></body></html>\n";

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
    if (g_npol > 0 && cur[0] && strcmp(g_pol_names[g_cur], cur) != 0) load_current();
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
    load_current();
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

/* GET /api/curve?tws=X[&i=N] : une courbe interpolée pour une TWS quelconque (mode dynamique),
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

static int    g_live_on = 0, g_live_src = 0, g_live_fd = -1;  /* src 1=tcp 2=udp 3=vdr 4=ngx (série) */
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
static long   g_live_count = 0;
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
static bool   g_live_unsaved = false;       /* dernière écriture échouée : grilles gardées pour réessayer */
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
} live_file_t;
static live_file_t g_lfile[BOAT_MAX_POLARS];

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
    g_lpt_n = g_lpt_head = 0; g_live_count = 0; g_live_engine_auto = 0;
    g_cur_twa = -1; g_cur_bsp = g_cur_tws = 0; g_acclen = 0;
    g_live_saved[0] = 0; g_live_saved_at = 0;
    for (int k = 0; k < BOAT_MAX_POLARS; k++) g_gadd[k] = 0;
}

/* Range un point tenu (moyenne de la minute) : routage multi-polaires si actif (toutes
 * les polaires dont les critères matchent l'état courant), sinon grille unique. Le nuage
 * et le compteur reflètent la polaire AFFICHÉE (g_disp). Ignoré si moteur embrayé. */
static void live_add(double twa, double tws, double bsp, double secs, int side)
{
    if (g_live_moteur) return;
    int disp_hit = 0;
    if (g_routing) {
        for (int k = 0; k < g_ng; k++)
            if (polar_def_matches(&g_boat_config.polars[k], g_cur_main, g_cur_head, g_cur_sea)) {
                add_data_point_w(&g_grids[k], twa, tws, bsp, secs, false, side); g_gadd[k]++;
                if (k == g_disp) disp_hit = 1;
            }
    } else {
        add_data_point_w(&g_grids[0], twa, tws, bsp, secs, false, side); g_gadd[0]++; disp_hit = 1;
    }
    if (!disp_hit) return;
    g_lpt[g_lpt_head][0] = (float)twa; g_lpt[g_lpt_head][1] = (float)bsp;
    g_lpt_head = (g_lpt_head + 1) % LIVE_PTS; if (g_lpt_n < LIVE_PTS) g_lpt_n++;
    g_live_count++;
}

/* Une mesure brute : le point courant affiché la suit en direct ; la polaire reçoit la
 * moyenne de la minute, un point par créneau de 10 s (sustain_push, comme les imports). */
static void live_sample(double t, int side, double twa, double tws, double stw, int sustained)
{
    if (!(twa >= 0 && twa <= 180 && tws >= 0 && tws <= 70 && stw >= 0 && stw <= 50)) return;   /* = add_data_point_w */
    g_cur_twa = twa; g_cur_bsp = stw; g_cur_tws = tws; g_cur_at = g_get_monotonic_time();
    if (g_live_moteur || g_live_engine_auto) { sustain_reset(&g_lsus); return; }   /* minute moteur : ne compte pas */
    if (!sustained) { live_add(twa, tws, stw, g_vdr_step > 0 ? fmin(g_vdr_step, 120.0) : SUSTAIN_STEP, side); return; }  /* VDR à une ligne par minute */
    double out[3];
    if (sustain_push(&g_lsus, t, side, twa, tws, stw, out)) live_add(out[0], out[1], out[2], SUSTAIN_STEP, g_lsus.side);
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
    if (!lf->path[0] || !load_polar_file(lf->path, &now)) return;
    gchar *rev = polar_rev(&now);
    if (lf->rev && strcmp(lf->rev, rev) == 0) { g_free(rev); return; }
    g_free(lf->rev); lf->rev = rev;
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
    char dir[512] = ".", ts[32];
    if (g_boat_dir[0]) g_strlcpy(dir, g_boat_dir, sizeof dir);
    else if (g_cur < g_npol) {
        g_strlcpy(dir, g_pol_paths[g_cur], sizeof dir);
        char *sl = last_sep(dir);
        if (sl) *sl = '\0'; else g_strlcpy(dir, ".", sizeof dir);
    }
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
    build_output_polar(&lp, &g_grids[k], res, lf->base, NULL);
    bool ok = save_polar_file(lf->path, &lp);
    if (ok) {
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
    g_lpt_n = g_lpt_head = 0; g_live_count = 0; g_cur_twa = -1;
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
    g_string_append_printf(o, "{\"on\":%s,\"src\":%d,\"count\":%ld,\"err\":", g_live_on ? "true" : "false", g_live_src, g_live_count);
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
    g_string_append(o, ",\"pts\":[");
    int start = (g_lpt_head - g_lpt_n + LIVE_PTS) % LIVE_PTS;
    for (int k = 0; k < g_lpt_n; k++) {
        const float *q = g_lpt[(start + k) % LIVE_PTS];
        g_string_append_printf(o, "%s[%.1f,%.2f]", k ? "," : "", q[0], q[1]);
    }
    g_string_append_printf(o, "],\"moteur\":%s,\"saved\":", g_live_moteur ? "true" : "false");
    js_str(o, g_live_saved);
    g_string_append_printf(o, ",\"saved_at\":%lld", (long long)g_live_saved_at);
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

/* POST /api/save[?name=X&rev=R] : corps = texte .pol (édité côté navigateur). Écrit dans un .tmp,
 * relu (lecture tolérante de load_polar_file), puis réécrit au format normal à la place de la
 * polaire. name = polaire que la page affiche (un autre appareil a pu en choisir une autre depuis),
 * rev = version qu'elle a lue : 409 "changed" si le fichier n'est plus celui-là. Sans eux (scripts) :
 * polaire courante, sans contrôle. */
static void serve_save(int fd, const char *path, const char *body)
{
    static PolarData test;
    char name[128], rev[64], tmp[700];
    int i = g_cur;
    if (query_str(path, "name", name, sizeof name)) {
        i = -1;
        for (int k = 0; k < g_npol; k++) if (strcmp(g_pol_names[k], name) == 0) i = k;
        if (i < 0) { send_err(fd, 409, "changed"); return; }
    }
    if (i < 0 || i >= g_npol) { send_err(fd, 400, "nopolar"); return; }
    if (query_str(path, "rev", rev, sizeof rev)) {
        gchar *now = load_polar_file(g_pol_paths[i], &test) ? polar_rev(&test) : NULL;
        bool same = now && strcmp(now, rev) == 0;
        g_free(now);
        if (!same) { send_err(fd, 409, "changed"); return; }
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", g_pol_paths[i]);
    if (!g_file_set_contents(tmp, body, -1, NULL)) { send_err(fd, 500, "write"); return; }
    /* load_polar_file est laxiste : on exige une polaire non dégénérée (>=1 TWA, >=2 colonnes TWS
     * dont la sentinelle 0) avant de remplacer le fichier. */
    bool valid = load_polar_file(tmp, &test) && test.num_angles >= 1 && test.num_speeds >= 2;
    g_unlink(tmp);
    if (!valid) { send_err(fd, 400, "polar"); return; }
    if (!save_polar_file(g_pol_paths[i], &test)) { send_err(fd, 500, "write"); return; }
    g_cur = i; g_disp = def_index_for_selected();
    load_current();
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

/* POST /api/import?mode=create|update : corps = chemins de fichiers NMEA/VDR
 * (un par ligne, locaux au serveur) ou « upload:<id> » (fichier envoyé par /api/upload).
 * create → nouvelle polaire import_<ts>.pol ;
 * update → réagrège la polaire sélectionnée (ensemencée de son .pol) + les fichiers, écrit sur
 * place. Update routé (comme la 1.x GTK et comme le live) : si la polaire sélectionnée est une
 * définition du bateau, chaque point va dans toutes les définitions dont les critères
 * correspondent (état voile/mer tiré des commentaires VDR ; NMEA : définitions sans critère
 * seulement), chacune ensemencée de son <nom>.pol, agrégée à son percentile et réécrite si elle
 * a reçu des points (créée si absente). */
static void serve_import(int fd, char *body, int update)
{
    int sk = (update && g_boat_dir[0]) ? selected_def() : -1;
    int routed = sk >= 0;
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
    polar_router_t router = { grids, g_boat_config.polars, ng };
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
     * hors routage, même sans point : comportement d'avant). */
    static double res[PG_MAX_ANGLES][PG_MAX_SPEEDS];
    static PolarData lp, orig;
    GString *list = g_string_new("");
    char saved[700] = "";
    int nsaved = 0, shown = -1, own = selected_own_pct();
    for (int k = 0; files > 0 && k < ng; k++) {
        if (routed && grids[k].point_count == seeded[k]) continue;
        int pct = routed ? def_pct(k) : (update && own ? own : g_polar_percentile);
        compute_polar_pct(&grids[k], res, pct);
        bool has_orig = paths[k][0] && load_polar_file(paths[k], &orig);
        polar_build_stats_t st;
        build_output_polar(&lp, &grids[k], res, has_orig ? &orig : NULL, &st);

        char path[700];
        if (paths[k][0]) snprintf(path, sizeof path, "%s", paths[k]);
        else new_polar_path("import", path, sizeof path);
        if (!(lp.num_angles >= 1 && lp.num_speeds >= 2 && save_polar_file(path, &lp))) continue;

        char nm[700]; base_no_ext(path, nm, sizeof nm);
        g_string_append(list, nsaved ? ",{\"name\":" : "{\"name\":");
        js_str(list, nm);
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
        char mode[16];
        query_str(path, "mode", mode, sizeof mode);
        if (!body) send_text(fd, 400, "400\n");
        else if (route(path, "/api/save")) serve_save(fd, path, body);
        else if (route(path, "/api/config")) serve_config_post(fd, body);
        else if (route(path, "/api/import")) serve_import(fd, body, strcmp(mode, "update") == 0);
        else send_text(fd, 404, "404\n");
        return;
    }
    if (strcmp(method, "GET") != 0) { send_text(fd, 400, "400\n"); return; }

    char f[BOAT_PATH_LEN], fp[BOAT_PATH_LEN], v[128];
    if (is_page) send_resp(fd, 200, "text/html; charset=utf-8", "no-store", PAGE, sizeof PAGE - 1);
    else if (route(path, "/api/polar")) serve_polar(fd);
    else if (route(path, "/api/curve")) {
        query_str(path, "tws", v, sizeof v);
        serve_curve(fd, g_ascii_strtod(v, NULL), query_int(path, "i"));
    }
    else if (route(path, "/api/compare")) serve_compare(fd, query_int(path, "i"));
    else if (route(path, "/api/boat")) serve_boat(fd);
    else if (route(path, "/api/boats")) serve_boats(fd);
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
        sustain_reset(&g_lsus);   /* autre voilure : la minute en cours n'est pas comptée */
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
