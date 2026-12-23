# Internet Radio

Internet radio for [Q2 Pod](https://github.com/DiamondBond/q2-pod): your own station lists and [radio-browser.info](https://www.radio-browser.info)'s directory, played by Q2 Pod's own station player.

A card app for the Shanling Q2. Unzip `radio.zip` at the card's root (it holds one folder, `.radio`), or install it from Q2 Pod's App Store where it is listed. It then appears in **Streaming** as **Internet Radio**. It needs Q2 Pod 1.7.3 or later, and 1.8.1 for the heart on Now Playing; on an older one, a press on a station says so.

## Stations

```
Internet Radio
├── Last Played      the station you played last
├── Favourites       your own lists, from the card
├── Featured         six stations to start with
├── Top Stations     the directory's 100 most voted
├── By Country       60 countries, then a country's 100 most voted stations
└── By Genre         60 genres, then a genre's 100 most voted stations
```

**Search** is the magnifying glass in the title bar, or the first row where the theme has no title bar. It finds stations by a part of their name.

Favourites are the files in the `Radio` folder at the card's root: `favourites.m3u` first, then every other `.m3u` and `.pls` there, so a list from a computer or from a station's website only has to be copied in. Favourites shows 200 stations in all, a station that is in two lists once.

Top Stations, By Country, By Genre and Search need Wi-Fi. Favourites and Featured list without it, and play with it.

## Adding a station

**From the directory.** Search for the station by a part of its name, then hold **Play/Pause** on its row to put it in Favourites. ICI Musique and BBC Radio 1, for example, are both found this way.

**By its address.** For a station that isn't in the directory, or to use a stream you choose, make a text file in the card's `Radio` folder whose name ends in `.m3u`, such as `Radio/my stations.m3u`. For each station, write a line with `#EXTINF:-1,` and then its name, and on the next line its stream's address:

```
#EXTM3U
#EXTINF:-1,ICI Musique (Montréal)
http://playerservices.streamtheworld.com/api/livestream-redirect/CBFXFM_SRC.mp3
#EXTINF:-1,BBC Radio 1
http://as-hls-ww-live.akamaized.net/pool_01505109/live/ww/bbc_radio_one/bbc_radio_one.isml/bbc_radio_one-audio%3d128000.norewind.m3u8
```

Its stations show up in Favourites.

- The address is the stream itself, starting with `http://` or `https://`. A station's web page won't play. The station's site, or its page on [radio-browser.info](https://www.radio-browser.info), gives the stream address. The addresses above are only examples, and a station can change its address.
- Q2 Pod 2.0.0 and later also play HLS streams (addresses ending in `.m3u8`), which is how the BBC streams.
- Only `.m3u` and `.pls` files in `Radio` are read. Keep your stations in a file of your own: `favourites.m3u` belongs to the app, which rewrites it each time a favourite changes.

## Playing

Press a station. It plays on Q2 Pod's **Now Playing**, as a song does: the wheel is the volume, Play/Pause pauses, and the side buttons go to the previous or the next station of the list you chose it from. The EQ, the output (the headphone jack, Bluetooth or a USB DAC) and the sleep timer are the music's.

| To | Do |
| --- | --- |
| Add a station to Favourites, or take it out | Hold **Play/Pause** on its row, or tap the heart on Now Playing |
| Play the last station again | **Last Played** |

The hold and the heart change `favourites.m3u` only. A station from one of your own lists stays in Favourites until you take it out of that file.

A heart tapped on Now Playing is written to Favourites while the app runs: within seconds when you have just used its page, else the next time you open Internet Radio.

- Now Playing shows the station's name and the song it is playing, when the station sends it. A station that drops is started again. Before Q2 Pod 2.0.0, Now Playing shows the station's name only, and a station that drops goes on to the next one.
- A station whose address is not `http://` or `https://` is listed, and says it can't play.
- A station whose address is 128 bytes or longer has no heart on Now Playing: hold Play/Pause on its row.

## Files

On the card: `Radio/favourites.m3u` (written whole each time a favourite changes), your other lists beside it, and `Radio/.last`, the station played last. These are the files Q2 Pod's built-in Internet Radio used before it became this app, so its favourites carry over, and on a Q2 Pod that still has it both use them side by side. Q2 Pod records each tap on the Now Playing heart in `fav.log` until the app reads it. Look for that file in `.q2/apps/radio/` or, before the move, in `.radio/`.

Removing the app deletes its app folder and keeps the `Radio` folder.

## Building

`make` builds `dist/radio.zip` with clang and ld.lld for the Q2 (mipsel, glibc 2.28). The app fetches the directory with the Q2's own libcurl and bundles none, so the build needs two things besides make, zip and unsquashfs:

- **The Q2 sysroot** in `~/.cache/q2/sysroot` (`make SYSROOT=…`).
- **A Q2 Pod build's `rootfs.squashfs`** (`make ROOTFS=…`; by default the one under `~/git/q2/q2-pod/dist` that sorts last by version).

| Command | Does |
| --- | --- |
| `make` | Builds `dist/.radio/` and `dist/radio.zip`, the card app |
| `make check` | Runs `tests/check.c` on this computer under ASan and UBSan, with a card of its own and the directory's answers given by the check, and checks `run`'s syntax |
| `make check-q2` | Starts the Q2's binary under `qemu-mipsel-static` with the Q2's libraries, every symbol bound |
| `make clean` | Removes `build/` and `dist/` |

## How it works

Q2 Pod draws the pages; the app fills them over Q2 Pod's card-app protocol ([Q2SPOT/1](https://github.com/DiamondBond/q2-pod/blob/main/docs/librespot.md)) on `/tmp/q2-radio.browse.sock`. A pressed station's list is written to `/tmp/q2-radio.stations`, which Q2 Pod's station player plays from the station pressed (`source=1` in `q2app`, and `source` in Q2 Pod's card-app words); before Q2 Pod 2.0.0, to `/tmp/q2-radio.urls` as a URL queue for its own player. The app plays nothing itself and ends after ten minutes without a request; the station plays on.

## Licence

GPL-3.0-only. `src/crt-q2.c` is GPL-2.0-or-later, from q2-groovebox. The station directory is [radio-browser.info](https://www.radio-browser.info)'s, a free community service.
