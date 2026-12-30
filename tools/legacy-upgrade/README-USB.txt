LoopPad system upgrade
======================

This upgrades a LoopPad to this release of the LoopPad system: from the
original system, or from an earlier (or later) release of the new one. The
stick works out which by itself, and does nothing on a LoopPad that already
runs this release. Your loops, settings and licence stay exactly where they
are. You need a USB stick and about ten minutes. You do not need a computer
connected to the LoopPad, or a network.

PREPARING THE STICK
-------------------
1. Use a USB stick formatted FAT32 (most sticks are). It must have room for a
   backup of your tracks and settings - 1.5 GB free is always enough.
2. Copy the CONTENTS of this package to the TOP of the stick - not inside a
   folder. When you are done, the stick must show these directly:

       README.txt
       rpi_lp1_9_99.bin
       looppad-upgrade        (a folder)

   Careful: "Extract All" on Windows and double-clicking on a Mac both put
   everything inside a new folder. Open that folder and copy what is in it
   to the stick instead.

UPGRADING
---------
3. Switch the LoopPad on and wait until it is running normally. On the
   original system, first unplug anything else from the USB ports (a
   Launchpad or other controller): it only looks at the first USB device.
4. Plug the stick in. On the original system the LoopPad restarts by itself
   after a few seconds; on the new system the pads simply start to fill up.
   Leave the stick in.
5. Watch the 16 pads:

   four corners blink amber    waiting for the stick - leave it in
   pads fill up in blue        checking (and, from the original system,
                               backing up your tracks)
   pads fill up in AMBER       writing the new system - please do not switch
                               off now (it is safe, but it has to start over)
   all green                   finished - it restarts into the new release
   all red, one pad blinking   see IF SOMETHING GOES WRONG below

6. The LoopPad restarts and comes up as usual, on the new release. Leave it
   switched on for one more minute: it is checking that everything works, and
   only then makes the new release permanent. Then remove the stick. Done.
   Do not leave it in: if you install another release later, a LoopPad that
   finds this stick puts this release back.

If nothing happens at all when you plug the stick in, the files are probably
inside a folder on the stick (see step 2), or the stick is not FAT32, or (on
the original system) another USB device is plugged in (see step 3).

IF SOMETHING GOES WRONG
-----------------------
You never need a computer to get your LoopPad back. Your loops and settings
are never moved, and a backup of your settings and licence is written to the
stick before anything else happens (looppad-backup-*.tgz - keep it), with
your tracks if the stick has room. Saved sessions are not in that backup;
they stay on the LoopPad.

- All pads red, one blinking: the upgrade stopped and undid what it had done.
  Pull the stick out. The LoopPad restarts and works exactly as before.
  Note which pad was blinking (count them like reading a page: pad 1 is the
  first pad of the top row) and send it to your dealer, with the file
  upgrade.log from the stick if there is one.

- The power goes off during the upgrade: switch it back on. The old system
  starts. With the stick still in, the upgrade begins again.

- Corner pads keep blinking amber for minutes: the LoopPad cannot find the
  files on the stick. After three minutes it gives up and goes back to normal
  by itself (pull the stick out if it shows red).

- The new release does not start properly after the green pads: just wait,
  or switch the LoopPad off and on again. It goes back to the system it had
  before by itself. If the stick is still in it then shows red with pad 16
  blinking: pull the stick out, and it works as before. To try once more, plug
  the stick back in.

- You want to go back to the original system later: use the LoopPad rollback
  stick (a separate package, looppad-...-rollback-usb.zip), the same way.
  That works until the LoopPad has been upgraded once more on the new system:
  that upgrade takes the space the original system was kept in. To go back to
  an earlier release of the new system instead, use that release's upgrade
  stick.
