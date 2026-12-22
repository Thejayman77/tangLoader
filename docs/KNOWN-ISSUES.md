# Known issues in V2

## Galaga sometimes stays on the startup test screen

Open the in-game menu and choose Reset. This restarts the game.

## DOSPGA may miss a keyboard after a USB swap

When a directly connected USB device has no supported input interface,
DOSPGA may miss its removal and fail to detect the next device. This
happened in simulation. Connect the keyboard before launching DOS.
If a working gamepad is available, save your work, use Start + Select
to exit to the loader and start DOS again with the keyboard connected.

## A controller stops responding during play

We saw this once with a wireless NES receiver connected through a USB
adapter. The loader still detected the adapter. Reconnecting the receiver
alone did not restore input. The cause is still open.

If another input device works, save and exit the game first. Wait for any
card operation to finish before restarting the unit. Unsaved progress can
be lost.

If only the confirm button stopped working after remapping, use Settings >
Controllers on the loader. Highlight Reset P1 (or your player) and hold
Right for three seconds. You can also close the controller settings on the
TV and use Board > Controllers > Reset to basics on the web. This restores
directions, A and B for that pad model. Reassign Start and Select for the
in-game menu. Alternate layouts are preserved.
