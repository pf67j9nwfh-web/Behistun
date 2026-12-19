Behistun - Snow Leopard from an installation disc
=================================================

Behistun Setup (in Behistun Launcher) does all of this itself: its Snow Leopard step takes the installation
disc (an .iso / .dmg image or the disc), its Snow Leopard Updates step downloads Apple's 10.6.8 updates
or takes copies you have, and the install runs import_from_dvd.sh before install.sh. This folder is the
part of Behistun's Setup files that does it.

  import_from_dvd.sh  --dvd DISC --updates DIR [--work DIR] [--keep] [OUTPUT.tar.gz]
      unpacks the disc's system packages and then the updates (xar, cpio, ditto: nothing is installed),
      and collects the files Behistun needs into OUTPUT (default ~/Desktop/Behistun-SL-export.tar.gz)
      with Snow Leopard's own Python, run by ppcx from the unpacked system - no Command Line Tools and
      no Python of this Mac are needed. About 12 GB of free space in the work folder; 5-40 minutes.
  updates.tsv
      the updates, in the order they are applied: Mac OS X 10.6.8 Update Combo v1.1, the 10.6.8
      Supplemental Update, Security Update 2013-004, Safari 5.1.10, Java for Mac OS X 10.6 (its last
      update) and the Mac App Store update - 22 packages, 1.5 GB, from Apple's servers.

Tested with the retail 10.6.3 DVD (691-6634-A, the one at the Internet Archive) and the 10.6.7 disc of
the 2011 MacBook Pro. An install disc holds other builds of some files than a Snow Leopard Mac updated
through Software Update, so install.sh reports a few thousand "different build" files: that is
expected. The handful of files Behistun patches have patches for the known builds (import/patches/
*.alt1.rpatch, made with tools/mkaltpatch.py); install.sh picks the one that fits.
