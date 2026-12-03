# PandoHealth load-cell bench firmware

ESP-IDF firmware for the **Adafruit ESP32-S3 Feather**, a **TCA9548A** at `0x70`, and **four NAU7802** boards at `0x2A`, each connected to one four-wire load cell. Tests all four mux channels, reports signed raw counts, supports tare and known-mass calibration, and saves calibration factors in NVS. No network connection required.

This is bench firmware. A successful build or an ADC ACK does not establish that a load cell is wired, mounted, or measuring correctly. Physical acceptance requires the checks below. Do not exceed the load cells' rated capacity; use small known masses for initial tests.

## Wiring

Disconnect power before changing wires. Match terminal labels; load-cell wire colors vary.

| ESP32-S3 Feather | Connection |
| --- | --- |
| 3.3 V | Mux VIN and each NAU7802 VIN/VDD |
| GND | Common ground on every board |
| SDA / GPIO3 | Mux SDA |
| SCL / GPIO4 | Mux SCL |
| GPIO7 | Onboard I²C power enable, driven HIGH by firmware |

| Mux branch | ADC/load cell |
| --- | --- |
| SD0 + SC0 | NAU7802 #1 SDA + SCL, cell #1 |
| SD1 + SC1 | NAU7802 #2 SDA + SCL, cell #2 |
| SD2 + SC2 | NAU7802 #3 SDA + SCL, cell #3 |
| SD3 + SC3 | NAU7802 #4 SDA + SCL, cell #4 |

Each NAU7802 uses its **AIN1 / A+ and A−** input pair: cell excitation E+/E− to board E+/E−, signal S+/S− to A+/A−. Use the board's labels. The other ADC input is unused. All ADCs stay at fixed address `0x2A`. Connect ADCs downstream of the mux only. Mux address pins A0–A2 must match `0x70` (LOW); keep RESET deasserted. Use 3.3 V I²C pull-ups, as provided by the Feather/breakouts; internal weak pull-ups are disabled.

Defaults follow the existing firmware's GPIO3/GPIO4 wiring, superseding older project notes naming GPIO5/GPIO6. For custom header wiring, change **Pando load sensors** in `idf.py menuconfig`. Choose a sensor count of 1–4 for consecutive branches starting at 0. The normal all-four test uses 4. Never configure fewer sensors just to hide a missing sensor in a four-cell assembly.

## Build and deploy

Open this folder in VS Code with the ESP-IDF extension and use the configured **ESP-IDF v6.1** environment. Or use an ESP-IDF terminal:

```sh
cd /Users/kjsegovi/Projects/PandoHealth/pando_bed_firmware
source /Users/kjsegovi/.espressif/tools/activate_idf_v6.1.sh
idf.py -B build-load build
ls /dev/cu.usbmodem*
idf.py -B build-load -p /dev/cu.usbmodem1101 flash monitor
```

Replace the port with the current one printed by `ls`. The port can change after reconnecting. Native USB Serial/JTAG is the primary console; use the Feather's USB data port/cable. Serial monitor runs at 115200. If a monitor is already open in VS Code, close it before flashing. If connection fails, hold BOOT, tap RESET, release BOOT, then retry with the newly listed port. Exit IDF monitor with **Ctrl+]**.

The existing configuration targets **ESP32-S3 with 8 MB flash**, matching this checkout. `sdkconfig.defaults` preserves these and the USB console setting for a fresh configuration. Existing build artifacts stay untouched; use `build-load` for this firmware. The original user-edited `main/hello.c` is preserved but no longer compiled.

After flashing, expect:

```text
PandoHealth four load-cell bench firmware (NAU7802 + TCA9548A)
...
ch0: ADC initialized (ESP_OK)
ch1: ADC initialized (ESP_OK)
ch2: ADC initialized (ESP_OK)
ch3: ADC initialized (ESP_OK)
pando>
```

Type `help` and press Enter. If your terminal reports unsupported escape sequences, enter `dumb` as instructed by the ESP-IDF console.

## Test all four sensors

1. Start with small loads and stable mounting. Enter `load status`. All four must initialize. `kg=NA` is expected before tare/calibration.
2. With the cells still, enter `load test`. It takes roughly 12 seconds and prints 30 samples' mean, standard deviation, minimum and maximum for each ADC. `ADC_READ_OK` proves readable, unclipped ADC data only. It cannot detect an unattached bridge or certify acceptable noise. An unloaded ADC need not read zero.
3. Enter `load stream on`. Press and release cell 1, then 2, 3, and 4. Identify each physical cell's channel. Confirm a repeatable change on that channel and return toward its starting value. A mechanically connected platform may distribute force across several cells. Enter `load stream off` when finished (the prompt can be obscured by streaming; commands still work).
4. Calibrate each cell as described below. Then verify zero, at least two known masses, and repeat loading/unloading. Record errors against your required accuracy. Hold a fixed mass for several minutes to assess drift. Firmware does not impose an unverified accuracy tolerance.
5. Power off, disconnect one ADC, and restart. Its channel must show OFFLINE and total weight must be `NA`. Restore it with power off, restart, and repeat tare. Runtime disconnects produce OFFLINE or STALE; reconnecting requires `load scan` and fresh tare. `load scan` reinitializes all ADCs and clears every tare.

`load status` shows sample/error counters, current state, raw counts and available kilograms. Raw values beside OFFLINE/STALE are historical and must not be interpreted as live readings. Saturation means ADC input is near its numerical rails; check bridge wiring, excitation, mounting and applied load. An electrically readable ADC can still have a disconnected or miswired load cell.

### When every ADC is offline

Run `load bus` and retain its complete output. This diagnostic disconnects every mux branch, checks the mux control register, then selects and checks each of the eight branches individually. It reports the address-only `0x2A` probe and a separate read of the ADC revision register (`0x1F`), even when probing fails. It does not reset or calibrate the ADCs. Sampling pauses during the command and resumes afterward; streaming may be turned off for a clean transcript.

For channel 0, successful mux selection should show `select=ESP_OK mask=0x01 readback=ESP_OK`. A responding NAU7802 should show `revision_read=ESP_OK` and `EXPECTED_ID`. Other branches use masks `0x02`, `0x04`, etc. Branch `-1` means all branches off; no ADC should respond there. `ESP_ERR_NOT_FINISHED` in a diagnostic field means that step was skipped because an earlier mux operation failed. If a mux readback fails or an ADC responds upstream, the diagnostic stops and reports why. A successful register read with a failed address-only probe distinguishes a detection-method issue from complete lack of ADC communication; it is not a verified fix.

If power, idle SDA/SCL voltages, and end-to-end cable continuity are correct but ADC communication still fails, these logs provide the next evidence for checking mux selection and live I²C transactions. Do not infer a loose solder joint from a photograph alone; inspect or measure it.

## Calibrate with a known mass

Calibrate each cell independently **before installing it under a shared platform**, or use a fixture that applies the entire known force to the selected cell. A mass on a shared bed/platform is distributed across supports and cannot be assigned in full to one cell.

For channel 0 and a known **2 kg** mass:

```text
load tare 0
```

Run tare without the calibration mass. Keep the cell still while it collects 30 readings. Place the mass on that cell, allow it to settle, then run:

```text
load cal 0 2
```

Repeat for channels 1, 2, 3 with their own unloaded tare and known applied mass. `cal` rejects clipping, invalid masses, or response below 100 counts or ten times measured noise. A negative calibration factor is supported and reports the reversed direction; verify polarity and mounting. A failed calibration leaves the previous factor intact.

After all four are calibrated:

```text
load save
```

This explicitly saves factors only, without erasing other NVS contents. Tare offsets are session-only. After every boot, scan, or final installation, remove the measurement load, leave the intended baseline/platform dead load in place, and run:

```text
load tare all
load stream on
```

Total kilograms are the sum of the configured cells and appear only when **every configured channel** has a fresh reading (under 1 second old), valid tare and calibration, and no saturation. Readings are polled from independent ADCs, not synchronized snapshots. Calibrate again after replacing a cell, changing wiring, excitation, gain, or mechanical load path. `load save` is needed after updating calibration.

## Implementation and verification

The bus runs at 100 kHz. Each ADC uses gain 128, 3.0 V excitation LDO, AIN1, 10 samples/second, and internal ADC offset calibration with a bounded completion wait and explicit CAL_ERR check. Five settling samples are discarded. Internal ADC calibration is separate from system tare and known-mass scaling. One mutex serializes sampling, mux selection, and console operations. Captures pause background sampling, and cached timestamps are invalidated afterward. Missing sensors do not prevent the console from starting.

Host arithmetic checks:

```sh
cc -std=c11 -Wall -Wextra -Werror -I main tests/sensor_math_test.c -lm -o /private/tmp/pando-sensor-test
/private/tmp/pando-sensor-test
cc -std=c11 -Wall -Wextra -Werror -I tests/stubs -I main tests/driver_test.c main/nau7802.c -lm -o /private/tmp/pando-driver-test
/private/tmp/pando-driver-test
```

These verify signed 24-bit conversion, clipping boundaries, positive/negative calibration and rejection of noisy/invalid inputs. A simulated I²C bus also checks all four mux selections, ADC initialization, busy/completed/failed calibration, bounded timeouts, missing ADCs, and data readiness. The simulation does not model analog behavior or establish physical communication. Build verification does not test the physical I²C bus, sensor response, calibration accuracy, or power cycling.

References: [NAU7802 datasheet, sections 8.6 and 11](https://cdn-learn.adafruit.com/assets/assets/000/111/947/original/NAU7802_Data_Sheet_V1.7.pdf), [Adafruit Feather pinouts](https://learn.adafruit.com/adafruit-esp32-s3-feather/pinouts), [Adafruit NAU7802 driver register reference](https://github.com/adafruit/Adafruit_NAU7802).
