# Interstate 75 W Scroller

A Wi-Fi-controlled LED message board: four independently scrolling lines of text on a **256×64** display (two chained 128×64 HUB75 panels), driven by a **Pimoroni Interstate 75 W (RP2350)** with a phone-friendly web page for control — no app, no cloud, everything runs on the board.

```
┌──────────────────────────────────────────────┐
│  RASPBERRY PI INTERSTATE 75 W  →             │
│  ← 256X64 DUAL-PANEL SCROLLING TEXT          │
│  WI-FI CONNECTED  →                          │
│  ← OPEN HTTP://192.168.1.123                 │
└──────────────────────────────────────────────┘
        two 128×64 HUB75 panels, side by side
```

## Why

HUB75 LED matrix panels are cheap, bright, and everywhere — but they are also *dumb*: no per-pixel memory, no controller, just shift registers. The driving hardware has to re-paint every row hundreds of times a second with exact timing, and almost every visual defect these panels are famous for (ghosting, smearing, tearing, banding, flicker) is a timing or configuration mistake. This project is both a useful message board and a worked example of getting all of that right on the RP2350 — see [REPORT.md](REPORT.md) for the full engineering write-up of each artefact and the specific configuration that eliminates it.

## Features

- **Four scrolling lines**, each with its own text (up to 95 characters), colour, speed, and direction
- Optional per-line **hold**: the line pauses briefly when the text is centred, then continues
- **Background animations**: sparkles, scanlines, wipe, dots — or none
- **Pictures**: heart, smiley, star, rocket drawn behind the text
- **Brightness control**
- **Web control page** served from the board itself; the display shows its IP address on boot
- Clean rendering: no ghosting, tearing, trails, or colour banding (see [REPORT.md](REPORT.md))

## Hardware

| Item | Notes |
|---|---|
| Pimoroni Interstate 75 W | The RP2350 version (Wi-Fi via CYW43). |
| 2× 128×64 HUB75 panels | 1/32 scan. Chained side by side with the ribbon cable for 256×64. Other sizes work by changing `WIDTH`/`HEIGHT` in `scroller.cpp`. |
| 5 V PSU | Size for the panels, not the board: two 128×64 panels can pull 8 A+ showing bright content. A 5 V / 10 A supply is a safe choice. |

## How it works

Three layers, each doing what it's best at:

1. **PIO + DMA refresh (hardware, continuous).** Pimoroni's `hub75` driver runs the panel refresh entirely in the RP2350's PIO state machines, fed by DMA from an interleaved back buffer. The PIO program blanks the LEDs (OE off) while row addresses change and data latches, which is the single biggest anti-ghosting measure. Colour depth comes from binary-code modulation — each row is re-sent 10 times with power-of-two OE pulse widths — through a monotonic 10-bit gamma table, so ramps stay smooth. This refresh loop never stops and never waits for the application.

2. **Draw loop (software, ~125 fps).** `scroller.cpp` keeps a `PicoGraphics` RGB888 canvas. Every frame it clears the canvas completely, draws the background animation, picture, then the four text lines (sub-pixel positions held as floats), and hands the finished frame to the driver with `hub75.update(&graphics)`. Full clear-and-redraw means no pixel ever survives from a previous frame — no trails.

3. **Web server (background).** A minimal HTTP server on raw lwIP TCP serves the control page and parses form posts. The build links `pico_cyw43_arch_lwip_threadsafe_background`, so all network servicing happens off the main loop — serving the page never stutters the display.

The full artefact-by-artefact analysis (why each timing decision exists and what it prevents) is in **[REPORT.md](REPORT.md)**.

## Building

This project builds inside the [pimoroni-pico](https://github.com/pimoroni/pimoroni-pico) tree, which in turn needs the [pico-sdk](https://github.com/raspberrypi/pico-sdk).

### 1. Toolchain

- **macOS**: `brew install cmake ninja` and the [Arm GNU toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads) (`brew install --cask gcc-arm-embedded`)
- **Debian/Ubuntu/Raspberry Pi OS**: `sudo apt install cmake gcc-arm-none-eabi libnewlib-arm-none-eabi build-essential`

### 2. Sources

```sh
git clone https://github.com/raspberrypi/pico-sdk --recurse-submodules
git clone https://github.com/pimoroni/pimoroni-pico
export PICO_SDK_PATH=$(pwd)/pico-sdk

# Put this project into the examples tree:
git clone https://github.com/tobyroberts925-dot/interstate75-scroller \
    pimoroni-pico/examples/interstate75_scroller
echo 'add_subdirectory(interstate75_scroller)' >> pimoroni-pico/examples/CMakeLists.txt
```

### 3. Wi-Fi credentials

```sh
cd pimoroni-pico/examples/interstate75_scroller
cp wifi_config.h.example wifi_config.h
# edit wifi_config.h with your SSID and password — it is gitignored
```

### 4. Compile

```sh
cd pimoroni-pico
mkdir build && cd build
cmake .. -DPICO_BOARD=pico2_w      # RP2350 with Wi-Fi — matches Interstate 75 W
make interstate75_scroller -j4
```

The output is `build/examples/interstate75_scroller/interstate75_scroller.uf2`.

### 5. Flash

Hold the **BOOTSEL** button on the Interstate 75 W while plugging in USB — it mounts as a drive. Copy the `.uf2` onto it; the board reboots straight into the scroller.

## Using it

On boot the display scrolls its status: connecting, then **`Open http://<ip-address>`** once DHCP completes. Open that address on anything on the same network. The page has:

- a text box, colour picker, speed slider, direction and hold checkboxes for each of the four lines
- animation and picture selectors
- a brightness slider

Changes apply the moment you submit. If Wi-Fi fails, the display says so (check `wifi_config.h`, signal, and that the network is 2.4 GHz — the CYW43 doesn't do 5 GHz). USB serial (115200) carries debug logs.

## Configuration constants

The interesting knobs at the top of `scroller.cpp`:

| Constant | Default | Meaning |
|---|---|---|
| `WIDTH`, `HEIGHT` | 256, 64 | Total display size across the chain |
| `LINE_COUNT` | 4 | Number of text lines (`HEIGHT / LINE_COUNT` px each) |
| `TEXT_SCALE` | 2 | PicoGraphics bitmap font scale |
| `FRAME_DELAY_MS` | 8 | Draw-loop pacing (~125 fps) |
| `MIN_SPEED`–`MAX_SPEED` | 0.1–2.0 | Px per frame, per line |
| `HOLD_MS` | 1500 | Pause duration for lines with hold enabled |

## Files

- `scroller.cpp` — the whole application: display, animations, web server
- `CMakeLists.txt` — build target; links `hub75`, `pico_graphics`, threadsafe-background lwIP
- `lwipopts.h` — minimal lwIP configuration for the HTTP server
- `wifi_config.h.example` — template for your network credentials
- `REPORT.md` — engineering report: how each display artefact is eliminated
