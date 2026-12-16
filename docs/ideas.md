# Ferrite Touch: ideas

Not planned or promised. A place to keep ideas until one is picked up.

## Big band scanner with waterfall

The 1024×600 screen can show far more than the radio's own display.
A full-width band view: frequency axis across the top, live signal bars,
and a scrolling waterfall underneath, so activity over time stands out.
Tap a signal to tune to it, and long-press to save it to a slot or channel.

Where the data could come from:
- **The radio stepping and reporting signal strength.** No extra hardware.
  Slow (one frequency at a time), so it's a sweep waterfall, not real time.
  First check what the state record gives us for RSSI and how fast we can step.
- **An RTL-SDR on the panel's USB.** True wideband real-time waterfall.
  Needs the second USB port (waiting on the IO26/IO27 header check) and a
  clean-room RTL2832U/R820T driver, because librtlsdr is GPL.

Either way: band presets, step size, squelch line on the bars, pause,
and a "busy list" of frequencies that keep lighting up.

## Cross-band repeater screen

A dedicated screen for when the radio is running as a cross-band repeater,
with status you can read from across the room:
- Both sides (A and B) as big cards: frequency, tone, power, and which way
  it's passing right now (RX on A → TX on B, or the reverse).
- Live activity: who's talking, signal strength, how long the current
  transmission has run, and the time-out timer counting down.
- Totals since start: number of transmissions, total TX time, last heard.
- Supply voltage and temperature, prominently, since repeating is hard on both.
- A short activity log (time, direction, duration).

First check what the RM-08 exposes for cross-band mode in the state record
and Live View, and what Ferrite would need to add.

## Other hardware

- **Other 7" panels.** The board layer is in (`main/board.h`, README "Boards"),
  with the Waveshare ESP32-P4-WIFI6-Touch-LCD-7B as the second board (built,
  not yet run on one). Still to do: drawing for other sizes (some 7" panels
  are 800×480) and unrotated panels.
- **Screenless option.** Built (`./head build headless`), not yet run on hardware.
  Setup still needs the USB cable once, for Wi-Fi and the access code.

## Panel updates from Ferrite Console

After the first install from the web page, Ferrite Console finds the panel on the
network and updates it next to the radio, so the two stay in step. The panel
already takes an update image over HTTP (`/ota`, with the access code) and rolls
back if the new one can't reach the network; Console needs to find the panel
(mDNS `_http._tcp`), know the latest release, and send it with the code.
The web page already says this is coming.

## Smaller ones already mentioned

- Panel clock from network time (the radio's state record has no clock).
- Channel browser.
- Native settings menu (after #542).
