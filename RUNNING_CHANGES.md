# Running changes (custom firmware)

Changes in this fork on top of upstream ChameleonUltra v2.3.0. Everything here is Ultra-only.

| Feature | Where it lives | Can be changed without rebuilding? |
|---|---|---|
| LF auto-clone button action | A button function you assign | Yes: any button, short or long press (`hw settings btnpress`) |
| Quiet NFC field generator | The existing "field generator" button function | Yes: any button, short or long press |
| Field detector slot | A persisted setting | Yes: `hw settings detector -s <1-8>` / `--disable` (CLI, no rebuild) |
| Extra LF formats | Per-format `econfig` CLI commands | Yes: assign to any slot with the card's own fields (CLI, no rebuild) |

Everything is assignable from this repo's CLI (`software/script`, `python chameleon_cli_main.py`). See each section below for the exact commands.

---

## 1. LF auto-clone (button function `CLONE_LF`)

**What it does:** press the button with an LF card on the back of the Chameleon. It works out what kind of card it is, copies it into the **current slot's LF side**, turns LF emulation on for that slot and saves it. The slot's HF side is not touched.

- **Supported cards:** EM410x (including Electra), HID Prox, ioProx, Paradox, PAC, Viking, Jablotron and Pyramid.
- **Result:** a **green** blink means it cloned the card, and the slot's LF name is set to e.g. `cloned EM410x`. A **red** blink means it found no supported card.
- **Timing:** it tries every card type, up to 3 rounds. A well-placed card is found almost instantly; with no card the search takes up to about 12 seconds before the red blink.

**Configurable states:**

- **Any button, short or long press.** It's an ordinary button function (value `6`), so it can go on A or B, short or long. It's not tied to long-press B.
- **Long-press length:** the long-press threshold is adjustable from 200 to 65535 ms.
- **What can't be changed without rebuilding:** the list of card types, the number of retry rounds (`LF_AUTO_CLONE_ATTEMPTS` in `app_main.c`), and the fact that it always writes to the current slot.

Set it with the CLI (`software/script`, run `python chameleon_cli_main.py`):

```
hw settings btnpress -b -l -f CLONE_LF     # long-press B
hw settings btnpress -a -f CLONE_LF        # or short-press A, etc.
hw settings longpressthreshold -d 1000     # optional: long press = 1 s
hw settings store                          # save settings to flash
```

> The official Chameleon apps/GUIs don't know function `6`. They may show it as unknown, and changing button settings from them could overwrite it. Use this repo's CLI.

---

## 2. Quiet NFC field generator (button function `FIELDGEN`)

The field generator itself comes from upstream: it toggles the 13.56 MHz HF reader field on and off. This fork only changes how it behaves while it's on:

- **LEDs:** no more rainbow animation. All slot LEDs are off and only the **white field LED stays solid** for as long as the field is on.
- **Emulation is paused** while the field is on. Otherwise the Chameleon picks up its own field as a reader and the white LED blinks. In this state it does not act as a card. Turning the field off resumes normal emulation and restores the slot LED.
- **Sleep:** the device doesn't go to sleep while the field is on.

**Configurable states:**

- **Any button, short or long press:** `hw settings btnpress -a -l -f FIELDGEN`, then `hw settings store`.
- **Fixed in code:** the LED behaviour and the emulation pause.

---

## 3. Field detector slot (default slot 8, CLI-assignable)

When the **detector slot** (slot 8 by default; set it with `hw settings detector`) is selected in normal (tag) mode, the Chameleon stops being a credential and becomes a field detector:

- It **never answers a reader**: no HF response and no LF ID broadcast, so a reader sees nothing.
- It senses which kind of reader field is present and shows it on the detector slot's LED:

| Field present | Slot LED | White field LED |
|---|---|---|
| None | White (you're on the detector slot) | Off |
| LF (~125 kHz) | **Blue** | On |
| HF (13.56 MHz) | **Red** | On |
| LF + HF | **Green** | On |

- **LF field-strength meter (LED bar).** On top of the band colour, the detector shows how
  *strong* the LF field is as a bar: it lights more of the 8 slot LEDs (in the band colour) the
  stronger the 125 kHz field — a reader-aiming / antenna-proximity aid. The reading comes from
  the LF antenna's peak-detector envelope on `LF_RSSI` (P0.02 = SAADC AIN0), sampled on the
  existing detector timer and smoothed. HF has **no** amplitude available on the nRF52840 NFCT
  (only field present/absent), so HF stays the single red indicator; LF-only shows a blue bar,
  LF+HF a green bar, idle/HF-only keep the original single-LED behaviour. The raw counts are
  readable with `hw settings detector --read` to calibrate the two thresholds
  (`DETECTOR_LF_RSSI_FLOOR`/`CEIL` in `app_main.c`), which are first-guess estimates until bench-tuned.
- **Live sampling with a 3-second memory:** both bands are sampled every 0.1 s. A band counts as present while it has been seen in the last **3 seconds**. After that it's forgotten. So the colour shows what's in range *now*: go from an HF reader to an LF reader and it shows green briefly, then blue within about 3 s. Take it out of every field and it goes back to white within about 3 s. The hold also keeps pulsing low-power readers (which only switch their field on every few hundred ms) from flickering.
- **Fixed: "HF stuck on".** Before this, once HF had been seen, the detector kept thinking it was there. A later LF-only field showed green instead of blue, and no field at all showed red instead of white. The cause: on the nRF52840 the NFC driver ignores every field event, including "field lost", until the NFC block is activated, and the detector never activated it. Now it activates (still with auto-anticollision off and receive never enabled, so it still never answers). The HF reading is also double-checked against the chip's live field-present register every sample, so a missed "field lost" can't make it stick again.
- **What it can tell apart:** LF vs HF only. It can't measure the exact frequency, so a 134 kHz reader will most likely show as LF.
- **Range:** about the same as emulating a real card.
- **What still works on the detector slot:** the buttons (slot switching, field generator, LF clone). Whatever card data is stored in that slot is ignored while it's the detector.

**Configurable states:**

- **Any slot, assignable over the CLI (no rebuild).** The detector slot is a persisted
  setting (`settings_data_t.detector_slot`, config version 8), so you pick which slot is the
  detector, or turn it off entirely:

  ```
  hw settings detector               # show the current detector slot
  hw settings detector -s 8          # make slot 8 the detector (default)
  hw settings detector -s 3          # make slot 3 the detector instead
  hw settings detector --disable     # no detector slot; all 8 slots behave like upstream
  hw settings store                  # persist to flash
  ```

  The default after upgrading is slot 8 (the previous hardcoded value), so nothing changes
  until you move or disable it. When disabled, every slot behaves exactly like upstream.

- **Colours:** hardcoded in `detector_led_process()` in `firmware/application/src/app_main.c`.
- **Memory time and sample rate:** `DETECTOR_HOLD_MS` (default `3000`) and `DETECTOR_SAMPLE_MS` (default `100`) in `app_main.c`. Rebuild to change them.
- **Every other slot** behaves exactly like upstream.

---

## 4. Extra LF formats (read + emulation)

Ten more 125 kHz tag-talk-first formats were added, reusing the three demod/modulation
engines the firmware already proves on hardware (ASK/Manchester edge-decode, ASK/biphase
edge-decode, and FSK2a Goertzel). Each stores the **raw on-air frame** (MSB-first) and the
emulator replays it bit-for-bit, so read and emulate are exact inverses.

| Format | Modulation | Bits | Type name (CLI) | Notes |
|---|---|---|---|---|
| Gallagher | ASK/Manchester RF/32 | 96 | `Gallagher` | CRC-8 checked |
| Securakey | ASK/Manchester RF/40 | 96 | `Securakey` | marker + length checks (no public checksum) |
| Visa2000 | ASK/Manchester RF/64 | 96 | `Visa2000` | parity checked; **STT not handled** |
| Noralsy | ASK/Manchester RF/32 | 96 | `Noralsy` | nibble-XOR checks; **STT not handled** |
| Presco | ASK/Manchester RF/32 | 128 | `Presco` | no checksum; needs repeated frame |
| FDX-B | ASK/biphase RF/32 | 128 | `FDXB` | CRC-16 checked (animal) |
| Guard gProxII | ASK/biphase RF/64 | 96 | `gProxII` | preamble + spacer checks |
| Nedap | ASK/biphase RF/64 | 128 | `Nedap` | full parity + CRC-16 validation (128-bit only) |
| AWID | FSK2a RF/50 | 96 | `AWID` | per-group odd parity |
| Destron | FSK2a RF/50 | 96 | `Destron` | Manchester + parity (animal) |

### Verification status — please read

- **Emulation (replaying a frame you already have) is the higher-confidence half.** It's
  deterministic raw-frame replay built on the proven Viking/Jablotron/Pyramid PWM patterns.
- **Reading/cloning each format is implemented but NOT yet validated against real cards.** The
  demodulators were ported from the Proxmark3 source, and they compile and run without resetting
  the device, but no new format has been confirmed end-to-end on a physical tag. Treat each as
  "should work, needs a field test." Known specifics:
  - **Visa2000 / Noralsy**: their start/stop-bit (STT) framing is not decoded. They may fail to
    read real cards even though emulation is fine.
  - **Destron / gProxII**: FSK/biphase polarity was derived from the Proxmark source, not a tag.
    If one won't read, the fix is a one-line polarity flip in its decoder + modulator.
  - **FDX-B / Nedap**: CRCs were ported but not run against a known-good tag.
- The pre-existing formats (EM410x, HID, ioProx, Paradox, PAC, Viking, Jablotron, Pyramid) are
  unchanged.

### Excluded formats (can't work on this hardware)

- **PSK** (Indala, Motorola, NexWatch, Keri-MS, Trovan): the tag-side ADC is envelope-filtered, so
  subcarrier phase can't be recovered to read. (Emulate-only, like IDTECK.)
- **134.2 kHz** (TI, FDX-A): the antenna/PWM is fixed at 125 kHz.
- **ICT (224-bit), COTAG (RF/768)**: exceed the 20-byte LF slot buffer / impractical capture time.
- **Hitag, T5577, EM4305, EM4x50, Paxton (Hitag2)**: reader-talk-first / auth / bidirectional.

### Using them

**Clone (hold-B button):** the "clone any LF into current slot" action now tries all 18 formats.
It loops over every type indefinitely, retrying if a card is missed on the first pass, and only
stops when it clones a tag **or you press either button** to cancel. The watchdog is fed before
every individual scan, so a long search never resets the device.

**Assign to a slot with the card's own fields (CLI, no rebuild).** Each format has an
`econfig` command that takes the fields the card actually carries, builds the exact on-air
frame (MSB-first) and writes it to the slot — `-s <1-8>` targets a slot, otherwise the active
slot is used. The frame the emulator replays is validated against a Python mirror of the
firmware decoders (`software/script/tests/test_lf_encode.py`), so read and emulate round-trip.

```
lf awid econfig --fmt 26 --fc 12 --cn 3456     # AWID 26/34/37/40/50-bit Wiegand
lf gallagher econfig --rc 0 --fc 9876 --cn 1234 --il 1
lf visa2000 econfig --id 618173
lf noralsy econfig --cn 1337 --year 2019
lf presco econfig --code 0x8D1BC100            # 32-bit fullcode (decimal or 0x hex)
lf fdxb econfig --country 999 --national 1234567890   # ISO 11784/85 animal tag
lf gproxii econfig --xor 141 --fmt 26 --fc 123 --cn 1337
lf destron econfig --uid 123456787F            # 5 bytes, each 00-7F
hw slot store                                  # persist to flash
```

Run any of them with no fields (e.g. `lf awid econfig`) to read back the current frame.

**Securakey and Nedap have no public field encoder**, so they are raw-frame only. Give the
full on-air frame with `--raw` (or use the generic `lf raw econfig`):

```
lf securakey econfig --raw <12-byte hex>
lf nedap econfig --raw <16-byte hex>
```

**Generic raw path (any of the ten formats):** set the slot type, then write/read the raw frame.

```
hw slot type -t AWID          # set active slot's LF type (any name from the table)
lf raw econfig --data 011d81711dd1181111111111   # write the on-air frame (12B 96-bit / 16B 128-bit)
lf raw econfig                # no --data: read back the current frame
hw slot store                 # persist to flash
```

The raw frame is the full on-air bitstream including preamble. The device validates the byte
length against the slot's current LF type.

## Files touched

- `firmware/application/src/app_main.c`: LF auto-clone, field generator LEDs and emulation pause, detector LED painting and the detector's 100 ms sample / 3 s hold timer.
- `firmware/application/src/settings.h`: new button function `SettingsButtonCloneLfAuto = 6`.
- `firmware/application/src/rfid/nfctag/tag_emulation.c/.h`: the detector slot always senses HF and LF (now driven by the runtime setting).
- `firmware/application/src/rfid/nfctag/hf/nfc_14a.c`: in detector mode, HF field sensing without ever responding. The NFCT is activated so "field lost" events get through.
- `firmware/application/src/rfid/nfctag/lf/lf_tag_em.c`: in detector mode, LF field sensing with no broadcast, plus polling for when the field goes away.
- `software/script/chameleon_enum.py`: `ButtonPressFunction.CLONE_LF = 6`, so the CLI can set it.
- LF format pack (§4):
  - `firmware/application/src/rfid/nfctag/lf/protocols/{gallagher,securakey,visa2000,noralsy,presco,fdxb,gproxii,nedap,awid,destron}.c/.h`: the ten new codecs (raw-frame decode + replay).
  - `firmware/application/src/rfid/reader/lf/lf_{…}_data.c`: the matching readers (edge-capture for ASK, SAADC for FSK).
  - `firmware/application/src/rfid/nfctag/tag_base_type.h`: new `TAG_TYPE_*` IDs + LF type list.
  - `firmware/application/src/rfid/nfctag/lf/lf_tag_em.{c,h}`: load/save/factory callbacks + raw sizes.
  - `firmware/application/src/rfid/nfctag/tag_emulation.c`: tag-type map entries.
  - `firmware/application/src/rfid/reader/lf/lf_reader_main.{c,h}`: `scan_*` wrappers.
  - `firmware/application/src/app_main.c`: clone auto-detect loops over all formats until found/cancelled.
  - `firmware/application/src/app_cmd.c` + `data_cmd.h`: generic `LF_RAW_SET/GET_EMU_DATA` commands.
  - `firmware/application/Makefile`: new source files.
  - `software/script/chameleon_enum.py`, `chameleon_cmd.py`, `chameleon_cli_unit.py`: CLI types, methods and the `lf raw econfig` command.

- Per-format field assignment (§4):
  - `software/script/chameleon_lf_encode.py`: field→on-air-frame encoders for AWID, Gallagher, Visa2000, Noralsy, Presco, FDX-B, gProxII and Destron (ported from the Proxmark3 client).
  - `software/script/chameleon_cli_unit.py`: `lf <format> econfig` commands (fields, `-s` slot targeting, `--raw` fallback; Securakey/Nedap are raw-only).
  - `software/script/tests/test_lf_encode.py`: checks every encoder against a Python mirror of the firmware validators.

- Runtime field-detector slot (§3):
  - `firmware/application/src/settings.{h,c}`: config version 8 adds `detector_slot` (0-based, `0xFF` = off) with init/migration/getter/setter.
  - `firmware/application/src/rfid/nfctag/tag_emulation.{c,h}`: `tag_emulation_is_detector_slot()` / `tag_emulation_get_detector_slot()` read the setting; the hardcoded `TAG_DETECTOR_SLOT` macro is gone.
  - `firmware/application/src/app_cmd.c` + `data_cmd.h`: `GET/SET_DETECTOR_SLOT` commands (1045/1046).
  - `software/script/chameleon_enum.py`, `chameleon_cmd.py`, `chameleon_cli_unit.py`: `hw settings detector` command.

- LF field-strength meter (§3):
  - `firmware/application/src/ble_main.c/.h`: 2nd SAADC channel on `LF_RSSI`/AIN0 and `lf_rssi_adc_sample()` (single-shot, guarded against the reader's SAADC use).
  - `firmware/application/src/app_main.c`: sample + smooth LF strength in the detector timer, paint a 1–8 LED bar, and `detector_get_field_strength()` readout.
  - `firmware/application/src/app_cmd.c` + `data_cmd.h`: `GET_FIELD_STRENGTH` command (1049) for calibration.
  - `software/script/chameleon_enum.py`, `chameleon_cmd.py`, `chameleon_cli_unit.py`: `hw settings detector --read` readout.
