# Interstate 75 W Scroller — Clean-Display Report

**Target:** Interstate 75 W (RP2350) driving a 256×64 area (two chained 128×64 HUB75 panels), 24-bit RGB.
**Goal:** Smooth scrolling text and pictures with **no ghosting, smearing, tearing or trailing artifacts**.
**Firmware:** `interstate75_scroller.uf2`, built from `scroller.cpp` + `CMakeLists.txt`.

---

## What "clean" required

A HUB75 matrix has no per-pixel memory. Every row is re-lit hundreds of times a second by shifting pixel data into shift registers, latching it, selecting a row address, and pulsing Output-Enable (OE) for a timed window. Ghosting and artifacts come from getting the *timing* of those steps wrong, or from stale software state. Both were addressed.

## 1. Correct panel configuration (root cause of most ghosting)

```cpp
Hub75 hub75(WIDTH, HEIGHT, nullptr, PANEL_GENERIC, false);   // 256 x 64
```

`PANEL_GENERIC` with **non-inverted strobe** matches the panels shipped for the Interstate 75 W (confirmed against the board's reference config). The wrong panel type or strobe polarity latches data on the wrong clock edge, producing shifted/duplicated columns and the classic "faint copy of the previous row" ghost. Colour order is left at the default `RGB`, which matches the panels — a mismatch would tint or bleed channels.

## 2. Blank-during-latch in the PIO (`hub75.pio`)

The row state machine **de-asserts OE (blanks the LEDs) before it changes the row-select address and while it latches**, and only asserts OE — for a precisely counted pulse — *after* the new row is safely latched. Because the panel is dark whenever the address lines move, the previous row's image is never briefly shown on the next row's address. This hardware-timed blanking is the single biggest anti-ghosting measure.

## 3. Strict shift → stall → latch handshake (`Hub75::dma_complete`)

Per row the driver:
1. Pushes **two dummy pixels** so the *last* real pixel is actually clocked out (the clock edge for pixel *n* lands in the middle of pixel *n+1*).
2. Calls `hub75_wait_tx_stall()` on the **data** SM — guaranteeing every pixel has finished shifting before anything latches.
3. Calls `hub75_wait_tx_stall()` on the **row** SM — guaranteeing the *previous* OE pulse has fully completed before the next latch.

Latching mid-shift, or before the prior OE pulse ends, is what produces torn or smeared rows. These two stall checks make that impossible, keeping every row crisp.

## 4. Bit-planed PWM + 10-bit gamma (smooth, band-free colour)

Colour depth is built by re-sending each pixel `BIT_DEPTH = 10` times and varying the OE pulse width in ascending powers of two (binary-code modulation). 8-bit input is expanded through a **10-bit gamma table** that is forced monotonic (min +1 between entries, no leading zeros), so dark tones and colour ramps stay smooth with no banding or dead codes. `brightness` is left at the RP2350-tuned default of **6**, which keeps the OE window short enough to avoid over-drive smear on the wide panel.

## 5. Refresh decoupled from the draw loop

The DMA + PIO refresh runs continuously in the background off the `DMA_IRQ_0` handler, independent of the ~125 fps redraw (`FRAME_DELAY_MS = 8`). The panel is therefore refreshed far faster than the animation updates, so scrolling never introduces flicker or tearing tied to frame cadence. The top and bottom halves are **interleaved in the back buffer** (row *N* adjacent to row *N + height/2*) so both shift-register chains fill cleanly in one DMA pass.

## 6. Full clear-and-redraw every frame (no software trails)

```cpp
graphics.set_pen(black); graphics.clear();   // wipe first
draw_background(); draw_picture(); /* then text */
```

Each frame starts from a fully cleared buffer, so no pixels survive from the previous frame — eliminating trails behind moving text and pictures. Text uses a floating-point `x` position (cast to int only at draw time) for smooth sub-pixel scrolling, and `measure_text()` resets each line cleanly once fully off-screen, avoiding wrap-around glitches.

## 7. Non-blocking networking (no display hitches)

`CMakeLists.txt` links `pico_cyw43_arch_lwip_threadsafe_background`. Wi-Fi/lwIP servicing for the HTTP control page happens in the background rather than blocking the main loop, so serving the web UI never stalls the tight display timing or causes visible stutter.

---

## Summary

| Artifact | Cause avoided by |
|---|---|
| Row-to-row ghosting | PANEL_GENERIC/non-inverted config (§1) + blank-during-latch (§2) |
| Torn / smeared rows | dummy-pixel + dual TX-stall handshake (§3) |
| Colour banding | 10-bit monotonic gamma + tuned brightness (§4) |
| Flicker / tearing | background DMA refresh decoupled from draw loop (§5) |
| Trails behind motion | full clear-and-redraw each frame (§6) |
| Stutter while serving UI | threadsafe-background lwIP (§7) |

The clean result is a combination of **correct panel/timing configuration in the HUB75 driver** (which does the anti-ghosting work in hardware/PIO) and **disciplined per-frame software** (clear, redraw, non-blocking network) in `scroller.cpp`.
