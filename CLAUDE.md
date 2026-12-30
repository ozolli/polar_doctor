# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Project Overview

Polar Doctor builds sailboat performance polars (boat speed for each true wind angle / true
wind speed) from real sailing data: NMEA0183 logs, qtVlm VDR SQLite databases, or live
capture. Since 2.0 it is a **web application**: a C server (`polar_doctor_web`) embeds its
single-page UI (HTML/CSS/JS/Canvas) and is used from any browser. There is no GUI toolkit;
the only dependencies are **glib-2.0** and **sqlite3**.

## Build and Run

```bash
make                                   # -> polar_doctor_web (Windows/MSYS2: polar_doctor_web.exe)
./polar_doctor_web ~/Boat --port 18081 # bind 127.0.0.1 by default, no password needed
sudo make install                      # binary + systemd service (see web/polar_doctor_web.service)
```

- Default port **8081** (8080 is n2k-mux-web on the target machine). Test on another port
  and never kill a process you did not start.
- Listening on a non-loopback address requires credentials (`WEB_AUTH=user:pass`) or
  `--allow-anonymous`. Settings precedence: command line > environment > `web.conf`
  (`g_get_user_config_dir()/polar_doctor/web.conf`, i.e. `%LOCALAPPDATA%` on Windows where a
  commented template is created on first run; `--config FILE`; must be 0600 on POSIX).
- The UI lives in `web/ui/` (plain HTML/CSS/JS). `make` concatenates `head.html style.css body.html texts.js help.js
  app.js tail.html` (and `login.html`) and turns them into C strings in the generated `web/page.h` (git-ignored).
  After editing: `cat web/ui/{texts,help,app}.js > /tmp/x.js && node --check /tmp/x.js`, then `make` (the page is
  embedded in the binary). ES2018 at most (no `?.`, `??`): old MFD browsers. Every visible text is in `texts.js`
  as `key:[fr, en]`, inserted with `T(key, {x:…})`; data shown through `innerHTML` goes through `esc()`.

## Source Layout

- `libpolar.h` / `libpolar.c` — core types, constants, globals and prototypes (no UI)
- `import.c` — NMEA + VDR parsing, smoothing, STW/SOG denoising, engine filter, percentile
  aggregation, polar grid
- `polar_data.c` — `PolarData` model: .pol load/save, interpolation, display curve (PCHIP) and VMG
  optimal angles
- `boat_config.c` — boat inventory, polar definitions and routing, `boat.cfg` INI, recent boats
- `web/server.c` — HTTP server, JSON API, live capture, previous versions, authentication,
  POSIX/Windows portability layer
- `web/ui/` — the page: `texts.js` (all labels FR/EN, `QX` = definitions behind the `?` buttons), `help.js` (built-in
  help by page), `app.js`, `body.html`, `style.css`, `login.html`
- `web/polar_doctor_web.service`, `web/polar_doctor_web.default` — systemd unit and settings
- `web/icons/` — app icon (sail at the pole of its half polar): `make_icons.py` writes the SVGs,
  PNGs, `favicon.ico`, `polar_doctor.ico` (Windows exe, `web/polar_doctor.rc` + windres in the
  Makefile) and the generated `web/icons.h` (embedded, served without auth with the web manifest
  by `serve_static()`); all outputs are committed, regenerate only when the design changes

## Architecture

### Server
Single process, single thread, one `poll()` loop over the HTTP listening socket, the live
capture socket and a ~1 s tick (VDR tail). Requests are handled sequentially
(accept → read → respond → close); state (loaded polar, boat, live grids) is in globals.
The UI polls `/api/live` every second (no SSE/WebSocket).
Page = 5 hash routes (`#home`, `#polar[/tab|/ang]`, `#live`, `#import`, `#boat`), one task each, for people who open it
rarely: plain words first, expert settings folded, a message says what to do next. Diagram: capped to `CAP` (20 kn)
until the user asks for more; > `GAP` (25°) without a row is dotted; best angle at the edge of the measurements = unknown
(`edgeOf()`); the comparison is dashed for the chosen wind only. A click acts only within `NEAR` px of a curve, a drag turns the target
angle, a double-click only resets the zoom. During a capture `FOLLOW` = true (wind and angle), `'w'` (wind only) or false. The page never
switches polar by itself: `others()` suggests those that have a value. Coral = target, `--ink` = own boat. No target under engine
(`sailing()`) nor once the server is silent (`lostNet()`).
**Previous versions**: every rewrite of an existing polar first copies the file as is to
`<boat>/versions/<name>__YYYYMMDD_HHMMSS__<why>.pol` (`polar_backup()`, why = save|import|live|restore|retire), never purged;
one copy per capture. A failed copy refuses save/import (`err:"backup"`) but not live (`bakerr` in `/api/live`).
Replies carry `bak` (id, "" = the polar did not exist) so the page can offer Undo: `POST /api/restore?id=` (byte for byte,
itself backed up) or `POST /api/retire?name=` (moves the file to `versions/`, 409 `live` during a capture).
`versions/last_change` records the last operation (`change_note()`, `last:{t,why,polars:[{name,bak}]}` in `/api/boat`) for
the Home page's go-back; several restore/retire calls sharing `op=<digits>` count as one. `POST /api/rename?name=&to=`
renames the file, its versions, its definition in `boat.cfg` and `last_change` (409 `live`/`exists`). `GET
/api/versions`, `POST /api/addpolar?name=` (body = .pol text). `/api/import?mode=create[&name=]|update|one&name=|boat`:
`one` = that polar alone, `boat` = routed whatever is selected (`&main=&head=&sea=` = the same sails for the whole
import, `polar_router_t.fixed`, comments ignored), `update` = pre-2.9 behaviour, kept for scripts. Every POST accepts `&dir=<boat folder the page shows>`: 409 `otherboat` if another one is open (`jpost()` always sends it);
`/api/curve` and `/api/compare` take `&name=` for the same reason. `undo[].cells` in `/api/live` = cells computed with the capture's data.
Failure causes in `err`:
`nodata|nomatch|few|write|backup|noboat`. Import and live start are refused (400 `noboat`) without a boat or a polar.
`/api/live` also has `mean` (`[twa,bsp,tws]`, 1-min mean: the only speed comparable with the polar), `total` (points over
all polars) and `wf` (factor to 10 m wind). Main endpoints: `/api/polar`,
`/api/curve`, `/api/boat`, `/api/boats`, `/api/open`, `/api/newboat`, `/api/select`,
`/api/config` (GET JSON / POST INI), `/api/save` (POST .pol text), `/api/import`,
`/api/percentile`, `/api/live*`, `/api/upload?name=` (POST from the browser's file picker: `serve_upload()` is
dispatched in `handle_client()` *before* the 256 KB body read, checks auth on the headers alone,
then streams the raw body to a private `g_dir_make_tmp` folder, 1 GiB max; import lines
`upload:<id>`; files deleted once read, unclaimed ones after 1 h or on SIGTERM/SIGINT), `/api/compare?i=N` (polar N of the boat evaluated at the current
polar's TWS columns: dashed overlay + per-cell `grid`; `/api/curve?tws=X&i=N` for dynamic mode;
never drawn beyond its highest TWS). JSON is built in a `GString`
(`js_str()`, `js_list()`, `send_gjson()`), routes are matched with `route()`, parameters read with `query_str()`.
POSTs are validated by reloading a `.tmp` file; every write (`save_polar_file()`, `boat_config_save()`) goes
through `g_file_set_contents()` (atomic). The file on disk is what `load_polar_file()` understood
(tolerant: empty fields keep their column, decimal comma accepted, `nan`/`inf`/negative = empty cell, rows
sorted by TWA, duplicate or out-of-range TWA and non-increasing TWS columns dropped). `/api/polar` re-reads the
file each time and returns `name` + `rev` (MD5 of path and content); `/api/save?name=&rev=` writes that polar, 409
`changed` if the file is no longer that version (page asks, then resends without `rev`). Polar definition names become `<name>.pol`: `polar_name_ok()` (no path separator,
Windows-forbidden character or leading dot) in `boat_config_load()` and `/api/config` (400 `err:"name"`).
`config_names_err()` also refuses duplicate names (`err:"dup"`).
Live: `silent` in `/api/live` = seconds since the last byte or VDR row beyond `live_quiet_limit()` (the page
warns; a dead link may stay open), and `cur` is null once stale. Serial unplugged, TCP closed, or TCP open
but silent for `TCP_SILENT_S`: `live_link_lost()` saves new points, the capture stays on (`down` in `/api/live`) and
`live_serial_tick()` (same port name) / `live_tcp_tick()` reconnects at most every `LINK_RETRY_S`, without ever waiting (TCP address resolved once, at Start; only that
first connect waits, 3 s at most). The single loop must never block for long: accepted sockets
wait in `g_wait` until readable (browsers open idle connections in advance), then a request must be
complete within `REQ_HEAD_MS` + `REQ_BODY_MS` (`recv_until()`). A running capture is never dropped:
`live_save()` on SIGTERM/SIGINT, every `LIVE_AUTOSAVE` (600 s, `-DLIVE_AUTOSAVE=3` for tests) when points were
added (`live_autosave()`, `saved_at` in `/api/live` makes the page reload), before a second start, and when another boat is opened (`live_leave_boat()`);
a new `boat.cfg` remaps the grids to polars by name (`live_config_change()`). A failed write
keeps the grids (`g_live_unsaved`): Stop, Start and shutdown retry it, Start is refused while it fails, and so is a
`boat.cfg` that drops or renames a polar whose points cannot be written (`live_save_removed()`, 409 `err:"unsaved"`);
opening another boat drops them and says so. Repeated saves
must equal a single one: each grid keeps in `g_lfile[k]` the polar it started from (`base`, the `orig` of
`build_output_polar()`), never the file it wrote itself; if someone else changed the file (`rev`: table edit, import,
by hand), `live_rebase()` makes it the new base and replaces the seed points.
Core file I/O uses `g_fopen` (UTF-8 paths on Windows), never `fopen`.
Paths typed in the UI (import list, Open/New boat folder, VDR live source) go through
`boat_user_path()`: `~`/`~/` = home of the server's account, surrounding blanks/quotes stripped,
`file://` URIs decoded. Imported VDR databases are opened `SQLITE_OPEN_READWRITE` without
`SQLITE_OPEN_CREATE`: a mistyped `.db` path must not create a file, and a read-only connection to
a WAL database (qtVlm) would leave `-shm`/`-wal` files behind. Nothing is ever written to them.

Auth: login page + `pd_auth` cookie (HttpOnly, SameSite=Strict, 1 year) = HMAC-SHA256 of
`user:pass` with a server secret in `~/.config/polar_doctor/web_secret`; HTTP Basic is still
accepted for scripts. 401 responses carry no `WWW-Authenticate` (it would open the browser popup).
`/api/*` refuses cross-origin requests (`same_origin()`: `Sec-Fetch-Site` must be `same-origin`/`none`,
else an `Origin` must match `Host`; curl sends neither); without credentials, `host_ok()` also refuses
public host names (DNS rebinding): IPs, `localhost`, dot-less names, `.local`/`.lan`/`.home.arpa`/
`.internal` only. `--trust-ip` (env `POLAR_DOCTOR_WEB_TRUST_IP`/`WEB_TRUST_IP`, `web.conf`
`WEB_TRUST_IP`): IPv4 peers (`getpeername`) admitted without credentials, full rights (a
keyboard-less MFD), only under a local host name (`host_local()`, the same check `host_ok()` makes
without auth); same rule as n2k-mux-web. POST bodies need a `Content-Length` that fits `REQ_MAX` (411/413) and must arrive
whole (400): a truncated body must never replace a polar. Names inserted with `innerHTML` go through `esc()`.

### Data Processing Pipeline

1. **Input parsing**
   - NMEA0183: fields are split preserving empty fields (fixed positions) — `nmea_split()` /
     `nmea_field_num()`. Wind: `MWV` with reference `T` (true, water-referenced) has priority;
     its 0–360° angle is folded to a 0–180° TWA. `MWD` + heading is the fallback
     (ground-referenced, biased by current): `HDT`, or `HDG`/`VHW` magnetic + deviation +
     variation (from `HDG` or `RMC`; no variation known → heading ignored). `MWV,R` (apparent)
     is ignored. STW from `VHW`; SOG from RMC/VTG/VBW/RMA/OSD (`parse_sog_sentence()`).
   - Point assembly (0183 and N2K share `nmea_set_*` / `nmea_emit()`): a point is emitted only
     when wind AND STW were both received since the previous point (`wind_new`, `stw_new`) —
     a silent sensor yields no points, and one point per STW update rather than per wind
     sentence. Water wind keeps priority for `NMEA_WTRUE_HOLD` STW updates, then MWD takes
     over; a heading older than `NMEA_HEADING_HOLD` STW updates or a MWD without speed gives no point; SOG older than `NMEA_SOG_HOLD` STW updates is ignored (`nmea_sog_fresh()`).
   - NMEA 2000 as YDRAW text (`hh:mm:ss.ddd R <29-bit id> <bytes>`, n2k-mux TCP 2700):
     `parse_ydraw_line()` → `n2k_apply_frame()` fills the same `nmea_data_t` (130306 wind ref 4 =
     MWV,T priority, ref 3 / ref 0+heading fallback, apparent ignored; 128259 STW; 129026 SOG;
     127250 heading). All single-frame, no fast-packet. `parse_nav_line()` dispatches 0183 vs
     YDRAW per line — used by file import and live capture.
   - Actisense NGX-1/NGT-1 serial gateway (live source `ngx`, `port[@baud]`): `actisense_rx_byte()`
     unframes DLE STX…DLE ETX, checks the zero-sum checksum, keeps command 0x93 and feeds
     `n2k_apply_frame()`. The server sends `actisense_startup_frame()` (0xA1 11 02 00, "all
     PGNs") on open and every 20 s, like canboat's actisense-serial. Serial I/O is in
     web/server.c (`serial_open/read/write`: termios / CreateFileW), polled every 50 ms.
   - VDR SQLite: the `VDR` table's TWA/TWS/STW, plus SOG/RPM/COMMENT/TIME when present.
2. **Denoising / filtering**
   - **Sustained speed** (`sustain_t` / `sustain_push()`): each polar point is the mean of the
     last `SUSTAIN_WINDOW` (60 s) of samples, one per `SUSTAIN_STEP` (10 s) time slot. The window
     is emptied on a data gap > `SUSTAIN_GAP` (15 s), a tack/gybe (`twa_side()`, undecided within
     `SIDE_DEADBAND` of 0°/180° so dead-run TWA flicker is not a gybe) or a sail/sea change, so the
     minute after is not counted. Clocks: server monotonic time (live), VDR `TIME`, YDRAW line time,
     RMC date+time (`nmea_clock_fresh()`). Measured on real 10 s VDRs: instantaneous P90 was
     0.66 kn above sustained P90 (median), up to 4 kn in surfing cells.
   - Fallbacks: VDR with median step > 15 s (`vdr_median_step()`, e.g. 1 row/min) keeps raw rows;
     NMEA logs without RMC keep the old smoothing (`nmea_smoother_t`, 10 points).
   - qtVlm writes `-1000000` (`VDR_MISSING`) for missing TWA/TWS/STW: rows skipped explicitly.
   - Wind height: `tws_to_ref()` (boat_config.c) scales measured TWS to 10 m with the power law
     V10 = V × (10/h)^a (Expedition's formula; a = `WIND_SHEAR_DEFAULT` 0.11, Hsu 1994 / NOAA NDBC)
     when the open boat has `wind_height` (and optional `wind_shear`) in `[boat]`. Applied to
     measurements only (import + live), never to seeds from an existing .pol.
   - STW vs SOG debounce (`stw_sog_filter_t`): tracks the slowly-varying STW−SOG offset and
     rejects abrupt log glitches; `STW_SOG_RESEED` consecutive *consistent* rejections re-seed
     the offset (bad first sample, current change), erratic jumps stay rejected.
   - Engine filter (VDR): `RPM > 0` excluded, except while the comment holds the charge
     keyword (engine in neutral). The `RPM` column counts only if some row is > 0: without a sensor qtVlm
     writes 0 everywhere, which must not cancel the `Moteur` comment keyword. Inventory terms in comments:
     longest match wins (`comment_term()`). NMEA/N2K (import and live): `RPM` sentence (source `E` only:
     a shaft can freewheel under sail), PGN 127488 speed, 127493 gear; `nmea_engine_running()` =
     any of `ENGINE_MAX` instances with fresh (`NMEA_ENGINE_HOLD`) rpm > `ENGINE_RPM_MIN` (100)
     and gear not neutral → point dropped and sustain window reset. Live Engine button still works.
3. **Grid bucketing**: TWA 5° buckets, TWS 2 kn buckets; raw points kept in linked lists.
4. **Aggregation** (`aggregate_cell()`): each `data_point_t` carries the sailing time it
   represents (`w`: 10 s per sustained point, row interval for 1-row/min VDRs, 1 s for NMEA without
   RMC) and a `seed` flag (value taken from the existing .pol on update, weight `SEED_SECONDS`
   per bucket, shared by the values of a finer polar that fall in it).
   A new cell is published only with ≥ `g_min_cell_seconds` (default 300 s, `/api/mincell`, 1–10 min
   in the Boat page); a seeded cell keeps its value until new data reach that duration, then the
   percentile is computed over all points. Both settings survive a restart
   (`~/.config/polar_doctor/data_settings`, with the last live source and the Engine button; the sail/sea
   state deliberately does not: the page follows the server's and asks for it). Percentile `g_polar_percentile` (default P90, P50–P95 via
   `/api/percentile`) or a polar definition's own `pct` (`compute_polar_pct()`, `aggregate_cell_pct()`) is
   **duration-weighted** (each point at the middle of its weight share, linear interpolation): a
   higher existing value yields to worse new data between ~8 and ~19 min of sustained data.
5. **Output**: `.pol`, semicolon-separated; header `TWA\TWS;0;<tws…>` — the **TWS 0 column is
   a sentinel**, always present and never displayed. Built by `build_output_polar()`: row 0° always
   written at zero; with `orig` (import into an existing polar, live stop with routing) the existing
   polar's grid and values are kept exactly where no bucket has `g_min_cell_seconds` of new data
   (odd columns, 52° rows, zero storm column survive), new buckets outside its grid add rows/cols;
   interior holes are interpolated (TWS first, then TWA, never from the 0° row), exterior ones stay 0.
   `load_polar_from_grid()` = create mode (no orig).
6. **Dips** (UI only, Table view, `rowScan()` in `web/ui/app.js`): a cell lower (by > 0.05 kn) than a
   lighter-wind cell of its row, before the row's maximum, is highlighted; “Lisser…”
   lists them, none ticked, and linearly interpolates the ticked ones between the surrounding cells (Junk Rig Association method). Drops after
   the maximum (storm, reefs) are left alone. Never automatic, never saved without Save.
7. **Port/starboard check** (`side_compare()`): each point keeps its tack (`data_point_t.side`, window
   side for sustained points); for cells with ≥ `g_min_cell_seconds` on both tacks, weighted P90
   starboard − port; median, count > 0.5 kn and worst cell returned by `/api/import` and `/api/live`
   (`sides`), shown in the UI (live only when |median| ≥ 0.3 kn).
8. **Display curve and VMG** (`polar_curve()`, polar_data.c): one curve per TWS shared by the diagram,
   dynamic mode and VMG table. Knots = present rows with known BSP (between two TWS columns, linear;
   an empty cell in either column drops the row, except in the TWS 0 sentinel where 0 is real); the
   0° row is never a knot. Between knots: monotone cubic Hermite of BSP vs TWA (PCHIP, Fritsch-Carlson,
   scipy's slopes) — never above/below the neighbouring rows. `polar_curve_vmg()` maximises
   BSP·cos(TWA) on that curve (0.1° scan + golden section); no extrapolation outside the knots.
   JSON `pts` = `[twa, bsp, slope]`; the page evaluates the same Hermite (`hermAt()`), so the start of the thin
   (degraded VMG) line is the curve's tangent point and the VMG table matches the drawing.

### Update mode
"Update" seeds the grid from the existing polar and adds the new data, then re-aggregates at
the percentile: the polar can go up or down (no "keep only better" filter since 1.3.0).

### Multi-polar routing
A boat folder holds `boat.cfg` and its `.pol` files. Each polar definition has criteria
(mainsail / headsail / sea state; empty = any). During live capture every point goes to all
matching polars (`polar_def_matches`, case-insensitive), each grid seeded from its `.pol`.
Import "Dans les polaires du bateau" (`mode=boat`) does the same, as does `mode=update` when the selected polar is one of the definitions
(`selected_def()` ≥ 0): `serve_import()` sets `g_polar_router` (import.c routes VDR rows by the
sail/sea state read from comments, NMEA/YDRAW only to criteria-free defs), then aggregates each
grid that received points at `def_pct(k)` and rewrites/creates `<name>.pol` (1.x GTK behaviour,
lost in 2.0). A selected polar outside the definitions (CM50, `import_*`) is updated alone.
A definition may carry its own percentile (`; pct: 65` in `[polars]`, `PolarDef.pct`, 0 = global):
a "typical" P65 polar with the same criteria as a P90 one learns alongside it (`def_pct()` in live,
`selected_own_pct()` for an import into that polar alone).

### Key Data Structures
- `polar_grid_t`: `PG_MAX_ANGLES (181) × PG_MAX_SPEEDS (100)` linked lists of `data_point_t`
- `PolarData`: display/edit model, `MAX_ANGLES (181) × MAX_SPEEDS (100)` (~146 KB: keep it `static`, not on the stack)
- `nmea_data_t`: sentence-assembly state (latest TWA/TWS/STW/SOG/TWD/heading, `has_mwv_true`)
- `BoatConfig` / `PolarDef`: inventory and polar definitions

### Data Validation
TWA 0–180°, TWS 0–70 kn, BSP/STW 0–50 kn; NMEA checksums validated before parsing.

## Sample Test Files

Under `Test/`:
- VDR databases from passages (e.g. `Horta-SantaCruz.db`, `SantaCruz-Mindelo.db`) — simulation
  recordings, clean by construction (good for non-regression checks).
- `Comments.db` — exercises the `COMMENT`/`RPM` columns (charge keyword, sail/sea tags).
- `Hakefjord.nmea` — a real NMEA0183 log (RMC/RMA/VHW…, no wind sentences) for STW/SOG tests.
- `n2k-mux-sim.ydraw` — 5 s of NMEA 2000 YDRAW from the n2k-mux simulator (apparent + true/water
  wind, STW, SOG, heading), 150 s: 11 sustained points.

Unit tests: `tests/*.c`, run with `make test` (link the core modules, not the server).
Server tests: `tests/test_versions.py` (copies, undo, add/remove, import destinations), `tests/test_server.py` and `tests/test_reconnect.py` (TCP or serial source lost and back), run together with `make test-web` (Linux, python3, ~2 min, not run by CI).
