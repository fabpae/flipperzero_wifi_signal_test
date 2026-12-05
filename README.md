# flipperzero_wifi_signal_test
# Wifi_signal_test  A compact Flipper Zero External Application (`.fap`) for monitoring Wi-Fi signal strength (RSSI) over UART (`115200` baud) paired with an external ESP32 / WiFi Marauder board. The UI follows a clean, Flipper-style menu and list layout with inverted selection bars, a scrollbar, and straightforward navigation.

# Wifi_signal_test

A compact Flipper Zero External Application (`.fap`) for monitoring Wi-Fi signal strength (RSSI) over UART (`115200` baud) paired with an external ESP32 / WiFi Marauder board. The UI follows a clean, Flipper-style menu and list layout with inverted selection bars, a scrollbar, and straightforward navigation.

## Features

* **Marauder-Inspired Menu & Lists:** Clean navigation with inverted selection highlights, a right-edge scrollbar, and inline option switching (`< ap >` / `< stop >`) on the `Scan` entry.
* **AP Scan & Reset:** Starts and stops access point scans (`scanap` / `stopscan`) over UART and includes `Reset` options to clear discovered APs and selections before starting fresh measurements.
* **Sorted AP List & Target Selection (`Select ap`):** Displays detected access points sorted by strongest RSSI and lets you select up to **2 target APs** (`[1]` / `[2]`), with horizontal scrolling for long SSID names.
* **Live RSSI Monitor:** Shows signal strength in `dBm` with a visual bar, focus switching (`^` / `v`) when two APs are selected, and zoom mode (`OK`) on the focused AP.
* **AP Details View (`Info`):** Displays parsed details for selected (or current) access points, including SSID, BSSID/MAC, channel (`Ch`), RSSI (`dBm`), and signal quality.
* **Signal Quality Classification:** Categorizes RSSI readings into `Excellent`, `Very Good`, `Good`, `Fair`, and `Weak`.

## Signal Quality Classification

| Quality Label | RSSI Range (`dBm`) | Practical Signal Meaning |
| :--- | :--- | :--- |
| **Excellent** | `>= -50 dBm` | Very strong signal, maximum throughput, close to transmitter |
| **Very Good** | `-51` to `-60 dBm` | Reliable high-speed connection |
| **Good** | `-61` to `-70 dBm` | Solid everyday reception for browsing and streaming |
| **Fair** | `-71` to `-80 dBm` | Weaker signal; speeds may drop under interference |
| **Weak** | `<= -81 dBm` | Poor reception near coverage edge; dropouts possible |

## Controls

* **Main Menu:**
  * `Up` / `Down`: Navigate menu items (`Scan`, `List`, `Select`, `Info`, `Live`, `Reset`)
  * `Left` / `Right`: Toggle between `ap` and `stop` on `Scan`
  * `OK`: Trigger the selected action or open the view
  * `Back`: Exit the app
* **Lists & Target Selection (`List ap` / `Select ap`):**
  * `Up` / `Down`: Move selection cursor (`[ Reset List & Scan ]` is placed at the top of `List ap`)
  * `Left` / `Right`: Start or pause scanning (`scanap` / `stopscan`)
  * `OK`: Toggle target selection (`[1]` / `[2]`) in `Select ap`, or open the live monitor for the chosen AP in `List ap`
  * `Back`: Return to the main menu
* **Info & Live RSSI:**
  * `Up` / `Down`: Switch between selected APs (`[1]` / `[2]`)
  * `OK`: Toggle zoom on the focused AP in the live monitor (when 2 APs are selected)
  * `Left` / `Right`: Start or pause scanning in the live monitor
  * `Back`: Exit zoom or return to the main menu

## Project Structure

* `wifi_signal_test.c`: Main application logic, UART RX handling and parsing, state management, and `Canvas` rendering
* `application.fam`: App metadata, dependencies, and stack configuration for `ufbt`

## Build & Installation

1. Build the `.fap` with `ufbt`:
   ```bash
   ufbt
