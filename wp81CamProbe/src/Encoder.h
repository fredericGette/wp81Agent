#pragma once
#include <vector>
#include <icodecapi.h>

// The H.264 hardware encoder of the phone (QcVidEncmftH2648930.dll), driven directly: no MediaCapture, no sink writer.
struct EncoderConfig
{
	UINT32 width = 1440, height = 1080;
	UINT32 fpsNum = 1, fpsDen = 1;	// what the encoder is told: the rate control gives bitrate / fps bits to each frame
	UINT32 bitrate = 93000;
	UINT32 profile = 100;		// eAVEncH264VProfile: 66 Base, 77 Main, 100 High
	UINT32 level = 40;
	UINT32 gop = 60;
	int rateControl = -1;		// eAVEncCommonRateControlMode, -1: not set
	int hiddenMode = -1;		// mode of the driver (0 to 4) put in place of eAVEncCommonRateControlMode_CBR: Windows has no name for 4
	int qp = -1;			// CODECAPI_AVEncVideoEncodeQP, -1: not set
	UINT32 vbvBytes = 0;		// CODECAPI_AVEncCommonBufferSize, 0: not set
	BOOL lowLatency = FALSE;
};

struct EncodedFrame
{
	std::vector<BYTE> data;		// Annex B
	LONGLONG time = 0;
	BOOL key = FALSE;
};

class Encoder
{
public:
	~Encoder() { Close(); }
	HRESULT Open(const EncoderConfig &config);
	// nv12: width x height, stride = width. Encoded frames come out in order, maybe not at once.
	HRESULT Encode(const BYTE *nv12, LONGLONG time, LONGLONG duration, BOOL forceKey, std::vector<EncodedFrame> &out, DWORD waitMs);
	HRESULT Drain(std::vector<EncodedFrame> &out);
	HRESULT SetBitrate(UINT32 bitrate);
	HRESULT SetQp(UINT32 qp);
	// Budget of a segment: before each frame, spreads what is left of "budget" bytes over the frames left
	void StartSegment(UINT32 budget, int frames) { budgetLeft = (LONG)budget; framesLeft = frames; }
	void FollowBudget();
	const std::vector<BYTE> &Header() const { return header; }	// SPS + PPS, Annex B
	void Close();

private:
	HRESULT Pump(std::vector<EncodedFrame> &out, BOOL untilInput, BOOL untilOutput, BOOL untilDrained, DWORD timeoutMs);
	HRESULT ReadOutput(std::vector<EncodedFrame> &out);
	HRESULT SetApi(const GUID &api, const char *name, UINT32 value, BOOL boolean = FALSE);

	EncoderConfig config;
	Microsoft::WRL::ComPtr<IMFTransform> mft;
	Microsoft::WRL::ComPtr<IMFMediaEventGenerator> events;
	Microsoft::WRL::ComPtr<ICodecAPI> api;
	std::vector<BYTE> header;
	int inputsWanted = 0;
	LONG budgetLeft = 0;
	int framesLeft = 0;
	UINT32 currentBitrate = 0;
};
