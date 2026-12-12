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
<img width="100%" src="https://github.com/user-attachments/assets/506c9b27-3820-4884-8c2c-b5ac06fceeae" />

<br />
<br />
<br />

## wsends v 0.4.1 - (c) 2026 - Patrick-Gilles Maillot
A WING sends/monitors application you can use as a remote control tool for your monitor or in-ear mixing needs; It provides a selected output (which can be locked so the end-user doesn't mess up with someone else's monitor), interfacing with a real console over the network (automatically finding the console), and providing fader, on/off, tap/post/grp, and when applicable, pan for all sends to the selected output. The user can therefore create and manage his/her own mix for in-ear or monitoring. WING banks can be selected from buttons situated on the left side of the application, adjusting the window size and optimize screen space use. This application has been created with the help from ClaudeAI, using wapi; It intentionally shares many similarities with wpanel.
<img width="100%" src="https://github.com/user-attachments/assets/cde4d8a8-4e69-4740-8263-f2e19e3c4702" />
<table style="border: none">
  <tbody style="border: none">
    <tr style="border: none">
      <td style="border: none"><img width="90%" src="https://github.com/user-attachments/assets/cc04fe4c-4d33-4d3d-a4ae-5e8c6c36af3c" /></td>
      <td style="border: none"><img width="90%" src="https://github.com/user-attachments/assets/71133cbb-4ab6-4303-bd98-e619e1d21f6b" /></td>
    </tr>
       <tr style="border: none">
      <td style="border: none"><img width="90%" src="https://github.com/user-attachments/assets/425bbb67-32c5-4e91-9bc1-d2553e16b1b3" /></td>
      <td style="border: none"><img width="90%" src="https://github.com/user-attachments/assets/768eb543-5636-453c-9fb4-3b83cc1c881e" /></td>
    </tr>
  </tbody>
</table>

<br />
<br />
<br />

## wplayer v 1.5 - (c) 2021-2026 - Patrick-Gilles Maillot

a Windows application to play audio data contained in the USB stick playlist, or from SD cards. 
You select a source for the Player from the proposed list and just hit Play/Pause/Stop. 
For USB, make sure a USB playlist is available for playing audio from USB.
You can navigate to the next or previous song in the USB or SD song/session list. 
Note that for SD cards, the list circulates through 1st and last sessions, when it blocks at 1st song 
or last song for USB stick. When playing SD card sessions, Random can be used to select a random 
session within the available sessions.
You can set/force the current starting point of the song by entering a value in seconds and pressing “From”. 
If you enter a value in seconds right of “Loop” and press that button, the playing song will loop between 
the two values (from and loop). The current counter (in seconds too) is given bottom left.
This application has not been created with the help from any AI, but AI was used to get the GUI more 'trendy',
with a dark mode.
<table style="border: none">
  <tbody style="border: none">
    <tr style="border: none">
      <td style="border: none"><img width="60%" src="https://github.com/user-attachments/assets/8a9f50bd-8321-48e2-be0b-97b44917ba08" /></td>
      <td style="border: none"><img width="60%" src="https://github.com/user-attachments/assets/7781a3b0-5f02-45da-abca-fd74564b3d49" />
</td>
    </tr>
  </tbody>
</table>

<br />
<br />
<br />

## wtap v 1.3 - (c) 2019-26 - Patrick-Gilles Maillot

A wapi-based Windows program to manage Tap Tempo for any delay capable WING effect, either from tapping tempo on the GUI button, ctrl-t from the keyboard (app must have Windows' focus), or getting the tap tempo from MIDI beat or audio signals on a chosen WING Channel 

<br />
<img width=40%" src="https://github.com/user-attachments/assets/8afbd3cb-f4f8-4c01-a870-ecb586490736" />

<br />
<br />
<br />

## wautorec v 1.00 - (c) 2026 - Patrick-Gilles Maillot

**wautorec**: A wapi-based Windows program to help with automatically starting recording for you based on the state, fader level or even sound coming out your WING Mains!
You can select SD card(s)  or DAW for recording, act manually with starting or stopping recording by hand, on a time/duration or WIng event triggers basis and add markers on an on-going recording. 
By default, Main 1 unmuting is the active trigger action for starting recording on SD1.
If using meter levels for controlling recording start/stop, a delay after which recording will stop if audio meters are kept below the meter threshold can be set up to 60mns.

<br />
<img width="50%" src="https://github.com/user-attachments/assets/e5862831-61e1-4e7a-8761-22b5e5c8dfc8" />

--------------------------------------------------------------------------------------
