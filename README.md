# Pocket puck

A pocket puck (Waveshare ESP32-S3-Touch-AMOLED-1.8) you talk to: hold the bottom button, talk, let go,
and ChatGPT's answer is spoken back. It needs only Wi-Fi: no computer after setup. Own firmware, not
made or endorsed by Meta, OpenAI or Anthropic.

```
puck ── speech ──> speech-to-text service (Groq by default)
     ── text ───> ChatGPT, on the owner's own plan (Sign in with ChatGPT)
     voice made on the puck itself (SVOX Pico, British English)
```

## Status, 26 December 2026

Checked on the puck: Wi-Fi, the secure link to OpenAI's sign-in server, a lapsed sign-in, the voice (made faster
than it plays). Checked on a Mac: the screens and the sign-in helper's checks.
**Not tested yet:** a real ChatGPT sign-in, and a whole conversation (speech to text, ChatGPT's answer, saved conversations).

## Setting it up

1. Put this firmware on the puck first, unless it is already there: see "Building and testing" below.
2. Swipe down on the puck, tap Wi-Fi and join a network (2.4 GHz only).
3. Plug it into a computer. On a Mac, double-click `tools/Set up puck.command`. Elsewhere:
   `python -m pip install pyserial`, then `python tools/chatgpt_setup.py`.
4. Sign in to ChatGPT in the browser. The plan has to be Go, Plus, Pro or Business.
5. Paste a speech key. ChatGPT sign-in does not cover speech to text, so this is a second, separate
   account. Groq's is free, up to 100 questions a day: <https://console.groq.com/keys>.

The sign-in lapses if the puck is off for about 30 days; run the setup again then.
`--speech` changes only the speech key, `--new-account` signs in to another account, and `--wipe` erases everything.

## Using it

- **Bottom button (PWR):** hold to talk, up to a minute. Pressing while it speaks interrupts it.
- **Top button (BOOT):** tap to stop; hold 1.5 s for a new conversation. Don't hold it while switching on:
  the chip then waits to be flashed, with a black screen.
- **Swipe right:** the last conversations, to carry on with. **Swipe down:** volume, brightness, Wi-Fi, voice, power off.
- **Board tests:** tap BOOT within 5 s of start-up.

## What goes where

- Recordings go to the speech service, the words to OpenAI.
- The sign-in, speech key, Wi-Fi passwords and conversations are on the puck, **not encrypted**: someone
  who has the puck and a USB cable could read them. `tools/flash.sh --encrypt` fixes that, permanently.

## Building and testing

| Folder | What |
|---|---|
| `firmware/` | ESP-IDF v6.0.3 firmware |
| `firmware/ui_sim/` | The screens on the Mac: `render.sh` makes previews, `render.sh check` runs the touch tests |
| `firmware/test_host/gpt/` | `speech_test.c`, and `fake_openai.py`, which stands in for the services |
| `tools/` | `flash.sh`, `chatgpt_setup.py` and its test |

```
tools/flash.sh                       # build, flash, show the log (Ctrl+] to quit)
python3 tools/test_chatgpt_setup.py
```

Building needs [ESP-IDF v6.0.3](https://docs.espressif.com/projects/esp-idf/en/v6.0.3/esp32s3/get-started/).
Load its `export.sh` first (`export.bat` on Windows, then `idf.py -p PORT build flash` in `firmware/`).
Flashing keeps what is saved on the puck; run `chatgpt_setup.py --wipe` to clear it.

`firmware/sdkconfig.test` makes a test build, which talks to `fake_openai.py` and has `talk <ms>` and
`say <text>` on the USB console. Never hand over a puck with one on it.

## Licences

The firmware as a whole is under AGPL-3.0 (`LICENSE`), because of `character.c`.

- `firmware/main/character.c` is a C port of the JARVIS look from Roamies (KenKaiii, AGPL-3.0), so that
  file is AGPL-3.0. Giving someone the puck or its firmware means offering them this source too.
- `firmware/main/pmu.c` adapts Meta's `muse_pmu.c` (Apache-2.0); notice kept in the file.
- Pico TTS (`jmattsson/picotts`, Apache-2.0), Waveshare BSP, LVGL, ESP-IDF: their own licences,
  fetched by the component manager. The Jollybot avatar is not used.
