# wsends v 0.3.0 - (c) 2026 - Patrick-Gilles Maillot

A WING sends/monitors application you can use as a remote control tool for your monitor or in-ear mixing needs; It provides a selected output (which can be locked so the end-user doesn't mess up with someone else's monitor),  interfacing with a real console over the network (automatically finding the console), and providing fader, on/off, tap/post/grp, and when applicable, pan for all sends to the selected output. The user can therefore create and manage his/her own mix for in-ear or monitoring.
WING banks can be selected from buttons situated on the left side of the application, adjusting the window size and optimize screen space use.
This application has been created with the help from ClaudeAI, using wapi; It intentionally shares many similarities with wpanel.

A **compiled version (Windows-x64)** can be found at https://drive.google.com/file/d/1bCDGlUjWRpMbBw6crs8g9_WAdN4oAfef/view?usp=drive_link

### Build (MinGW-w64)

`wsends.c` includes `../wapi/wapi.h` and `../wapi/wext.h`, so keep `wapi.h`, `wext.h` and `libwapi.a` in a `wapi` folder next to the `wsends` folder, then from inside `wsends`:

```
gcc -O3 -Wall -o wsends.exe wsends.c -L../wapi -lwapi -lws2_32 -lgdi32 -mwindows
```
## Mixer panel
### Use

**Launching** wsends can be done directly or through a command line with optional arguments:
 ```
		Usage: wsends [-i <ip address>] [-p <sources>] [-o <output>] [-l <0/1>] [-h]
		   -i  IP address of the WING (default: search the network)
		   -s  sources shown at launch (default: ch1-12): ch1-8, ch9-16, ch17-24,
               ch25-32, ch33-40, ch1-12, ch13-24, ch25-36, ch37-40, ch1-16, ch17-32,
               aux1-8, bus1-8, bus9-16, bus1-16, main1-4
		   -o  output at launch (default: bus1): bus1..bus16, mtx1..mtx8, main1..main4
		   -l  0/1: output user choice unlocked/locked
```

- **Finding the console:** leave the address box empty and press **Connect** (or **Find**; the app also does this at start-up). The app calls `wOpen("")`, which searches the local network, connects to the first WING that answers and returns its IP address, which is then shown in the box. You can also type an address yourself.

- **output:** The right-hand strip is the OUTPUT being edited (a BUS, a MATRIX or a MAIN, chosen in the top bar): scribble (name, color), meter, DYN state, MUTE and the output fader. This can be locked to a forced value at launch time.
- **mixer:** The strips on the left are the SOURCES feeding that output. Each shows what it sends to it: - send fader (level)
             - ON / OFF of the send
             - PRE / POST / GRP (group)
             - pan knob and its OFF / ON / REV selector, only for channel and aux
  
 A column of buttons at the left let the user choose which sources are shown (same idea as wpanel): **CH by 8, by 12, by 16, AUX 1-8, BUS 1-8, 9-16, 1-16,** and **MAIN 1-4** (the only sources a matrix has besides buses). Banks that cannot feed the chosen output are grayed out.

When the output is a bus, that bus is left out of the bank (a bus cannot send to itself).

What can feed what on the WING:
 - output BUS n  : CH, AUX (with pan), other BUS
 - output MTX n  : BUS, MAIN
 - output MAIN n : CH, AUX, BUS

**2-way:** Almost everything is two-way: changes made on the WING show up here and vice versa. Meters for the output channel are WING-> wsends only.

**Mouse:** Drag a fader or click on its track to set a level, double-click a fader for 0 dB. When enabled, drag the pan knob up or down, double-click it to center.


### Colors
The scribble-strip colors use the console' scribble LED state and 18 color indices (RGB values sampled from the color table in the WING Remote Protocols document, p. 249).

## EQ panel
In addition to the **Mixer** panel, the user can manage all **EQ** parameters of the selected output channel. All changes/updates are bi-directional. This is currently valid only for the WING STD EQ model.

## DYN panel
In addition to the **Mixer**  and **EQ** panels, the user can manage all **DYN** (Compressor or Expander) parameters of the selected output channel. All changes/updates are bi-directional. This is currently valid only for WING COMPRESSOR, WING EXPANDER, and B160 DYN models. B160 has been added as a further test for ClaudeAI; Quite a bit of adjusting and testing but in the end, it shows adding models is (of course) possible.
