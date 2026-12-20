/* The host checks (make check), under ASan and UBSan: the app's own source with a card and a /tmp
 * of its own under RADIO_ROOT, and this file answering for the directory. */
#define main app_main
#include "../src/radio.c"
#undef main
#include <assert.h>
#include <fcntl.h>

static char root[64] = "/tmp/q2-radio-check-XXXXXX";

static void put(const char *path, const char *text) {
    FILE *f = fopen(R(path), "wb");
    assert(f && fwrite(text, 1, strlen(text), f) == strlen(text));
    fclose(f);
}
static const char *get(const char *path) {
    static char buf[4][FETCH_MAX];
    static unsigned k;
    char *b = buf[k++ & 3];
    FILE *f = fopen(R(path), "rb");
    b[f ? fread(b, 1, FETCH_MAX - 1, f) : 0] = 0;
    if (f) fclose(f);
    return b;
}

/* A request as Q2 Pod sends it, through serve_one: the reply's text. */
static const char *ask(const char *line) {
    static char out[REPLY_MAX + 1024];
    int sv[2], n = 0;
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert(write(sv[0], "Q2SPOT/1\n", 9) == 9 && write(sv[0], line, strlen(line)) > 0);
    shutdown(sv[0], SHUT_WR);
    serve_one(sv[1]);
    for (int in; (in = (int)read(sv[0], out + n, sizeof out - 1 - (size_t)n)) > 0;) n += in;
    out[n] = 0;
    close(sv[0]);
    return out;
}
static int rows(const char *reply) {
    int n = -2; /* the version line and the header */
    for (const char *c = reply; *c; ++c) n += *c == '\n';
    return n;
}

/* The directory, as radio-browser answers: what was asked for is kept. */
static char asked[400];
static int fetches, down;
static unsigned directory_stub(const char *path, char *body) {
    snprintf(asked, sizeof asked, "%s", path);
    ++fetches;
    if (down) return 0;
    int n = 0;
    if (!strncmp(path, "/csv/countries", 14))
        n = sprintf(body, "name,iso_3166_1,stationcount\nThe Netherlands,NL,900\nGermany,DE,5000\n"
                          "\"Korea, Republic of\",KR,300\n");
    else if (!strncmp(path, "/csv/tags", 9))
        n = sprintf(body, "name,stationcount\npop,9000\nclassic rock,4000\n%0120d,5\n", 7);
    else if (strstr(path, "byname/nothing"))
        n = sprintf(body, "#EXTM3U\n");
    else if (strstr(path, "topvote")) { /* 120 stations: three pages */
        n = sprintf(body, "#EXTM3U\n");
        for (int i = 0; i < 120; ++i)
            n += sprintf(body + n, "#EXTINF:1,Station %03d\nhttp://top.example/%d\n", 119 - i, i);
    } else
        n = sprintf(body, "#EXTM3U\r\n#RADIOBROWSERUUID:1\r\n#EXTINF:1,Zulu FM\r\n"
                          "http://z.example/a\r\n#EXTINF:1,The Alpha\r\nhttps://a.example/b}c\r\n"
                          "#EXTINF:1,alpha\r\nmms://old.example/x\r\n");
    return (unsigned)n;
}

static void check_parsers(void) {
    unsigned name[RADIO_MAX + 1], url[RADIO_MAX + 1];
    char m3u[] =
        "\xef\xbb\xbf#EXTM3U\r\n#EXTINF:-1 tvg-id=\"x\",One, and only\r\n http://one/a\r\n"
        "# a comment\r\nnot a station\r\nhttp://two/b\r\n#EXTINF:-1,\r\nhttp://three/c\r\n";
    assert(playlist(m3u, name, url, RADIO_MAX + 1) == 3);
    assert(!strcmp(m3u + name[0], "One, and only")); /* all after #EXTINF's first comma */
    assert(!strcmp(m3u + url[0], "http://one/a") && !strcmp(m3u + url[1], "http://two/b"));
    assert(name[1] == url[1]); /* no #EXTINF: its address names it */
    assert(name[2] == url[2]); /* an empty #EXTINF name too */
    char pls[] = "[playlist]\nTitle2=Second\nFile1=http://one/a\nTitle1=First\nFile2=http://two/b\n"
                 "File3=file://x=y://z\nTITLE3=third\ntitle3=Third\nNumberOfEntries=3\n";
    assert(playlist(pls, name, url, RADIO_MAX + 1) == 3);
    assert(!strcmp(pls + name[0], "First") && !strcmp(pls + name[1], "Second"));
    assert(!strcmp(pls + url[2], "file://x=y://z") && !strcmp(pls + name[2], "Third"));
    char many[40 * (RADIO_MAX + 5)];
    int n = 0;
    for (int i = 0; i < RADIO_MAX + 5; ++i) n += sprintf(many + n, "http://s/%d\n", i);
    assert(playlist(many, name, url, RADIO_MAX + 1) == RADIO_MAX + 1); /* one over: truncated */

    char csv[] =
        "name,iso_3166_1,stationcount\nGermany,DE,5000\n\"Korea, Republic of\",KR,3\n,XX,1\n";
    assert(choices(csv, name, url, RADIO_MAX, 1) == 2);
    assert(!strcmp(csv + name[1], "Korea, Republic of") && !strcmp(csv + url[1], "KR"));
    char tags[] = "name,stationcount\npop,9000\n\"rock, classic\",4\n";
    assert(choices(tags, name, url, RADIO_MAX, 0) == 2);
    assert(!strcmp(tags + name[1], "rock, classic") && name[1] == url[1]);

    char e[32];
    url_escape("drum & bass/é", e, sizeof e);
    assert(!strcmp(e, "drum%20%26%20bass%2F%C3%A9"));
    url_escape("abcdefgh", e, 6); /* never past its room */
    assert(strlen(e) < 6);
    assert(playable("http://a/b") && playable("https://a/b") && !playable("mms://a/b") &&
           !playable("http://a/\tb"));
    char longurl[URL_MAX + 8] = "http://a/";
    memset(longurl + 9, 'x', URL_MAX - 14), longurl[URL_MAX - 5] = 0; /* 1019 bytes */
    assert(playable(longurl));
    longurl[20] = longurl[21] = '}'; /* the player holds each as five bytes: 1027 */
    assert(!playable(longurl));
}

static void check_favourites(void) {
    list_t l = { 0 }, one = { 0 };
    assert(favs_read(&l, 1) && !l.n); /* no folder yet: no favourites, and no failure */
    assert(strstr(ask("1\tfavs\n"), "info\t\tNo favourites\t"));
    char text[] = "#EXTINF:-1,Jazz, Live\nhttp://jazz/1\n";
    list_set(&one, text, sizeof text - 1, 0, 0);
    assert(one.n == 1 && fav_put(&one, 0, -1) == 1);
    assert(!strcmp(get(FAVS), "#EXTM3U\n#EXTINF:-1,Jazz, Live\nhttp://jazz/1\n"));
    assert(fav_put(&one, 0, 1) == 1); /* already there: left as it is */
    put(RADIO_DIR "/more.pls", "[playlist]\nFile1=http://pls/1\nTitle1=From a PLS\n");
    put(RADIO_DIR "/.hidden.m3u", "http://hidden/1\n");
    put(RADIO_DIR "/notes.txt", "http://notes/1\n");
    assert(favs_read(&l, 1) && l.n == 2 && !strcmp(name_of(&l, 1), "From a PLS"));
    assert(favs_read(&l, 0) && l.n == 1); /* the heart's file alone */
    const char *reply = ask("2\tfavs\n");
    assert(rows(reply) == 3 && strstr(reply, "search\t\tSearch\t"));
    assert(strstr(reply, "action\tplay\tJazz, Live\t\t0 "));
    assert(strstr(reply, " favs\tfav\n")); /* its list, then the op Play/Pause held sends */
    assert(fav_put(&one, 0, 0) == 0 && fav_put(&one, 0, 0) == 0);
    assert(!strcmp(get(FAVS), "#EXTM3U\n"));

    /* each list is read by itself (two .pls files both have a File1 and a Title1), and a station
     * in two of them is listed once */
    put(RADIO_DIR "/b.pls", "[playlist]\nFile1=http://beta/1\nTitle1=Beta\n");
    put(RADIO_DIR "/c.m3u", "#EXTINF:-1,Again\nhttp://pls/1\n#EXTINF:-1,Gamma\nhttp://gamma/1\n");
    assert(favs_read(&l, 1) && l.n == 3);
    int alpha = index_of(&l, "http://pls/1"), beta = index_of(&l, "http://beta/1");
    assert(alpha >= 0 && beta >= 0 && index_of(&l, "http://gamma/1") >= 0);
    assert(!strcmp(name_of(&l, beta), "Beta"));
    assert(!strcmp(name_of(&l, alpha), "From a PLS") || !strcmp(name_of(&l, alpha), "Again"));
    /* one in favourites.m3u twice goes in one hold; one too long for a line is not taken */
    put(FAVS, "#EXTM3U\n#EXTINF:-1,Twice\nhttp://jazz/1\nhttp://keep/1\nhttp://jazz/1\n");
    assert(fav_put(&one, 0, -1) == 0);
    assert(!strcmp(get(FAVS), "#EXTM3U\n#EXTINF:-1,http://keep/1\nhttp://keep/1\n"));
    static char longname[1200], big[1400];
    memset(longname, 'n', sizeof longname - 1);
    int bn = sprintf(big, "#EXTINF:-1,%s\nhttp://long/1\n", longname);
    list_set(&l, big, (unsigned)bn, 0, 0);
    assert(l.n == 1 && fav_put(&l, 0, 1) == -1 && !strstr(get(FAVS), "long"));
    unlink(R(FAVS));

    /* a full file is never rewritten to take one more, nor one a station too long to hold */
    static char full[64 * (RADIO_MAX + 2)];
    int n = 0;
    for (int i = 0; i < RADIO_MAX; ++i) n += sprintf(full + n, "http://full/%d\n", i);
    put(FAVS, full);
    assert(fav_put(&one, 0, 1) == -1 && !strcmp(get(FAVS), full));
    n += sprintf(full + n, "http://full/%d\n", RADIO_MAX);
    put(FAVS, full);
    char first[] = "http://full/0\n";
    list_set(&one, first, sizeof first - 1, 0, 0);
    assert(fav_put(&one, 0, 0) == -1 && !strcmp(get(FAVS), full));
    unlink(R(FAVS));
    list_free(&l), list_free(&one);
}

static void check_pages(void) {
    const char *reply = ask("3\tmenu\n");
    assert(!strncmp(reply, "Q2SPOT/1\n3\tok\t\t\n", 16));
    assert(rows(reply) == 6 && !strstr(reply, "Last Played")); /* nothing played yet */
    assert(strstr(reply, "list\tfavs\tFavourites\t") && strstr(reply, "list\tgenres\tBy Genre\t"));
    reply = ask("4\tfeatured\n");
    assert(rows(reply) == 7 && !fetches);
    assert(strstr(reply, "action\tplay\tKEXP\t\t3 ") && strstr(reply, " featured\tfav\n"));

    /* Top Stations: the directory's order, 120 in three pages, fetched once */
    put(CAPS, "urls pages fav playkept\n");
    reply = ask("5\ttop\n");
    assert(!strcmp(asked, "/m3u/stations/topvote/100?hidebroken=true") && fetches == 1);
    assert(!strncmp(reply, "Q2SPOT/1\n5\tok\tpages\t49\n", 23) && rows(reply) == 50);
    assert(strstr(reply, "action\tplay\tStation 119\t\t0 "));
    reply = ask("6\ttop\t49\n");
    assert(!strncmp(reply, "Q2SPOT/1\n6\tok\tpages\t99\n", 23) && rows(reply) == 50);
    assert(!strstr(reply, "search\t") && strstr(reply, "action\tplay\tStation 070\t\t49 "));
    reply = ask("7\ttop\t99\n");
    assert(!strncmp(reply, "Q2SPOT/1\n7\tok\t\t\n", 16) && rows(reply) == 21 && fetches == 1);
    put(CAPS, "urls fav\n"); /* firmware without "pages": More… from the cursor alone */
    assert(!strncmp(ask("8\ttop\n"), "Q2SPOT/1\n8\tok\t\t49\n", 18));

    /* By Country: A-Z without "The", the code as the level's argument; its stations A-Z too */
    reply = ask("9\tcountries\n");
    const char *de = strstr(reply, "list\tcountry\tGermany\t\tDE\t"),
               *kr = strstr(reply, "list\tcountry\tKorea, Republic of\t\tKR\t"),
               *nl = strstr(reply, "list\tcountry\tThe Netherlands\t\tNL\t");
    assert(de && kr && nl && de < kr && kr < nl);
    reply = ask("10\tcountry\tNL\n");
    assert(!strcmp(asked, "/m3u/stations/bycountrycodeexact/NL" QUERY));
    const char *a1 = strstr(reply, "\tThe Alpha\t"), *a2 = strstr(reply, "\talpha\t"),
               *z = strstr(reply, "\tZulu FM\t");
    assert(a1 && a2 && z && a1 < a2 && a2 < z); /* equal names keep the directory's order */
    assert(strstr(reply, " country NL\tfav\n"));
    int before = fetches;
    ask("11\tcountry\tNL\n"); /* Back to it: the list kept */
    assert(fetches == before);
    reply = ask("12\tgenres\n");
    assert(strstr(reply, "list\tgenre\tclassic rock\t\tclassic rock\t"));
    assert(rows(reply) == 3 && !strstr(reply, "0007")); /* Search and two genres */
    ask("13\tgenre\tclassic rock\n");
    assert(!strcmp(asked, "/m3u/stations/bytagexact/classic%20rock" QUERY));
    ask("14\tsearch\tjazz & co\n");
    assert(!strcmp(asked, "/m3u/stations/byname/jazz%20%26%20co" QUERY));
    assert(strstr(ask("15\tsearch\tnothing\n"), "info\t\tNo stations\t"));
    down = 1;
    reply = ask("16\tsearch\tdown\n");
    assert(!strncmp(reply, "Q2SPOT/1\n16\terror\t", 18) && rows(reply) == 0);
    down = 0;
    assert(!strncmp(ask("17\tnope\n"), "Q2SPOT/1\n17\tunsupported\t", 24));
    assert(strstr(ask("18\tsearch\t%1 x\n"), "\tbad\t"));
    assert(strstr(ask("18\tsearch\t%00\n"), "\tbad\t"));
    static char huge[REQ_MAX + 64];
    memset(huge, 'x', sizeof huge - 2), memcpy(huge, "18\tsearch\t", 10);
    huge[sizeof huge - 2] = '\n';
    assert(strstr(ask(huge), "\tbad\t"));
    /* a page that gave up while its request waited is not answered, nor its work done */
    int sv[2], was = fetches;
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sv));
    assert(write(sv[0], "Q2SPOT/1\n19\tsearch\tgone\n", 24) == 24);
    assert(!gone(sv[1]));
    shutdown(sv[0], SHUT_WR);
    assert(!gone(sv[1])); /* waiting for its answer */
    close(sv[0]);
    assert(gone(sv[1]));
    serve_one(sv[1]);
    assert(fetches == was);
    assert(!strncmp(ask("x\n"), "Q2SPOT/1\nx\tbad\t", 15)); /* no op */
}

/* A reply's row whose title is name: its context, unescaped. */
static const char *context(const char *reply, const char *name) {
    static char ctx[256];
    char want[128];
    snprintf(want, sizeof want, "\t%s\t\t", name);
    const char *c = strstr(reply, want);
    assert(c);
    c += strlen(want);
    snprintf(ctx, sizeof ctx, "%.*s", (int)strcspn(c, "\t"), c);
    return ctx;
}

static void check_play(void) {
    char req[400];
    put(CAPS, "urls pages fav playkept\n");
    put(FAVS, "#EXTM3U\n#EXTINF:-1,Zulu\nhttp://z.example/a\n");
    /* a country's list, A-Z: The Alpha, alpha (mms: not the player's), Zulu FM */
    snprintf(req, sizeof req, "20\tplay\t%s\n", context(ask("19\tcountry\tNL\n"), "Zulu FM"));
    assert(!strncmp(ask(req), "Q2SPOT/1\n20\tok\t\t\n", 17));
    assert(!strcmp(get(URLS), "#Q2URLS/1\tstart=1\n"
                              "https://a.example/b}c\tThe Alpha\t\tInternet Radio\t\t0\t"
                              "https://a.example/b}c\t0\n"
                              "http://z.example/a\tZulu FM\t\tInternet Radio\t\t0\t"
                              "http://z.example/a\t1\n"));
    const char *play = get(PLAY);
    assert(strlen(play) > 20 && !strcmp(strchr(play, ' '), " /tmp/q2-radio.urls\n"));
    assert(!strcmp(get(LAST), "#EXTM3U\n#EXTINF:-1,Zulu FM\nhttp://z.example/a\n"));
    char first[64];
    snprintf(first, sizeof first, "%s", play);
    ask(req); /* again: a new seq, so Q2 Pod plays it again */
    assert(strcmp(first, get(PLAY)));

    snprintf(req, sizeof req, "21\tplay\t%s\n", context(ask("19\tcountry\tNL\n"), "alpha"));
    assert(strstr(ask(req), "\tok\tCan't play this station\t"));
    /* the menu's Last Played plays it alone, after a restart too (no list kept) */
    const char *menu = ask("22\tmenu\n");
    assert(strstr(menu, "action\tplay\tLast Played\tZulu FM\t0 "));
    const char *c = strstr(menu, "Last Played\tZulu FM\t") + 20;
    snprintf(req, sizeof req, "23\tplay\t%.*s\n", (int)strcspn(c, "\t"), c);
    list_free(&st);
    assert(!strncmp(ask(req), "Q2SPOT/1\n23\tok\t\t\n", 17));
    assert(!strcmp(get(URLS), "#Q2URLS/1\tstart=0\nhttp://z.example/a\tZulu FM\t\tInternet Radio"
                              "\t\t0\thttp://z.example/a\t1\n"));
    /* a Q2 Pod with the station player: the list as stations, a favourite marked, the heart's
     * names found there */
    put(CAPS, "urls pages fav playkept source\n");
    snprintf(req, sizeof req, "30\tplay\t%s\n", context(ask("19\tcountry\tNL\n"), "Zulu FM"));
    assert(!strncmp(ask(req), "Q2SPOT/1\n30\tok\t\t\n", 17));
    assert(!strcmp(get(STATIONS), "#Q2STATIONS/1\tstart=1\n"
                                  "https://a.example/b}c\tThe Alpha\n"
                                  "http://z.example/a\tZulu FM\t1\n"));
    assert(!strcmp(strchr(get(PLAY), ' '), " /tmp/q2-radio.stations\n"));
    put(CAPS, "urls pages fav playkept\n");
    /* a row from a list that has changed since: found by its address, or refused */
    assert(strstr(ask("24\tplay\t7 00000000 featured\n"), "\n24\tok\tThis list has changed\t"));
    assert(strstr(ask("25\tplay\tjunk\n"), "\n25\tok\tCan't play that\t"));
    put(CAPS, "playlist progress\n"); /* firmware before URL queues */
    snprintf(req, sizeof req, "26\tplay\t%s\n", context(ask("4\tfeatured\n"), "KEXP"));
    assert(strstr(ask(req), "\tok\tUpdate Q2 Pod to play stations\t"));
    put(CAPS, "urls pages fav playkept\n");

    /* a name longer than Now Playing shows is cut for the queue, on a whole character */
    static char wide[700];
    int w = sprintf(wide, "#EXTM3U\n#EXTINF:-1,");
    for (int i = 0; i < 150; ++i) w += sprintf(wide + w, "\xc3\xa9"); /* 300 bytes of e-acute */
    sprintf(wide + w, "\nhttp://wide.example/1\n");
    put(FAVS, wide);
    const char *wc = strstr(ask("28\tfavs\n"), " favs\tfav");
    assert(wc);
    while (wc[-1] != '\t') --wc; /* its context's start */
    snprintf(req, sizeof req, "29\tplay\t%.*s\n", (int)strcspn(wc, "\t"), wc);
    assert(!strncmp(ask(req), "Q2SPOT/1\n29\tok\t\t\n", 17));
    const char *q = strchr(get(URLS), '\n') + 1;
    assert(!strncmp(q, "http://wide.example/1\t", 22) && strcspn(q + 22, "\t") == 254);
    unlink(R(FAVS));

    /* Play/Pause held on a row: in, then out */
    snprintf(req, sizeof req, "27\tfav\t%s\n", context(ask("4\tfeatured\n"), "KEXP"));
    assert(strstr(ask(req), "\tok\tAdded to Favourites\t"));
    assert(
        strstr(get(FAVS), "#EXTINF:-1,KEXP\nhttps://kexp-mp3-128.streamguys1.com/kexp128.mp3\n"));
    assert(strstr(ask(req), "\tok\tRemoved from Favourites\t") && !strstr(get(FAVS), "KEXP"));
}

/* Now Playing's heart: the presses Q2 Pod logged, taken a second after the file is set aside. */
static void check_hearts(void) {
    put(FAVS, "#EXTM3U\n#EXTINF:-1,Zulu\nhttp://z.example/a\n");
    put(URLS, "#Q2URLS/1\tstart=0\nhttp://q.example/1\tFrom the Queue\t\tInternet Radio\t\t0\t"
              "http://q.example/1\t0\n");
    put(LAST, "#EXTM3U\n#EXTINF:-1,The Last One\nhttp://last.example/1\n");
    put(FAV_LOG,
        "\nitem\t1\thttp://q.example/1\n\nitem\t0\thttp://z.example/a\n"
        "\npath\t1\t/mnt/mmc/x.flac\n\nitem\t2\thttp://bad/1\n\nitem\t1\thttp://last.example/1\n"
        "\nitem\t1\thttp://unnamed.example/1\n\nitem\t1\thttp://cut.exam");
    favs_take(); /* set aside */
    assert(access(R(FAV_LOG), F_OK) && !access(R(FAV_TAKING), F_OK));
    assert(strstr(get(FAVS), "Zulu")); /* not read yet */
    favs_take(); /* too soon: a press written as the file was set aside may still land */
    assert(!access(R(FAV_TAKING), F_OK));
    sleep(2);
    favs_take();
    assert(access(R(FAV_TAKING), F_OK));
    assert(!strcmp(get(FAVS), "#EXTM3U\n#EXTINF:-1,From the Queue\nhttp://q.example/1\n"
                              "#EXTINF:-1,The Last One\nhttp://last.example/1\n"
                              "#EXTINF:-1,http://unnamed.example/1\nhttp://unnamed.example/1\n"));
    favs_take(); /* nothing waiting: nothing done */
    assert(access(R(FAV_TAKING), F_OK));
}

int main(void) {
    assert(mkdtemp(root));
    setenv("RADIO_ROOT", root, 1);
    char cmd[256];
    snprintf(cmd, sizeof cmd, "mkdir -p %s/tmp %s/mnt/mmc/.radio", root, root);
    assert(!system(cmd));
    fetch_stub = directory_stub;
    check_parsers();
    check_favourites();
    check_pages();
    check_play();
    check_hearts();
    setenv("Q2_APP_DIR", "/mnt/mmc/.q2/apps/radio", 1);
    snprintf(cmd, sizeof cmd, "mkdir -p %s/mnt/mmc/.q2/apps/radio", root);
    assert(!system(cmd));
    assert(strstr(R(FAV_LOG), "/mnt/mmc/.q2/apps/radio/fav.log"));
    check_hearts();
    list_free(&st), list_free(&pk);
    snprintf(cmd, sizeof cmd, "rm -rf %s", root);
    assert(!system(cmd));
    puts("check: ok");
    return 0;
}
