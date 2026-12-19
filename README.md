# X11 24.1.6-1

For programs that only speak X11 (older games, Java Swing, many tools): Xwayland, the real X server of the X.Org project, runs on Colibri's Wayland and starts by itself when an X11 program opens a window. Its windows are Colibri windows. 2D only for now (no 3D drivers yet).

- **Group:** Runtimes
- **Kind:** runtime (for other programs)
- **Size:** 24.8 MB
- **SHA-256:** `13d00e39e02a6169f03c7ae62b73f29c3787e9891a2663bfd265349b45357dcc`
- **Signed** with Colibri's key: Colibri's installer checks it ("Checked by Colibri") and refuses it when
  anything in it was changed.
- **Needs first:** linux

## Install it

The file is here: [X11.COLIBRI](X11.COLIBRI).

Put the file into `COLIBRI/DESKTOP` on the stick, or download it in Colibri, and double-click it.
The installer asks for your password. From Colibri 0.8.0.0; back to the [main page](https://github.com/Toobad269/colibri-os).
