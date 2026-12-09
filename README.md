# sdrpp-aprs-decoder

An [SDR++](https://github.com/AlexandreRouma/SDRPlusPlus) module that decodes APRS (1200 bd AFSK, Bell 202) and puts
the stations on an OpenStreetMap map.

- **Demodulator** written from scratch: band-pass prefilter, mark/space tone detectors and eight slicers with their own
  bit clocks, covering -3..+6 dB of tone twist (pre-/de-emphasis), plus HDLC deframing with FCS check.
  On the WA8LMF TNC test CD it decodes **1010 frames on track 1** and **975 on track 2**, on par with Dire Wolf.
- **APRS parser**: plain and compressed positions, Mic-E (status, altitude, radio model), objects, items, messages and
  acks, status, weather (positional and positionless), telemetry, NMEA, third-party traffic, `!DAO!`, altitude,
  course/speed, PHG, position ambiguity.
- **Window** with four tabs: a slippy **map** (OSM tiles, tracks, click a station for details), a sortable
  **station list** (distance from your locator, heard direct or via a digipeater), the **packet log** and the
  **messages**.
- **KISS TCP server** (receive only) to feed Xastir, YAAC, APRSdroid, PinPoint and similar programs.
- Optional log file in TNC2 format (`aprs_<instance>.log` in the SDR++ config folder).

No libraries beyond what SDR++ itself uses. Map tiles are fetched over HTTPS with WinHTTP on Windows and with the
system libcurl (loaded at run time, nothing to install at build time) on Linux and macOS, decoded with the stb_image
copy that ships with SDR++, and cached on disk in `aprs_tiles/` in the SDR++ config folder.

## Use

1. Module Manager: add an `aprs_decoder` instance.
2. Tune its VFO onto the APRS channel (144.800 MHz in Region 1, 144.390 MHz in North America). The VFO is a
   12.5 kHz channel at 48 kS/s; the module FM-demodulates it itself, no radio module needed.
3. Optionally enter your Maidenhead locator (home marker, distances), enable the KISS server (default port 8001)
   or the log file in the module menu.

Map tiles come from `tile.openstreetmap.org` by default, which is fine for interactive use under the
[OSM tile usage policy](https://operations.osmfoundation.org/policies/tiles/) (the module sends an identifying
User-Agent, keeps to two connections and caches tiles for 30 days). Any XYZ tile server can be set under
*Tile server*; untick *Download map tiles* to use only what is already cached.

## Build

### Linux (out of tree, against an SDR++ build)

```sh
cmake -S . -B build-mod -DCMAKE_BUILD_TYPE=Release \
  -DSDRPP_MODULE_CMAKE=/path/to/SDRPlusPlus/build/sdrpp_module.cmake \
  -DSDRPP_CORE_ROOT=/path/to/SDRPlusPlus/core
cmake --build build-mod
cp build-mod/aprs_decoder.so /usr/lib/sdrpp/plugins/   # or wherever your SDR++ loads modules from
```

The module must be built against the same SDR++ source as the SDR++ that loads it (SDR++ has no plugin ABI check).

### Windows

```powershell
powershell -ExecutionPolicy Bypass -File windows\build.ps1
```

Builds the DLL against the commit of the current SDR++ nightly and writes a ready-to-run SDR++ with the module to
`dist\sdrpp_windows_x64`. GitHub Actions runs the same script; the DLL and the bundled SDR++ are attached to each run
as artifacts.

### Offline decoder and tests

```sh
./build.sh
build/test_aprs                          # parser, framing and loopback tests
build/aprs_cli audio.wav                 # FM-demodulated audio, any sample rate
build/aprs_cli baseband.wav --offset -50000   # SDR++ I/Q recording; offset = channel - centre (Hz)
```

## Layout

| Path | Contents |
|------|----------|
| `core/` | Demodulator, HDLC, AX.25, APRS parser (plain C++17, no SDR++ headers) |
| `module/` | SDR++ glue, window, tile map, HTTPS helper, station store |
| `cli/` | Offline decoder |
| `tests/` | Unit and loopback tests |
| `windows/` | Windows build script |

## License

MIT, see [LICENSE](LICENSE). The module is loaded into SDR++, which is GPL-3.0: a built `.so`/`.dll` combined with
SDR++ is distributed under SDR++'s terms, which MIT permits. PNG decoding uses the stb_image copy bundled with SDR++
(public domain / MIT). Map data © OpenStreetMap contributors, available under the
[Open Database License](https://www.openstreetmap.org/copyright).
