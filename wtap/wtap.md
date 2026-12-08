# wtap v 1.3 - (c) 2019-26 - Patrick-Gilles Maillot

A wapi-based Windows program to manage Tap Tempo for any delay capable WING effect, either from tapping tempo on the GUI button, ctrl-t from the keyboard (app must have Windows' focus), or getting the tap tempo from MIDI beat or audio signals on a chosen WING Channel 

A **compiled version (Windows-x64)** can be found at https://drive.google.com/file/d/1BMJAnz1PNNu8vGZahD6dZ58lPYjoNiI9/view
### Build (MinGW-w64)

`wtap.c` includes `../wapi/wapi.h` and `../wapi/wext.h`, so keep `wapi.h`, `wext.h` and `libwapi.a` in a `wapi` folder next to the `wtap` folder, then from inside `wtap`:

```
gcc -O3 -Wall -o wtap.exe wtap.c -L../wapi -lwapi -lws2_32 -lgdi32 -l winmm -mwindows
```

### Use

**Launching** wtap can be done directly or through a command line with optional arguments:
 ```
usage: wtap [-i <IP>, provide WING IP for the program, not searching for it in network]
            [-h this screen]
```


- **Finding the console:** leave the address box empty and press **Connect** (or **Find**; the app also does this at start-up). The app calls `wOpen("")`, which searches the local network, connects to the first WING that answers and returns its IP address, which is then shown in the box. You can also type an address yourself.
- **FX:** enter a valid 'FX SLOT' number and click on the 'Check' button. **wtap** will then display the name of the FX it found and its current tempo value.
- **TAP**: click this button to set the desited tap temp. you can use 'Avg/5' to average up to 5 consecutive taps together, a 'Multiplier' to modify the actual tap value, and set that value to become a 'Global tap' value for other FX in WING when you chose them with **wtap**.
- **Auto OFF/ON**: use this to set a 'CH' number and a sensitivity 'SENS' threshold in dB to set tap tempo.
- **Set BPM**: use this to enter a 'BPM' value manually and apply a divider to it.
- **MIDI**: set a MIDI in channel to acquire tap tempo from a MIDI clock.

<br />
<img width=50%" src="https://github.com/user-attachments/assets/8afbd3cb-f4f8-4c01-a870-ecb586490736" />

