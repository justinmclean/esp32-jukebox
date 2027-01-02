# Jukebox

A simple app launcher for the M5Stack CoreS3 and CoreS3 SE. Put app `.bin` files on the SD card, tap one to install it into one of eight slots, and tap an installed app to run it. Press reset to get back.

![The app list](docs/screen.png)

## Using it

Installed apps are at the top of the list in slot order, each with its slot number. Below them are the SD card's folders, each with how many apps it holds, then any app files in the card's top folder.

- **Tap an installed app** to run it.
- **Long-press an installed app** to remove it and free its slot.
- **Tap a folder** to list the apps in it. Tap **Back** at the top to return.
- **Tap a file on the SD card** to install it and run it. It goes into an empty slot. If there are none, it replaces the app used longest ago, and the confirm screen says which.

The lights in the top right show which of the eight slots hold an app. A file whose app is already installed isn't listed again, unless it's a different build: then it's marked "update", and so is its folder.

## Starting up

![The start-up screen](docs/startup.png)

On power-on or after the reset button, Jukebox shows the last app you ran and starts it after two seconds. Tap the screen to stay in Jukebox instead.

After a reset over USB, from a flasher or the serial monitor, Jukebox stays put and starts nothing, so you can flash the board without racing the countdown.

## The SD card

Jukebox looks for apps in the card's top folder and in folders up to two levels down. It only lists files that are real app images, so data files sitting next to them are left out. It skips hidden files and folders, and folders named `models`.

An app file can be either:

- a plain app image, as `pio run` builds it (`.pio/build/<env>/firmware.bin`), or
- a merged image that also holds the bootloader and partition table, as `esptool merge-bin` makes. Jukebox finds the app inside it, at 0x10000.

Each slot holds up to 1.5 MB (1,572,864 bytes).

## How it works

Jukebox lives in the factory partition, and apps go in eight OTA partitions, `slot1` to `slot8` (see `firmware/partitions.csv`). Running an app sets it as the boot partition and restarts.

Getting back to Jukebox needs a custom bootloader. Arduino apps mark themselves as good on every boot, so ESP-IDF's app rollback can't be used to return to Jukebox. Instead, a bootloader hook (`bootloader/bootloader_components/poweron_launcher/hook.c`) erases the OTA data on a power-on reset, which sends the board to the factory partition. Software resets and deep-sleep wakes leave it alone, so an app that restarts itself or sleeps keeps running.

Slot names and the order they were last used are kept in NVS, under the `launcher` namespace. While an install is writing a slot, Jukebox marks it there. If the install is cut short, by a reset or losing power, the slot is wiped at the next start so a half-written app never runs.

## Things to know

- **Flashing Jukebox replaces the board's partition table**, so anything already on it, including another launcher and its apps, is gone. Back up the flash first if you want it: `esptool read-flash 0 0x1000000 backup.bin`.
- **Apps share NVS and the SPIFFS partition** with Jukebox and with each other. An app that clears NVS, for example to reset its settings, also clears Jukebox's slot names. The apps stay installed and show as "slot 1", "slot 2" and so on.
- **An app that updates itself over the air** writes to the next OTA partition, which is another app's slot here. Install updates through Jukebox instead.

## Build and flash

Needs [PlatformIO](https://platformio.org). Build Jukebox, then flash it with the bootloader and partition table:

```bash
cd firmware
pio run
cd ..
./flash.sh
```

`flash.sh` uses PlatformIO's esptool and the first `/dev/cu.usbmodem*` port, or the port you give it. It writes the prebuilt `bootloader/bootloader.bin`, the partition table and Jukebox. It doesn't touch the app slots, so reflashing Jukebox keeps your installed apps.

To rebuild the bootloader, which needs ESP-IDF through PlatformIO:

```bash
bootloader/build.sh
```

ESP-IDF won't build in a path with spaces, so the script builds in a temporary copy and brings `bootloader.bin` back.

## Serial

Jukebox listens on USB serial at 115200:

- any line not listed here prints the slots and the list;
- `install <slot> </path/app.bin>` installs a file from the SD card into slot 1 to 8 without asking, and stays in Jukebox;
- `forget <slot>` drops a slot's saved name, as an app clearing NVS would;
- `name <slot> <name>` sets a slot's name, for an app written into its slot without Jukebox;
- `splash` shows the start-up screen without starting anything, and `list` goes back to the list;
- `shot` sends the screen as RGB565 rows, for a screenshot script.

It also logs each tap, install and app start.

## Credits

Built with [M5Unified](https://github.com/m5stack/M5Unified), which brings in [M5GFX](https://github.com/m5stack/M5GFX), on the [Arduino core for ESP32](https://github.com/espressif/arduino-esp32). The bootloader is built with [ESP-IDF](https://github.com/espressif/esp-idf).

## Licence

MIT. See [LICENSE](LICENSE).
