/* Generated: translate Classic's Blue Box vRefNum (-1) to the host vRefNum for TBE's File Manager calls.
   All these parameter blocks have ioVRefNum at offset 22 (after the 22-byte ParamBlockHeader). */
static OSErr vf_PBAllocateSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBAllocateSync");
    OSErr e = PBAllocateSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBAllocateSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBAllocateSync, PBAllocateSync)

static OSErr vf_PBCatMoveSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBCatMoveSync");
    OSErr e = PBCatMoveSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBCatMoveSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBCatMoveSync, PBCatMoveSync)

static OSErr vf_PBCatSearchSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBCatSearchSync");
    OSErr e = PBCatSearchSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBCatSearchSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBCatSearchSync, PBCatSearchSync)

static OSErr vf_PBCloseSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBCloseSync");
    OSErr e = PBCloseSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBCloseSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBCloseSync, PBCloseSync)

static OSErr vf_PBCreateDirectoryUnicodeSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBCreateDirectoryUnicodeSync");
    OSErr e = PBCreateDirectoryUnicodeSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBCreateDirectoryUnicodeSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBCreateDirectoryUnicodeSync, PBCreateDirectoryUnicodeSync)

static OSErr vf_PBCreateFileIDRefSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBCreateFileIDRefSync");
    OSErr e = PBCreateFileIDRefSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBCreateFileIDRefSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBCreateFileIDRefSync, PBCreateFileIDRefSync)

static OSErr vf_PBCreateFileUnicodeSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBCreateFileUnicodeSync");
    OSErr e = PBCreateFileUnicodeSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBCreateFileUnicodeSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBCreateFileUnicodeSync, PBCreateFileUnicodeSync)

static OSErr vf_PBDTAddAPPLSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTAddAPPLSync");
    OSErr e = PBDTAddAPPLSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBDTAddAPPLSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTAddAPPLSync, PBDTAddAPPLSync)

static OSErr vf_PBDTAddIconSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTAddIconSync");
    OSErr e = PBDTAddIconSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBDTAddIconSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTAddIconSync, PBDTAddIconSync)

static OSErr vf_PBDTCancelRebuild(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTCancelRebuild");
    OSErr e = PBDTCancelRebuild(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBDTCancelRebuild(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTCancelRebuild, PBDTCancelRebuild)

static OSErr vf_PBDTCloseDown(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTCloseDown");
    OSErr e = PBDTCloseDown(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTCloseDown(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTCloseDown, PBDTCloseDown)

static OSErr vf_PBDTDeleteSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTDeleteSync");
    OSErr e = PBDTDeleteSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBDTDeleteSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTDeleteSync, PBDTDeleteSync)

static OSErr vf_PBDTGetAPPLSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTGetAPPLSync");
    OSErr e = PBDTGetAPPLSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBDTGetAPPLSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTGetAPPLSync, PBDTGetAPPLSync)

static OSErr vf_PBDTGetCommentSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTGetCommentSync");
    OSErr e = PBDTGetCommentSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTGetCommentSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTGetCommentSync, PBDTGetCommentSync)

static OSErr vf_PBDTGetIconInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTGetIconInfoSync");
    OSErr e = PBDTGetIconInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTGetIconInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTGetIconInfoSync, PBDTGetIconInfoSync)

static OSErr vf_PBDTGetIconSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTGetIconSync");
    OSErr e = PBDTGetIconSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBDTGetIconSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTGetIconSync, PBDTGetIconSync)

static OSErr vf_PBDTGetPath(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTGetPath");
    OSErr e = PBDTGetPath(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTGetPath(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTGetPath, PBDTGetPath)

static OSErr vf_PBDTGetRebuildStatus(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTGetRebuildStatus");
    OSErr e = PBDTGetRebuildStatus(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTGetRebuildStatus(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTGetRebuildStatus, PBDTGetRebuildStatus)

static OSErr vf_PBDTOpenInform(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTOpenInform");
    OSErr e = PBDTOpenInform(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBDTOpenInform(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTOpenInform, PBDTOpenInform)

static OSErr vf_PBDTRemoveAPPLSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTRemoveAPPLSync");
    OSErr e = PBDTRemoveAPPLSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTRemoveAPPLSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTRemoveAPPLSync, PBDTRemoveAPPLSync)

static OSErr vf_PBDTRemoveCommentSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTRemoveCommentSync");
    OSErr e = PBDTRemoveCommentSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTRemoveCommentSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTRemoveCommentSync, PBDTRemoveCommentSync)

static OSErr vf_PBDTResetSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTResetSync");
    OSErr e = PBDTResetSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTResetSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTResetSync, PBDTResetSync)

static OSErr vf_PBDTSetCommentSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDTSetCommentSync");
    OSErr e = PBDTSetCommentSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDTSetCommentSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDTSetCommentSync, PBDTSetCommentSync)

static OSErr vf_PBDeleteObjectSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDeleteObjectSync");
    OSErr e = PBDeleteObjectSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBDeleteObjectSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDeleteObjectSync, PBDeleteObjectSync)

static OSErr vf_PBDirCreateSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBDirCreateSync");
    OSErr e = PBDirCreateSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBDirCreateSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBDirCreateSync, PBDirCreateSync)

static OSErr vf_PBExchangeFilesSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBExchangeFilesSync");
    OSErr e = PBExchangeFilesSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBExchangeFilesSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBExchangeFilesSync, PBExchangeFilesSync)

static OSErr vf_PBExchangeObjectsSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBExchangeObjectsSync");
    OSErr e = PBExchangeObjectsSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBExchangeObjectsSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBExchangeObjectsSync, PBExchangeObjectsSync)

static OSErr vf_PBFlushFileSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBFlushFileSync");
    OSErr e = PBFlushFileSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBFlushFileSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBFlushFileSync, PBFlushFileSync)

static OSErr vf_PBGetCatInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBGetCatInfoSync");
    OSErr e = PBGetCatInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBGetCatInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBGetCatInfoSync, PBGetCatInfoSync)

static OSErr vf_PBGetCatalogInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBGetCatalogInfoSync");
    OSErr e = PBGetCatalogInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBGetCatalogInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    if (fsd_trace_all > 0) {
        FSRefParam *q = (FSRefParam *)pb;
        char path[300] = "?";
        if (q->ref) FSRefMakePath(q->ref, (UInt8 *)path, sizeof path);
        fprintf(stderr, "[host]   catinfo '%s' which %lx cat %p spec %p date %04x.%08lx\n", path,
            (unsigned long)q->whichInfo, q->catInfo, q->spec, q->catInfo ? q->catInfo->contentModDate.highSeconds : 0,
            q->catInfo ? (unsigned long)q->catInfo->contentModDate.lowSeconds : 0);
    }
    return e;
}
DYLD_INTERPOSE(vf_PBGetCatalogInfoSync, PBGetCatalogInfoSync)

static OSErr vf_PBGetEOFSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBGetEOFSync");
    OSErr e = PBGetEOFSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBGetEOFSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBGetEOFSync, PBGetEOFSync)

static OSErr vf_PBGetFCBInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBGetFCBInfoSync");
    OSErr e = PBGetFCBInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBGetFCBInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBGetFCBInfoSync, PBGetFCBInfoSync)

static OSErr vf_PBGetVolMountInfo(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBGetVolMountInfo");
    OSErr e = PBGetVolMountInfo(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBGetVolMountInfo(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBGetVolMountInfo, PBGetVolMountInfo)

static OSErr vf_PBGetVolMountInfoSize(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBGetVolMountInfoSize");
    OSErr e = PBGetVolMountInfoSize(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBGetVolMountInfoSize(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBGetVolMountInfoSize, PBGetVolMountInfoSize)

static OSErr vf_PBHCopyFileSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHCopyFileSync");
    OSErr e = PBHCopyFileSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBHCopyFileSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHCopyFileSync, PBHCopyFileSync)

static OSErr vf_PBHCreateSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHCreateSync");
    OSErr e = PBHCreateSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHCreateSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHCreateSync, PBHCreateSync)

static OSErr vf_PBHDeleteSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHDeleteSync");
    OSErr e = PBHDeleteSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHDeleteSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHDeleteSync, PBHDeleteSync)

static OSErr vf_PBHGetDirAccessSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHGetDirAccessSync");
    OSErr e = PBHGetDirAccessSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHGetDirAccessSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHGetDirAccessSync, PBHGetDirAccessSync)

static OSErr vf_PBHGetFInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHGetFInfoSync");
    OSErr e = PBHGetFInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBHGetFInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    if (fsd_trace_all > 0) {
        UInt32 *f = (UInt32 *)((char *)pb + 32);
        fprintf(stderr, "[host]   finfo type %08lx creator %08lx flags %08lx %08lx  ioResult %d\n", (unsigned long)f[0],
            (unsigned long)f[1], (unsigned long)f[2], (unsigned long)f[3], *(short *)((char *)pb + 16));
    }
    return e;
}
DYLD_INTERPOSE(vf_PBHGetFInfoSync, PBHGetFInfoSync)

static OSErr vf_PBHGetLogInInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHGetLogInInfoSync");
    OSErr e = PBHGetLogInInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHGetLogInInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHGetLogInInfoSync, PBHGetLogInInfoSync)

static OSErr vf_PBHGetVInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHGetVInfoSync");
    OSErr e = PBHGetVInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBHGetVInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHGetVInfoSync, PBHGetVInfoSync)

static OSErr vf_PBHGetVolParmsSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHGetVolParmsSync");
    OSErr e = PBHGetVolParmsSync(pb);
    cl_fix_volparms(pb, e);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHGetVolParmsSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHGetVolParmsSync, PBHGetVolParmsSync)

static OSErr vf_PBHMapIDSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHMapIDSync");
    OSErr e = PBHMapIDSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHMapIDSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHMapIDSync, PBHMapIDSync)

static OSErr vf_PBHMapNameSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHMapNameSync");
    OSErr e = PBHMapNameSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBHMapNameSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHMapNameSync, PBHMapNameSync)

static OSErr vf_PBHOpenDFSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHOpenDFSync");
    OSErr e = PBHOpenDFSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHOpenDFSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHOpenDFSync, PBHOpenDFSync)

static OSErr vf_PBHOpenDenySync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHOpenDenySync");
    OSErr e = PBHOpenDenySync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBHOpenDenySync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHOpenDenySync, PBHOpenDenySync)

static OSErr vf_PBHOpenRFDenySync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHOpenRFDenySync");
    OSErr e = PBHOpenRFDenySync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBHOpenRFDenySync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHOpenRFDenySync, PBHOpenRFDenySync)

static OSErr vf_PBHOpenRFSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHOpenRFSync");
    OSErr e = PBHOpenRFSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHOpenRFSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHOpenRFSync, PBHOpenRFSync)

static OSErr vf_PBHRenameSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHRenameSync");
    OSErr e = PBHRenameSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHRenameSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHRenameSync, PBHRenameSync)

static OSErr vf_PBHRstFLockSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHRstFLockSync");
    OSErr e = PBHRstFLockSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBHRstFLockSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHRstFLockSync, PBHRstFLockSync)

static OSErr vf_PBHSetDirAccessSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHSetDirAccessSync");
    OSErr e = PBHSetDirAccessSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBHSetDirAccessSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHSetDirAccessSync, PBHSetDirAccessSync)

static OSErr vf_PBHSetFLockSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBHSetFLockSync");
    OSErr e = PBHSetFLockSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBHSetFLockSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBHSetFLockSync, PBHSetFLockSync)

static OSErr vf_PBMakeFSRefSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBMakeFSRefSync");
    OSErr e = PBMakeFSRefSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBMakeFSRefSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBMakeFSRefSync, PBMakeFSRefSync)

static OSErr vf_PBMakeFSRefUnicodeSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBMakeFSRefUnicodeSync");
    OSErr e = PBMakeFSRefUnicodeSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBMakeFSRefUnicodeSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBMakeFSRefUnicodeSync, PBMakeFSRefUnicodeSync)

static OSErr vf_PBMoveObjectSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBMoveObjectSync");
    OSErr e = PBMoveObjectSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBMoveObjectSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBMoveObjectSync, PBMoveObjectSync)

static OSErr vf_PBRenameUnicodeSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBRenameUnicodeSync");
    OSErr e = PBRenameUnicodeSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBRenameUnicodeSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBRenameUnicodeSync, PBRenameUnicodeSync)

static OSErr vf_PBResolveFileIDRefSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBResolveFileIDRefSync");
    OSErr e = PBResolveFileIDRefSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBResolveFileIDRefSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBResolveFileIDRefSync, PBResolveFileIDRefSync)

static OSErr vf_PBSetCatInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBSetCatInfoSync");
    OSErr e = PBSetCatInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBSetCatInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBSetCatInfoSync, PBSetCatInfoSync)

static OSErr vf_PBSetCatalogInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBSetCatalogInfoSync");
    OSErr e = PBSetCatalogInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBSetCatalogInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBSetCatalogInfoSync, PBSetCatalogInfoSync)

static OSErr vf_PBSetVInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBSetVInfoSync");
    OSErr e = PBSetVInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBSetVInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBSetVInfoSync, PBSetVInfoSync)

static OSErr vf_PBSetVolumeInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBSetVolumeInfoSync");
    OSErr e = PBSetVolumeInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBSetVolumeInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e,
            cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBSetVolumeInfoSync, PBSetVolumeInfoSync)

static OSErr vf_PBXGetVolInfoSync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBXGetVolInfoSync");
    OSErr e = PBXGetVolInfoSync(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(
            stderr, "[host] PBXGetVolInfoSync(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBXGetVolInfoSync, PBXGetVolInfoSync)

static OSErr vf_PBVolumeMount(void *pb) {
    short *v = (short *)((char *)pb + 22);
    int s = bb_fix(v, "PBVolumeMount");
    OSErr e = PBVolumeMount(pb);
    if (s && *v == bb_host) *v = -1;
    if (hfs_log_vref(s) || fs_trace(e))
        fprintf(stderr, "[host] PBVolumeMount(vref %d->%d) = %d %s\n", s ? -1 : *v, s ? bb_host : *v, e, cl_pbdesc(pb));
    return e;
}
DYLD_INTERPOSE(vf_PBVolumeMount, PBVolumeMount)

static OSErr vf_PBDTRebuildAsync(void *pb) {
    short *v = (short *)((char *)pb + 22);
    bb_fix(v, "PBDTRebuildAsync");
    return PBDTRebuildAsync(pb);
}
DYLD_INTERPOSE(vf_PBDTRebuildAsync, PBDTRebuildAsync)

static OSErr vf_FSpMakeFSRef(const FSSpec *s, FSRef *r) {
    FSSpec c = *s;
    bb_fix(&c.vRefNum, "FSpMakeFSRef");
    return FSpMakeFSRef(&c, r);
}
DYLD_INTERPOSE(vf_FSpMakeFSRef, FSpMakeFSRef)

static OSErr vf_FSpOpenDF(const FSSpec *s, SInt8 p, short *r) {
    FSSpec c = *s;
    bb_fix(&c.vRefNum, "FSpOpenDF");
    return FSpOpenDF(&c, p, r);
}
DYLD_INTERPOSE(vf_FSpOpenDF, FSpOpenDF)

static OSErr vf_FSpOpenRF(const FSSpec *s, SInt8 p, short *r) {
    FSSpec c = *s;
    bb_fix(&c.vRefNum, "FSpOpenRF");
    return FSpOpenRF(&c, p, r);
}
DYLD_INTERPOSE(vf_FSpOpenRF, FSpOpenRF)

static OSErr vf_FSpGetFInfo(const FSSpec *s, FInfo *i) {
    FSSpec c = *s;
    bb_fix(&c.vRefNum, "FSpGetFInfo");
    return FSpGetFInfo(&c, i);
}
DYLD_INTERPOSE(vf_FSpGetFInfo, FSpGetFInfo)

static OSErr vf_FSpDirCreate(const FSSpec *s, ScriptCode sc, long *d) {
    FSSpec c = *s;
    bb_fix(&c.vRefNum, "FSpDirCreate");
    return FSpDirCreate(&c, sc, d);
}
DYLD_INTERPOSE(vf_FSpDirCreate, FSpDirCreate)

static void vf_FSpCreateResFile(const FSSpec *s, OSType cr, OSType ty, ScriptCode sc) {
    FSSpec c = *s;
    bb_fix(&c.vRefNum, "FSpCreateResFile");
    FSpCreateResFile(&c, cr, ty, sc);
}
DYLD_INTERPOSE(vf_FSpCreateResFile, FSpCreateResFile)

static short vf_FSpOpenResFile(const FSSpec *s, SInt8 p) {
    FSSpec c = *s;
    bb_fix(&c.vRefNum, "FSpOpenResFile");
    return FSpOpenResFile(&c, p);
}
DYLD_INTERPOSE(vf_FSpOpenResFile, FSpOpenResFile)

static OSErr vf_FSMakeFSSpec(short v, long d, ConstStr255Param n, FSSpec *s) {
    bb_fix(&v, "FSMakeFSSpec");
    return FSMakeFSSpec(v, d, n, s);
}
DYLD_INTERPOSE(vf_FSMakeFSSpec, FSMakeFSSpec)

static OSErr vf_FlushVol(ConstStr63Param n, short v) {
    bb_fix(&v, "FlushVol");
    return FlushVol(n, v);
}
DYLD_INTERPOSE(vf_FlushVol, FlushVol)

static OSErr vf_FSGetVolumeInfo(FSVolumeRefNum v, ItemCount idx, FSVolumeRefNum *av, FSVolumeInfoBitmap w,
    FSVolumeInfo *i, HFSUniStr255 *nm, FSRef *r) {
    short s = v;
    OSErr e;
    static int n;
    bb_fix(&s, "FSGetVolumeInfo");
    e = FSGetVolumeInfo(s, idx, av, w, i, nm, r);
    if (n++ < 80 || fs_trace(e)) {
        char b[64] = "";
        int k;
        if (nm && !e)
            for (k = 0; k < nm->length && k < 63; k++) b[k] = nm->unicode[k] < 128 ? nm->unicode[k] : '?';
        fprintf(stderr,
            "[host] FSGetVolumeInfo(vol %d->%d, idx %lu, bits %lx) = %d -> vol %d '%s' flags %x signature %x\n", v, s,
            (unsigned long)idx, (unsigned long)w, e, av ? *av : 0, b, (i && !e) ? i->flags : 0,
            (i && !e) ? i->signature : 0);
    }
    return e;
}
DYLD_INTERPOSE(vf_FSGetVolumeInfo, FSGetVolumeInfo)

/* Alias Manager, Icon Services and the old file calls that take an FSSpec or a volume number. Without these every
   ResolveAliasFile on the Blue Box volume failed with -35 (no such volume): Apple menu items, QuickTime movies and
   Internet Config all resolve aliases first. TBE turns the host's vRefNum in the results back into Mac OS 9's. */
static int vf_al_n;
#define VF_AL(fn, e, s)                                                                       \
    if (((e) && vf_al_n++ < 200) || fsd_trace_all > 0)                                        \
    fprintf(stderr, "[host] <%s> " fn "('%.*s') = %d\n", cl_curapp(), (s) ? (s)->name[0] : 0, \
        (s) ? (char *)(s)->name + 1 : "", e)

static OSErr vf_ResolveAliasFile(FSSpec *s, Boolean chain, Boolean *folder, Boolean *aliased) {
    int f = s && bb_fix(&s->vRefNum, "ResolveAliasFile");
    OSErr e = ResolveAliasFile(s, chain, folder, aliased);
    if (e && f && s->vRefNum == bb_host) s->vRefNum = -1;
    VF_AL("ResolveAliasFile", e, s);
    return e;
}
DYLD_INTERPOSE(vf_ResolveAliasFile, ResolveAliasFile)

static const FSSpec *vf_spec(const FSSpec *s, FSSpec *c, const char *who) {
    if (!s) return 0;
    *c = *s;
    bb_fix(&c->vRefNum, who);
    return c;
}

static OSErr vf_MatchAlias(const FSSpec *from, unsigned long rules, AliasHandle a, short *cnt, FSSpecArrayPtr l,
    Boolean *upd, AliasFilterUPP flt, void *d) {
    FSSpec c;
    OSErr e = MatchAlias(vf_spec(from, &c, "MatchAlias"), rules, a, cnt, l, upd, flt, d);
    VF_AL("MatchAlias", e, from);
    return e;
}
DYLD_INTERPOSE(vf_MatchAlias, MatchAlias)

static OSErr vf_NewAlias(const FSSpec *from, const FSSpec *t, AliasHandle *a) {
    FSSpec c, c2;
    OSErr e = NewAlias(vf_spec(from, &c, "NewAlias"), vf_spec(t, &c2, "NewAlias"), a);
    VF_AL("NewAlias", e, t);
    return e;
}
DYLD_INTERPOSE(vf_NewAlias, NewAlias)

static OSErr vf_NewAliasMinimal(const FSSpec *t, AliasHandle *a) {
    FSSpec c;
    OSErr e = NewAliasMinimal(vf_spec(t, &c, "NewAliasMinimal"), a);
    VF_AL("NewAliasMinimal", e, t);
    return e;
}
DYLD_INTERPOSE(vf_NewAliasMinimal, NewAliasMinimal)

static OSErr vf_UpdateAlias(const FSSpec *from, const FSSpec *t, AliasHandle a, Boolean *ch) {
    FSSpec c, c2;
    OSErr e = UpdateAlias(vf_spec(from, &c, "UpdateAlias"), vf_spec(t, &c2, "UpdateAlias"), a, ch);
    VF_AL("UpdateAlias", e, t);
    return e;
}
DYLD_INTERPOSE(vf_UpdateAlias, UpdateAlias)

static OSErr vf_GetIconRefFromFile(const FSSpec *t, IconRef *r, SInt16 *l) {
    FSSpec c;
    OSErr e = GetIconRefFromFile(vf_spec(t, &c, "GetIconRefFromFile"), r, l);
    VF_AL("GetIconRefFromFile", e, t);
    return e;
}
DYLD_INTERPOSE(vf_GetIconRefFromFile, GetIconRefFromFile)

static OSErr vf_HSetFLock(short v, long d, ConstStr255Param n) {
    bb_fix(&v, "HSetFLock");
    return HSetFLock(v, d, n);
}
DYLD_INTERPOSE(vf_HSetFLock, HSetFLock)

static OSErr vf_HRstFLock(short v, long d, ConstStr255Param n) {
    bb_fix(&v, "HRstFLock");
    return HRstFLock(v, d, n);
}
DYLD_INTERPOSE(vf_HRstFLock, HRstFLock)
