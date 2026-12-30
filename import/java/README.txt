PowerPC Java for Behistun, from Apple's Own Software Update Packages
====================================================================

Snow Leopard has no PowerPC Java. Behistun can run Apple's PowerPC Java 1.3.1, 1.4.2 and 5.0; this
folder makes them from Apple's Software Update Packages, so no PowerPC Mac is needed.

Easiest: Behistun Setup's PowerPC Java step (Behistun Launcher > File > Behistun Setup) downloads
Apple's last Tiger Java updates from Apple's Software Update servers, or takes copies you have, and
installs them:
       Java 1.3.1 and 1.4.2 Release 2          -> Java 1.3.1_16
       Java for Mac OS X 10.4 Release 9        -> Java 1.4.2_21 and 1.5.0_19
This folder holds the tools it uses: fetch_java_update.sh (the download, checked against known
checksums), import_java_from_media.sh (Behistun-Java-PPC.tar.gz from Apple's installers) and
/Library/Behistun/tools/install_java.sh (the install). Then Java programs run with
/Library/Behistun/rjava (rjava -version; rjava -j 1.4 / -j 1.3 for the older versions).

For Behistun Subsystem for 64-bit PowerPC Mac OS X (Leopard), Setup has the same step: Java 5 (1.5.0_30) comes
with Leopard's updates, and 1.3.1 and 1.4.2 are added next to it (tools/install_java.sh --leopard ARCHIVE;
rjava --leopard -j 1.4 -version).

Without Internet access, an install DVD image works as well:
  ./import_java_from_media.sh "Mac OS X Leopard Install DVD.iso"     -> Java 1.4.2_16, 1.5.0_13
Disc images are attached read-only. A Tiger DVD carries Java 1.3.1_15 (stops at start under Behistun;
1.3.1_16 from Release 2 works) and 1.4.2_07, so Leopard's disc is the better one of the two. Discs
and updates can be combined; later sources replace the versions they contain.

Experimental: Java 5 built for Leopard (Java for Mac OS X 10.5 Update 10: 1.5.0_30, downloaded with
"fetch_java_update.sh --update10"; the Leopard DVD's 1.5.0_13) starts and runs small programs, but
crashes under load in its garbage collector under Behistun. 1.5.0_19 from Release 9 does not.

On a PowerPC Mac, export_java_from_tiger.sh (in the Tiger Export Kit) collects the
Java it has instead. Apple's files are never part of Behistun: they come from Apple's servers or
your own discs.
