#include "stdafx.h"
#include "Mp4Writer.h"

typedef std::vector<BYTE> Bytes;

static const DWORD TIMESCALE = 1000;

static void Put8(Bytes &b, DWORD v) { b.push_back((BYTE)v); }
static void Put16(Bytes &b, DWORD v) { Put8(b, v >> 8); Put8(b, v); }
static void Put32(Bytes &b, DWORD v) { Put16(b, v >> 16); Put16(b, v); }
static void PutZeros(Bytes &b, int n) { b.insert(b.end(), n, 0); }
static void Set32(Bytes &b, size_t at, DWORD v) { for (int i = 0; i < 4; i++) b[at + i] = (BYTE)(v >> (24 - 8 * i)); }

// Open(...) writes the header of a box, its destructor the size
class Box
{
public:
	Box(Bytes &bytes, const char *type) : b(bytes), start(bytes.size()) { Put32(b, 0); for (int i = 0; i < 4; i++) Put8(b, (BYTE)type[i]); }
	Box(Bytes &bytes, const char *type, DWORD versionFlags) : Box(bytes, type) { Put32(b, versionFlags); }
	~Box() { Set32(b, start, (DWORD)(b.size() - start)); }
private:
	Bytes &b;
	size_t start;
};

// Calls f(first byte, size) for each NAL unit
template <typename F> static void ForEachNal(const Bytes &s, F f)
{
	size_t start = 0, zeros = 0;
	BOOL inside = FALSE;
	for (size_t i = 0; i < s.size(); i++)
	{
		if (s[i] == 1 && zeros >= 2)
		{
			if (inside && i - zeros > start) f(&s[start], (DWORD)(i - zeros - start));
			start = i + 1;
			inside = TRUE;
			zeros = 0;
		}
		else if (s[i] == 0) zeros++;
		else zeros = 0;
	}
	if (inside && s.size() > start) f(&s[start], (DWORD)(s.size() - start));
}

void Mp4Writer::Start(int w, int h, const Bytes &header)
{
	width = w;
	height = h;
	data.clear();
	frames.clear();
	ForEachNal(header, [this](const BYTE *nal, DWORD size)
	{
		if ((nal[0] & 31) == 7) sps.assign(nal, nal + size);
		if ((nal[0] & 31) == 8) pps.assign(nal, nal + size);
	});
}

void Mp4Writer::Add(const Bytes &annexB, double timeMs, BOOL key)
{
	size_t before = data.size();
	ForEachNal(annexB, [this](const BYTE *nal, DWORD size)
	{
		int type = nal[0] & 31;
		if (type >= 7 && type <= 9) return;	// SPS and PPS are in the index, the delimiters are useless
		Put32(data, size);
		data.insert(data.end(), nal, nal + size);
	});
	frames.push_back({ (DWORD)(data.size() - before), timeMs, key });
}

static void PutMatrix(Bytes &b)
{
	static const DWORD matrix[9] = { 0x10000, 0, 0, 0, 0x10000, 0, 0, 0, 0x40000000 };
	for (DWORD v : matrix) Put32(b, v);
}

HRESULT Mp4Writer::Save(const wchar_t *path, double endMs) const
{
	if (frames.empty() || sps.size() < 4 || pps.empty()) return E_UNEXPECTED;
	DWORD count = (DWORD)frames.size();
	// Rounded times, so that the rounding errors don't add up
	std::vector<DWORD> durations(count);
	DWORD previous = 0;
	for (DWORD i = 0; i < count; i++)
	{
		DWORD end = (DWORD)((i + 1 < count ? frames[i + 1].time : endMs) - frames[0].time + 0.5);
		durations[i] = end > previous ? end - previous : 1;
		previous += durations[i];
	}
	DWORD duration = previous;

	Bytes b;
	b.reserve(4096);
	{
		Box ftyp(b, "ftyp");
		for (const char *p = "isom"; *p; p++) Put8(b, (BYTE)*p);
		Put32(b, 0x200);
		for (const char *p = "isomiso2avc1mp41"; *p; p++) Put8(b, (BYTE)*p);
	}
	size_t chunkOffset;
	{
		Box moov(b, "moov");
		{
			Box mvhd(b, "mvhd", 0);
			PutZeros(b, 8);
			Put32(b, TIMESCALE);
			Put32(b, duration);
			Put32(b, 0x10000);	// rate
			Put16(b, 0x100);	// volume
			PutZeros(b, 10);
			PutMatrix(b);
			PutZeros(b, 24);
			Put32(b, 2);		// next track
		}
		Box trak(b, "trak");
		{
			Box tkhd(b, "tkhd", 3);
			PutZeros(b, 8);
			Put32(b, 1);
			Put32(b, 0);
			Put32(b, duration);
			PutZeros(b, 16);
			PutMatrix(b);
			Put32(b, (DWORD)width << 16);
			Put32(b, (DWORD)height << 16);
		}
		Box mdia(b, "mdia");
		{
			Box mdhd(b, "mdhd", 0);
			PutZeros(b, 8);
			Put32(b, TIMESCALE);
			Put32(b, duration);
			Put16(b, 0x55C4);	// language: und
			Put16(b, 0);
		}
		{
			Box hdlr(b, "hdlr", 0);
			Put32(b, 0);
			for (const char *p = "vide"; *p; p++) Put8(b, (BYTE)*p);
			PutZeros(b, 13);
		}
		Box minf(b, "minf");
		{
			Box vmhd(b, "vmhd", 1);
			PutZeros(b, 8);
		}
		{
			Box dinf(b, "dinf");
			Box dref(b, "dref", 0);
			Put32(b, 1);
			Box url(b, "url ", 1);
		}
		Box stbl(b, "stbl");
		{
			Box stsd(b, "stsd", 0);
			Put32(b, 1);
			Box avc1(b, "avc1");
			PutZeros(b, 6);
			Put16(b, 1);
			PutZeros(b, 16);
			Put16(b, width);
			Put16(b, height);
			Put32(b, 0x480000);	// 72 dpi
			Put32(b, 0x480000);
			Put32(b, 0);
			Put16(b, 1);
			PutZeros(b, 32);
			Put16(b, 24);
			Put16(b, 0xFFFF);
			{
				Box avcC(b, "avcC");
				Put8(b, 1);
				Put8(b, sps[1]);
				Put8(b, sps[2]);
				Put8(b, sps[3]);
				Put8(b, 0xFF);	// sizes on 4 bytes
				Put8(b, 0xE1);
				Put16(b, (DWORD)sps.size());
				b.insert(b.end(), sps.begin(), sps.end());
				Put8(b, 1);
				Put16(b, (DWORD)pps.size());
				b.insert(b.end(), pps.begin(), pps.end());
				if (sps[1] == 100) { Put8(b, 0xFD); Put8(b, 0xF8); Put8(b, 0xF8); Put8(b, 0); }	// High: 4:2:0, 8 bits
			}
			Box colr(b, "colr");		// BT.709, 16-235: the stream itself doesn't say it
			for (const char *p = "nclx"; *p; p++) Put8(b, (BYTE)*p);
			Put16(b, 1);
			Put16(b, 1);
			Put16(b, 1);
			Put8(b, 0);
		}
		{
			Box stts(b, "stts", 0);
			Put32(b, count);
			for (DWORD d : durations) { Put32(b, 1); Put32(b, d); }
		}
		{
			Box stss(b, "stss", 0);
			DWORD keys = 0;
			for (const Frame &f : frames) if (f.key) keys++;
			Put32(b, keys);
			for (DWORD i = 0; i < count; i++) if (frames[i].key) Put32(b, i + 1);
		}
		{
			Box stsc(b, "stsc", 0);
			Put32(b, 1);
			Put32(b, 1);
			Put32(b, count);
			Put32(b, 1);
		}
		{
			Box stsz(b, "stsz", 0);
			Put32(b, 0);
			Put32(b, count);
			for (const Frame &f : frames) Put32(b, f.size);
		}
		Box stco(b, "stco", 0);
		Put32(b, 1);
		chunkOffset = b.size();
		Put32(b, 0);
	}
	Set32(b, chunkOffset, (DWORD)b.size() + 8);
	Put32(b, (DWORD)data.size() + 8);
	for (const char *p = "mdat"; *p; p++) Put8(b, (BYTE)*p);

	wchar_t temp[MAX_PATH];
	swprintf_s(temp, MAX_PATH, L"%s.tmp", path);
	HANDLE file = CreateFile2(temp, GENERIC_WRITE, 0, CREATE_ALWAYS, nullptr);
	if (file == INVALID_HANDLE_VALUE) return HRESULT_FROM_WIN32(GetLastError());
	DWORD written;
	BOOL ok = WriteFile(file, b.data(), (DWORD)b.size(), &written, NULL) && WriteFile(file, data.data(), (DWORD)data.size(), &written, NULL) && FlushFileBuffers(file);
	HRESULT hr = ok ? S_OK : HRESULT_FROM_WIN32(GetLastError());
	CloseHandle(file);
	if (ok && !MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING)) hr = HRESULT_FROM_WIN32(GetLastError());
	if (FAILED(hr)) DeleteFileW(temp);
	return hr;
}
