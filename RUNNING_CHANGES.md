# Running changes (custom firmware)

Changes in this fork on top of upstream ChameleonUltra v2.3.0. Everything here is Ultra-only.

| Feature | Where it lives | Can be changed without rebuilding? |
|---|---|---|
| LF auto-clone button action | A button function you assign | Yes: any button, short or long press |
| Quiet NFC field generator | The existing "field generator" button function | Yes: any button, short or long press |
| Field detector slot | Hardcoded to slot 8 | No: change one line and rebuild |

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

## 3. Field detector slot (slot 8)

When **slot 8** is selected in normal (tag) mode, the Chameleon stops being a credential and becomes a field detector:

- It **never answers a reader**: no HF response and no LF ID broadcast, so a reader sees nothing.
- It senses which kind of reader field is present and shows it on slot 8's LED:

| Field present | Slot LED | White field LED |
|---|---|---|
| None | White (you're on the detector slot) | Off |
| LF (~125 kHz) | **Blue** | On |
| HF (13.56 MHz) | **Red** | On |
| LF + HF | **Green** | On |

- **Live sampling with a 3-second memory:** both bands are sampled every 0.1 s. A band counts as present while it has been seen in the last **3 seconds**. After that it's forgotten. So the colour shows what's in range *now*: go from an HF reader to an LF reader and it shows green briefly, then blue within about 3 s. Take it out of every field and it goes back to white within about 3 s. The hold also keeps pulsing low-power readers (which only switch their field on every few hundred ms) from flickering.
- **Fixed: "HF stuck on".** Before this, once HF had been seen, the detector kept thinking it was there. A later LF-only field showed green instead of blue, and no field at all showed red instead of white. The cause: on the nRF52840 the NFC driver ignores every field event, including "field lost", until the NFC block is activated, and the detector never activated it. Now it activates (still with auto-anticollision off and receive never enabled, so it still never answers). The HF reading is also double-checked against the chip's live field-present register every sample, so a missed "field lost" can't make it stick again.
- **What it can tell apart:** LF vs HF only. It can't measure the exact frequency, so a 134 kHz reader will most likely show as LF.
- **Range:** about the same as emulating a real card.
- **What still works on slot 8:** the buttons (slot switching, field generator, LF clone). Whatever card data is stored in slot 8 is ignored while it's the detector.

**Configurable states:**

- **Only one slot, chosen at build time.** It can't be applied to an arbitrary slot from the CLI or the buttons. To use a different slot, change this line in `firmware/application/src/rfid/nfctag/tag_emulation.h` and rebuild:

  ```c
  #define TAG_DETECTOR_SLOT 7   // 0-based: 7 = slot 8, 0 = slot 1
  ```

- **Colours:** hardcoded in `detector_led_process()` in `firmware/application/src/app_main.c`.
- **Memory time and sample rate:** `DETECTOR_HOLD_MS` (default `3000`) and `DETECTOR_SAMPLE_MS` (default `100`) in `app_main.c`. Rebuild to change them.
- **Slots 1–7** behave exactly like upstream.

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

**Assign manually over USB CLI** (set the slot type, then write the raw frame, MSB-first):

```
hw slot type -t AWID          # set active slot's LF type (any name from the table)
lf raw econfig --data 01aa55aa55aa55aa55aa55a5   # write the on-air frame (12B 96-bit / 16B 128-bit)
lf raw econfig                # no --data: read back the current frame
hw slot store                 # persist to flash
```

The raw frame is the full on-air bitstream including preamble. `lf raw econfig` works for any of
the ten formats above; the device validates the byte length against the slot's current LF type.

## Files touched

- `firmware/application/src/app_main.c`: LF auto-clone, field generator LEDs and emulation pause, detector LED painting and the detector's 100 ms sample / 3 s hold timer.
- `firmware/application/src/settings.h`: new button function `SettingsButtonCloneLfAuto = 6`.
- `firmware/application/src/rfid/nfctag/tag_emulation.c/.h`: detector slot definition; slot 8 always senses HF and LF.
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
