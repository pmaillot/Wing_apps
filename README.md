# Wing_apps
**Applications for Behringer WING consoles**

This repository regroups a set of applications aimed at remote-controlling a WING mixing console from Music-Group/Behringer, either using the **wapi** library (see https://github/pmaillot/wapi) or **OSC**. 

Both protocols are fully detailed in the **Wing Remote Protocols document** I write and maintain with the authorization of Music Group, and can be found at https://drive.google.com/file/d/1-iptgd2Uxw4qPEbmegG2Sqccf8AbRRfk/view?usp=drive_link

Compiling wapi-based applications is typically done with the following script, assuming you are using gcc for compiler:
```
gcc -O3 -Wall -I<wapi include dir> -o <app>.exe <app>.c -L<wapi lib dir> -lwapi -lws2_32 -lgdi32 -mwindows
```

 --------------------------------------------------------------------------------------
# Applications:

## wpanel v 0.1.6 - (c) 2026 - Patrick-Gilles Maillot
A WING panel interface you can use as a remote surface or control tool for your mixing needs; It provides the standard WING strips in a computer window,  interfacing with a real console over the network (automatically finding the console), and providing pre/post fader meter/dyn/gate feedback as well as Select/Solo/Mute/Fader controls in both directions.
WING banks can be selected, adjusting the application window size to minimize screen space use. FX controls are not part of the app at this time.

## wsends v 0.1.0 - (c) 2026 - Patrick-Gilles Maillot
A WING sends/monitors application you can use as a remote control tool for your monitor or in-ear mixing needs; It provides a selected output (which can be locked so the end-user doesn't mess up with someone else's monitor), interfacing with a real console over the network (automatically finding the console), and providing fader, on/off, tap/post/grp, and when applicable, pan for all sends to the selected output. The user can therefore create and manage his/her own mix for in-ear or monitoring. WING banks can be selected from buttons situated on the left side of the application, adjusting the window size and optimize screen space use. This application has been created with the help from ClaudeAI, using wapi; It intentionally shares many similarities with wpanel.

--------------------------------------------------------------------------------------
