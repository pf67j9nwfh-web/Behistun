/* Error logging for the host File Manager calls vref_fix.h doesn't wrap ("!fslog N" budget; -35 always, first 40). */
#define fe_log fs_trace

static OSErr fe_PBOpenForkSync(void *pb) {
    OSErr e = PBOpenForkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBOpenForkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBOpenForkSync, PBOpenForkSync)

static OSErr fe_PBReadForkSync(void *pb) {
    OSErr e = PBReadForkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBReadForkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBReadForkSync, PBReadForkSync)

static OSErr fe_PBGetForkSizeSync(void *pb) {
    OSErr e = PBGetForkSizeSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBGetForkSizeSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBGetForkSizeSync, PBGetForkSizeSync)

static OSErr fe_PBOpenIteratorSync(void *pb) {
    OSErr e = PBOpenIteratorSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBOpenIteratorSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBOpenIteratorSync, PBOpenIteratorSync)

static OSErr fe_PBGetCatalogInfoBulkSync(void *pb) {
    OSErr e = PBGetCatalogInfoBulkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBGetCatalogInfoBulkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBGetCatalogInfoBulkSync, PBGetCatalogInfoBulkSync)

static OSErr fe_PBIterateForksSync(void *pb) {
    OSErr e = PBIterateForksSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBIterateForksSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBIterateForksSync, PBIterateForksSync)

static OSErr fe_PBCatalogSearchSync(void *pb) {
    OSErr e = PBCatalogSearchSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBCatalogSearchSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBCatalogSearchSync, PBCatalogSearchSync)

static OSErr fe_PBReadSync(void *pb) {
    OSErr e = PBReadSync(pb);
    cl_allow_finder(*(void **)((char *)pb + 32), *(long *)((char *)pb + 40));
    if (!e)
        cl_no_desktop_printers(*(short *)((char *)pb + 24), *(void **)((char *)pb + 32), *(long *)((char *)pb + 40));
    if (!e) cl_more_for_finder(*(short *)((char *)pb + 24), *(void **)((char *)pb + 32), *(long *)((char *)pb + 40));
    if (fe_log(e)) {
        char *b = (char *)pb;
        HFSUniStr255 nm;
        FSRef r;
        char path[300] = "?";
        nm.length = 0;
        if (!FSGetForkCBInfo(*(short *)(b + 24), 0, NULL, NULL, NULL, &r, &nm))
            FSRefMakePath(&r, (UInt8 *)path, sizeof path);
        fprintf(stderr, "[host] PBReadSync(<%s> ref %d%s '%s', req %ld act %ld pos %x:%ld) = %d\n", cl_curapp(),
            *(short *)(b + 24), nm.length ? " rsrc" : "", path, *(long *)(b + 36), *(long *)(b + 40),
            *(unsigned short *)(b + 44), *(long *)(b + 46), e);
    }
    return e;
}
DYLD_INTERPOSE(fe_PBReadSync, PBReadSync)

static OSErr fe_PBWriteSync(void *pb) {
    OSErr e = PBWriteSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBWriteSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBWriteSync, PBWriteSync)

static OSErr fe_PBSetEOFSync(void *pb) {
    OSErr e = PBSetEOFSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBSetEOFSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBSetEOFSync, PBSetEOFSync)

static OSErr fe_PBLockRangeSync(void *pb) {
    OSErr e = PBLockRangeSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBLockRangeSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBLockRangeSync, PBLockRangeSync)

static OSErr fe_PBUnlockRangeSync(void *pb) {
    OSErr e = PBUnlockRangeSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBUnlockRangeSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBUnlockRangeSync, PBUnlockRangeSync)

static OSErr fe_PBSetForkPositionSync(void *pb) {
    OSErr e = PBSetForkPositionSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBSetForkPositionSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBSetForkPositionSync, PBSetForkPositionSync)

static OSErr fe_PBCloseForkSync(void *pb) {
    OSErr e = PBCloseForkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBCloseForkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBCloseForkSync, PBCloseForkSync)

static OSErr fe_PBFlushForkSync(void *pb) {
    OSErr e = PBFlushForkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBFlushForkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBFlushForkSync, PBFlushForkSync)

static OSErr fe_PBCreateForkSync(void *pb) {
    OSErr e = PBCreateForkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBCreateForkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBCreateForkSync, PBCreateForkSync)

static OSErr fe_PBDeleteForkSync(void *pb) {
    OSErr e = PBDeleteForkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBDeleteForkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBDeleteForkSync, PBDeleteForkSync)

static OSErr fe_PBAllocateForkSync(void *pb) {
    OSErr e = PBAllocateForkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBAllocateForkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBAllocateForkSync, PBAllocateForkSync)

static OSErr fe_PBSetForkSizeSync(void *pb) {
    OSErr e = PBSetForkSizeSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBSetForkSizeSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBSetForkSizeSync, PBSetForkSizeSync)

static OSErr fe_PBWriteForkSync(void *pb) {
    OSErr e = PBWriteForkSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBWriteForkSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBWriteForkSync, PBWriteForkSync)

static OSErr fe_PBCloseIteratorSync(void *pb) {
    OSErr e = PBCloseIteratorSync(pb);
    if (fe_log(e)) fprintf(stderr, "[host] PBCloseIteratorSync(vref %d) = %d\n", *(short *)((char *)pb + 22), e);
    return e;
}
DYLD_INTERPOSE(fe_PBCloseIteratorSync, PBCloseIteratorSync)

static OSErr fe_FSOpenFork(const FSRef *r, UniCharCount n, const UniChar *nm, SInt8 perm, SInt16 *ref) {
    OSErr e = FSOpenFork(r, n, nm, perm, ref);
    if (fe_log(e)) fprintf(stderr, "[host] FSOpenFork(perm %d) = %d\n", perm, e);
    return e;
}
DYLD_INTERPOSE(fe_FSOpenFork, FSOpenFork)

static OSErr fe_FSReadFork(SInt16 ref, UInt16 pm, SInt64 off, ByteCount c, void *b, ByteCount *a) {
    OSErr e = FSReadFork(ref, pm, off, c, b, a);
    if (fe_log(e) && e != eofErr) fprintf(stderr, "[host] FSReadFork(%d) = %d\n", ref, e);
    return e;
}
DYLD_INTERPOSE(fe_FSReadFork, FSReadFork)

static OSErr fe_FSGetForkCBInfo(
    SInt16 d, FSVolumeRefNum v, short *it, SInt16 *ar, FSForkInfo *fi, FSRef *r, HFSUniStr255 *n) {
    OSErr e = FSGetForkCBInfo(d, v, it, ar, fi, r, n);
    if (fe_log(e) && e != fnfErr) fprintf(stderr, "[host] FSGetForkCBInfo(ref %d vol %d) = %d\n", d, v, e);
    return e;
}
DYLD_INTERPOSE(fe_FSGetForkCBInfo, FSGetForkCBInfo)

static OSErr fe_FSOpenIterator(const FSRef *r, FSIteratorFlags fl, FSIterator *it) {
    OSErr e = FSOpenIterator(r, fl, it);
    if (fe_log(e)) fprintf(stderr, "[host] FSOpenIterator = %d\n", e);
    return e;
}
DYLD_INTERPOSE(fe_FSOpenIterator, FSOpenIterator)

static OSErr fe_FSCompareFSRefs(const FSRef *a, const FSRef *b) {
    OSErr e = FSCompareFSRefs(a, b);
    if (fe_log(e) && e != diffVolErr) fprintf(stderr, "[host] FSCompareFSRefs = %d\n", e);
    return e;
}
DYLD_INTERPOSE(fe_FSCompareFSRefs, FSCompareFSRefs)

static OSErr fe_FSResolveAliasFile(FSRef *r, Boolean rs, Boolean *f, Boolean *a) {
    OSErr e = FSResolveAliasFile(r, rs, f, a);
    if (fe_log(e)) fprintf(stderr, "[host] FSResolveAliasFile = %d\n", e);
    return e;
}
DYLD_INTERPOSE(fe_FSResolveAliasFile, FSResolveAliasFile)

static OSErr fe_FSGetCatalogInfoBulk(FSIterator it, ItemCount m, ItemCount *ac, Boolean *ch, FSCatalogInfoBitmap w,
    FSCatalogInfo *ci, FSRef *r, FSSpec *sp, HFSUniStr255 *n) {
    OSErr e = FSGetCatalogInfoBulk(it, m, ac, ch, w, ci, r, sp, n);
    if (fe_log(e) && e != errFSNoMoreItems) fprintf(stderr, "[host] FSGetCatalogInfoBulk = %d\n", e);
    return e;
}
DYLD_INTERPOSE(fe_FSGetCatalogInfoBulk, FSGetCatalogInfoBulk)
