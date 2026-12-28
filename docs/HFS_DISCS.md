# Old "Mac OS Standard" (HFS) discs

macOS 10.15 and later cannot read HFS ("Mac OS Standard"), the file system of most Mac CDs and floppies from
before about 2000, and of the Mac side of many hybrid Mac/PC CDs. Such a disc image mounts empty, shows only its
PC (ISO 9660) side, or does not mount at all - AppleWorks 6's installer CD, Bejeweled 2's hybrid CD.

Behistun converts them: **File › Mount Disc Image…** in Behistun Launcher (or dropping the image on the
Launcher's Dock icon) notices an HFS volume in the image, copies its files into a new HFS+ image with the same
volume name, and mounts that (read-only). The copy is made once and kept in
`~/Library/Application Support/Behistun/HFS+ Images/`; the original image is not changed. Programs that look for
their disc by name find it.

The converter is `hfs2hfsplus` (`/Library/Behistun/hfs2hfsplus`, source `src/hfs2hfsplus`, Behistun's own code:
it reads the HFS catalog and extents B-trees itself, no FUSE and no third-party code). It keeps the files' resource
forks, type and creator codes, Finder flags and dates:

```
/Library/Behistun/hfs2hfsplus "AppleWorks 6.iso"                 # -> "AppleWorks 6 (HFS+).dmg" beside it
/Library/Behistun/hfs2hfsplus "Bejeweled 2.toast" ~/Desktop/B2.dmg
/Library/Behistun/hfs2hfsplus disk.img --list                    # what is on the volume
/Library/Behistun/hfs2hfsplus disk.img --folder ~/Desktop/Disk    # the files into a folder, no image
```

Images it reads: raw images (.iso .toast .cdr .img .dsk ...), bare or with an Apple partition map (its HFS
partition: a hybrid CD's Mac side), Disk Copy 4.2 floppy images, and UDIF / Disk Copy 6 images (made raw with
`hdiutil convert` first). An HFS+ volume, or HFS+ inside an HFS wrapper, needs no conversion: macOS mounts those.
Japanese file names are recognized and kept. The setup of Behistun Subsystem for Classic uses the converter as well, for Mac OS 9 discs.
Checked: the AppleWorks 6.2.9 CD (146 files, identical data, resource forks and Finder info to a copy made on an
older macOS) and Bejeweled 2's hybrid CD (795 files).
