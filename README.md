# Colibri OS 0.9.10.1: the stick

1. Download this page as a ZIP: the green button **Code**, then **Download ZIP**.
2. Take an empty USB stick, formatted as **FAT32**.
3. Copy the two folders **EFI** and **COLIBRI** from the ZIP onto it, at the top, not into another folder.
4. Switch off "Secure Boot" in the PC's firmware settings and pick the stick in its boot menu.

You need a PC with UEFI and an Intel or AMD 64-bit processor. Colibri runs from the stick; it changes
the drives of the PC only if you install it there.

**Use an empty stick, not one Colibri already ran from:** your files lie in the folder COLIBRI, and copying
over it can delete them (on a Mac, "Replace" does). A Colibri that is installed in a PC is updated like this:
start it, plug in the new stick, Settings > General.

The runtimes every Colibri has (Firefox, Python, Java ...) are not on this branch (too big for it): Colibri
fetches each one when a program first needs it. The ZIP of the release has them all ready.

This is a hobby project: do not trust it with files you have no copy of. The source code and more help:
[main page](https://github.com/Toobad269/colibri-os). The licences are in `COLIBRI/SYSTEM/licenses.txt`.
