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
<img width="2336" height="1018" alt="Screenshot 2026-12-02 162730" src="https://github.com/user-attachments/assets/b3b14b21-740f-4071-9dc8-3d6b35ac28d6" />


## wsends v 0.1.0 - (c) 2026 - Patrick-Gilles Maillot
A WING sends/monitors application you can use as a remote control tool for your monitor or in-ear mixing needs; It provides a selected output (which can be locked so the end-user doesn't mess up with someone else's monitor), interfacing with a real console over the network (automatically finding the console), and providing fader, on/off, tap/post/grp, and when applicable, pan for all sends to the selected output. The user can therefore create and manage his/her own mix for in-ear or monitoring. WING banks can be selected from buttons situated on the left side of the application, adjusting the window size and optimize screen space use. This application has been created with the help from ClaudeAI, using wapi; It intentionally shares many similarities with wpanel.
<img width="2336" height="1018" alt="Screenshot 2026-12-04 195700" src="https://github.com/user-attachments/assets/cde4d8a8-4e69-4740-8263-f2e19e3c4702" />
<img width="1678" height="1018" alt="Screenshot 2026-12-04 195854" src="https://github.com/user-attachments/assets/cc04fe4c-4d33-4d3d-a4ae-5e8c6c36af3c" />
<img width="1678" height="1018" alt="Screenshot 2026-12-04 195906" src="https://github.com/user-attachments/assets/71133cbb-4ab6-4303-bd98-e619e1d21f6b" />



--------------------------------------------------------------------------------------
