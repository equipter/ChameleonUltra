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

- **Response time:** the colour clears as soon as the field goes away (almost instantly for HF, within about 0.1 s for LF).
- **What it can tell apart:** LF vs HF only. It can't measure the exact frequency, so a 134 kHz reader will most likely show as LF.
- **Range:** about the same as emulating a real card.
- **What still works on slot 8:** the buttons (slot switching, field generator, LF clone). Whatever card data is stored in slot 8 is ignored while it's the detector.

**Configurable states:**

- **Only one slot, chosen at build time.** It can't be applied to an arbitrary slot from the CLI or the buttons. To use a different slot, change this line in `firmware/application/src/rfid/nfctag/tag_emulation.h` and rebuild:

  ```c
  #define TAG_DETECTOR_SLOT 7   // 0-based: 7 = slot 8, 0 = slot 1
  ```

- **Colours:** hardcoded in `detector_led_process()` in `firmware/application/src/app_main.c`.
- **Slots 1–7** behave exactly like upstream.

---

## Files touched

- `firmware/application/src/app_main.c`: LF auto-clone, field generator LEDs and emulation pause, detector LED painting.
- `firmware/application/src/settings.h`: new button function `SettingsButtonCloneLfAuto = 6`.
- `firmware/application/src/rfid/nfctag/tag_emulation.c/.h`: detector slot definition; slot 8 always senses HF and LF.
- `firmware/application/src/rfid/nfctag/hf/nfc_14a.c`: in detector mode, HF field sensing without ever responding.
- `firmware/application/src/rfid/nfctag/lf/lf_tag_em.c`: in detector mode, LF field sensing with no broadcast, plus polling for when the field goes away.
- `software/script/chameleon_enum.py`: `ButtonPressFunction.CLONE_LF = 6`, so the CLI can set it.
