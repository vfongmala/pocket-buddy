# pocket-buddy

Custom Arduino firmware built from scratch for the **Seeed Studio reTerminal Sticky** (ESP32-S3R8, 3.97" 800x480 SSD1677 e-paper).

## Goal

Learn embedded firmware by building a minimal base OS and EPUB reader from an empty `main.cpp`, designed around a clean Host API so installable apps can run on top of the base firmware.

See [docs/ROADMAP.md](docs/ROADMAP.md) for the phased feature plan and app architecture.

## Quick start

```bash
# Build
pio run

# Flash (pull microSD first; native USB needs no baud flag)
pio run -t upload

# Serial monitor
pio device monitor
```
