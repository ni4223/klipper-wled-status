# Klipper Status (WLED usermod)

A U-shaped LED strip around a Klipper printer that shows what the printer is doing.
It reads Moonraker every 1.2 s.

![The status bar on a FlashForge Creator 5](images/creator5-bar.jpg)

**Status: beta.** Tested on an ESP32-S2 mini with a 60-LED SK6812 RGBW strip on a FlashForge
Creator 5 (Klipper/Kalico, 4 nozzles + chamber heater), WLED commit `30abc01` (17.0.0-dev).
Print-complete and cancel are still being tested.

## What you need

- An **ESP32-S2 mini** (Lolin/Wemos S2 Mini) for the ready-made firmware file.
  Other ESP32 boards work too, but you have to build the firmware yourself (see "Build it yourself").
- An addressable LED strip bent into a U. An **RGBW** strip (for example SK6812 RGBW) is best,
  because the white LED is used for the white parts.
- A Klipper printer with Moonraker on the same network.

## Wiring

| Strip wire | S2 mini pin |
|---|---|
| +5V (often red) | `VBUS` |
| GND (often white) | `GND` |
| Data / DIN (often green) | `16` |

Solder to the strip's **input** end: the arrows on the strip point **away** from the board.
Check the pad labels on the strip; wire colors are not a standard.

## Flash it (no tools to install, about 10 minutes)

**1. Install stock WLED**
1. Plug the S2 mini into a computer with a USB **data** cable.
2. Open **https://install.wled.me** in **Chrome** or **Edge**.
3. Install the newest version and pick the board's port.
   - No port showing? Unplug, hold the **0** button, plug back in, wait 2 s, let go. Try again.
4. When it's done, tap **RST** on the board.

**2. Put WLED on your Wi-Fi**
1. On your phone, join the Wi-Fi **WLED-AP** (password **wled1234**).
2. A WLED page opens (if not, go to **4.3.2.1**). Tap **WIFI SETTINGS**.
3. Enter your home Wi-Fi name and password, then tap **Save & Connect**.
4. Find WLED's new IP in your router, or in the WLED phone app.

**3. Upload the Klipper Status firmware**
1. Open WLED's IP in a browser, then **Config** > **Security & Updates** > **Update WLED**.
2. Under **Manual upload**, choose `KlipperStatus-ESP32-S2.bin` (from this repo's **Releases** page)
   and press **Upload**.
   - If WLED refuses the file, select **Ignore firmware validation** and press **Upload** again.
3. Wait about 20 s until WLED is back.

Don't press **Auto update** later: it replaces this firmware with stock WLED.

**4. Set up the LEDs** (Config > **LED & Hardware**)
- LED type: your strip (e.g. **SK6812 RGBW**), Color Order **GRB** for SK6812
- Length: total LEDs (left + bottom + right)
- GPIO: **16**
- **Auto-calculate W channel from RGB: None**
- Save.

**5. Set up the printer** (Config > **Usermods** > **KlipperStatus**, about 1 minute)

| Field | What to put |
|---|---|
| `ip` | your printer's IP |
| `port` | Moonraker port (usually 7125) |
| `api` | leave empty unless Moonraker needs an API key |
| `leftLeds` / `middleLeds` / `rightLeds` | LEDs on the left side, the bottom of the U, the right side |
| `dataAtLeft` | selected = data wire enters at the **left** tip, not selected = at the right tip |
| `idleLevel` | idle brightness in % of the other states (70 = a bit dimmer) |
| `idleTimeoutMin` | minutes of idle before the lights go off |

Save. The bar starts working within a few seconds.

**6. Make sure the printer reports layers.** The bar switches from Heating to Printing at layer 1.
In the slicer (e.g. OrcaSlicer), the printer profile needs:
- Machine start G-code: `SET_PRINT_STATS_INFO TOTAL_LAYER=[total_layer_count]`
- Layer change G-code: `SET_PRINT_STATS_INFO CURRENT_LAYER={layer_num + 1}`

Without them the bar stays on Heating for the whole print.

## What the LEDs show

| State | Effect |
|---|---|
| Off | Dark (after `idleTimeoutMin` of idle) |
| Idle | White-LED breathing (one breath every 8 s) with a faint color hint that drifts through the rainbow every 3 min, at `idleLevel` brightness |
| Heating | Orange candle flicker on the whole strip: at print start until layer 1, and during a manual preheat |
| Printing | Bottom = white LED. Sides = green fill by print % (position in the G-code file), from the corners to the tips; the edge LED fades in, so the bar grows smoothly. Unfilled = dim green |
| Paused | Bottom = white LED. Done part = green, the rest = full blue. The % stays where it was when you paused |
| Paused by a problem | Same, but the rest is **red**: the printer paused itself (clog, filament runout, error) |
| Error | Red breathing on the whole strip (Klipper error, or no Moonraker answer for 10 s) |
| Complete | Green blink 3 s, then a 60 s rainbow, then Idle |

<table>
  <tr>
    <td><img src="images/heating.jpg" alt="Heating" width="260"></td>
    <td><img src="images/printing.jpg" alt="Printing" width="260"></td>
    <td><img src="images/paused.jpg" alt="Paused" width="260"></td>
  </tr>
  <tr>
    <td align="center">Heating</td>
    <td align="center">Printing</td>
    <td align="center">Paused</td>
  </tr>
</table>

Paused vs. paused by a problem: Klipper doesn't report why it paused, so the bar reads the printer's console
when a pause starts. An error line (`!! ...`) or a runout message means a problem.

Heating watches every heater Klipper reports (bed, every nozzle, chamber), found automatically.
`/json/info` shows how many it found, e.g. `6 heaters`.

Check the state without looking at the LEDs: open `http://<wled-ip>/json/info` and read `u.KlipperStatus`.

## Build it yourself (other boards, or to change the code)

1. Clone [WLED](https://github.com/wled/WLED) (tested on commit `30abc01`) and copy this repo's
   `usermod_v2_klipper_status` folder into WLED's `usermods/`.
2. Optional: change the defaults in the **SETUP** block at the top of `usermod_v2_klipper_status.cpp`.
   (Values saved on the Usermods page always win over these defaults.)
3. Copy `platformio_override.ini.example` to the WLED root as `platformio_override.ini`.
   It is set up for the ESP32-S2 mini:

   ```ini
   [platformio]
   default_envs = lolin_s2_mini_klipper

   [env:lolin_s2_mini_klipper]
   extends = env:lolin_s2_mini
   custom_usermods = usermod_v2_klipper_status
   ```

   For another board, extend its WLED env instead (e.g. `env:esp32dev`).
4. `npm ci && npm run build` once, then `pio run -e lolin_s2_mini_klipper -t upload`.
   The file for step 3 above is `.pio/build/lolin_s2_mini_klipper/firmware.bin`.

A firmware file only works on the chip it was built for: never put an ESP32 (esp32dev) file on an ESP32-S2.
