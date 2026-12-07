# wplayer v 1.5 - (c) 2021-2026 - Patrick-Gilles Maillot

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

A **compiled version (Windows-x64)** can be found at https://drive.google.com/file/d/1IyQcP9H5zKwMlXvz9Hbur6LaspMeaqcu/view

### Build (MinGW-w64)

`wplayer.c` includes `../wapi/wapi.h` and `../wapi/wext.h`, so keep `wapi.h`, `wext.h` and `libwapi.a` in a `wapi` folder 
next to the `wplayer` folder, then from inside `wplayer`:

```
gcc -O3 -Wall -o wplayer.exe wplayer.c -L../wapi -lwapi -lws2_32 -lgdi32 -mwindows
```
## Main panel
### Use

**Launching** wplayer can be done directly by clicking on the application icon; it starts with a small panel offering 
media connection options (USB, SD1, or SD2).

**Finding the console:** leave the address box empty and press **Connect** (or **Find**; the app also does this at start-up). The app calls `wOpen("")`, which searches the local network, connects to the first WING that answers and returns its IP address, which is then shown in the box. You can also type an address yourself.

<img width="40%" alt="image" src="https://github.com/user-attachments/assets/8a9f50bd-8321-48e2-be0b-97b44917ba08" />

<br /><br />

**Running the app**
 Upon clicking on one of the options, an extended panel opens, offering transport controls for the selected source.
 You can play, jump to next or previous song, and repeat/loop within given song sections.
 <img width="40%" alt="image" src="https://github.com/user-attachments/assets/7781a3b0-5f02-45da-abca-fd74564b3d49" />
