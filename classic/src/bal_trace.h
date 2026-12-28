/* Generated from bal_table_1840000.txt: logging trampolines for every BAL slot. */
#define BAL_N 333
static const struct { unsigned long slot, fn; const char *name; } bal_tab[BAL_N] = {
  {0x5e0820ac, 0x5e01fc48, "BALFSDispatch"},
  {0x5e0820b0, 0x5e01d2c8, "BALDiskOpen"},
  {0x5e0820b4, 0x5e01eaf8, "BALDiskDiscoverAll"},
  {0x5e0820b8, 0x5e01ccfc, "BALDiskDiscoverOne"},
  {0x5e0820bc, 0x5e01eb1c, "BALDiskPrime"},
  {0x5e0820c0, 0x5e01ce10, "BALDiskEject"},
  {0x5e0820c4, 0x5e01ecd8, "BALDiskSetEvents"},
  {0x5e0820c8, 0x5e01ece0, "BALDiskClearEvents"},
  {0x5e0820cc, 0x5e01ece8, "BALDiskInsertInterruptBegin"},
  {0x5e0820d0, 0x5e01ecf0, "BALDiskInsertInterruptGetNextNewDrive"},
  {0x5e0820d4, 0x5e01eb60, "BALDiskInsertInterruptEnd"},
  {0x5e0820d8, 0x5e01ecf4, "BALDiskIOInterruptBegin"},
  {0x5e0820dc, 0x5e01ecfc, "BALDiskIOInterruptEnd"},
  {0x5e0820e0, 0x5e01cec4, "BALDiskControl"},
  {0x5e0820e4, 0x5e01d1d8, "BALDiskStatus"},
  {0x5e0820e8, 0x5e01e91c, "BALDiskIsSharedDriveNum"},
  {0x5e0820ec, 0x5e0227e0, "BALSharedDiskInterruptBegin"},
  {0x5e0820f0, 0x5e022810, "BALSharedDiskInterruptEnd"},
  {0x5e0820f4, 0x5e01ebe4, "BALDiskMatchBootPRAM"},
  {0x5e0820f8, 0x5e01ea60, "BALDiskCDROMBootCheck"},
  {0x5e0820fc, 0x5e022880, "BALDiskIsSharedVCB"},
  {0x5e082100, 0x5e022950, "BALSharedDiskSaveDTFakeRefNum"},
  {0x5e082104, 0x5e0229b8, "BALSharedDiskGetDTFakeRefNum"},
  {0x5e082108, 0x5e01eac8, "BALDiskFreeDrvQEl"},
  {0x5e08210c, 0x5e02d370, "BALDesktopDBRebuild"},
  {0x5e082110, 0x5e02d3a0, "BALDesktopDBGetRebuildStatus"},
  {0x5e082114, 0x5e02d3e4, "BALDesktopDBCancelRebuild"},
  {0x5e082118, 0x5e01e9a8, "BALDiskIsDQEOneOfOurs"},
  {0x5e08211c, 0x5e01ca74, "BALDiskGetStartupDiskFromPrefs"},
  {0x5e082120, 0x5e01e8a0, "BALAFPClientBypassEntry"},
  {0x5e082124, 0x5e022488, "BALFSMountDiskImage"},
  {0x5e082128, 0x5e0226b0, "BALFSEnqueueVCB"},
  {0x5e08212c, 0x5e01e9e4, "BALDiskFinishDiskChanged"},
  {0x5e082130, 0x5e022a90, "BALEnsureWritePermissions"},
  {0x5e082134, 0x5e01e8a4, "BALDiskFindDQEByCarbonVRefNum"},
  {0x5e0821c4, 0x5e013f68, "BALGetNativeProcessorType"},
  {0x5e0821c8, 0x5e012dd0, "BALWritePRAMByte"},
  {0x5e0821cc, 0x5e014324, "BALReadPRAMByte"},
  {0x5e0821d0, 0x5e0144c4, "BALReadTime"},
  {0x5e0821d4, 0x5e01454c, "BALWriteTime"},
  {0x5e0821d8, 0x5e014470, "BALReadNVRAMByte"},
  {0x5e0821dc, 0x5e014478, "BALWriteNVRAMByte"},
  {0x5e0821e0, 0x5e013ecc, "BALGetDispatchInfoPtr"},
  {0x5e0821e4, 0x5e014554, "BALGetVersionString"},
  {0x5e0821e8, 0x5e0145d0, "BALIsBoxless"},
  {0x5e0821ec, 0x5e014f04, "BALChkEnabler"},
  {0x5e0821f0, 0x5e013f64, "BALGetMachineType"},
  {0x5e0821f4, 0x5e013f58, "BALGetCDFL"},
  {0x5e0821f8, 0x5e013f0c, "BALGestalt"},
  {0x5e08229c, 0x5e03c4e4, "BALSerialException"},
  {0x5e0822a0, 0x5e03c614, "BALSerialInit"},
  {0x5e0822a4, 0x5e03c684, "BALSerialSetSCCInts"},
  {0x5e0822a8, 0x5e03c68c, "BALSerialOpen"},
  {0x5e0822ac, 0x5e03c694, "BALSerialClose"},
  {0x5e0822b0, 0x5e03c6f4, "BALSerialReadRegister"},
  {0x5e0822b4, 0x5e03c6ec, "BALSerialWriteRegister"},
  {0x5e0822b8, 0x5e03c69c, "BALSerialConfigClock"},
  {0x5e0822bc, 0x5e03c6a4, "BALSerialNotifyEnv"},
  {0x5e0822c0, 0x5e03c6ac, "BALSerialSendBreak"},
  {0x5e0822c4, 0x5e03c6bc, "BALSerialWrite"},
  {0x5e0822c8, 0x5e03c6c4, "BALSerialControlWriting"},
  {0x5e0822cc, 0x5e03c6cc, "BALSerialInsertChar"},
  {0x5e0822d0, 0x5e03c6d4, "BALSerialReadReq"},
  {0x5e0822d4, 0x5e03c6dc, "BALSerialControlReading"},
  {0x5e0822d8, 0x5e03c6e4, "BALSerialBytesAvail"},
  {0x5e0822dc, 0x5e03c6b4, "BALSerialClearESInt"},
  {0x5e082324, 0x5e019e2c, "BALSoundOpenOutput"},
  {0x5e082328, 0x5e019efc, "BALSoundCloseOutput"},
  {0x5e08232c, 0x5e019fe8, "BALSoundStartOutput"},
  {0x5e082330, 0x5e019f4c, "BALSoundStopOutput"},
  {0x5e082334, 0x5e01a310, "BALSoundWriteOutput"},
  {0x5e082338, 0x5e01a434, "BALClearSoundOutInterrupt"},
  {0x5e08233c, 0x5e019a98, "BALSoundComponentOpen"},
  {0x5e082340, 0x5e019d4c, "BALSoundSetInfo"},
  {0x5e082344, 0x5e01a294, "BALSoundGetInfo"},
  {0x5e082348, 0x5e01c204, "BALSoundInOpen"},
  {0x5e08234c, 0x5e01c3f8, "BALSoundInPrime"},
  {0x5e082350, 0x5e01c6e0, "BALSoundInDone"},
  {0x5e082354, 0x5e01c780, "BALSoundInClose"},
  {0x5e082358, 0x5e01ae18, "BALGetSoundInputDeviceInfo"},
  {0x5e08235c, 0x5e01ba0c, "BALSetSoundInputDeviceInfo"},
  {0x5e082360, 0x5e01a1e8, "BALSysBeep"},
  {0x5e082364, 0x5e01a254, "BALSleepSound"},
  {0x5e082368, 0x5e01a20c, "BALWakeSound"},
  {0x5e08236c, 0x5e01c6c8, "BALSoundInLock"},
  {0x5e082370, 0x5e01c6d4, "BALSoundInUnlock"},
  {0x5e082444, 0x5e04dd30, "BALInitUserInput"},
  {0x5e082448, 0x5e04fbf8, "BALCloseUserInput"},
  {0x5e08244c, 0x5e04db24, "BALSendADBRequest"},
  {0x5e082450, 0x5e04f92c, "BALClearUserInputInterrupt"},
  {0x5e082454, 0x5e04fab4, "BALPollUserInputInterrupt"},
  {0x5e08245c, 0x5e04fa14, "BALDebugEnter"},
  {0x5e082460, 0x5e04fb64, "BALDebugExit"},
  {0x5e082464, 0x5e04ee88, "BALInitEventInterrupt"},
  {0x5e082468, 0x5e04ff88, "BALUnusedUserInputSelector"},
  {0x5e08246c, 0x5e04ff90, "BALGetExposeEventData"},
  {0x5e082470, 0x5e050038, "BALClearExposeEventData"},
  {0x5e082474, 0x5e04e848, "BALBlueProcessLaunched"},
  {0x5e082478, 0x5e04ea90, "BALBlueProcessDied"},
  {0x5e08247c, 0x5e04fd48, "BALRegisteredWithCPS"},
  {0x5e082480, 0x5e04eb54, "BALGetProcessInfo"},
  {0x5e082484, 0x5e04fd8c, "BALBluePMReadyForCPSInput"},
  {0x5e082488, 0x5e04fdbc, "BALGetNextProcess"},
  {0x5e08248c, 0x5e04fe38, "BALGetFrontProcess"},
  {0x5e082490, 0x5e04fe74, "BALSetFrontProcess"},
  {0x5e082494, 0x5e04fdb4, "BALGetNextExternalProcess"},
  {0x5e082498, 0x5e04e590, "BALFreeCPSEvtMsg"},
  {0x5e08249c, 0x5e04fc88, "BALCompleteServiceReq"},
  {0x5e0824a0, 0x5e04e5b8, "BALLaunchProcess"},
  {0x5e0824a4, 0x5e04e228, "BALDoServiceRequests"},
  {0x5e0824a8, 0x5e050cd4, "BALInitProgressBar"},
  {0x5e0824ac, 0x5e050d18, "BALDrawProgressBar"},
  {0x5e0824b0, 0x5e04fd14, "BALAEDisposeDesc"},
  {0x5e0824b4, 0x5e0500a8, "BALGetEventNotifierData"},
  {0x5e0824b8, 0x5e050150, "BALClearEventNotifierData"},
  {0x5e0824bc, 0x5e04fc8c, "BALPostAppShowHideReq"},
  {0x5e0824c0, 0x5e0501c0, "BALRegisterScrollWheelCallback"},
  {0x5e0824c4, 0x5e0501c8, "BALGetScrollEventData"},
  {0x5e0824c8, 0x5e0501d0, "BALClearScrollEventData"},
  {0x5e0824cc, 0x5e068464, "BALTabletProc"},
  {0x5e0824d0, 0x5e04fdf8, "BALGetCurrentProcess"},
  {0x5e0824d4, 0x5e04fe18, "BALDoNotifyForProcess"},
  {0x5e0824d8, 0x5e04fe28, "BALCancelNotifyForProcess"},
  {0x5e0824dc, 0x5e0504b0, "BALMouseMoveCheck"},
  {0x5e0824e0, 0x5e0504a0, "BALMouseDataRegisterUserData"},
  {0x5e0824e4, 0x5e0503c4, "BALMouseDataGet"},
  {0x5e0824e8, 0x5e050280, "BALMouseDataComplete"},
  {0x5e0829e4, 0x5e05533c, "BALClipe4"},
  {0x5e0829e8, 0x5e052fd8, "BALClipe8"},
  {0x5e0829ec, 0x5e052670, "BALClipec"},
  {0x5e0829f0, 0x5e052b70, "BALClipf0"},
  {0x5e0829f4, 0x5e0533d4, "BALClipf4"},
  {0x5e0829f8, 0x5e05344c, "BALClipf8"},
  {0x5e0829fc, 0x5e053440, "BALClipfc"},
  {0x5e082a00, 0x5e05347c, "BALClip00"},
  {0x5e082a04, 0x5e053458, "BALClip04"},
  {0x5e082a08, 0x5e0534b0, "BALClip08"},
  {0x5e082a0c, 0x5e053624, "BALClip0c"},
  {0x5e082a10, 0x5e053660, "BALClip10"},
  {0x5e082a14, 0x5e053628, "BALClip14"},
  {0x5e082a1c, 0x5e053488, "BALClip1c"},
  {0x5e082a20, 0x5e053670, "BALClip20"},
  {0x5e082a24, 0x5e053674, "BALClip24"},
  {0x5e082a28, 0x5e053678, "BALClip28"},
  {0x5e082a2c, 0x5e05348c, "BALClip2c"},
  {0x5e082534, 0x5e068cac, "BALHIDDeviceGetName"},
  {0x5e082538, 0x5e068d2c, "BALHIDDeviceGetID"},
  {0x5e08253c, 0x5e04e4a0, "BALGetIconSuite"},
  {0x5e082540, 0x5e04fd0c, "BALReleaseIconSuite"},
  {0x5e082644, 0x5e032ca8, "BALVIA1Init"},
  {0x5e082648, 0x5e032010, "BALVIA1Exception"},
  {0x5e0826fc, 0x5e04be9c, "BALVDOpen"},
  {0x5e082700, 0x5e04ce8c, "BALVDClose"},
  {0x5e082704, 0x5e04bfb0, "BALVDCtlSetMode"},
  {0x5e082708, 0x5e04c110, "BALVDCtlSetEntries"},
  {0x5e08270c, 0x5e04c2e8, "BALVDCtlSetGamma"},
  {0x5e082710, 0x5e04c480, "BALVDCtlGrayPage"},
  {0x5e082714, 0x5e04ce94, "BALVDCtlSetGray"},
  {0x5e082718, 0x5e04ce9c, "BALVDCtlSetInterrupt"},
  {0x5e08271c, 0x5e04cea4, "BALVDCtlSetDefaultMode"},
  {0x5e082720, 0x5e04cf4c, "BALVDCtlSetHardwareCursor"},
  {0x5e082724, 0x5e04cf98, "BALVDCtlDrawHardwareCursor"},
  {0x5e082728, 0x5e04ceac, "BALVDCtlSwitchMode"},
  {0x5e08272c, 0x5e04c678, "BALVDStatusGetMode"},
  {0x5e082730, 0x5e04c74c, "BALVDStatusGetEntries"},
  {0x5e082734, 0x5e04ceb0, "BALVDStatusGetPages"},
  {0x5e082738, 0x5e04ceb8, "BALVDStatusGetBaseAddr"},
  {0x5e08273c, 0x5e04c880, "BALVDStatusGetGray"},
  {0x5e082740, 0x5e04cf30, "BALVDStatusGetInterrupt"},
  {0x5e082744, 0x5e04c904, "BALVDStatusGetGamma"},
  {0x5e082748, 0x5e04cf38, "BALVDStatusGetDefaultMode"},
  {0x5e08274c, 0x5e04cf40, "BALVDStatusGetCurMode"},
  {0x5e082750, 0x5e04cf44, "BALVDStatusGetConnection"},
  {0x5e082754, 0x5e04ca6c, "BALVDStatusGetModeTiming"},
  {0x5e082758, 0x5e04cb20, "BALVDStatusGetNextResolution"},
  {0x5e08275c, 0x5e04cc00, "BALVDStatusGetVideoParameters"},
  {0x5e082760, 0x5e04cff4, "BALVDStatusSupportsHardwareCursor"},
  {0x5e082764, 0x5e04d024, "BALVDStatusGetHardwareCursorDrawState"},
  {0x5e0827d4, 0x5e04d51c, "BALVIOpen"},
  {0x5e0827d8, 0x5e04d520, "BALVIClose"},
  {0x5e0827dc, 0x5e04d524, "BALVICtlSetMode"},
  {0x5e0827e0, 0x5e04d528, "BALVICtlSetEntries"},
  {0x5e0827e4, 0x5e04d52c, "BALVICtlSetGamma"},
  {0x5e0827e8, 0x5e04d530, "BALVICtlGrayPage"},
  {0x5e0827ec, 0x5e04d534, "BALVICtlSetGray"},
  {0x5e0827f0, 0x5e04d538, "BALVICtlSetInterrupt"},
  {0x5e0827f4, 0x5e04d53c, "BALVICtlSetDefaultMode"},
  {0x5e0827f8, 0x5e04d540, "BALVICtlSetHardwareCursor"},
  {0x5e0827fc, 0x5e04d544, "BALVICtlDrawHardwareCursor"},
  {0x5e082800, 0x5e04d548, "BALVICtlSwitchMode"},
  {0x5e082804, 0x5e04d54c, "BALVIStatusGetMode"},
  {0x5e082808, 0x5e04d550, "BALVIStatusGetEntries"},
  {0x5e08280c, 0x5e04d554, "BALVIStatusGetPages"},
  {0x5e082810, 0x5e04d558, "BALVIStatusGetBaseAddr"},
  {0x5e082814, 0x5e04d55c, "BALVIStatusGetGray"},
  {0x5e082818, 0x5e04d560, "BALVIStatusGetInterrupt"},
  {0x5e08281c, 0x5e04d564, "BALVIStatusGetGamma"},
  {0x5e082820, 0x5e04d568, "BALVIStatusGetDefaultMode"},
  {0x5e082824, 0x5e04d56c, "BALVIStatusGetCurMode"},
  {0x5e082828, 0x5e04d570, "BALVIStatusGetConnection"},
  {0x5e08282c, 0x5e04d574, "BALVIStatusGetModeTiming"},
  {0x5e082830, 0x5e04d578, "BALVIStatusGetNextResolution"},
  {0x5e082834, 0x5e04d57c, "BALVIStatusGetVideoParameters"},
  {0x5e082838, 0x5e04d580, "BALVIStatusSupportsHardwareCursor"},
  {0x5e08283c, 0x5e04d584, "BALVIStatusGetHardwareCursorDrawState"},
  {0x5e0828ac, 0x5e053980, "BALShutDown"},
  {0x5e0828b0, 0x5e0538f0, "BALReStart"},
  {0x5e0828b4, 0x5e053f38, "BALResetStartupDiskFlag"},
  {0x5e0828b8, 0x5e0539d8, "BALEnablerVersionCheck"},
  {0x5e0828bc, 0x5e053a1c, "BALReportMiscError"},
  {0x5e0828d4, 0x5e033088, "BALEtherOpen"},
  {0x5e0828d8, 0x5e0335f0, "BALEtherClose"},
  {0x5e0828dc, 0x5e0352c0, "BALEtherGetAddr"},
  {0x5e0828e0, 0x5e035334, "BALEtherSetAddr"},
  {0x5e0828e4, 0x5e03533c, "BALEtherRegHandler"},
  {0x5e0828e8, 0x5e0353f8, "BALEtherUnRegHandler"},
  {0x5e0828ec, 0x5e0354c8, "BALEtherEnableInt"},
  {0x5e0828f0, 0x5e03556c, "BALEtherDisableInt"},
  {0x5e0828f4, 0x5e033800, "BALEtherRegMulticast"},
  {0x5e0828f8, 0x5e033930, "BALEtherUnRegMulticast"},
  {0x5e0828fc, 0x5e035610, "BALEtherTurnOnPromisc"},
  {0x5e082900, 0x5e035618, "BALEtherTurnOffPromisc"},
  {0x5e082904, 0x5e0352b8, "BALEtherRead"},
  {0x5e082908, 0x5e033738, "BALEtherWrite"},
  {0x5e08290c, 0x5e0350f8, "BALEtherClearInterrupt"},
  {0x5e082910, 0x5e033be4, "BALEtherFilter"},
  {0x5e082914, 0x5e035620, "BALEtherGetInterface"},
  {0x5e082918, 0x5e03562c, "BALPortReserve"},
  {0x5e08291c, 0x5e0356d4, "BALPortRelease"},
  {0x5e082920, 0x5e03576c, "BALGetNetState"},
  {0x5e082924, 0x5e03407c, "BALGetNetInfo"},
  {0x5e082928, 0x5e034c5c, "BALRegConfigHandler"},
  {0x5e08292c, 0x5e0359f0, "BALUnRegConfigHandler"},
  {0x5e08298c, 0x5e053fac, "BALInitializeSCSI"},
  {0x5e082990, 0x5e053fc4, "BALTerminateSCSI"},
  {0x5e082994, 0x5e053fbc, "BALProcessSCSIRequest"},
  {0x5e082998, 0x5e053f9c, "BALDequeueSCSIRequest"},
  {0x5e08299c, 0x5e053f98, "BALClearSCSIInterrupt"},
  {0x5e0829a0, 0x5e053f90, "BALAbortAllSCSIRequests"},
  {0x5e0829a4, 0x5e053fa4, "BALGetSCSIDeviceInfo"},
  {0x5e0829a8, 0x5e053f4c, "BALOpenSCSIConfigList"},
  {0x5e0829ac, 0x5e053f44, "BALGetSCSIConfigInfo"},
  {0x5e0829b0, 0x5e053f5c, "BALSetSCSIDevOverride"},
  {0x5e0829b4, 0x5e053f3c, "BALCloseSCSIConfigList"},
  {0x5e082a7c, 0x5e053eec, "BALInitPersonality"},
  {0x5e082a80, 0x5e053ef4, "BALPostPILMessage"},
  {0x5e082a84, 0x5e053efc, "BALSetProxyPSN"},
  {0x5e082a88, 0x5e053f00, "BALProxyTerminationNotify"},
  {0x5e082a8c, 0x5e053f04, "BALSetPILMsgResponse"},
  {0x5e082a90, 0x5e053f08, "BALClearPILInterrupt"},
  {0x5e082a94, 0x5e053f0c, "BALDequeuPILMessage"},
  {0x5e082a98, 0x5e053eb4, "BALRegisterPILWindow"},
  {0x5e082a9c, 0x5e053ebc, "BALUnregisterPILWindow"},
  {0x5e082aa0, 0x5e053ec4, "BALSetPILWindowAperture"},
  {0x5e082aa4, 0x5e053ecc, "BALEnumPILWindow"},
  {0x5e082aa8, 0x5e053ed4, "BALGetPILWindowRefCon"},
  {0x5e082aac, 0x5e053edc, "BALSuspendPILDrawing"},
  {0x5e082ab0, 0x5e053ee4, "BALResumePILDrawing"},
  {0x5e082ab4, 0x5e053f14, "BALSendEventFromProxyToEv"},
  {0x5e082ab8, 0x5e053f1c, "BALExec"},
  {0x5e082afc, 0x5e053c30, "BALVideoAccelNoOp"},
  {0x5e082b00, 0x5e053a34, "BALVideoAccelMisc"},
  {0x5e082b04, 0x5e053a84, "BALVideoAccelSupports"},
  {0x5e082b08, 0x5e053c38, "BALVideoAccelBitBlit"},
  {0x5e082b0c, 0x5e053ca0, "BALVideoAccelRgnBlit"},
  {0x5e082b10, 0x5e053c40, "BALVideoAccelPatBlit"},
  {0x5e082b14, 0x5e053ca8, "BALVideoAccelPatRgnBlit"},
  {0x5e082b18, 0x5e053cb0, "BALVideoAccelScaleBlit"},
  {0x5e082b1c, 0x5e053cb8, "BALVideoAccelLineBlit"},
  {0x5e082b20, 0x5e053c48, "BALVideoAccelSlabBlit"},
  {0x5e082b24, 0x5e053cc0, "BALVideoAccelFinish"},
  {0x5e082be4, 0x5e012050, "BALMPDelayUntilSys"},
  {0x5e082be8, 0x5e012154, "BALMPDelayForSys"},
  {0x5e082bec, 0x5e03dde8, "BALSetProcessID"},
  {0x5e082bfc, 0x5e02de4c, "BALDebugStr"},
  {0x5e082c00, 0x5e02dc24, "BALDebugData"},
  {0x5e082c04, 0x5e02de68, "BALDebugAddItemToDebugRec"},
  {0x5e082c08, 0x5e02de90, "BALDebug_PString"},
  {0x5e082c0c, 0x5e02df10, "BALDebug_CString"},
  {0x5e082c10, 0x5e02df80, "BALDebug_HexInt"},
  {0x5e082c14, 0x5e02dfec, "BALDebug_DecInt"},
  {0x5e082c18, 0x5e02e058, "BALDebug_OSType"},
  {0x5e082c1c, 0x5e02e0fc, "BALDebug_NewLine"},
  {0x5e082c20, 0x5e02e114, "BALDebug_System"},
  {0x5e082c24, 0x5e02de60, "BALDebugCStr"},
  {0x5e082c28, 0x5e02e0d4, "BALDebug_Microseconds"},
  {0x5e082c2c, 0x5e02e11c, "BALLogStr"},
  {0x5e082c30, 0x5e02e15c, "BALLog_PString"},
  {0x5e082c34, 0x5e02e19c, "BALLog_CString"},
  {0x5e082c38, 0x5e02e1d4, "BALLog_HexInt"},
  {0x5e082c3c, 0x5e02e204, "BALLog_DecInt"},
  {0x5e082c40, 0x5e02e234, "BALLog_OSType"},
  {0x5e082c44, 0x5e02e274, "BALLog_NewLine"},
  {0x5e0831b4, 0x5e05b97c, "BALDragSendMsg"},
  {0x5e0831b8, 0x5e05b1c8, "BALDragAddRequest"},
  {0x5e0831bc, 0x5e05b2ec, "BALDragDequeueRequest"},
  {0x5e0831c0, 0x5e05b3b0, "BALDragStartDrag"},
  {0x5e0831c4, 0x5e05ba9c, "BALDragSendMsgNoReply"},
  {0x5e0831c8, 0x5e05aacc, "BALDragCopyItemFlavorData"},
  {0x5e0831cc, 0x5e05a974, "BALGetCoreDragDropLocation"},
  {0x5e0831d0, 0x5e05aa40, "BALSetCoreDragDropLocation"},
  {0x5e0831d4, 0x5e05bba8, "BALDragEndDrag"},
  {0x5e0831fc, 0x5e02ade0, "BALFindFolder"},
  {0x5e083200, 0x5e02b2a0, "BALInitFindFolder"},
  {0x5e083204, 0x5e02b3f4, "BALAskToPopulateRedirectedFolders"},
  {0x5e083324, 0x5e03bb04, "BALICStart"},
  {0x5e083328, 0x5e03bb08, "BALICStop"},
  {0x5e08332c, 0x5e03bb0c, "BALICGetVersion"},
  {0x5e083330, 0x5e03bb10, "BALICGetConfigName"},
  {0x5e083334, 0x5e03bb18, "BALICGetSeed"},
  {0x5e083338, 0x5e03bb1c, "BALICGetPerm"},
  {0x5e08333c, 0x5e03bb20, "BALICBegin"},
  {0x5e083340, 0x5e03bb28, "BALICGetPref"},
  {0x5e083344, 0x5e03bb2c, "BALICSetPref"},
  {0x5e083348, 0x5e03bb30, "BALICCountPref"},
  {0x5e08334c, 0x5e03bb34, "BALICGetIndPref"},
  {0x5e083350, 0x5e03bb38, "BALICDeletePref"},
  {0x5e083354, 0x5e03bb3c, "BALICEnd"},
  {0x5e083358, 0x5e03bb40, "BALICGetDefaultPref"},
  {0x5e08335c, 0x5e03bba4, "BALICEditPreferences"},
  {0x5e083360, 0x5e03b944, "BALICLaunchURL"},
  {0x5e083364, 0x5e03bba8, "BALICParseURL"},
  {0x5e083368, 0x5e03bc2c, "BALICCreateGURLEvent"},
  {0x5e08336c, 0x5e03bcb0, "BALICSendGURLEvent"},
  {0x5e083370, 0x5e03bcb4, "BALICMapFilename"},
  {0x5e083374, 0x5e03bcb8, "BALICMapTypeCreator"},
  {0x5e083378, 0x5e03bcbc, "BAL_DisposeCarbonCoreHandle"},
  {0x5e0833d4, 0x5e02cf3c, "BALCopyObject"},
  {0x5e0833d8, 0x5e02cf78, "BALDeleteObject"},
  {0x5e0833e4, 0x5e03bce8, "BALGetCurrentXPrinter"},
  {0x5e0833e8, 0x5e03c160, "BALReleasePrinterDesc"},
  {0x5e0833ec, 0x5e03c184, "BALPrinterIsAuthorized"},
  {0x5e0833f0, 0x5e03bee8, "BALGetCurrentXPrinterClientName"},
};
static bal_fn bal_orig[BAL_N];
static int bal_count[BAL_N];
#define BALT(i) static long bal_t##i(long a,long b,long c,long d,long e,long f,long g,long h) { long r; int n = ++bal_count[i]; r = bal_orig[i](a,b,c,d,e,f,g,h); if (n <= bal_log_limit || r == (long)0xffff8d8d || (bal_window > 0 && bal_window--)) fprintf(stderr, "[bal] <%s> %s(0x%lx, 0x%lx, 0x%lx, 0x%lx) = 0x%lx%s\n", cl_curapp(), bal_tab[i].name, a,b,c,d, r, n == bal_log_limit ? " (further calls not logged)" : ""); return r; }
BALT(0)
BALT(1)
BALT(2)
BALT(3)
BALT(4)
BALT(5)
BALT(6)
BALT(7)
BALT(8)
BALT(9)
BALT(10)
BALT(11)
BALT(12)
BALT(13)
BALT(14)
BALT(15)
BALT(16)
BALT(17)
BALT(18)
BALT(19)
BALT(20)
BALT(21)
BALT(22)
BALT(23)
BALT(24)
BALT(25)
BALT(26)
BALT(27)
BALT(28)
BALT(29)
BALT(30)
BALT(31)
BALT(32)
BALT(33)
BALT(34)
BALT(35)
BALT(36)
BALT(37)
BALT(38)
BALT(39)
BALT(40)
BALT(41)
BALT(42)
BALT(43)
BALT(44)
BALT(45)
BALT(46)
BALT(47)
BALT(48)
BALT(49)
BALT(50)
BALT(51)
BALT(52)
BALT(53)
BALT(54)
BALT(55)
BALT(56)
BALT(57)
BALT(58)
BALT(59)
BALT(60)
BALT(61)
BALT(62)
BALT(63)
BALT(64)
BALT(65)
BALT(66)
BALT(67)
BALT(68)
BALT(69)
BALT(70)
BALT(71)
BALT(72)
BALT(73)
BALT(74)
BALT(75)
BALT(76)
BALT(77)
BALT(78)
BALT(79)
BALT(80)
BALT(81)
BALT(82)
BALT(83)
BALT(84)
BALT(85)
BALT(86)
BALT(87)
BALT(88)
BALT(89)
BALT(90)
BALT(91)
BALT(92)
BALT(93)
BALT(94)
BALT(95)
BALT(96)
BALT(97)
BALT(98)
BALT(99)
BALT(100)
BALT(101)
BALT(102)
BALT(103)
BALT(104)
BALT(105)
BALT(106)
BALT(107)
BALT(108)
BALT(109)
BALT(110)
BALT(111)
BALT(112)
BALT(113)
BALT(114)
BALT(115)
BALT(116)
BALT(117)
BALT(118)
BALT(119)
BALT(120)
BALT(121)
BALT(122)
BALT(123)
BALT(124)
BALT(125)
BALT(126)
BALT(127)
BALT(128)
BALT(129)
BALT(130)
BALT(131)
BALT(132)
BALT(133)
BALT(134)
BALT(135)
BALT(136)
BALT(137)
BALT(138)
BALT(139)
BALT(140)
BALT(141)
BALT(142)
BALT(143)
BALT(144)
BALT(145)
BALT(146)
BALT(147)
BALT(148)
BALT(149)
BALT(150)
BALT(151)
BALT(152)
BALT(153)
BALT(154)
BALT(155)
BALT(156)
BALT(157)
BALT(158)
BALT(159)
BALT(160)
BALT(161)
BALT(162)
BALT(163)
BALT(164)
BALT(165)
BALT(166)
BALT(167)
BALT(168)
BALT(169)
BALT(170)
BALT(171)
BALT(172)
BALT(173)
BALT(174)
BALT(175)
BALT(176)
BALT(177)
BALT(178)
BALT(179)
BALT(180)
BALT(181)
BALT(182)
BALT(183)
BALT(184)
BALT(185)
BALT(186)
BALT(187)
BALT(188)
BALT(189)
BALT(190)
BALT(191)
BALT(192)
BALT(193)
BALT(194)
BALT(195)
BALT(196)
BALT(197)
BALT(198)
BALT(199)
BALT(200)
BALT(201)
BALT(202)
BALT(203)
BALT(204)
BALT(205)
BALT(206)
BALT(207)
BALT(208)
BALT(209)
BALT(210)
BALT(211)
BALT(212)
BALT(213)
BALT(214)
BALT(215)
BALT(216)
BALT(217)
BALT(218)
BALT(219)
BALT(220)
BALT(221)
BALT(222)
BALT(223)
BALT(224)
BALT(225)
BALT(226)
BALT(227)
BALT(228)
BALT(229)
BALT(230)
BALT(231)
BALT(232)
BALT(233)
BALT(234)
BALT(235)
BALT(236)
BALT(237)
BALT(238)
BALT(239)
BALT(240)
BALT(241)
BALT(242)
BALT(243)
BALT(244)
BALT(245)
BALT(246)
BALT(247)
BALT(248)
BALT(249)
BALT(250)
BALT(251)
BALT(252)
BALT(253)
BALT(254)
BALT(255)
BALT(256)
BALT(257)
BALT(258)
BALT(259)
BALT(260)
BALT(261)
BALT(262)
BALT(263)
BALT(264)
BALT(265)
BALT(266)
BALT(267)
BALT(268)
BALT(269)
BALT(270)
BALT(271)
BALT(272)
BALT(273)
BALT(274)
BALT(275)
BALT(276)
BALT(277)
BALT(278)
BALT(279)
BALT(280)
BALT(281)
BALT(282)
BALT(283)
BALT(284)
BALT(285)
BALT(286)
BALT(287)
BALT(288)
BALT(289)
BALT(290)
BALT(291)
BALT(292)
BALT(293)
BALT(294)
BALT(295)
BALT(296)
BALT(297)
BALT(298)
BALT(299)
BALT(300)
BALT(301)
BALT(302)
BALT(303)
BALT(304)
BALT(305)
BALT(306)
BALT(307)
BALT(308)
BALT(309)
BALT(310)
BALT(311)
BALT(312)
BALT(313)
BALT(314)
BALT(315)
BALT(316)
BALT(317)
BALT(318)
BALT(319)
BALT(320)
BALT(321)
BALT(322)
BALT(323)
BALT(324)
BALT(325)
BALT(326)
BALT(327)
BALT(328)
BALT(329)
BALT(330)
BALT(331)
BALT(332)
static void *bal_tramp[BAL_N] = {bal_t0,bal_t1,bal_t2,bal_t3,bal_t4,bal_t5,bal_t6,bal_t7,bal_t8,bal_t9,bal_t10,bal_t11,bal_t12,bal_t13,bal_t14,bal_t15,bal_t16,bal_t17,bal_t18,bal_t19,bal_t20,bal_t21,bal_t22,bal_t23,bal_t24,bal_t25,bal_t26,bal_t27,bal_t28,bal_t29,bal_t30,bal_t31,bal_t32,bal_t33,bal_t34,bal_t35,bal_t36,bal_t37,bal_t38,bal_t39,bal_t40,bal_t41,bal_t42,bal_t43,bal_t44,bal_t45,bal_t46,bal_t47,bal_t48,bal_t49,bal_t50,bal_t51,bal_t52,bal_t53,bal_t54,bal_t55,bal_t56,bal_t57,bal_t58,bal_t59,bal_t60,bal_t61,bal_t62,bal_t63,bal_t64,bal_t65,bal_t66,bal_t67,bal_t68,bal_t69,bal_t70,bal_t71,bal_t72,bal_t73,bal_t74,bal_t75,bal_t76,bal_t77,bal_t78,bal_t79,bal_t80,bal_t81,bal_t82,bal_t83,bal_t84,bal_t85,bal_t86,bal_t87,bal_t88,bal_t89,bal_t90,bal_t91,bal_t92,bal_t93,bal_t94,bal_t95,bal_t96,bal_t97,bal_t98,bal_t99,bal_t100,bal_t101,bal_t102,bal_t103,bal_t104,bal_t105,bal_t106,bal_t107,bal_t108,bal_t109,bal_t110,bal_t111,bal_t112,bal_t113,bal_t114,bal_t115,bal_t116,bal_t117,bal_t118,bal_t119,bal_t120,bal_t121,bal_t122,bal_t123,bal_t124,bal_t125,bal_t126,bal_t127,bal_t128,bal_t129,bal_t130,bal_t131,bal_t132,bal_t133,bal_t134,bal_t135,bal_t136,bal_t137,bal_t138,bal_t139,bal_t140,bal_t141,bal_t142,bal_t143,bal_t144,bal_t145,bal_t146,bal_t147,bal_t148,bal_t149,bal_t150,bal_t151,bal_t152,bal_t153,bal_t154,bal_t155,bal_t156,bal_t157,bal_t158,bal_t159,bal_t160,bal_t161,bal_t162,bal_t163,bal_t164,bal_t165,bal_t166,bal_t167,bal_t168,bal_t169,bal_t170,bal_t171,bal_t172,bal_t173,bal_t174,bal_t175,bal_t176,bal_t177,bal_t178,bal_t179,bal_t180,bal_t181,bal_t182,bal_t183,bal_t184,bal_t185,bal_t186,bal_t187,bal_t188,bal_t189,bal_t190,bal_t191,bal_t192,bal_t193,bal_t194,bal_t195,bal_t196,bal_t197,bal_t198,bal_t199,bal_t200,bal_t201,bal_t202,bal_t203,bal_t204,bal_t205,bal_t206,bal_t207,bal_t208,bal_t209,bal_t210,bal_t211,bal_t212,bal_t213,bal_t214,bal_t215,bal_t216,bal_t217,bal_t218,bal_t219,bal_t220,bal_t221,bal_t222,bal_t223,bal_t224,bal_t225,bal_t226,bal_t227,bal_t228,bal_t229,bal_t230,bal_t231,bal_t232,bal_t233,bal_t234,bal_t235,bal_t236,bal_t237,bal_t238,bal_t239,bal_t240,bal_t241,bal_t242,bal_t243,bal_t244,bal_t245,bal_t246,bal_t247,bal_t248,bal_t249,bal_t250,bal_t251,bal_t252,bal_t253,bal_t254,bal_t255,bal_t256,bal_t257,bal_t258,bal_t259,bal_t260,bal_t261,bal_t262,bal_t263,bal_t264,bal_t265,bal_t266,bal_t267,bal_t268,bal_t269,bal_t270,bal_t271,bal_t272,bal_t273,bal_t274,bal_t275,bal_t276,bal_t277,bal_t278,bal_t279,bal_t280,bal_t281,bal_t282,bal_t283,bal_t284,bal_t285,bal_t286,bal_t287,bal_t288,bal_t289,bal_t290,bal_t291,bal_t292,bal_t293,bal_t294,bal_t295,bal_t296,bal_t297,bal_t298,bal_t299,bal_t300,bal_t301,bal_t302,bal_t303,bal_t304,bal_t305,bal_t306,bal_t307,bal_t308,bal_t309,bal_t310,bal_t311,bal_t312,bal_t313,bal_t314,bal_t315,bal_t316,bal_t317,bal_t318,bal_t319,bal_t320,bal_t321,bal_t322,bal_t323,bal_t324,bal_t325,bal_t326,bal_t327,bal_t328,bal_t329,bal_t330,bal_t331,bal_t332};
