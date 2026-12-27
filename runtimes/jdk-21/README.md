# The runtime "jdk-21"

Java 21 with its compiler (javac, jar, jshell ...): what makes Java programs. The runtimes `java-*` only
run them (a JRE). Family `jdk`, so programs ask for it with `c_runtime_need("jdk>=17")` (Virtual Bird's
Java plugin, Maven's `mvn`).

1. Download `OpenJDK21U-jdk_x64_linux_hotspot_21.0.13.1_2.tar.gz` (Eclipse Temurin, Linux x64, glibc) from
   https://github.com/adoptium/temurin21-binaries/releases into `extern.nosync/linux-dl/jdk/` and compare
   its SHA-256 with the one Adoptium gives (`shasum -a 256`):
   `bb8a93f9ae6e7a693b2b721e85dbeff26ae1a77447985a8d7afcdd9c7cf6222e`.
2. `python3 tools/prepare_jdk.py` makes `extern.nosync/linux-dl/jdk/colibri`: without jmods, the sources
   and the manual pages; links become copies (FAT has none).
3. `python3 build.py` packs it as `output/Runtimes/JDK-21.COLIBRI` (it needs the runtime "linux").

Not preinstalled (about 200 MB): it is downloaded when a program needs it.
Licence: GPL v2 with the Classpath Exception (`legal/` in the runtime).
