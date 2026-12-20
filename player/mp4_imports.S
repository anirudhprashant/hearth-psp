/* Weak imports (0x0009) for Sony's official sceMp4 + sceMpegAvcResource APIs.
 * Exact NIDs verified on real PSP hardware in pspautotests/tests/video/mp4/mp4-imports.S.
 * Uses pspstub.s (STUB_START/STUB_FUNC/STUB_END) so psp-fixup-imports links cleanly. */
	.set noreorder

#include "pspstub.s"

	STUB_START "sceMp4",0x00090000,0x00180005
	STUB_FUNC  0x68651CBC,sceMp4Init
	STUB_FUNC  0x9042B257,sceMp4Finish
	STUB_FUNC  0xB1221EE7,sceMp4Create
	STUB_FUNC  0x538C2057,sceMp4Delete
	STUB_FUNC  0x7443AF1D,sceMp4GetMovieInfo
	STUB_FUNC  0x5EB65F26,sceMp4GetNumberOfSpecificTrack
	STUB_FUNC  0x7ADFD01C,sceMp4RegistTrack
	STUB_FUNC  0x6710FE77,sceMp4UnregistTrack
	STUB_FUNC  0xBCA9389C,sceMp4TrackSampleBufQueryMemSize
	STUB_FUNC  0x9C8F4FC1,sceMp4TrackSampleBufConstruct
	STUB_FUNC  0x01C76489,sceMp4TrackSampleBufDestruct
	STUB_FUNC  0x0F0187D2,sceMp4GetAvcTrackInfoData
	STUB_FUNC  0x9CE6F5CF,sceMp4GetAacTrackInfoData
	STUB_FUNC  0x496E8A65,sceMp4TrackSampleBufFlush
	STUB_FUNC  0xD8250B75,sceMp4PutSampleNum
	STUB_FUNC  0x8754ECB8,sceMp4TrackSampleBufAvailableSize
	STUB_FUNC  0x31BCD7E0,sceMp4TrackSampleBufPut
	STUB_FUNC  0x503A3CBA,sceMp4GetAvcAu
	STUB_FUNC  0x5601A6F0,sceMp4GetAacAu
	STUB_FUNC  0x4ED4AB1E,sceMp4AacDecodeInitResource
	STUB_FUNC  0x10EE0D2C,sceMp4AacDecodeInit
	STUB_FUNC  0x7663CB5C,sceMp4AacDecode
	STUB_FUNC  0x5D72B333,sceMp4AacDecodeExit
	STUB_FUNC  0x7D332394,sceMp4AacDecodeTermResource
	STUB_END

	STUB_START "sceMpeg",0x00090000,0x000C0005
	STUB_FUNC  0x682A619B,sceMpegInit
	STUB_FUNC  0x874624D6,sceMpegFinish
	STUB_FUNC  0xC132E22F,sceMpegQueryMemSize
	STUB_FUNC  0xD8C5F121,sceMpegCreate
	STUB_FUNC  0x606A4649,sceMpegDelete
	STUB_FUNC  0x167AFD9E,sceMpegInitAu
	STUB_FUNC  0x0E3C2E9D,sceMpegAvcDecode
	STUB_FUNC  0x740FCCD1,sceMpegAvcDecodeStop
	STUB_FUNC  0xFCBDB5AD,sceMpegAvcResourceInit
	STUB_FUNC  0x8160A2FE,sceMpegAvcResourceFinish
	STUB_FUNC  0x63B9536A,sceMpegAvcResourceGetAvcDecTopAddr
	STUB_FUNC  0xAF26BB01,sceMpegAvcResourceGetAvcEsBuf
	STUB_END
