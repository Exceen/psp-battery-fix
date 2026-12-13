# PSP Battery Fix (BattFix)

A PSP plugin that corrects the battery percentage and the "time remaining"
value, using a [BatterySteve](https://github.com/koutsie/BatterySteve) log of
your battery as reference.

Many aftermarket PSP batteries report a percentage that follows the voltage
instead of the real charge: it drops quickly at first, crawls in the middle,
and the time estimate can be off by a factor of two. BattFix replaces both
values system-wide (XMB, games, homebrew) with ones based on how your battery
really discharged.

Example from the battery this was written for. A full BatterySteve run lasted
3 h 43 min, so that is what 100% really means for it:

| PSP shows without BattFix | BattFix shows instead |
|---|---|
| 100%, 7 h 20 min | 100%, 3 h 43 min |
| 75%, 5 h 19 min | 85%, 3 h 11 min |
| 50%, 3 h 30 min | 65%, 2 h 25 min |
| 20%, 1 h 13 min | 19%, 43 min |

The right column is what was really left at that point of the logged run.

## Requirements

- A PSP with [ARK](https://github.com/PSP-Archive/ARK-4) custom firmware.
  Tested on a PSP-3000 with ARK-4.
- One complete BatterySteve run (100% until the PSP switches off) per battery.

## Install

1. Download `battfix.prx` from the
   [releases](https://github.com/Exceen/psp-battery-fix/releases) and copy it
   to `ms0:/SEPLUGINS/battfix.prx`.
2. Run BatterySteve from a full charge until the PSP turns itself off.
3. Create the folder `ms0:/SEPLUGINS/battfix/` and copy BatterySteve's
   `score.final.txt` into it. The file name is free, it only has to end in
   `.txt`.
4. Add this line to `ms0:/SEPLUGINS/PLUGINS.TXT` and restart the PSP:

       always, ms0:/SEPLUGINS/battfix.prx, on

To check that it runs: after about five minutes a file `sessions_<mAh>.csv`
appears in `ms0:/SEPLUGINS/battfix/`.

## How it works

- **Reference curve:** the log gives, for every shown percent, the moment it
  first appeared. Corrected percent = share of the logged runtime still left.
- **Several batteries:** the full capacity a battery reports is compared with
  the capacity written in each log. The closest log within 30 mAh is used, so
  you can put one log per battery into the folder and swap freely. If no log
  matches, the values are left untouched. Two batteries that report the same
  capacity cannot be told apart.
- **Learning:** one number is learned per battery, a speed factor stored in
  `learn_<mAh>.dat` (1000 = drains like the logged run). It is measured from
  how long the shown percent takes to drop compared with the log, needs about
  10 minutes of the reference curve, and moves the stored value slowly. It
  scales the time remaining to your real usage. The shape of the curve always
  comes from the full BatterySteve run. Learning happens only in games and
  homebrew, not in the XMB.
- **Own log:** every percent change is appended to `sessions_<mAh>.csv`
  (`seconds,shown,corrected,minutes_left,millivolt,on_ac,factor`).
  At 512 KB the oldest half is dropped.
- **BatterySteve:** while BatterySteve is running (the app's path contains
  "batterysteve") the plugin does nothing, so new logs contain the real
  values.

Untouched on purpose: the low-battery warning and shutdown, and the capacity
and voltage values.

## Limitations

- The correction is only as good as the log. A log made at a very different
  load, or with a battery that has aged since, will be less accurate.
- Other kernel plugins that read the battery level directly instead of through
  the normal system call may still see the original values.
- The memory stick path is fixed to `ms0:` (no PSP Go internal storage).

## Build

With Docker:

    docker run --rm --platform linux/amd64 -v "$PWD":/build -w /build pspdev/pspdev:latest make

Or run `make` with a local [pspdev](https://github.com/pspdev/pspdev)
toolchain.

PC test of the calculation part:

    cc -O2 -Wall -o host_test test/host_test.c core.c && ./host_test score.final.txt

## License

[MIT](LICENSE)
