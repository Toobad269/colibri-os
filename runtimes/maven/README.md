# The runtime "maven"

Apache Maven, the build tool for Java projects: `mvn package`, `mvn test` ... in the Terminal and through
Virtual Bird's Maven plugin.

1. Download `apache-maven-3.10.3-bin.tar.gz` and its `.sha512` from https://maven.apache.org/download.cgi
   into `extern.nosync/linux-dl/maven/` and compare (`shasum -a 512`).
2. `python3 tools/prepare_maven.py` makes `extern.nosync/linux-dl/maven/colibri`. Maven's own `bin/mvn` is a
   bash script and Colibri has no bash, so `bin/mvn` is `launcher.c` here (a few KB, against Linux Base's
   glibc): it finds the newest runtime of the family `jdk` (or `JAVA_HOME`) and starts Maven's starter
   (plexus-classworlds) with it, as Maven's script does. `MAVEN_OPTS` is passed on.
3. `python3 build.py` packs it as `output/Runtimes/MAVEN.COLIBRI` (it needs "linux" and a "jdk").

Downloaded artifacts go to `/documents/.m2/repository`, as on Linux.
Licence: Apache 2.0 (`LICENSE`, `NOTICE` and `lib/*.license` in the runtime).
