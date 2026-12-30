# Licences

Tvmisu OS is free of charge. The Tvmisu interface belongs to Tvmisu, all rights reserved. The programs below are separate works with
their own licences and stay under them. Tvmisu is not affiliated with any of these projects, nor with Recalbox, Raspberry Pi or the
makers of the consoles. No games and no console system files (BIOS) are included.

## The system

| Part | Licence | Source |
|---|---|---|
| Raspberry Pi OS Lite (Debian), with the Linux kernel, NetworkManager, BlueZ, ALSA, Mesa and others | each package under its own, see `/usr/share/doc` on the card | https://www.raspberrypi.com/software/operating-systems/ |
| mpv, plays the films | GPL 2 or later | https://github.com/mpv-player/mpv |
| Python and Pillow | PSF licence; MIT-CMU | https://www.python.org, https://github.com/python-pillow/Pillow |
| IBM Plex Sans and Mono | SIL Open Font License 1.1 | https://github.com/IBM/plex |

Every package of the system with its exact version is listed in `packages.txt`. The sources of all of them are at
https://snapshot.debian.org and https://archive.raspberrypi.com/debian/pool/main/, those of the kernel at https://github.com/raspberrypi/linux.

## The emulators

Unchanged builds of the libretro project and of Debian. The links lead to exactly the source each was built from.
The full texts of the licences are in the folder `licences`.

| Part | For | Licence | Source of this build |
|---|---|---|---|
| Snes9x 1.63 | Super Nintendo | own licence, non-commercial use only | https://snapshot.debian.org/package/libretro-snes9x/1.63%2Bdfsg-1/ |
| Genesis Plus GX 1.7.4 | Mega Drive | own licence, not to be sold or used commercially | https://snapshot.debian.org/package/genesisplusgx/1.7.4%2Bgit20221128-2/ |
| FinalBurn Neo | Neo Geo | own licence, no profit and no asking for donations; parts under the MAME licence | https://github.com/libretro/FBNeo/tree/a559778bdc4566fe6fa6c27947a320200faf7778 |
| Beetle PSX | PlayStation | GPL 2 | https://github.com/libretro/beetle-psx-libretro/tree/a88f27eef5907e5192ae2e6f8119c389161423a0 |
| SwanStation | PlayStation, single games | GPL 3 | https://github.com/libretro/swanstation/tree/782f09dc8f7299ad6f397f73544c15decf6161e7 |
| Flycast | Dreamcast | GPL 2 | https://github.com/flyinghead/flycast/tree/b515623c6a88a10b76417891119cbe5c02faee23 |
| ARMSX2 | PlayStation 2 | GPL 3 | https://github.com/ARMSX2/ARMSX2/tree/6ce63faf30ccf47a8aeac2cf170bbf0a97e8fd1b |

Should one of these links no longer work, write to hi@lonsimai.com and you will get the source.

## Our own small programs, with source

| Part | Licence |
|---|---|
| `play.c`, runs the emulators | MIT |
| `mode60.c`, `direct.c`, `probe.lua`, work inside mpv | GPL 2 or later |

## Data

Film data and pictures: TMDB. This product uses the TMDB API but is not endorsed or certified by TMDB.
Descriptions of games: Wikipedia, CC BY-SA 4.0. Box pictures and game data: the libretro collections.
