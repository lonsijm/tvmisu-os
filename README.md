# Tvmisu OS

Your films, series and games from your own drives, on your television. A memory card, a Raspberry Pi 5 and a drive, that is the whole system. No server, no account, no adverts, free of charge.

**[Download](https://github.com/lonsijm/tvmisu-os/releases/latest)** · **[Pictures and instructions](https://tvmisu.com/os/)**

- Films and series with covers, cast and trailers, picked up where you stopped
- 4K and HDR over HDMI, surround sound if your television or receiver takes it
- An interface of its own for tube televisions: 15 kHz RGB over SCART, 240p, 288p, 480i and 576i, with the Recalbox RGB Dual 2 board
- Super Nintendo, Mega Drive, Neo Geo, PlayStation, Dreamcast and PlayStation 2. No games and no BIOS files are included

## Install

You need a Raspberry Pi 5 with 4 GB of memory or more, a microSD card, an HDMI cable, a controller or keyboard, and a drive with your films.

1. Download `tvmisu-os-1.0.img.xz` from the [latest release](https://github.com/lonsijm/tvmisu-os/releases/latest). There is no need to unpack it.
2. Open [Raspberry Pi Imager](https://www.raspberrypi.com/software/), choose Raspberry Pi 5, then *Use custom* and the file, then your card. If it offers to customise the settings, leave that out. **Everything on the card is erased.**
3. Put the card into the Pi, connect the television, switch on. The first start takes a minute or two.
4. Choose your Wi-Fi, plug in your drive, add a folder.

New versions are offered on the television itself, under Settings, Update.

## On a tube

Tvmisu OS drives the Recalbox RGB Dual 2 board with Linux's own display driver and with timings we worked out and measured ourselves. There is no Recalbox software inside. The SCART output is only switched on once the signal has been checked.

## If there is no picture

Take the television off the mains for a minute, then switch on the television first and the Pi after it. Use the HDMI socket next to the power socket. The television has to show Full HD (1080p).

## Tested so far

One Raspberry Pi 5 with a 4K HDR television over HDMI, and with a tube television over SCART. Other televisions and boards should work, but nobody has tried them yet. Please say what works and what does not under [Issues](https://github.com/lonsijm/tvmisu-os/issues).

## What is in this repository

| Folder | What it is | Licence |
|---|---|---|
| `play` | runs one libretro core with one game, on a 15 kHz SCART television or over HDMI | MIT |
| `mpv` | three small helpers loaded into mpv: 60 pictures a second on a tube, HDR on a flat television, reading what is in a file | GPL 2 or later |

The Tvmisu interface itself, its design and the logo are not open source. All rights reserved.
The other programs on the card and their licences are listed in [LICENCES.md](LICENCES.md).

Tvmisu is an independent project, not connected with Raspberry Pi, Recalbox or the makers of the consoles. Film data and pictures come from TMDB. This product uses the TMDB API but is not endorsed or certified by TMDB.
