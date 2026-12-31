/* oc-spaghetti - print failure ("spaghetti") detection on the Creator 5, native.
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Watches the printer camera while a print is running, scores each frame with a
 * PrintGuard model (NCNN, MSA build) and acts when the risk stays high.
 * Web page + JSON API on port 8793.
 */
#define _GNU_SOURCE
#include "detect.h"
#include "happypage.h"
#include "json.h"
#include "util.h"
#include "oc_peer.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <malloc.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define VERSION "0.6.0"
#define WEB_PORT 8793
#define HIST_N 240          /* last frames for the live sparkline */
#define BUCKETS 1440        /* 24 h of one-minute buckets */
#define ALERTS_PER_PRINT 40
#define ALERTS_KEEP 200
#define JPEG_MAX (4 * 1024 * 1024)

static char ROOT[512], DATA[512], ALERTS[600], CFG_PATH[600], WEB_DIR[600], MODELS[600];
static const char *MODE_MARKER = "/usr/data/opencreator/tunneled/tunneled.sh";
static const char *API_CONFIG = "/usr/data/opencreator/api-server.json";

/* ------------------------------------------------------------------ config */

typedef struct {
    int enabled, light, consecutive, cooldown, safe_minutes, camera_loss_pause, camera_grace;
    double interval, threshold, quad[8];  /* zone corners tl,tr,br,bl (x,y in %) */
    char action[16];            /* notify | pause | pause_safe | cancel | custom */
    char custom_gcode[512];
    char camera_url[256];
    char moonraker_url[256];    /* empty = automatic (SoC local / SBC in tunneled) */
    int nt_enabled, nt_risk, nt_file, nt_layer, nt_time, nt_action, nt_photo, nt_extra;
    char nt_macro[128], nt_text[1024];   /* OpenCreator Notifier: macro and message */
    char lang[8];               /* auto | it | en */
} Config;

/* on/off settings of the OpenCreator Notifier card */
static const struct { const char *key; size_t off; int def; } NT[] = {
    {"nt_enabled", offsetof(Config, nt_enabled), 1},
    {"nt_risk", offsetof(Config, nt_risk), 1},
    {"nt_file", offsetof(Config, nt_file), 1},
    {"nt_layer", offsetof(Config, nt_layer), 1},
    {"nt_time", offsetof(Config, nt_time), 0},
    {"nt_action", offsetof(Config, nt_action), 1},
    {"nt_photo", offsetof(Config, nt_photo), 1},
    {"nt_extra", offsetof(Config, nt_extra), 1},
};
#define NT_N (sizeof(NT) / sizeof(NT[0]))
#define NT_AT(c, k) (*(int *)((char *)(c) + NT[k].off))

static Config CFG;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;   /* guards CFG and S */
static pthread_mutex_t det_mu = PTHREAD_MUTEX_INITIALIZER; /* the model: one user at a time (load/score/unload) */

static void cfg_defaults(Config *c)
{
    size_t i;
    memset(c, 0, sizeof(*c));
    for (i = 0; i < NT_N; i++) NT_AT(c, i) = NT[i].def;
    c->enabled = 1;
    c->light = 0;
    c->interval = 2;
    c->threshold = 0.75;
    c->consecutive = 3;
    c->cooldown = 60;
    c->safe_minutes = 15;
    c->camera_loss_pause = 0;
    c->camera_grace = 60;
    {   /* Creator 5 build plate as seen by the stock camera (corners tl,tr,br,bl in %) */
        static const double q[8] = {49.1, 20.9, 92.2, 27.4, 52.0, 75.3, 7.4, 29.5};
        memcpy(c->quad, q, sizeof(q));
    }
    snprintf(c->action, sizeof(c->action), "pause");
    snprintf(c->camera_url, sizeof(c->camera_url), "http://127.0.0.1:8080/?action=snapshot");
    snprintf(c->lang, sizeof(c->lang), "auto");
}

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static double jd(const Json *o, const char *k, double def)
{
    double v;
    Json *j = jget(o, k);
    return j && jto_double(j, &v) == 0 ? v : def;
}

/* src may be dst itself (setting not in the request): snprintf would empty it */
static void set_str(char *dst, size_t sz, const char *src)
{
    if (src != dst) snprintf(dst, sz, "%s", src);
}

static void cfg_from_json(Config *c, const Json *j)
{
    const char *s;
    Json *r;
    size_t i;
    for (i = 0; i < NT_N; i++)
        if ((r = jget(j, NT[i].key))) NT_AT(c, i) = jtruthy(r);
    set_str(c->nt_macro, sizeof(c->nt_macro), jstr_or(j, "nt_macro", c->nt_macro));
    str_trim(c->nt_macro);
    set_str(c->nt_text, sizeof(c->nt_text), jstr_or(j, "nt_text", c->nt_text));
    str_trim(c->nt_text);
    c->enabled = jget(j, "enabled") ? jtruthy(jget(j, "enabled")) : c->enabled;
    s = jstr_or(j, "model", c->light ? "light" : "standard");
    c->light = !strcmp(s, "light");
    c->interval = clampd(jd(j, "interval", c->interval), 1, 30);
    c->threshold = clampd(jd(j, "threshold", c->threshold), 0.05, 0.95);
    c->consecutive = (int)clampd(jd(j, "consecutive", c->consecutive), 1, 30);
    c->cooldown = (int)clampd(jd(j, "cooldown", c->cooldown), 0, 600);
    c->safe_minutes = (int)clampd(jd(j, "safe_minutes", c->safe_minutes), 1, 240);
    c->camera_loss_pause = jget(j, "camera_loss_pause") ? jtruthy(jget(j, "camera_loss_pause")) : c->camera_loss_pause;
    c->camera_grace = (int)clampd(jd(j, "camera_grace", c->camera_grace), 10, 600);
    s = jstr_or(j, "action", c->action);
    if (!strcmp(s, "notify") || !strcmp(s, "pause") || !strcmp(s, "pause_safe") || !strcmp(s, "cancel") ||
        !strcmp(s, "custom"))
        set_str(c->action, sizeof(c->action), s);
    set_str(c->custom_gcode, sizeof(c->custom_gcode), jstr_or(j, "custom_gcode", c->custom_gcode));
    s = jstr_or(j, "camera_url", c->camera_url);
    if (starts_with(s, "http://")) set_str(c->camera_url, sizeof(c->camera_url), s);
    s = jstr_or(j, "moonraker_url", c->moonraker_url);
    if (!*s || starts_with(s, "http://")) set_str(c->moonraker_url, sizeof(c->moonraker_url), s);
    s = jstr_or(j, "lang", c->lang);
    if (!strcmp(s, "auto") || !strcmp(s, "it") || !strcmp(s, "en")) set_str(c->lang, sizeof(c->lang), s);
    r = jget(j, "quad");
    if (r && r->t == J_ARR && r->len == 8) {
        double v[8];
        int k, ok = 1;
        for (k = 0; k < 8; k++) ok &= jto_double(r->items[k], &v[k]) == 0;
        if (ok) {
            for (k = 0; k < 8; k++) v[k] = clampd(v[k], 0, 100);
            memcpy(c->quad, v, sizeof(v));
        }
    } else if ((r = jget(j, "roi")) && r->t == J_ARR && r->len == 4) {   /* 0.1.0 rectangle */
        double v[4];
        int k, ok = 1;
        for (k = 0; k < 4; k++) ok &= jto_double(r->items[k], &v[k]) == 0;
        if (ok) {
            double q[8] = {v[0], v[1], v[0] + v[2], v[1], v[0] + v[2], v[1] + v[3], v[0], v[1] + v[3]};
            for (k = 0; k < 8; k++) q[k] = clampd(q[k], 0, 100);
            memcpy(c->quad, q, sizeof(q));
        }
    }
}

static Json *cfg_to_json(const Config *c)
{
    Json *j = jobj(), *r = jarr();
    int k;
    size_t i;
    for (i = 0; i < NT_N; i++) jset(j, NT[i].key, jbool(NT_AT(c, i)));
    jset(j, "nt_macro", jstr(c->nt_macro));
    jset(j, "nt_text", jstr(c->nt_text));
    jset(j, "enabled", jbool(c->enabled));
    jset(j, "model", jstr(c->light ? "light" : "standard"));
    jset(j, "interval", jdbl(c->interval));
    jset(j, "threshold", jdbl(c->threshold));
    jset(j, "consecutive", jint(c->consecutive));
    jset(j, "cooldown", jint(c->cooldown));
    jset(j, "action", jstr(c->action));
    jset(j, "safe_minutes", jint(c->safe_minutes));
    jset(j, "custom_gcode", jstr(c->custom_gcode));
    jset(j, "camera_url", jstr(c->camera_url));
    jset(j, "camera_loss_pause", jbool(c->camera_loss_pause));
    jset(j, "camera_grace", jint(c->camera_grace));
    jset(j, "moonraker_url", jstr(c->moonraker_url));
    jset(j, "lang", jstr(c->lang));
    for (k = 0; k < 8; k++) jpush(r, jdbl(round(c->quad[k] * 10) / 10));
    jset(j, "quad", r);
    return j;
}

static void cfg_load(void)
{
    size_t n;
    char *t = read_file(CFG_PATH, &n, 65536);
    cfg_defaults(&CFG);
    if (t) {
        Json *j = json_parse(t, n, NULL, 0);
        if (j && j->t == J_OBJ) cfg_from_json(&CFG, j);
        json_free(j);
        free(t);
    }
}

static int cfg_save(const Config *c)
{
    Json *j = cfg_to_json(c);
    size_t n;
    char *s = json_dump(j, 2, 0, &n);
    int rc = write_file_atomic(CFG_PATH, s, n, 0644);
    free(s);
    json_free(j);
    return rc;
}

/* ------------------------------------------------------------------ state */

typedef struct {
    char mode[12];              /* soc | tunneled */
    char moonraker[256];        /* URL in use */
    char pstate[24];            /* Klipper print_stats.state */
    char filename[256];
    int moon_ok, cam_ok, watching, printing;
    int ignored;                /* until the end of this print */
    int manual;                 /* 0 auto, 1 forced on, 2 forced off (until the end of this print) */
    int streak, alerts_print, cam_paused, layer, layers, check_warned;
    double print_time;
    double last_score, peak, decode_ms, infer_ms, last_frame_t, cam_fault_since;
    double cooldown_until, safety_deadline, check_at;
    double tile[8];
    int tiles, width, height;
    char check_cmd[16];         /* action to verify: PAUSE / CANCEL_PRINT */
    char last_alert[96], last_error[160];
    long frames, above, alerts_total;
    double sum;
    float hist[HIST_N];
    double hist_t[HIST_N];
    int hist_n, hist_i;
    struct { long minute; float max, sum; int n; } b[BUCKETS];
} State;

static State S;

static double mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static int tunneled(void)
{
    struct stat st;
    return stat(MODE_MARKER, &st) == 0 && (st.st_mode & 0111);
}

/* ------------------------------------------------------------------ moonraker */

/* SBC from the link, else from api-server's remote_host, else its name. v6: brackets needed. 0 ok */
static int sbc_ip(char *ip, size_t sz, int *v6)
{
    if (oc_peer_linked(ip, sz) == 0) {
        *v6 = 0;
        return 0;
    }
    char *t = read_file(API_CONFIG, NULL, 1 << 20), host[256] = "";
    if (t) {
        Json *j = json_parse(t, strlen(t), NULL, 0);
        snprintf(host, sizeof(host), "%s", j ? jstr_or(j, "remote_host", "") : "");
        str_trim(host);
        json_free(j);
        free(t);
    }
    *v6 = 0;
    return resolve_host_ip(host[0] ? host : "opencreatorsbc.local", ip, sz, v6);
}

static void moonraker_base(const Config *c, char *out, size_t sz)
{
    static char cached[256];
    static double at;
    if (c->moonraker_url[0]) {
        snprintf(out, sz, "%s", c->moonraker_url);
        return;
    }
    if (!tunneled()) {
        snprintf(out, sz, "http://127.0.0.1:7125");
        return;
    }
    if (!cached[0] || mono() - at > 60) {
        char ip[64];
        int v6;
        at = mono();
        if (sbc_ip(ip, sizeof(ip), &v6) == 0)
            snprintf(cached, sizeof(cached), v6 ? "http://[%s]:7125" : "http://%s:7125", ip);
        if (!cached[0]) snprintf(cached, sizeof(cached), "http://opencreatorsbc.local:7125");
    }
    snprintf(out, sz, "%s", cached);
}

/* print_stats -> state, filename, started (filament used or layer >= 1). 0 ok */
static int moonraker_status(const char *base, char *state, size_t ssz, char *file, size_t fsz, int *started,
                            int *layer, int *layers, double *secs)
{
    char url[400];
    HttpResp r;
    int rc = -1;
    snprintf(url, sizeof(url), "%s/printer/objects/query?print_stats", base);
    if (http_request("GET", url, NULL, NULL, 0, 4, 256 * 1024, &r) == 0 && r.status == 200) {
        Json *j = json_parse(r.body, r.len, NULL, 0);
        Json *ps = jget(jget(jget(j, "result"), "status"), "print_stats");
        if (ps) {
            double used = jd(ps, "filament_used", 0), cur = jd(jget(ps, "info"), "current_layer", 0);
            snprintf(state, ssz, "%s", jstr_or(ps, "state", "unknown"));
            snprintf(file, fsz, "%s", jstr_or(ps, "filename", ""));
            *started = used > 0 || cur >= 1;
            *layer = (int)cur;
            *layers = (int)jd(jget(ps, "info"), "total_layer", 0);
            *secs = jd(ps, "print_duration", 0);
            rc = 0;
        }
        json_free(j);
    }
    http_resp_free(&r);
    return rc;
}

static int moonraker_gcode(const char *base, const char *script)
{
    char url[400];
    HttpResp r;
    Json *b = jobj();
    char *body;
    size_t n;
    int rc;
    jset(b, "script", jstr(script));
    body = json_dump(b, -1, 0, &n);
    json_free(b);
    snprintf(url, sizeof(url), "%s/printer/gcode/script", base);
    rc = http_request("POST", url, "Content-Type: application/json\r\n", body, n, 90, 64 * 1024, &r);
    free(body);
    rc = rc == 0 && r.status == 200 ? 0 : -1;
    if (rc) LOGW("gcode failed (%s): %s", script, r.err[0] ? r.err : "HTTP error");
    http_resp_free(&r);
    return rc;
}

/* ------------------------------------------------------------------ camera */

static int camera_jpeg(const char *url, unsigned char **data, size_t *len)
{
    HttpResp r;
    *data = NULL;
    *len = 0;
    if (http_request("GET", url, "Accept: image/jpeg\r\n", NULL, 0, 4, JPEG_MAX, &r) != 0 || r.status != 200 ||
        r.len < 4 || r.len > JPEG_MAX || (unsigned char)r.body[0] != 0xFF || (unsigned char)r.body[1] != 0xD8) {
        http_resp_free(&r);
        return -1;
    }
    *data = (unsigned char *)r.body;
    *len = r.len;
    r.body = NULL;
    http_resp_free(&r);
    return 0;
}

static unsigned long long fnv(const unsigned char *p, size_t n)
{
    unsigned long long h = 1469598103934665603ULL;
    size_t i, step = n > 65536 ? n / 65536 : 1;   /* sample: enough to see a frozen feed */
    for (i = 0; i < n; i += step) h = (h ^ p[i]) * 1099511628211ULL;
    return h ^ n;
}

/* ------------------------------------------------------------------ alerts */

static void alerts_prune(void)
{
    DIR *d = opendir(ALERTS);
    struct dirent *e;
    char **names = NULL, path[900];
    int n = 0, cap = 0, i;
    if (!d) return;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 5 || strcmp(e->d_name + l - 4, ".jpg")) continue;
        if (n == cap) names = realloc(names, (cap = cap ? cap * 2 : 64) * sizeof(*names));
        names[n++] = xstrdup(e->d_name);
    }
    closedir(d);
    if (n > ALERTS_KEEP) {
        for (i = 0; i < n; i++)          /* names start with the date: sort = age */
            for (int k = i + 1; k < n; k++)
                if (strcmp(names[k], names[i]) < 0) { char *t = names[i]; names[i] = names[k]; names[k] = t; }
        for (i = 0; i < n - ALERTS_KEEP; i++) {
            snprintf(path, sizeof(path), "%s/%s", ALERTS, names[i]);
            unlink(path);
        }
    }
    for (i = 0; i < n; i++) free(names[i]);
    free(names);
}

static void alert_save(const unsigned char *jpeg, size_t len, double score, const char *why, char *name, size_t nsz)
{
    char path[900];
    time_t t = time(NULL);
    struct tm tm;
    localtime_r(&t, &tm);
    snprintf(name, nsz, "%04d%02d%02d-%02d%02d%02d_%s_%03d.jpg", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, why, (int)lround(score * 100));
    snprintf(path, sizeof(path), "%s/%s", ALERTS, name);
    if (jpeg && len) write_file_atomic(path, (const char *)jpeg, len, 0644);
    alerts_prune();
}

/* ------------------------------------------------------------------ OpenCreator Notifier */

/* Looked for at every message: opencreator_notifier (0.8.0+) here on the Creator, or oc-tunneled-notifier on the SBC. */
#define NOTIFIER_IMAGE_MAX (2 * 1024 * 1024)
#define NOTIFIER_CONFIG "/usr/data/opencreator/opencreator_notifier_data/config.json"

/* language of the messages: the page one, or the notifier one when "auto" */
static int msg_italian(const Config *c)
{
    char *t;
    int it = 0;
    if (strcmp(c->lang, "auto")) return !strcmp(c->lang, "it");
    if ((t = read_file(NOTIFIER_CONFIG, NULL, 1 << 20))) {
        Json *j = json_parse(t, strlen(t), NULL, 0);
        it = j && !strcmp(jstr_or(j, "language", ""), "it");
        json_free(j);
        free(t);
    }
    return it;
}

/* 1 if a notifier answers there. The ones before 0.10 do not know this page: any answer will do (any = 1) */
static int notifier_at(const char *base, int any)
{
    char url[128];
    HttpResp r;
    int ok;
    snprintf(url, sizeof(url), "%s/api/host", base);
    ok = http_request("GET", url, NULL, NULL, 0, 4, 65536, &r) == 0 &&
         (any || (r.status == 200 && r.body && strstr(r.body, "\"opencreator_notifier\"")));
    http_resp_free(&r);
    return ok;
}

/* base address of the notifier. In tunneled mode the one of the SBC comes first: the other keeps quiet. 0 found */
static int notifier_find(char *base, size_t sz, int *remote)
{
    int k, t = tunneled(), v6;
    char ip[64];
    for (k = 0; k < 2; k++) {
        *remote = t ? !k : k;
        if (!*remote) snprintf(base, sz, "http://127.0.0.1:8888");
        else if (sbc_ip(ip, sizeof(ip), &v6) != 0) continue;
        else snprintf(base, sz, v6 ? "http://[%s]:8888" : "http://%s:8888", ip);
        if (notifier_at(base, !*remote)) return 0;
    }
    return -1;
}

/* the SBC cannot read the files of the printer: the picture travels in the message */
static void notifier_embed(Json *j)
{
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const char *path = jstr_or(j, "image", "");
    unsigned char *d;
    char *out, *o;
    size_t n = 0, k;
    if (!*path) return;
    d = (unsigned char *)read_file(path, &n, NOTIFIER_IMAGE_MAX + 1);
    jdel(j, "image");
    out = d && n && n <= NOTIFIER_IMAGE_MAX ? malloc((n + 2) / 3 * 4 + 1) : NULL;
    if (!out) {
        jset(j, "photo", jbool(1));     /* the camera now, better than nothing */
    } else {
        for (o = out, k = 0; k < n; k += 3) {
            unsigned v = d[k] << 16 | (k + 1 < n ? d[k + 1] << 8 : 0) | (k + 2 < n ? d[k + 2] : 0);
            *o++ = A[v >> 18];
            *o++ = A[v >> 12 & 63];
            *o++ = k + 1 < n ? A[v >> 6 & 63] : '=';
            *o++ = k + 2 < n ? A[v & 63] : '=';
        }
        jset(j, "image_base64", jstrn(out, (size_t)(o - out)));
        free(out);
    }
    free(d);
}

/* 1 queued, 0 not sent (why filled). Takes msg */
static int notifier_post(Json *msg, char *why, size_t sz)
{
    HttpResp r;
    int ok = 0, remote, rc;
    char base[96], url[128], *body, *macro = NULL;
    size_t n;
    why[0] = 0;
    if (notifier_find(base, sizeof(base), &remote) != 0) {
        snprintf(why, sz, "not_found");
        json_free(msg);
        return 0;
    }
    if (remote) {
        notifier_embed(msg);
        if (!tunneled() && jget(msg, "macro")) {     /* the SBC would run it on its own Klipper, not on this printer */
            macro = xstrdup(jstr_or(msg, "macro", ""));
            jdel(msg, "macro");
        }
    }
    body = json_dump(msg, -1, 0, &n);
    json_free(msg);
    snprintf(url, sizeof(url), "%s/api/plugin-event", base);
    rc = http_request("POST", url, "Content-Type: application/json\r\n", body, n, 12, 65536, &r);
    free(body);
    if (rc != 0) {
        snprintf(why, sz, "%s", r.err[0] ? r.err : "not answering");
    } else {
        Json *j = json_parse(r.body, r.len, NULL, 0);
        ok = r.status == 200 && j && jtruthy(jget(j, "accepted"));
        if (r.status == 401 || r.status == 404) snprintf(why, sz, "version 0.8.0 or later needed");
        else if (!ok) snprintf(why, sz, "%s", j ? jstr_or(j, "reason", jstr_or(j, "error", "refused")) : "refused");
        else if (jget(j, "image_error")) LOGW("notifier: %s", jstr_or(j, "image_error", ""));
        json_free(j);
    }
    http_resp_free(&r);
    if (macro) moonraker_gcode("http://127.0.0.1:7125", macro);
    free(macro);
    return ok;
}

static Json *notifier_body(const char *title, const char *text, const char *macro, const char *image, int photo)
{
    Json *j = jobj();
    jset(j, "source", jstr("oc-spaghetti"));
    jset(j, "title", jstr(title));
    jset(j, "message", jstr(text));
    if (macro && *macro) jset(j, "macro", jstr(macro));
    if (image && *image) jset(j, "image", jstr(image));
    else jset(j, "photo", jbool(photo));
    return j;
}

static void *notifier_thread(void *arg)
{
    char why[160];
    if (notifier_post(arg, why, sizeof(why))) LOGI("notifier: queued");
    else LOGW("notifier: not sent (%s)", why);
    return NULL;
}

/* in background: pausing the printer never waits for the notifier. Takes msg */
static void notifier_async(Json *msg)
{
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 128 * 1024);
    if (pthread_create(&t, &at, notifier_thread, msg) != 0) { LOGW("notifier: no thread"); json_free(msg); }
    pthread_attr_destroy(&at);
}

typedef struct { char base[256], text[160], macro[128]; } ConsoleTest;

static void *console_thread(void *arg)
{
    ConsoleTest *t = arg;
    moonraker_gcode(t->base, t->text);
    if (t->macro[0]) moonraker_gcode(t->base, t->macro);
    free(t);
    return NULL;
}

/* Test of the page: the text in the console of Mainsail and the macro, in background. The macro only with the printer at
   rest, and never one that pauses, cancels or stops. Returns what happens to the macro: run | busy | skipped | "" (none) */
static const char *console_test(const Config *c, const char *pstate)
{
    static const char *const NEVER[] = {"PAUSE", "CANCEL_PRINT", "M25", "M112"};
    const char *m = c->nt_macro + strspn(c->nt_macro, " \t;"), *run = "";
    size_t n = strcspn(m, " \t;"), k;
    ConsoleTest *t = calloc(1, sizeof(*t));
    pthread_t id;
    pthread_attr_t at;
    if (*m) {
        run = !strcmp(pstate, "standby") || !strcmp(pstate, "complete") || !strcmp(pstate, "cancelled") ? "run" : "busy";
        for (k = 0; k < sizeof(NEVER) / sizeof(NEVER[0]); k++)
            if (n == strlen(NEVER[k]) && !strncasecmp(m, NEVER[k], n)) run = "skipped";
    }
    if (!t) return run;
    moonraker_base(c, t->base, sizeof(t->base));
    snprintf(t->text, sizeof(t->text), "RESPOND TYPE=error MSG=\"oc-spaghetti: TEST, print failure detected (risk %.2f)\"", c->threshold);
    if (!strcmp(run, "run")) snprintf(t->macro, sizeof(t->macro), "%s", c->nt_macro);
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 128 * 1024);
    if (pthread_create(&id, &at, console_thread, t) != 0) { LOGW("test: no thread"); free(t); }
    pthread_attr_destroy(&at);
    return run;
}

/* the text of the page plus the ticked details. why: risk | camera */
static char *notifier_text(const Config *c, int it, double score, const char *why, const char *file, int layer,
                           int layers, double secs)
{
    SB b;
    sb_init(&b);
    if (!strcmp(why, "camera"))
        sb_add(&b, it ? "Camera assente o bloccata" : "Camera lost or frozen");
    else
        sb_add(&b, c->nt_text[0] ? c->nt_text : it ? "Possibili spaghetti!" : "Possible print failure!");
    if (c->nt_risk && strcmp(why, "camera"))
        sb_addf(&b, "\n%s: %d%%", it ? "Rischio" : "Risk", (int)lround(score * 100));
    if (c->nt_file && file[0]) sb_addf(&b, "\nFile: %s", file);
    if (c->nt_layer && layer > 0) {
        sb_addf(&b, "\nLayer: %d", layer);
        if (layers > 0) sb_addf(&b, "/%d", layers);
    }
    if (c->nt_time && secs >= 1)
        sb_addf(&b, "\n%s: %dh %02dm", it ? "Tempo di stampa" : "Print time", (int)(secs / 3600), (int)(secs / 60) % 60);
    if (c->nt_action) {
        const char *a = c->action;
        sb_addf(&b, "\n%s: ", it ? "Azione" : "Action");
        if (!strcmp(a, "pause")) sb_add(&b, it ? "pausa" : "pause");
        else if (!strcmp(a, "pause_safe"))
            sb_addf(&b, it ? "pausa, ugelli spenti tra %d min" : "pause, nozzles off in %d min", c->safe_minutes);
        else if (!strcmp(a, "cancel")) sb_add(&b, it ? "stampa annullata" : "print cancelled");
        else if (!strcmp(a, "custom")) sb_add(&b, it ? "G-code personalizzato" : "custom G-code");
        else sb_add(&b, it ? "solo avviso" : "alert only");
    }
    return sb_take(&b);
}

/* other warnings: plain text, no macro and no photo */
static void notifier_extra(const Config *c, const char *it, const char *en)
{
    if (c->nt_enabled && c->nt_extra)
        notifier_async(notifier_body("OC Spaghetti", msg_italian(c) ? it : en, NULL, NULL, 0));
}

/* ------------------------------------------------------------------ monitor */

static void hist_add(double t, double score)
{
    long minute = (long)(time(NULL) / 60);
    int k = (int)(minute % BUCKETS);
    S.hist[S.hist_i] = (float)score;
    S.hist_t[S.hist_i] = t;
    S.hist_i = (S.hist_i + 1) % HIST_N;
    if (S.hist_n < HIST_N) S.hist_n++;
    if (S.b[k].minute != minute) { S.b[k].minute = minute; S.b[k].max = 0; S.b[k].sum = 0; S.b[k].n = 0; }
    if (score > S.b[k].max) S.b[k].max = (float)score;
    S.b[k].sum += (float)score;
    S.b[k].n++;
}

static void new_print_reset(void)
{
    S.ignored = 0;
    S.manual = 0;
    S.streak = 0;
    S.alerts_print = 0;
    S.cam_paused = 0;
    S.cam_fault_since = 0;
    S.safety_deadline = 0;
    S.check_at = 0;
    S.cooldown_until = 0;
}

static const char *action_gcode(const Config *c, char *buf, size_t sz)
{
    if (!strcmp(c->action, "pause") || !strcmp(c->action, "pause_safe")) return "PAUSE";
    if (!strcmp(c->action, "cancel")) return "CANCEL_PRINT";
    if (!strcmp(c->action, "custom") && c->custom_gcode[0]) {
        snprintf(buf, sz, "%s", c->custom_gcode);
        return buf;
    }
    return NULL;
}

/* called without the lock held */
static void do_alert(const Config *c, const char *base, const unsigned char *jpeg, size_t len, double score,
                     const char *why)
{
    char name[96], msg[256], buf[512], file[256];
    int saved, layer, layers;
    double secs;
    const char *g = action_gcode(c, buf, sizeof(buf));
    double now = mono();

    pthread_mutex_lock(&mu);
    S.alerts_print++;
    S.alerts_total++;
    S.cooldown_until = now + c->cooldown;
    S.streak = 0;
    S.check_warned = 0;
    saved = jpeg && len && S.alerts_print <= ALERTS_PER_PRINT;
    snprintf(file, sizeof(file), "%s", S.filename);
    layer = S.layer;
    layers = S.layers;
    secs = S.print_time;
    pthread_mutex_unlock(&mu);

    alert_save(saved ? jpeg : NULL, len, score, why, name, sizeof(name));
    if (c->nt_enabled) {        /* before the action: Moonraker answers only when the pause is over */
        int it = msg_italian(c), cam = !strcmp(why, "camera");
        char *text = notifier_text(c, it, score, why, file, layer, layers, secs), image[900] = "";
        if (c->nt_photo && saved && !cam) snprintf(image, sizeof(image), "%s/%s", ALERTS, name);
        notifier_async(notifier_body(it ? "Allarme stampa" : "Print alert", text, cam ? NULL : c->nt_macro, image,
                                     c->nt_photo && !cam));
        free(text);
    }
    if (!strcmp(why, "camera"))
        snprintf(msg, sizeof(msg), "RESPOND TYPE=error MSG=\"oc-spaghetti: camera lost or frozen\"");
    else
        snprintf(msg, sizeof(msg), "RESPOND TYPE=error MSG=\"oc-spaghetti: print failure detected (risk %.2f)\"", score);
    moonraker_gcode(base, msg);
    LOGW("ALERT %s risk=%.3f action=%s", why, score, g ? g : "notify only");

    if (g) moonraker_gcode(base, g);
    pthread_mutex_lock(&mu);
    snprintf(S.last_alert, sizeof(S.last_alert), "%s", name);
    if (g && (!strcmp(g, "PAUSE") || !strcmp(g, "CANCEL_PRINT"))) {
        snprintf(S.check_cmd, sizeof(S.check_cmd), "%.15s", g);
        S.check_at = now + 15;
    }
    if (!strcmp(c->action, "pause_safe")) S.safety_deadline = now + c->safe_minutes * 60.0;
    pthread_mutex_unlock(&mu);
}

static void heaters_off(const char *base)
{
    moonraker_gcode(base, "SET_HEATER_TEMPERATURE HEATER=extruder TARGET=0");
    moonraker_gcode(base, "SET_HEATER_TEMPERATURE HEATER=extruder1 TARGET=0");
    moonraker_gcode(base, "SET_HEATER_TEMPERATURE HEATER=extruder2 TARGET=0");
    moonraker_gcode(base, "SET_HEATER_TEMPERATURE HEATER=extruder3 TARGET=0");
    moonraker_gcode(base, "RESPOND TYPE=error MSG=\"oc-spaghetti: no answer after the alert, nozzle heaters off (bed kept warm)\"");
    LOGW("safety: nozzle heaters off");
}

static void *monitor_thread(void *arg)
{
    unsigned long long last_hash = 0;
    double frozen_since = 0, idle_since = 0;
    (void)arg;
    for (;;) {
        Config c;
        char base[256], state[24] = "unknown", file[256] = "";
        int started = 0, moon_ok, watching, finished, k_load, layer = 0, layers = 0;
        double secs = 0;
        double t0 = mono(), now;
        unsigned char *jpeg = NULL;
        size_t len = 0;

        pthread_mutex_lock(&mu);
        c = CFG;
        pthread_mutex_unlock(&mu);
        moonraker_base(&c, base, sizeof(base));
        moon_ok = moonraker_status(base, state, sizeof(state), file, sizeof(file), &started, &layer, &layers, &secs) == 0;
        now = mono();

        pthread_mutex_lock(&mu);
        snprintf(S.mode, sizeof(S.mode), "%s", tunneled() ? "tunneled" : "soc");
        snprintf(S.moonraker, sizeof(S.moonraker), "%s", base);
        S.moon_ok = moon_ok;
        if (!moon_ok) snprintf(state, sizeof(state), "%s", S.pstate[0] ? S.pstate : "unknown");  /* keep last */
        finished = strcmp(state, "printing") && strcmp(state, "paused");
        if (moon_ok && finished && (!strcmp(S.pstate, "printing") || !strcmp(S.pstate, "paused")))
            new_print_reset();                                   /* the print ended */
        if (moon_ok && strcmp(file, S.filename) && !finished) new_print_reset();
        snprintf(S.pstate, sizeof(S.pstate), "%s", state);
        snprintf(S.filename, sizeof(S.filename), "%s", file);
        if (moon_ok) { S.layer = layer; S.layers = layers; S.print_time = secs; }
        S.printing = !strcmp(state, "printing") && started;
        if (strcmp(state, "paused")) S.safety_deadline = 0;
        if (moon_ok && strcmp(state, "printing")) S.check_at = 0;   /* the pause worked: printing later is the user's choice */
        watching = c.enabled && !strcmp(state, "printing") && !S.ignored && S.manual != 2 &&
                   (started || S.manual == 1);
        S.watching = watching;
        {
            int safety = S.safety_deadline && now >= S.safety_deadline;
            int check = S.check_at && now >= S.check_at;
            char cmd[16];
            snprintf(cmd, sizeof(cmd), "%s", S.check_cmd);
            if (safety) S.safety_deadline = 0;
            if (check) S.check_at = 0;
            pthread_mutex_unlock(&mu);
            if (safety) {
                heaters_off(base);
                notifier_extra(&c, "Nessuna risposta dopo l'allarme: ugelli spenti, piatto ancora caldo",
                               "No answer after the alert: nozzles off, bed still warm");
            }
            if (check && moon_ok && !strcmp(state, "printing")) {   /* pause/cancel did not take: retry */
                int warned;
                LOGW("%s not confirmed, retrying", cmd);
                pthread_mutex_lock(&mu);
                warned = S.check_warned;
                S.check_warned = 1;
                pthread_mutex_unlock(&mu);
                if (!warned)
                    notifier_extra(&c, "ATTENZIONE: la stampante sta ancora stampando dopo l'allarme, riprovo",
                                   "WARNING: the printer is still printing after the alert, retrying");
                moonraker_gcode(base, cmd);
                pthread_mutex_lock(&mu);
                S.check_at = mono() + 30;
                pthread_mutex_unlock(&mu);
            }
        }

        if (!watching) {
            pthread_mutex_lock(&mu);
            S.streak = 0;
            S.cam_fault_since = 0;
            pthread_mutex_unlock(&mu);
            frozen_since = 0;
            if (!idle_since) idle_since = now;
            if (now - idle_since > 30) {                   /* free the model between prints */
                int was;
                pthread_mutex_lock(&det_mu);
                was = det_loaded();
                if (was) det_unload();
                pthread_mutex_unlock(&det_mu);
                if (was) { malloc_trim(0); LOGI("model unloaded"); }
            }
            sleep(2);
            continue;
        }
        idle_since = 0;
        pthread_mutex_lock(&det_mu);
        k_load = det_load(MODELS, c.light);
        pthread_mutex_unlock(&det_mu);
        if (k_load != 0) {
            pthread_mutex_lock(&mu);
            snprintf(S.last_error, sizeof(S.last_error), "cannot load the %s model", c.light ? "light" : "standard");
            pthread_mutex_unlock(&mu);
            sleep(5);
            continue;
        }

        /* camera: missing or frozen frames count as a fault */
        {
            int ok = camera_jpeg(c.camera_url, &jpeg, &len) == 0;
            unsigned long long h = ok ? fnv(jpeg, len) : 0;
            int frozen = ok && h == last_hash;
            if (ok && !frozen) frozen_since = 0;
            if (frozen && !frozen_since) frozen_since = now;
            last_hash = h;
            if (!ok || (frozen && now - frozen_since > 10)) {
                int act;
                pthread_mutex_lock(&mu);
                S.cam_ok = 0;
                S.streak = 0;
                if (!S.cam_fault_since) S.cam_fault_since = now;
                act = c.camera_loss_pause && !S.cam_paused && now - S.cam_fault_since >= c.camera_grace;
                if (act) S.cam_paused = 1;
                snprintf(S.last_error, sizeof(S.last_error), ok ? "camera frozen" : "camera not answering");
                pthread_mutex_unlock(&mu);
                if (act) {
                    Config cc = c;
                    snprintf(cc.action, sizeof(cc.action), "pause");
                    do_alert(&cc, base, jpeg, len, 0, "camera");
                }
                free(jpeg);
                sleep(2);
                continue;
            }
        }

        {
            DetResult r;
            int rc, fire;
            pthread_mutex_lock(&det_mu);
            rc = det_load(MODELS, c.light) == 0 ? det_score(jpeg, len, c.quad, &r) : -1;
            pthread_mutex_unlock(&det_mu);
            double s = r.score;
            pthread_mutex_lock(&mu);
            S.cam_ok = 1;
            S.cam_fault_since = 0;
            if (rc == 0) {
                S.last_score = s;
                S.decode_ms = r.decode_ms;
                S.infer_ms = r.infer_ms;
                S.tiles = r.tiles;
                S.width = r.width;
                S.height = r.height;
                memcpy(S.tile, r.tile, sizeof(S.tile));
                S.last_frame_t = now;
                S.frames++;
                S.sum += s;
                if (s > S.peak) S.peak = s;
                if (s >= c.threshold) { S.above++; S.streak++; } else S.streak = 0;
                hist_add(now, s);
                S.last_error[0] = 0;
            } else {
                snprintf(S.last_error, sizeof(S.last_error), "frame not scored (%d)", rc);
            }
            fire = rc == 0 && S.streak >= c.consecutive && now >= S.cooldown_until;
            pthread_mutex_unlock(&mu);
            if (fire) do_alert(&c, base, jpeg, len, s, "risk");
        }
        free(jpeg);
        malloc_trim(0);

        now = mono();
        if (now - t0 < c.interval) usleep((useconds_t)((c.interval - (now - t0)) * 1e6));
    }
    return NULL;
}

/* ------------------------------------------------------------------ http */

typedef struct {
    int fd;
    char method[8], path[512];
    char *body;
    size_t blen;
} Req;

static void send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) return;
        p += w;
        n -= (size_t)w;
    }
}

static void reply(int fd, int code, const char *ctype, const char *body, size_t n)
{
    char h[300];
    int l = snprintf(h, sizeof(h),
                     "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                     "Connection: close\r\n\r\n",
                     code, code == 200 ? "OK" : code == 404 ? "Not Found" : code == 400 ? "Bad Request" : "Error",
                     ctype, n);
    send_all(fd, h, (size_t)l);
    send_all(fd, body, n);
}

static void reply_json(int fd, Json *j)
{
    size_t n;
    char *s = json_dump(j, -1, 0, &n);
    reply(fd, 200, "application/json", s, n);
    free(s);
    json_free(j);
}

static void reply_err(int fd, int code, const char *msg)
{
    Json *j = jobj();
    char *s;
    size_t n;
    jset(j, "error", jstr(msg));
    s = json_dump(j, -1, 0, &n);
    reply(fd, code, "application/json", s, n);
    free(s);
    json_free(j);
}

static void serve_file(int fd, const char *path, const char *ctype)
{
    size_t n;
    char *t = read_file(path, &n, 8 * 1024 * 1024);
    if (!t) { reply_err(fd, 404, "not found"); return; }
    reply(fd, 200, ctype, t, n);
    free(t);
}

static Json *status_json(void)
{
    Json *j = jobj(), *t = jarr();
    double now = mono();
    int k;
    pthread_mutex_lock(&mu);
    jset(j, "version", jstr(VERSION));
    jset(j, "mode", jstr(S.mode));
    jset(j, "moonraker", jstr(S.moonraker));
    jset(j, "moonraker_ok", jbool(S.moon_ok));
    jset(j, "printer_state", jstr(S.pstate));
    jset(j, "filename", jstr(S.filename));
    jset(j, "printing", jbool(S.printing));
    jset(j, "watching", jbool(S.watching));
    jset(j, "camera_ok", jbool(S.cam_ok));
    jset(j, "model_loaded", jstr(det_loaded() == 2 ? "light" : det_loaded() == 1 ? "standard" : ""));
    jset(j, "ignored", jbool(S.ignored));
    jset(j, "manual", jstr(S.manual == 1 ? "on" : S.manual == 2 ? "off" : "auto"));
    jset(j, "score", jdbl(S.last_score));
    jset(j, "score_age", jdbl(S.last_frame_t ? now - S.last_frame_t : -1));
    jset(j, "streak", jint(S.streak));
    jset(j, "decode_ms", jdbl(round(S.decode_ms)));
    jset(j, "infer_ms", jdbl(round(S.infer_ms)));
    jset(j, "tiles", jint(S.tiles));
    jset(j, "frame_w", jint(S.width));
    jset(j, "frame_h", jint(S.height));
    for (k = 0; k < 8; k++) jpush(t, jdbl(round(S.tile[k] * 10) / 10));
    jset(j, "best_tile", t);
    jset(j, "cooldown_left", jdbl(S.cooldown_until > now ? S.cooldown_until - now : 0));
    jset(j, "safety_left", jdbl(S.safety_deadline > now ? S.safety_deadline - now : 0));
    jset(j, "alerts_print", jint(S.alerts_print));
    jset(j, "last_alert", jstr(S.last_alert));
    jset(j, "last_error", jstr(S.last_error));
    jset(j, "frames", jint(S.frames));
    jset(j, "above", jint(S.above));
    jset(j, "alerts_total", jint(S.alerts_total));
    jset(j, "avg", jdbl(S.frames ? S.sum / S.frames : 0));
    jset(j, "peak", jdbl(S.peak));
    pthread_mutex_unlock(&mu);
    return j;
}

static Json *history_json(void)
{
    Json *j = jobj(), *recent = jarr(), *mins = jarr();
    long now_min = (long)(time(NULL) / 60);
    double now = mono();
    int k;
    pthread_mutex_lock(&mu);
    for (k = 0; k < S.hist_n; k++) {
        int i = (S.hist_i - S.hist_n + k + HIST_N) % HIST_N;
        Json *p = jarr();
        jpush(p, jdbl(round((S.hist_t[i] - now) * 10) / 10));
        jpush(p, jdbl(round(S.hist[i] * 1000) / 1000));
        jpush(recent, p);
    }
    for (k = BUCKETS - 1; k >= 0; k--) {            /* oldest first, only minutes with frames */
        long m = now_min - k;
        int i = (int)(m % BUCKETS);
        if (S.b[i].minute == m && S.b[i].n) {
            Json *p = jarr();
            jpush(p, jint(m * 60));
            jpush(p, jdbl(round(S.b[i].sum / S.b[i].n * 1000) / 1000));
            jpush(p, jdbl(round(S.b[i].max * 1000) / 1000));
            jpush(mins, p);
        }
    }
    pthread_mutex_unlock(&mu);
    jset(j, "recent", recent);
    jset(j, "minutes", mins);
    return j;
}

static Json *alerts_json(void)
{
    Json *arr = jarr();
    DIR *d = opendir(ALERTS);
    struct dirent *e;
    char **names = NULL;
    int n = 0, cap = 0, i;
    if (d) {
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (l < 5 || strcmp(e->d_name + l - 4, ".jpg")) continue;
            if (n == cap) names = realloc(names, (cap = cap ? cap * 2 : 64) * sizeof(*names));
            names[n++] = xstrdup(e->d_name);
        }
        closedir(d);
    }
    for (i = 0; i < n; i++)
        for (int k = i + 1; k < n; k++)
            if (strcmp(names[k], names[i]) > 0) { char *t = names[i]; names[i] = names[k]; names[k] = t; }
    for (i = 0; i < n; i++) {
        jpush(arr, jstr(names[i]));
        free(names[i]);
    }
    free(names);
    return arr;
}

static int safe_name(const char *s)
{
    size_t l = strlen(s);
    if (l < 5 || l > 90 || strcmp(s + l - 4, ".jpg")) return 0;
    for (; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '-' || *s == '_' || *s == '.')) return 0;
    return 1;
}

/* ignore, watch, stop, start, resume. 0 done */
static int command(const char *cmd)
{
    char base[256];
    Config c;
    int ok = 1;
    pthread_mutex_lock(&mu);
    c = CFG;
    if (!strcmp(cmd, "ignore")) { S.ignored = 1; S.streak = 0; }
    else if (!strcmp(cmd, "watch")) { S.ignored = 0; S.manual = 0; }
    else if (!strcmp(cmd, "stop")) { S.manual = 2; S.streak = 0; }
    else if (!strcmp(cmd, "start")) { S.manual = 1; S.ignored = 0; }
    else if (!strcmp(cmd, "resume")) { S.safety_deadline = 0; S.check_at = 0; S.streak = 0; S.cooldown_until = mono() + c.cooldown; }
    else ok = 0;
    pthread_mutex_unlock(&mu);
    if (ok && !strcmp(cmd, "resume")) {
        moonraker_base(&c, base, sizeof(base));
        ok = moonraker_gcode(base, "RESUME") == 0;
    }
    if (ok && (!strcmp(cmd, "ignore") || !strcmp(cmd, "stop"))) LOGI("detection %s until the end of the print", cmd);
    return ok ? 0 : -1;
}

/* what an alert shows: console and macro (console_test), then a real message with sample data and the live camera */
static Json *notify_test(void)
{
    Config c;
    char *text, file[256], why[160], pstate[24];
    const char *run;
    int it, layer, layers, sent;
    double secs, score;
    Json *j;
    pthread_mutex_lock(&mu);
    c = CFG;
    snprintf(file, sizeof(file), "%s", S.filename[0] ? S.filename : "test.gcode");
    layer = S.layer > 0 ? S.layer : 12;
    layers = S.layer > 0 ? S.layers : 200;
    secs = S.print_time >= 1 ? S.print_time : 4980;
    score = c.threshold;
    snprintf(pstate, sizeof(pstate), "%s", S.pstate);
    pthread_mutex_unlock(&mu);
    it = msg_italian(&c);
    run = console_test(&c, pstate);
    text = notifier_text(&c, it, score, "risk", file, layer, layers, secs);
    sent = notifier_post(notifier_body(it ? "PROVA - Allarme stampa" : "TEST - Print alert", text, NULL, NULL,
                                       c.nt_photo), why, sizeof(why));
    free(text);
    j = jobj();
    jset(j, "sent", jbool(sent));
    jset(j, "reason", jstr(why));
    jset(j, "macro", jstr(run));
    return j;
}

/* the frame of now with the saved settings, no action. NULL, or why it has no score */
static const char *test_frame(DetResult *r, int *status)
{
    Config c;
    unsigned char *jpg;
    size_t n;
    int rc, had;
    pthread_mutex_lock(&mu);
    c = CFG;
    pthread_mutex_unlock(&mu);
    *status = 502;
    if (camera_jpeg(c.camera_url, &jpg, &n)) return "camera not answering";
    *status = 500;
    pthread_mutex_lock(&det_mu);
    had = det_loaded();
    rc = det_load(MODELS, c.light) ? -100 : det_score(jpg, n, c.quad, r);
    if (!had || rc == -100) det_unload();
    pthread_mutex_unlock(&det_mu);
    free(jpg);
    if (rc == -100) return "model";
    malloc_trim(0);
    return rc ? "frame not scored" : NULL;
}

/* ------------------------------------------------------------------ the page on the touchscreen */

static Json *screen_parts(void)
{
    Json *a = jarr();
    jpush(a, hp_part("risk", "bar", "Risk now", NULL, NULL));
    jpush(a, hp_part("enabled", "switch", "Detection during the prints", NULL, NULL));
    jpush(a, hp_part("print", "switch", "Watch this print", NULL, NULL));
    jpush(a, hp_part("resume", "button", "Resume print", "success", "Tap again to resume the print"));
    jpush(a, hp_part("test", "button", "Test the picture of now", NULL, NULL));
    jpush(a, hp_part("notify", "button", "Test notification", NULL, NULL));
    return a;
}

static Json *screen_values(void)
{
    Json *j = jobj();
    pthread_mutex_lock(&mu);
    jset(j, "risk", jint(S.last_frame_t && mono() - S.last_frame_t < 30 ? (int)(S.last_score * 100 + 0.5) : 0));
    jset(j, "enabled", jbool(CFG.enabled));
    jset(j, "print", jbool(!S.ignored && S.manual != 2));
    pthread_mutex_unlock(&mu);
    return j;
}

static Json *screen_hidden(void)
{
    Json *a = jarr();
    int paused, printing;
    pthread_mutex_lock(&mu);
    paused = !strcmp(S.pstate, "paused");
    printing = !strcmp(S.pstate, "printing");
    if (!paused) jpush(a, jstr("resume"));
    if ((!paused && !printing) || !CFG.enabled) jpush(a, jstr("print"));
    pthread_mutex_unlock(&mu);
    return a;
}

static void screen_line(char *t, size_t sz, const char **colour)
{
    int paused, busy;
    double age;
    pthread_mutex_lock(&mu);
    paused = !strcmp(S.pstate, "paused");
    busy = paused || !strcmp(S.pstate, "printing");
    age = S.last_frame_t ? mono() - S.last_frame_t : -1;
    if (!S.moon_ok) { snprintf(t, sz, "Moonraker is not answering"); *colour = "danger"; }
    else if (S.alerts_print && strlen(S.last_alert) > 20 && busy) {       /* 20261228-140530_risk_093.jpg */
        const char *a = S.last_alert;
        snprintf(t, sz, "ALERT at %.2s:%.2s: risk %d%%%s", a + 9, a + 11, atoi(a + strlen(a) - 7), paused ? ", the print is paused" : "");
        *colour = "danger";
    } else if (!CFG.enabled) { snprintf(t, sz, "Detection is off"); *colour = "warning"; }
    else if (S.ignored || S.manual == 2) { snprintf(t, sz, "Not watching until this print ends"); *colour = "warning"; }
    else if (!S.watching) snprintf(t, sz, paused ? "The print is paused" : "Waiting for a print");
    else if (S.last_error[0]) {
        snprintf(t, sz, "%c%s", toupper((unsigned char)S.last_error[0]), S.last_error + 1);
        *colour = "danger";
    } else if (age < 0 || age >= 30) snprintf(t, sz, "Watching: the first picture is on its way");
    else {
        if (age < 15) snprintf(t, sz, "Watching");
        else snprintf(t, sz, "Watching, last check %d s ago", (int)age);
        *colour = S.last_score >= CFG.threshold ? "warning" : "success";
    }
    pthread_mutex_unlock(&mu);
}

static void screen_work(const char *what, char *t, size_t sz, const char **colour)
{
    *colour = "danger";
    if (!strcmp(what, "resume")) {
        if (command("resume")) snprintf(t, sz, "It did not resume");
        else { snprintf(t, sz, "Resumed"); *colour = "success"; }
    } else if (!strcmp(what, "test")) {
        DetResult r;
        int status;
        double limit;
        const char *wrong = test_frame(&r, &status);
        pthread_mutex_lock(&mu);
        limit = CFG.threshold;
        pthread_mutex_unlock(&mu);
        if (wrong) { snprintf(t, sz, "%s", !strcmp(wrong, "model") ? "The model cannot be loaded" : wrong); return; }
        snprintf(t, sz, "Test: risk %d%%, the alert is at %d%%", (int)(r.score * 100 + 0.5), (int)(limit * 100 + 0.5));
        *colour = r.score >= limit ? "warning" : "success";
    } else {
        Json *j = notify_test();
        const char *why = jstr_or(j, "reason", "");
        if (jtruthy(jget(j, "sent"))) { snprintf(t, sz, "Notification sent"); *colour = "success"; }
        else snprintf(t, sz, "Not sent: %s", !strcmp(why, "not_found") ? "no notifier found" : !strcmp(why, "disabled") ? "switched off in the notifier" :
                      !strcmp(why, "no_services") ? "no service is on in the notifier" : !strcmp(why, "service_off") ? "the notifier is off" : why);
        json_free(j);
    }
}

static int screen_tap(const char *id, int on, char *err, size_t esz)
{
    if (!strcmp(id, "enabled")) {
        Config c;
        pthread_mutex_lock(&mu);
        CFG.enabled = on;
        c = CFG;
        pthread_mutex_unlock(&mu);
        if (cfg_save(&c)) { snprintf(err, esz, "It cannot be saved"); return -1; }
    } else if (!strcmp(id, "print")) {
        int was_off;
        pthread_mutex_lock(&mu);
        was_off = S.ignored || S.manual == 2;
        pthread_mutex_unlock(&mu);
        command(!on ? "stop" : was_off ? "watch" : "start");
    } else if (!strcmp(id, "resume")) {
        int paused;
        pthread_mutex_lock(&mu);
        paused = !strcmp(S.pstate, "paused");
        pthread_mutex_unlock(&mu);
        if (!paused) { snprintf(err, esz, "The print is not paused"); return -1; }
        hp_later("Resuming...", screen_work, "resume", 256 * 1024);
    } else if (!strcmp(id, "test")) hp_later("Testing: a few seconds...", screen_work, "test", 1024 * 1024);     /* the model runs there */
    else hp_later("Sending...", screen_work, "notify", 256 * 1024);
    return 0;
}

static int screen_moonraker(char *url, size_t sz)
{
    pthread_mutex_lock(&mu);
    snprintf(url, sz, "%s", S.moonraker);
    pthread_mutex_unlock(&mu);
    return url[0] ? 0 : -1;
}

static void screen_log(const char *text) { LOGI("%s", text); }

static void screen_start(void)
{
    static const HpConf page = {screen_parts, NULL, screen_values, screen_hidden, screen_line, screen_tap};
    static HsConf hs;
    const char *root = getenv("OC_DIR");        /* tests */
    hs.page = "oc-spaghetti";
    hs.key = "oc-spaghetti-screen";
    hs.agent = "oc_spaghetti";
    hs.version = VERSION;
    hs.data = DATA;
    hs.root = root && *root ? root : "/usr/data/opencreator";
    hs.moonraker = screen_moonraker;
    hs.log = screen_log;
    hp_start(&hs, &page);
}

static void handle(Req *q)
{
    const char *p = q->path;
    char path[900];
    char *qs = strchr(q->path, '?');
    if (qs) *qs = 0;

    if (!strcmp(q->method, "GET")) {
        if (!strcmp(p, "/") || !strcmp(p, "/index.html")) {
            snprintf(path, sizeof(path), "%s/index.html", WEB_DIR);
            serve_file(q->fd, path, "text/html; charset=utf-8");
        } else if (!strcmp(p, "/api/status")) {
            reply_json(q->fd, status_json());
        } else if (!strcmp(p, "/api/history")) {
            reply_json(q->fd, history_json());
        } else if (!strcmp(p, "/api/config")) {
            Json *j;
            pthread_mutex_lock(&mu);
            j = cfg_to_json(&CFG);
            pthread_mutex_unlock(&mu);
            reply_json(q->fd, j);
        } else if (!strcmp(p, "/api/screen")) {
            reply_json(q->fd, hp_shown());
        } else if (!strcmp(p, "/api/alerts")) {
            reply_json(q->fd, alerts_json());
        } else if (!strcmp(p, "/api/frame")) {
            char url[256];
            unsigned char *jpg;
            size_t n;
            pthread_mutex_lock(&mu);
            snprintf(url, sizeof(url), "%s", CFG.camera_url);
            pthread_mutex_unlock(&mu);
            if (camera_jpeg(url, &jpg, &n) == 0) {
                reply(q->fd, 200, "image/jpeg", (const char *)jpg, n);
                free(jpg);
            } else {
                reply_err(q->fd, 502, "camera not answering");
            }
        } else if (starts_with(p, "/alerts/") && safe_name(p + 8)) {
            snprintf(path, sizeof(path), "%s/%s", ALERTS, p + 8);
            serve_file(q->fd, path, "image/jpeg");
        } else {
            reply_err(q->fd, 404, "not found");
        }
        return;
    }
    if (strcmp(q->method, "POST")) { reply_err(q->fd, 400, "method"); return; }

    if (!strcmp(p, "/api/config")) {
        Json *j = q->body ? json_parse(q->body, q->blen, NULL, 0) : NULL;
        Config c;
        if (!j || j->t != J_OBJ) { json_free(j); reply_err(q->fd, 400, "bad json"); return; }
        pthread_mutex_lock(&mu);
        c = CFG;
        cfg_from_json(&c, j);
        CFG = c;
        pthread_mutex_unlock(&mu);
        json_free(j);
        if (cfg_save(&c)) { reply_err(q->fd, 500, "cannot save"); return; }
        LOGI("settings saved (model %s, action %s)", c.light ? "light" : "standard", c.action);
        reply_json(q->fd, cfg_to_json(&c));
    } else if (!strcmp(p, "/api/action")) {
        Json *j = q->body ? json_parse(q->body, q->blen, NULL, 0) : NULL;
        int rc = command(jstr_or(j, "cmd", ""));
        json_free(j);
        if (rc) { reply_err(q->fd, 400, "action failed"); return; }
        reply_json(q->fd, status_json());
    } else if (!strcmp(p, "/api/screen")) {
        Json *j = q->body ? json_parse(q->body, q->blen, NULL, 0) : NULL, *r;
        char err[160] = "bad json";
        r = j && j->t == J_OBJ ? hp_set(j, err, sizeof(err)) : NULL;
        json_free(j);
        if (r) reply_json(q->fd, r);
        else reply_err(q->fd, 400, err);
    } else if (!strcmp(p, "/api/notify-test")) {
        reply_json(q->fd, notify_test());
    } else if (!strcmp(p, "/api/test")) {
        DetResult r;
        int status, k;
        const char *wrong = test_frame(&r, &status);
        Json *j, *t;
        if (wrong) { reply_err(q->fd, status, wrong); return; }
        j = jobj();
        t = jarr();
        jset(j, "score", jdbl(r.score));
        jset(j, "tiles", jint(r.tiles));
        jset(j, "decode_ms", jdbl(round(r.decode_ms)));
        jset(j, "infer_ms", jdbl(round(r.infer_ms)));
        for (k = 0; k < 8; k++) jpush(t, jdbl(round(r.tile[k] * 10) / 10));
        jset(j, "best_tile", t);
        reply_json(q->fd, j);
    } else if (!strcmp(p, "/api/alerts/clear")) {
        Json *a = alerts_json();
        size_t k;
        for (k = 0; k < a->len; k++) {
            snprintf(path, sizeof(path), "%s/%s", ALERTS, a->items[k]->s);
            unlink(path);
        }
        json_free(a);
        reply_json(q->fd, alerts_json());
    } else {
        reply_err(q->fd, 404, "not found");
    }
}

static void *conn_thread(void *arg)
{
    Req q;
    char buf[16384], *hend, *cl;
    size_t used = 0, need;
    ssize_t n;
    struct timeval tv = {5, 0};
    memset(&q, 0, sizeof(q));
    q.fd = (int)(intptr_t)arg;
    setsockopt(q.fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(q.fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    while (used < sizeof(buf) - 1 && (n = recv(q.fd, buf + used, sizeof(buf) - 1 - used, 0)) > 0) {
        used += (size_t)n;
        buf[used] = 0;
        if ((hend = strstr(buf, "\r\n\r\n"))) {
            size_t hl = (size_t)(hend - buf) + 4, blen = 0;
            if ((cl = strcasestr(buf, "\r\nContent-Length:")) && cl < hend) blen = strtoul(cl + 17, NULL, 10);
            if (blen > sizeof(buf) - 1 - hl) break;
            need = hl + blen;
            while (used < need && (n = recv(q.fd, buf + used, need - used, 0)) > 0) used += (size_t)n;
            buf[used] = 0;
            if (sscanf(buf, "%7s %511s", q.method, q.path) == 2) {
                q.body = blen ? buf + hl : NULL;
                q.blen = used - hl;
                handle(&q);
            }
            break;
        }
    }
    close(q.fd);
    malloc_trim(0);
    return NULL;
}

static void spawn(void *(*fn)(void *), void *arg, size_t stack)
{
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, stack);
    if (pthread_create(&t, &at, fn, arg)) LOGE("pthread_create failed");
    pthread_attr_destroy(&at);
}

int main(int argc, char **argv)
{
    int ls, one = 1, port = WEB_PORT, k;
    struct sockaddr_in sa;
    char exe[512];
    const char *data = "/usr/data/opencreator/oc_spaghetti_data";

    for (k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "--data-dir") && k + 1 < argc) data = argv[++k];
        else if (!strcmp(argv[k], "--port") && k + 1 < argc) port = atoi(argv[++k]);
    }
    mallopt(M_ARENA_MAX, 1);                 /* one heap for all threads */
    mallopt(M_TRIM_THRESHOLD, 64 * 1024);
    signal(SIGPIPE, SIG_IGN);

    {   /* plugin root = parent of the folder holding this binary */
        ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        char *s;
        if (n <= 0) return 1;
        exe[n] = 0;
        if ((s = strrchr(exe, '/'))) *s = 0;
        if ((s = strrchr(exe, '/'))) *s = 0;
        snprintf(ROOT, sizeof(ROOT), "%s", exe);
    }
    snprintf(DATA, sizeof(DATA), "%s", data);
    snprintf(ALERTS, sizeof(ALERTS), "%s/alerts", DATA);
    snprintf(CFG_PATH, sizeof(CFG_PATH), "%s/config.json", DATA);
    snprintf(WEB_DIR, sizeof(WEB_DIR), "%s/web", ROOT);
    snprintf(MODELS, sizeof(MODELS), "%s/models", ROOT);
    mkdir_p(ALERTS, 0755);
    log_open("/tmp/oc-spaghetti.log");
    cfg_load();
    if (access(CFG_PATH, F_OK)) cfg_save(&CFG);

    spawn(monitor_thread, NULL, 1024 * 1024);   /* NCNN inference runs here */
    screen_start();

    ls = socket(AF_INET, SOCK_STREAM, 0);
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(ls, (struct sockaddr *)&sa, sizeof(sa)) || listen(ls, 16)) {
        LOGE("cannot listen on port %d: %s", port, strerror(errno));
        fprintf(stderr, "cannot listen on port %d\n", port);
        return 1;
    }
    LOGI("oc-spaghetti %s started, web on port %d", VERSION, port);
    printf("oc-spaghetti %s listening on port %d\n", VERSION, port);
    fflush(stdout);
    for (;;) {
        int c = accept(ls, NULL, NULL);
        if (c >= 0) spawn(conn_thread, (void *)(intptr_t)c, 512 * 1024);   /* /api/test runs the model here */
    }
}
