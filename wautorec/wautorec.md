# wautorec v 1.00 - (c) 2026 - Patrick-Gilles Maillot

A wapi-based Windows program to help with automatically starting recording for you based on the state, fader level or even sound coming out your WING Mains! You can select SD card(s) or DAW for recording, act manually with starting or stopping recording by hand, on a time/duration or WIng event triggers basis and add markers on an on-going recording. By default, Main 1 unmuting is the active trigger action for starting recording on SD1. If using meter levels for controlling recording start/stop, a delay after which recording will stop if audio meters are kept below the meter threshold can be set up to 60mns.
A **compiled version (Windows-x64)** can be found at https://drive.google.com/file/d/1iA3lG1QxQ2TS5Es-GvlCw4Q4zhOqj1Cb/view
### Build (MinGW-w64)

`wautorec.c` includes `../wapi/wapi.h` and `../wapi/wext.h`, so keep `wapi.h`, `wext.h` and `libwapi.a` in a `wapi` folder next to the `wautorec` folder, then from inside `wautorec`:

```
gcc -O3 -Wall -o wautorec.exe wautorec.c -L../wapi -lwapi -lcomctl32 -lgdi32 -luser32 -lws2_32

```

### Use

**Launching** wautorec can be done directly with clicking on the app icon in your directory.

Check the documentation that comes with the pre-compiled application for details on how to setup and use **wautorec**


