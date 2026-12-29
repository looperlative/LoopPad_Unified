LoopPad: going back to the previous system
==========================================

This takes a LoopPad that was upgraded to the new LoopPad system back to the
system it had before (LoopPad_OS). Your loops, settings and licence stay where
they are. You do not need a computer connected to the LoopPad, or a network.

1. Use a USB stick formatted FAT32. Copy the CONTENTS of this package to the
   TOP of the stick, not inside a folder. The stick must show directly:

       README.txt
       looppad-rollback       (a folder)

   Do not put the upgrade files (rpi_lp1_9_99.bin, looppad-upgrade) on the
   same stick.

2. With the LoopPad switched on and running, plug the stick in.

3. Watch the 16 pads:

   pads fill up in blue        checking
   pads fill up in AMBER       switching back - please do not switch off now
   all green                   finished - it restarts into the previous system
   all red, one pad blinking   it could not go back; NOTHING was changed.
                               Pull the stick out and the LoopPad carries on
                               as it was. Tell your dealer which pad blinked
                               and send them /data/log/rollback.log if you
                               can.

4. When it is running again, remove the stick. Done.

To upgrade again later, use the upgrade stick as before.

Going back is possible as long as the previous system is still on the card,
which it is after an upgrade from a stick. It is not possible on a LoopPad
that came with the new system, or after a technician has reused that space.
