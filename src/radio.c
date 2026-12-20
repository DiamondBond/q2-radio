/* Internet Radio for the Shanling Q2, a Q2 Pod card app (README.md). Its pages are Q2 Pod's own
 * lists, which this program fills over Q2SPOT/1 (q2-pod's docs/librespot.md): the card's favourite
 * stations (CARD/Radio's .m3u and .pls files) and radio-browser.info's directory, fetched with the
 * Q2's own libcurl. A station plays in Q2 Pod's station player, which shows the song a station plays
 * and starts it again when it drops: the list it is in goes to STATIONS ("source" in the caps). An
 * older Q2 Pod plays it in its own player as a URL queue (URLS). Either way the side buttons step
 * through that list, and Now Playing's heart is a favourite here (FAV_LOG). */
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define CARD "/mnt/mmc"
#define RADIO_DIR CARD "/Radio"
#define FAVS RADIO_DIR "/favourites.m3u"
#define LAST RADIO_DIR "/.last"        /* the station last played, as an .m3u */
#define FAV_LOG "/fav.log" /* Now Playing's heart presses, from Q2 Pod */
#define FAV_TAKING FAV_LOG ".taking"
#define SOCK "/tmp/q2-radio.browse.sock"
#define CAPS "/tmp/q2-addon.caps" /* the firmware's card-app words */
#define PLAY "/tmp/q2-radio.play"
#define URLS "/tmp/q2-radio.urls"      /* the queue Q2 Pod's player plays */
#define STATIONS "/tmp/q2-radio.stations" /* or, where Q2 Pod has a station player, the list */
#define CA_FILE "/etc/scrobble-ca.pem" /* Q2 Pod's bundle: ISRG Root X1 signs the directory */
#define API "https://all.api.radio-browser.info" /* the directory's round-robin name */
#define QUERY "?order=votes&reverse=true&limit=100&hidebroken=true"
#define ALBUM "Internet Radio" /* a station's album line on Now Playing */
#define RADIO_MAX 200          /* stations, countries or genres a list holds */
#define FETCH_MAX (256 << 10)
#define REPLY_MAX (64 << 10) /* Q2SPOT/1's limits */
#define REQ_MAX (8 << 10)
#define ROWS 50
#define URL_MAX 1024 /* Q2 Pod's player passes over a longer address (its AU_PATH) */
#define STATION_URL 512 /* and its station player one this long */
/* A queue line at most: an address under URL_MAX, a 255-byte name and 24 bytes more (an address
 * that long has no item), 1,302 in all. RADIO_MAX of them are under the 256 KB the player reads. */
#define LINE_ROOM 1536
#define STATION_MAX 1000 /* a favourite's name and address together, as a line of the file */
#define ITEM_MAX 128     /* and Now Playing has no heart for a longer item */
/* No request this long: the app ends, and the next page starts it again. The station plays on:
 * its queue is the player's. */
#define IDLE_S 600
#define KEEP_S 600 /* a list of the directory's is fetched again after this long */

/* A path, under RADIO_ROOT on a computer (the checks), as it is on the Q2 otherwise. */
static const char *R(const char *path) {
    static char buf[4][600];
    static unsigned k;
    const char *root = getenv("RADIO_ROOT");
    char *b = buf[k++ & 3];
    const char *dir = "";
    if (!strcmp(path, FAV_LOG) || !strcmp(path, FAV_TAKING)) {
        dir = getenv("Q2_APP_DIR");
        if (!dir || !*dir) dir = CARD "/.radio";
    }
    snprintf(b, sizeof *buf, "%s%s%s", root ? root : "", dir, path);
    return b;
}

/* path written whole: a temp beside it, synced, then renamed over it. 1 when it was. */
static int put_file(const char *path, const void *data, size_t n) {
    char tmp[640];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    int ok = f && fwrite(data, 1, n, f) == n;
    if (f && (fflush(f) || fsync(fileno(f)))) ok = 0;
    if (f && fclose(f)) ok = 0;
    if (ok && !rename(tmp, path)) return 1;
    unlink(tmp);
    return 0;
}

/* Seconds that only run forward: the Q2's clock is often set, over Wi-Fi, after the app starts. */
static time_t uptime(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}

static unsigned hash(const char *s) { /* FNV-1a 32 */
    unsigned h = 2166136261u;
    for (; *s; ++s) h = (h ^ (unsigned char)*s) * 16777619u;
    return h;
}

/* ---- Lists -------------------------------------------------------------------------------- */

/* A list's text, cut into strings in place; name and url (a country's code or a genre for those
 * lists) are offsets into it. key: the op and argument it answers, at: when it was made. */
typedef struct {
    char *buf;
    unsigned len;
    int n, truncated;
    unsigned name[RADIO_MAX + 1], url[RADIO_MAX + 1];
    char key[160];
    time_t at;
} list_t;

/* The line at s cut off; returns the next one's start. */
static char *line(char *s) {
    while (*s && *s != '\n' && *s != '\r') ++s;
    if (*s) *s++ = 0;
    return s;
}

/* A station's .pls key: N of its line's FileN=, len bytes before the '='; title, the last TitleN='s
 * offset, set on the first of the sorted keys equal to it. */
typedef struct {
    const char *key;
    unsigned len, title;
    int i;
} pls_key_t;

/* Two keys' order, case-insensitive, through a's '=': b's ends at an '=' too, so they differ there
 * at the latest. */
static int key_order(const void *a, const void *b) {
    const pls_key_t *x = a, *y = b;
    return strncasecmp(x->key, y->key, x->len + 1);
}

/* An .m3u's or .pls's stations in buf, at most max (RADIO_MAX + 1 at most): #EXTINF names the next
 * URL, a .pls's FileN= is a URL and TitleN= names FileN regardless of their order. A line without
 * "://" is no station. The stations' keys are sorted and each TitleN= looked up in them, so a list
 * costs its length times log2 of its stations, not its TitleN= lines times its stations' lines. */
static int playlist(char *buf, unsigned *name, unsigned *url, int max) {
    int n = 0, nk = 0;
    char *end = buf + strlen(buf);
    unsigned named = 0; /* 1 + the pending #EXTINF name's offset */
    pls_key_t keys[RADIO_MAX + 1];
    for (char *s = buf, *next; *s; s = next) {
        next = line(s);
        while (*s == ' ' || *s == '\t') ++s;
        char *v = strstr(s, "="), *comma = strstr(s, ",");
        int file = v && !strncasecmp(s, "File", 4) && s[4] != ':'; /* FileN=, no file:// URL */
        if (!strncasecmp(s, "#EXTINF:", 8))
            named = comma && comma[1] ? (unsigned)(comma + 1 - buf) + 1 : 0;
        else if (n < max && *s != '#' && !(v && !strncasecmp(s, "Title", 5)) &&
                 strstr(file ? v : s, "://")) {
            url[n] = (unsigned)((file ? v + 1 : s) - buf);
            name[n] = named ? named - 1 : url[n];
            if (v && !strncasecmp(s, "File", 4)) /* a URL line File:x= too: key :x */
                keys[nk++] = (pls_key_t){ s + 4, (unsigned)(v - s - 4), 0, n };
            named = 0, ++n;
        }
    }
    qsort(keys, (unsigned)nk, sizeof *keys, key_order);
    for (char *s = buf; s < end; s += strlen(s) + 1) {
        while (*s == ' ' || *s == '\t') ++s;
        char *v = strstr(s, "=");
        if (!v || strncasecmp(s, "Title", 5) || v <= s + 5 || !v[1]) continue;
        pls_key_t want = { .key = s + 5 };
        int lo = 0, hi = nk; /* the first key not before want's */
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (key_order(keys + mid, &want) < 0)
                lo = mid + 1;
            else
                hi = mid;
        }
        if (lo < nk && !key_order(keys + lo, &want))
            keys[lo].title = (unsigned)(v + 1 - buf); /* a later TitleN= replaces it */
    }
    for (int k = 0; k < nk; ++k) { /* equal keys take their first's title */
        if (k && !key_order(keys + k - 1, keys + k)) keys[k].title = keys[k - 1].title;
        if (keys[k].title) name[keys[k].i] = keys[k].title;
    }
    return n;
}

/* radio-browser's CSV in buf (a header, then name,stationcount or name,iso_3166_1,stationcount;
 * a name may be quoted and hold commas), at most max: name, and key the code (coded) or the name.
 */
static int choices(char *buf, unsigned *name, unsigned *key, int max, int coded) {
    int n = 0;
    for (char *s = line(buf) /* past the header */, *next; *s && n < max; s = next) {
        next = line(s);
        char *c = strrchr(s, ','), *k = s;
        if (!c) continue;
        *c = 0; /* the count */
        if (coded && (c = strrchr(s, ','))) *c = 0, k = c + 1;
        if (*s == '"' && (c = strrchr(s + 1, '"'))) *c = 0, ++s;
        if (!coded) k = s;
        if (!*s || !*k) continue;
        name[n] = (unsigned)(s - buf);
        key[n++] = (unsigned)(k - buf);
    }
    return n;
}

/* s %-encoded into out (n bytes) as a URL's path segment. */
static void url_escape(const char *s, char *out, unsigned n) {
    static const char hex[] = "0123456789ABCDEF";
    for (; *s && n > 3; ++s) {
        unsigned char c = (unsigned char)*s;
        if (((c | 32) >= 'a' && (c | 32) <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
            c == '_' || c == '.' || c == '~')
            *out++ = (char)c, --n;
        else
            *out++ = '%', *out++ = hex[c >> 4], *out++ = hex[c & 15], n -= 3;
    }
    *out = 0;
}

static void list_free(list_t *l) {
    free(l->buf);
    memset(l, 0, sizeof *l);
}

/* len bytes of text into l, a copy, parsed as a playlist or (pick) radio-browser's CSV. */
static void list_set(list_t *l, const char *text, unsigned len, int pick, int coded) {
    list_free(l);
    if (!(l->buf = calloc(len + 1, 1))) return;
    memcpy(l->buf, text, len);
    l->len = len;
    l->n = pick ? choices(l->buf, l->name, l->url, RADIO_MAX, coded)
                : playlist(l->buf, l->name, l->url, RADIO_MAX + 1);
    l->truncated = l->n > RADIO_MAX;
    if (l->truncated) l->n = RADIO_MAX;
}

static const char *name_of(const list_t *l, int i) { return l->buf + l->name[i]; }
static const char *url_of(const list_t *l, int i) { return l->buf + l->url[i]; }

/* a before b A-Z, as Q2 Pod's library sorts: without a leading "The", case ignored. */
static int before(const char *a, const char *b) {
    if (!strncasecmp(a, "The ", 4)) a += 4;
    if (!strncasecmp(b, "The ", 4)) b += 4;
    return strcasecmp(a, b) < 0;
}

/* l A-Z, stable, so equal names keep the directory's vote order. ponytail: insertion sort,
 * RADIO_MAX (200) rows once per fetch; qsort with an index for the tie if lists grow. */
static void list_sort(list_t *l) {
    for (int i = 1; i < l->n; ++i)
        for (int k = i; k > 0 && before(name_of(l, k), name_of(l, k - 1)); --k) {
            unsigned n = l->name[k], u = l->url[k];
            l->name[k] = l->name[k - 1], l->url[k] = l->url[k - 1];
            l->name[k - 1] = n, l->url[k - 1] = u;
        }
}

/* path's bytes appended to buf at *n, below cap, then a newline: whether it was read whole, or
 * isn't there. */
static int slurp(const char *path, char *buf, unsigned *n, unsigned cap) {
    FILE *f = *n + 2 <= cap ? fopen(path, "rb") : 0; /* full: cap - *n - 2 would wrap */
    if (!f) return access(path, F_OK) != 0;
    *n += (unsigned)fread(buf + *n, 1, cap - *n - 2, f);
    char extra;
    int ok = !fread(&extra, 1, 1, f) && !ferror(f);
    buf[(*n)++] = '\n';
    fclose(f);
    return ok;
}

/* url's index in l, else -1. */
static int index_of(const list_t *l, const char *url) {
    for (int k = 0; k < l->n; ++k)
        if (!strcmp(url_of(l, k), url)) return k;
    return -1;
}

/* path's stations after those l has, its text at l->len of l's FETCH_MAX + 1 bytes: whether it was
 * read whole, or isn't there. Each file is parsed by itself, so one .pls's Title1= never names
 * another's File1=, and a station whose address l already has is left out. */
static int list_add(list_t *l, const char *path) {
    unsigned at = l->len, name[RADIO_MAX + 1], url[RADIO_MAX + 1];
    int ok = slurp(path, l->buf, &l->len, FETCH_MAX);
    ok = ok && strlen(l->buf + at) == l->len - at; /* an embedded NUL would hide what follows it */
    int n = playlist(l->buf + at, name, url, RADIO_MAX + 1);
    for (int i = 0; i < n; ++i) {
        if (index_of(l, l->buf + at + url[i]) >= 0) continue;
        if (l->n == RADIO_MAX) {
            l->truncated = 1;
            break;
        }
        l->name[l->n] = at + name[i], l->url[l->n++] = at + url[i];
    }
    if (l->len < FETCH_MAX) ++l->len; /* the NUL that ends this file's text */
    return ok;
}

/* Favourites into l: favourites.m3u, then (all) every other .m3u and .pls in RADIO_DIR, 200
 * stations in all; 0 when favourites.m3u couldn't be read whole. */
static int favs_read(list_t *l, int all) {
    char path[600];
    list_free(l);
    if (!(l->buf = calloc(FETCH_MAX + 1, 1))) return 0;
    int ok = list_add(l, R(FAVS));
    DIR *dir = all ? opendir(R(RADIO_DIR)) : 0;
    for (struct dirent *e; dir && (e = readdir(dir));) {
        const char *dot = strrchr(e->d_name, '.');
        if (e->d_name[0] == '.' || !dot || (strcasecmp(dot, ".m3u") && strcasecmp(dot, ".pls")) ||
            !strcasecmp(e->d_name, "favourites.m3u"))
            continue;
        snprintf(path, sizeof path, "%s/%s", R(RADIO_DIR), e->d_name);
        list_add(l, path);
    }
    if (dir) closedir(dir);
    return ok;
}

/* An .m3u at path, written whole: l's stations but skip, then more's station at. */
static int m3u_write(const char *path, const list_t *l, int skip, const list_t *more, int at) {
    size_t room = 16, n = 0;
    for (int i = 0; i < l->n; ++i) room += strlen(name_of(l, i)) + strlen(url_of(l, i)) + 16;
    if (more) room += strlen(name_of(more, at)) + strlen(url_of(more, at)) + 16;
    char *t = malloc(room);
    if (!t) return 0;
    n += (size_t)sprintf(t, "#EXTM3U\n");
    for (int i = 0; i <= l->n; ++i) {
        const list_t *from = i < l->n ? l : more;
        int k = i < l->n ? i : at;
        if (i == skip || !from) continue;
        n += (size_t)sprintf(t + n, "#EXTINF:-1,%s\n%s\n", name_of(from, k), url_of(from, k));
    }
    int ok = put_file(path, t, n);
    free(t);
    return ok;
}

/* l's station i in favourites.m3u (want 1), out of it (0), or the other of what it is (-1): what
 * it is now, -1 when the file couldn't be read whole or written. A file already at RADIO_MAX is
 * never rewritten to take one more, so nothing past it is lost, and a station over STATION_MAX is
 * not taken, so the file stays one that reads whole. */
static int fav_put(const list_t *l, int i, int want) {
    list_t favs = { 0 };
    int ok = favs_read(&favs, 0), found = index_of(&favs, url_of(l, i));
    int on = want < 0 ? found < 0 : want;
    if (ok && on != (found >= 0)) {
        if (favs.truncated || (on && (favs.n == RADIO_MAX ||
                                      strlen(name_of(l, i)) + strlen(url_of(l, i)) > STATION_MAX)))
            ok = 0;
        mkdir(R(RADIO_DIR), 0777);
        ok = ok && m3u_write(R(FAVS), &favs, on ? -1 : found, on ? l : 0, i);
    }
    list_free(&favs);
    return ok ? on : -1;
}

/* ---- The directory ------------------------------------------------------------------------ */

/* The device's libcurl, linked as the Q2 has it: only what is used. */
void *curl_easy_init(void);
int curl_easy_setopt(void *, int, ...);
int curl_easy_perform(void *);
int curl_easy_getinfo(void *, int, ...);
void curl_easy_cleanup(void *);

typedef struct {
    char *p;
    unsigned n;
} body_t;

static size_t got(char *data, size_t size, size_t n, void *ctx) {
    body_t *b = ctx;
    if (b->n + size * n >= FETCH_MAX) return 0; /* stops the transfer */
    memcpy(b->p + b->n, data, size * n);
    b->n += (unsigned)(size * n);
    return size * n;
}

/* Whether the page that asked on fd has gone: Q2 Pod shuts only its writing side while it waits
 * for the answer, and closes its end when it gives up or the user goes back. */
static int asking = -1; /* the request being answered: its socket */
static int gone(int fd) {
    struct pollfd p = { fd, 0, 0 };
    return fd >= 0 && poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR));
}
/* About once a second of a transfer: ended when the page has gone, so the next request, waiting
 * behind this one, is answered inside its own 15 s. */
static int progress(void *u, long long a, long long b, long long c, long long d) {
    return gone(asking);
}

#ifdef HOST /* the checks answer for the directory */
static unsigned (*fetch_stub)(const char *path, char *body);
#endif

/* The directory's path into body (FETCH_MAX bytes, zeroed): its length, 0 when it didn't answer
 * with a list that fits. Over verified TLS, and inside the 15 s Q2 Pod waits for a page. */
static unsigned fetch(const char *path, char *body) {
#ifdef HOST
    if (fetch_stub) return fetch_stub(path, body);
#endif
    char url[400];
    body_t b = { body, 0 };
    long code = 0;
    void *c = curl_easy_init();
    if (!c) return 0;
    snprintf(url, sizeof url, API "%s", path);
    curl_easy_setopt(c, 10002, url);                 /* URL */
    curl_easy_setopt(c, 99, 1L);                     /* NOSIGNAL */
    curl_easy_setopt(c, 78, 6L);                     /* CONNECTTIMEOUT */
    curl_easy_setopt(c, 13, 12L);                    /* TIMEOUT */
    curl_easy_setopt(c, 52, 1L);                     /* FOLLOWLOCATION */
    curl_easy_setopt(c, 10018, "q2-radio/" VERSION); /* USERAGENT, as the directory asks */
    curl_easy_setopt(c, 20011, got);                 /* WRITEFUNCTION */
    curl_easy_setopt(c, 10001, &b);                  /* WRITEDATA */
    curl_easy_setopt(c, 20219, progress);            /* XFERINFOFUNCTION */
    curl_easy_setopt(c, 43, 0L);                     /* NOPROGRESS off, for it */
    curl_easy_setopt(c, 234, 1L);                    /* PATH_AS_IS: a search for ".." stays one */
    if (!access(CA_FILE, R_OK)) curl_easy_setopt(c, 10065, CA_FILE);  /* CAINFO */
    curl_easy_setopt(c, 64, 1L);                                      /* SSL_VERIFYPEER */
    curl_easy_setopt(c, 81, 2L);                                      /* SSL_VERIFYHOST */
    if (!curl_easy_perform(c)) curl_easy_getinfo(c, 0x200002, &code); /* RESPONSE_CODE */
    curl_easy_cleanup(c);
    return code == 200 ? b.n : 0;
}

/* Whether the Q2 has a way out: a default route. */
static int online(void) {
    char row[256], ifc[32];
    unsigned dst, gw;
    int up = 0;
    FILE *f = fopen("/proc/net/route", "r");
    while (f && fgets(row, sizeof row, f))
        if (sscanf(row, "%31s %x %x", ifc, &dst, &gw) == 3 && !dst) up = 1;
    if (f) fclose(f);
    return up;
}

/* ---- Replies ------------------------------------------------------------------------------ */

typedef struct {
    char rows[REPLY_MAX];
    int n, count;
    char status[16], msg[128], cursor[24];
} rep_t;

/* s escaped into o (room bytes), cut at max bytes on a character's boundary; its length, -1 when
 * it doesn't fit. */
static int esc(char *o, int room, const char *s, int max) {
    int k = 0, n = (int)strlen(s);
    if (n > max) {
        n = max;
        while (n && ((unsigned char)s[n] & 0xc0) == 0x80) --n;
    }
    for (int i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        int e = c == '%' || c == '\t' || c == '\n' || c == '\r';
        if (k + 3 >= room) return -1;
        if (e)
            k += sprintf(o + k, "%%%02X", c);
        else
            o[k++] = (char)c;
    }
    return k;
}
/* A row; 0 when the reply has no room for it. One too long for any reply is left out. */
static int row6(rep_t *r, const char *kind, const char *uri, const char *title, const char *sub,
                const char *ctx, const char *position) {
    const char *f[] = { kind, uri, title, sub, ctx, position };
    char text[2048];
    int k = 0;
    for (int i = 0; i < 6; ++i) {
        int n = esc(text + k, (int)sizeof text - k - 2, f[i], i == 2 || i == 3 ? 255 : 1024);
        if (n < 0) return 1;
        k += n;
        text[k++] = i < 5 ? '\t' : '\n';
    }
    if (r->count == ROWS || r->n + k > REPLY_MAX - 512) return 0; /* the header's room */
    memcpy(r->rows + r->n, text, (size_t)k);
    r->n += k, r->count++;
    return 1;
}
static int row(rep_t *r, const char *kind, const char *uri, const char *title, const char *sub,
               const char *ctx) {
    return row6(r, kind, uri, title, sub, ctx, "");
}
static void say(rep_t *r, const char *msg) { snprintf(r->msg, sizeof r->msg, "%s", msg); }

static int has_cap(const char *word) {
    char caps[1024] = " ";
    FILE *f = fopen(R(CAPS), "rb");
    size_t n = f ? fread(caps + 1, 1, sizeof caps - 3, f) : 0;
    if (f) fclose(f);
    caps[n + 1] = ' ', caps[n + 2] = 0;
    for (char *c = caps; *c; ++c)
        if (*c == '\n' || *c == '\r' || *c == '\t') *c = ' ';
    char want[40];
    snprintf(want, sizeof want, " %s ", word);
    return !!strstr(caps, want);
}

/* ---- Pages -------------------------------------------------------------------------------- */

static const char FEATURED[] = /* each checked against the Q2's own ffmpeg */
    "#EXTM3U\n"
    "#EXTINF:-1,Radio Paradise\nhttp://stream.radioparadise.com/mp3-128\n"
    "#EXTINF:-1,SomaFM Groove Salad\nhttp://ice1.somafm.com/groovesalad-128-mp3\n"
    "#EXTINF:-1,BBC World Service\nhttp://stream.live.vc.bbcmedia.co.uk/bbc_world_service\n"
    "#EXTINF:-1,KEXP\nhttps://kexp-mp3-128.streamguys1.com/kexp128.mp3\n"
    "#EXTINF:-1,FIP\nhttp://icecast.radiofrance.fr/fip-midfi.mp3\n"
    "#EXTINF:-1,NTS 1\nhttps://stream-relay-geo.ntslive.net/stream\n";

static list_t st; /* the stations last listed */
static list_t pk; /* the countries or genres last listed */

/* A list the directory didn't give: the page's error, its title saying why. */
static int unavailable(rep_t *r) {
    snprintf(r->status, sizeof r->status, "error");
    say(r, online() ? "Directory unavailable" : "No Wi-Fi");
    return 0;
}

/* The directory's path as l, kept under key while it is fresh: 1, or 0 with r saying why not. */
static int directory(rep_t *r, list_t *l, const char *key, const char *path, int pick, int coded,
                     int az) {
    if (!strcmp(l->key, key) && uptime() - l->at < KEEP_S) return 1;
    char *body = calloc(FETCH_MAX, 1);
    unsigned n = body ? fetch(path, body) : 0;
    if (n) {
        list_set(l, body, n, pick, coded);
        if (az) list_sort(l);
        snprintf(l->key, sizeof l->key, "%s", key);
        l->at = uptime();
    }
    free(body);
    return n ? 1 : unavailable(r);
}

/* The station last played into l. */
static void last_read(list_t *l) {
    list_free(l);
    if ((l->buf = calloc(FETCH_MAX + 1, 1))) list_add(l, R(LAST));
}

/* op's stations (arg: a country's code, a genre or a search's text) into st: 1, or 0 with r saying
 * why not. The card's lists are read each time, since a heart or a computer may have changed them.
 * Top Stations and a search stay by votes; a country's and a genre's are A-Z. */
static int stations(rep_t *r, const char *op, const char *arg) {
    char key[160], esc_arg[200], path[320];
    snprintf(key, sizeof key, "%s %s", op, arg);
    url_escape(arg, esc_arg, sizeof esc_arg);
    if (!strcmp(op, "favs"))
        favs_read(&st, 1);
    else if (!strcmp(op, "featured"))
        list_set(&st, FEATURED, sizeof FEATURED - 1, 0, 0);
    else if (!strcmp(op, "last"))
        last_read(&st);
    else if (!strcmp(op, "top"))
        return directory(r, &st, key, "/m3u/stations/topvote/100?hidebroken=true", 0, 0, 0);
    else if (!strcmp(op, "search")) {
        snprintf(path, sizeof path, "/m3u/stations/byname/%s" QUERY, esc_arg);
        return directory(r, &st, key, path, 0, 0, 0);
    } else if (!strcmp(op, "country") || !strcmp(op, "genre")) {
        snprintf(path, sizeof path,
                 op[0] == 'g' ? "/m3u/stations/bytagexact/%s" QUERY
                              : "/m3u/stations/bycountrycodeexact/%s" QUERY,
                 esc_arg);
        return directory(r, &st, key, path, 0, 0, 1);
    } else {
        snprintf(r->status, sizeof r->status, "unsupported");
        return 0;
    }
    snprintf(st.key, sizeof st.key, "%s", key);
    return 1;
}

/* The rows from cursor on: each made by one(), until the reply is full, when its cursor says where
 * the next page starts. Q2 Pod asks for the pages itself where it knows "pages", and shows More…
 * otherwise. */
static void paged(rep_t *r, int n, const char *cursor, int (*one)(rep_t *, int)) {
    int i = atoi(cursor);
    if (i <= 0) i = 0, row(r, "search", "", "Search", "", "");
    while (i < n && one(r, i)) ++i;
    if (i >= n) return;
    snprintf(r->cursor, sizeof r->cursor, "%d", i);
    if (has_cap("pages")) say(r, "pages");
}

static char st_op[16], st_arg[128]; /* station_row's list */

/* st's station i: a press plays it in its list, and Play/Pause held hearts it. Its context finds
 * it again in a list fetched or read since: its place, its address's hash, and the list. */
static int station_row(rep_t *r, int i) {
    char ctx[192];
    snprintf(ctx, sizeof ctx, "%d %08x %s%s%s", i, hash(url_of(&st, i)), st_op,
             st_arg[0] ? " " : "", st_arg);
    return row6(r, "action", "play", name_of(&st, i), "", ctx, "fav");
}

static void page_stations(rep_t *r, const char *op, const char *arg, const char *cursor) {
    if (!stations(r, op, arg)) return;
    snprintf(st_op, sizeof st_op, "%s", op), snprintf(st_arg, sizeof st_arg, "%s", arg);
    paged(r, st.n, cursor, station_row);
    if (st.n) return;
    if (!strcmp(op, "favs"))
        row(r, "info", "", "No favourites", "Hold Play/Pause on a station to add it", "");
    else
        row(r, "info", "", "No stations", "", "");
}

static int pick_row(rep_t *r, int i) {
    if (strlen(url_of(&pk, i)) >= 100) return 1; /* no request carries it: left out */
    return row(r, "list", pk.key[0] == 'g' ? "genre" : "country", name_of(&pk, i), "",
               url_of(&pk, i));
}

/* By Country and By Genre: the directory's 60 with the most stations, A-Z. */
static void page_picks(rep_t *r, int genre, const char *cursor) {
    if (!directory(r, &pk, genre ? "genres" : "countries",
                   genre ? "/csv/tags?order=stationcount&reverse=true&limit=60"
                         : "/csv/countries?order=stationcount&reverse=true&limit=60",
                   1, !genre, 1))
        return;
    paged(r, pk.n, cursor, pick_row);
    if (!pk.n) row(r, "info", "", genre ? "No genres" : "No countries", "", "");
}

static void page_menu(rep_t *r) {
    row(r, "search", "", "Search", "", "");
    list_t last = { 0 };
    last_read(&last);
    if (last.n) {
        char ctx[64];
        snprintf(ctx, sizeof ctx, "0 %08x last", hash(url_of(&last, 0)));
        row6(r, "action", "play", "Last Played", name_of(&last, 0), ctx, "fav");
    }
    list_free(&last);
    row(r, "list", "favs", "Favourites", "", "");
    row(r, "list", "featured", "Featured", "", "");
    row(r, "list", "top", "Top Stations", "", "");
    row(r, "list", "countries", "By Country", "", "");
    row(r, "list", "genres", "By Genre", "", "");
}

/* ---- Actions ------------------------------------------------------------------------------ */

/* A row's context (station_row) as its station in st, the list read or fetched again when it isn't
 * the one kept: its index, or -1 with r's message saying why not. A station that moved in its list
 * since is found by its address's hash. */
static int pick(rep_t *r, const char *ctx) {
    int i = -1, used = 0;
    unsigned h = 0;
    char op[16] = "";
    if (sscanf(ctx, "%d %x %15s%n", &i, &h, op, &used) < 3) return say(r, "Can't play that"), -1;
    if (!stations(r, op, ctx[used] == ' ' ? ctx + used + 1 : "")) {
        snprintf(r->status, sizeof r->status, "ok"); /* an action's reply: its message, toasted */
        if (!r->msg[0]) say(r, "Can't play that");
        return -1;
    }
    if (i >= 0 && i < st.n && hash(url_of(&st, i)) == h) return i;
    for (i = 0; i < st.n; ++i)
        if (hash(url_of(&st, i)) == h) return i;
    return say(r, "This list has changed"), -1;
}

/* Whether Q2 Pod's player takes url as a queue's line: a web address it has room for, a } counted
 * as it holds one (%0x7d), with nothing that would end its field. */
static int playable(const char *url) {
    size_t len = strlen(url);
    for (const char *c = url; *c; ++c) len += (*c == '}') * 4;
    return (!strncmp(url, "http://", 7) || !strncmp(url, "https://", 8)) &&
           (has_cap("source") ? strlen(url) < STATION_URL : len < URL_MAX) && !strchr(url, '\t');
}

static int stamp(char *o, size_t room) {
    static unsigned seq;
    return snprintf(o, room, "%lx%xp%u", (unsigned long)time(0), (unsigned)getpid(), ++seq);
}

/* st's station i as a queue line at t, LINE_ROOM bytes at most: its length. A line: address, title
 * (the station, 255 bytes of it), artist (none: a scrobbler takes no song without one), album,
 * cover (none), seconds (0: it has no end), then the heart's item, the address itself, and whether
 * it is a favourite now.
 * ponytail: a station whose address is ITEM_MAX bytes or more has no heart on Now Playing; hold
 * Play/Pause on its row instead. A hash as its item would need the queue kept on the card. */
static size_t queue_line(char *t, const list_t *favs, int i) {
    const char *url = url_of(&st, i), *name = name_of(&st, i);
    size_t n = (size_t)sprintf(t, "%s\t", url), len = strlen(name);
    if (len > 255)
        for (len = 255; len && ((unsigned char)name[len] & 0xc0) == 0x80;) --len;
    for (size_t k = 0; k < len; ++k) t[n++] = name[k] == '\t' ? ' ' : name[k];
    int fav = index_of(favs, url) >= 0;
    if (has_cap("source")) /* a station list's line: address, name, and 1 for a favourite */
        return n + (size_t)sprintf(t + n, fav ? "\t1\n" : "\n");
    return n + (size_t)sprintf(t + n, "\t\t" ALBUM "\t\t0\t%s\t%d\n",
                               strlen(url) < ITEM_MAX ? url : "", fav);
}

/* Where a station pressed goes: Q2 Pod's station player, which shows the song a station plays and
 * starts it again when it drops, or else its player's URL queue. */
static const char *queue_file(void) { return has_cap("source") ? STATIONS : URLS; }

/* A station pressed: its list becomes the player's queue, started at it, and it is kept in LAST.
 * The player counts only the lines it keeps, so start counts the playable ones before it. */
static void act_play(rep_t *r, const char *ctx) {
    enum { HEAD = 32 }; /* the header's room, before the lines */
    int at = pick(r, ctx), start = 0;
    if (at < 0) return;
    if (!has_cap("urls")) return say(r, "Update Q2 Pod to play stations");
    if (!playable(url_of(&st, at))) return say(r, "Can't play this station");
    list_t favs = { 0 };
    favs_read(&favs, 0);
    char *t = malloc(HEAD + (size_t)st.n * LINE_ROOM), head[HEAD], seq[64];
    size_t n = 0;
    for (int i = 0; t && i < st.n; ++i) {
        if (!playable(url_of(&st, i))) continue;
        if (i < at) ++start;
        n += queue_line(t + HEAD + n, &favs, i);
    }
    list_free(&favs);
    size_t h = (size_t)snprintf(head, sizeof head, "%s\tstart=%d\n",
                                has_cap("source") ? "#Q2STATIONS/1" : "#Q2URLS/1", start);
    if (t) memcpy(t + HEAD - h, head, h);
    int k = stamp(seq, sizeof seq);
    k += snprintf(seq + k, sizeof seq - (size_t)k, " %s\n", queue_file());
    if (!t || !put_file(R(queue_file()), t + HEAD - h, n + h) ||
        !put_file(R(PLAY), seq, (size_t)k))
        say(r, "Can't start the station");
    else {
        list_t none = { 0 };
        mkdir(R(RADIO_DIR), 0777);
        m3u_write(R(LAST), &none, -1, &st, at);
    }
    free(t);
}

/* Play/Pause held on a station: into favourites.m3u, or out of it when it is there. */
static void act_fav(rep_t *r, const char *ctx) {
    int i = pick(r, ctx);
    if (i < 0) return;
    int on = fav_put(&st, i, -1);
    say(r, on < 0 ? "Could not save Favourites"
           : on   ? "Added to Favourites"
                  : "Removed from Favourites");
}

/* Now Playing's heart: Q2 Pod appends each press to FAV_LOG as "item<TAB>0|1<TAB>address", an
 * empty line between presses. Taken as its docs/librespot.md says: renamed aside, read a second
 * later (a press written as the rename happens lands in the renamed file), then removed. A line
 * that isn't whole is dropped. The station's name is the queue's, else LAST's, else its address.
 * Called every second; a file a run left renamed is read at the next start.
 * ponytail: a log over FETCH_MAX (thousands of presses) loses its tail, and each press reads and
 * writes favourites.m3u; one pass over the log with one write, if a backlog ever shows. */
static void favs_take(void) {
    static time_t taken;
    if (access(R(FAV_TAKING), F_OK)) {
        if (!rename(R(FAV_LOG), R(FAV_TAKING))) taken = uptime();
        return;
    }
    if (uptime() - taken < 2) return; /* whole seconds: at least one */
    char *log = calloc(FETCH_MAX, 1), *queue = calloc(FETCH_MAX, 1);
    unsigned n = 0, qn = 0;
    if (log && queue)
        slurp(R(FAV_TAKING), log, &n, FETCH_MAX), slurp(R(queue_file()), queue, &qn, FETCH_MAX);
    if (n) log[n - 1] = 0; /* slurp's newline: a last line with none of its own stays cut */
    for (char *s = log, *next; s && *s; s = next) {
        next = strchr(s, '\n');
        if (!next) break; /* cut short by the card */
        *next++ = 0;
        if (strncmp(s, "item\t", 5) || (s[5] != '0' && s[5] != '1') || s[6] != '\t' || !s[7])
            continue;
        const char *url = s + 7, *name = url;
        char text[2400], found[256] = "";
        size_t ul = strlen(url);
        for (const char *q = queue; q && *q; q = strchr(q, '\n') ? strchr(q, '\n') + 1 : "")
            if (!strncmp(q, url, ul) && q[ul] == '\t') {
                snprintf(found, sizeof found, "%.*s", (int)strcspn(q + ul + 1, "\t\n"), q + ul + 1);
                break;
            }
        list_t one = { 0 };
        if (!found[0]) { /* after a restart: the station last played */
            last_read(&one);
            if (one.n && !strcmp(url_of(&one, 0), url))
                snprintf(found, sizeof found, "%s", name_of(&one, 0));
        }
        if (found[0]) name = found;
        int len = snprintf(text, sizeof text, "#EXTINF:-1,%s\n%s\n", name, url);
        if (len > 0 && len < (int)sizeof text) {
            list_set(&one, text, (unsigned)len, 0, 0);
            if (one.n == 1) fav_put(&one, 0, s[5] == '1');
        }
        list_free(&one);
    }
    free(log), free(queue);
    unlink(R(FAV_TAKING));
}

/* ---- The server --------------------------------------------------------------------------- */

static void handle(char **a, int n, rep_t *r) {
    const char *op = n > 1 ? a[1] : "", *x = n > 2 ? a[2] : "", *y = n > 3 ? a[3] : "";
    snprintf(r->status, sizeof r->status, "ok");
    if (!strcmp(op, "menu"))
        page_menu(r);
    else if (!strcmp(op, "favs") || !strcmp(op, "featured") || !strcmp(op, "top"))
        page_stations(r, op, "", x);
    else if (!strcmp(op, "country") || !strcmp(op, "genre") || !strcmp(op, "search"))
        page_stations(r, op, x, y);
    else if (!strcmp(op, "countries") || !strcmp(op, "genres"))
        page_picks(r, op[0] == 'g', x);
    else if (!strcmp(op, "play"))
        act_play(r, x);
    else if (!strcmp(op, "fav"))
        act_fav(r, x);
    else
        snprintf(r->status, sizeof r->status, "unsupported");
}

static int hexv(char c) {
    return c >= '0' && c <= '9'                 ? c - '0'
           : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10
                                                : -1;
}
/* s's escapes undone in place: 0 when one isn't a % and two hex digits, or is a NUL's. */
static int unescape(char *s) {
    char *o = s;
    for (; *s; ++o) {
        if (*s != '%') {
            *o = *s++;
            continue;
        }
        int hi = hexv(s[1]), lo = hi < 0 ? -1 : hexv(s[2]);
        if (lo < 0 || !(hi << 4 | lo)) return 0;
        *o = (char)(hi << 4 | lo), s += 3;
    }
    *o = 0;
    return 1;
}

static void serve_one(int fd) {
    static char req[REQ_MAX + 1];
    static rep_t r;
    struct timeval tv = { 5, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    int n = 0;
    for (int in; n < REQ_MAX && (in = (int)read(fd, req + n, (size_t)(REQ_MAX - n))) > 0;) n += in;
    req[n] = 0;
    if (gone(fd)) { /* given up on while it waited behind another: nothing to do for it */
        close(fd);
        return;
    }
    asking = fd;
    r.n = r.count = 0, r.status[0] = r.msg[0] = r.cursor[0] = 0;
    char *a[16], *first = n < REQ_MAX && !strncmp(req, "Q2SPOT/1\n", 9) ? req + 9 : 0;
    int k = 0;
    if (first) {
        first[strcspn(first, "\n")] = 0;
        for (char *s = first; s && k < 16;) a[k++] = strsep(&s, "\t");
        for (int i = 0; i < k; ++i)
            if (!unescape(a[i])) k = 0;
    }
    if (k >= 2)
        handle(a, k, &r);
    else
        snprintf(r.status, sizeof r.status, "bad");
    char head[512], m[400], cu[64], id[32] = "0";
    if (k) snprintf(id, sizeof id, "%.20s", a[0]);
    int mn = esc(m, sizeof m, r.msg, 120), cn = esc(cu, sizeof cu, r.cursor, 24);
    m[mn < 0 ? 0 : mn] = 0, cu[cn < 0 ? 0 : cn] = 0;
    int h = snprintf(head, sizeof head, "Q2SPOT/1\n%s\t%s\t%s\t%s\n", id, r.status, m, cu);
    if (write(fd, head, (size_t)h) == h)
        for (int at = 0, w; at < r.n; at += w)
            if ((w = (int)write(fd, r.rows + at, (size_t)(r.n - at))) <= 0) break;
    asking = -1;
    close(fd);
}

static volatile sig_atomic_t quit;
static void on_term(int sig) {
    (void)sig;
    quit = 1;
}

static int serve(void) {
    struct sigaction sa = { 0 };
    sa.sa_handler = on_term;
    sigaction(SIGTERM, &sa, 0);
    sigaction(SIGINT, &sa, 0);
    signal(SIGPIPE, SIG_IGN);
    struct sockaddr_un addr = { AF_UNIX, "" };
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", R(SOCK));
    unlink(addr.sun_path);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0 || bind(s, (struct sockaddr *)&addr, sizeof addr) || listen(s, 4)) return 1;
    mkdir(R(RADIO_DIR), 0777); /* where the user's own .m3u and .pls lists go */
    time_t last = uptime();
    while (!quit && uptime() - last <= IDLE_S) {
        struct pollfd p = { s, POLLIN, 0 };
        if (poll(&p, 1, 1000) > 0) {
            int fd = accept(s, 0, 0);
            if (fd >= 0) serve_one(fd), last = uptime();
        }
        favs_take();
    }
    close(s);
    unlink(addr.sun_path);
    /* Stopped, not idle, where the firmware doesn't list playkept: Q2 Pod started again (back from
     * Rockbox) would take a .play left behind for a new one and play the station again. */
    if (quit && !has_cap("playkept")) unlink(R(PLAY));
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--version")) return puts(VERSION) < 0;
    return serve();
}
