// EXIF header of the pictures, from wp81camdump (the camera writes a JPEG with a JFIF header only).

#include "stdafx.h"
#include "Camera.h"

static HRESULT WriteFileData(const wchar_t *path, const void *data, DWORD size)
{
	HANDLE hFile = CreateFile2(path, GENERIC_WRITE, 0, CREATE_ALWAYS, NULL);
	if (hFile == INVALID_HANDLE_VALUE)
	{
		DWORD err = GetLastError();
		printf("CreateFile2(%ls) failed 0x%08lX\n", path, err);
		return HRESULT_FROM_WIN32(err);
	}
	DWORD written = 0;
	BOOL ok = WriteFile(hFile, data, size, &written, NULL);
	DWORD err = GetLastError();
	CloseHandle(hFile);
	if (!ok || written != size)
	{
		printf("WriteFile(%ls) failed 0x%08lX\n", path, err);
		return HRESULT_FROM_WIN32(err);
	}
	return S_OK;
}

// Minimal EXIF (TIFF little-endian) writer
enum { EXIF_SHORT = 3, EXIF_LONG = 4, EXIF_RATIONAL = 5, EXIF_ASCII = 2, EXIF_UNDEFINED = 7 };

struct ExifEntry
{
	WORD tag;
	WORD type;
	DWORD count;
	BYTE data[64];
	DWORD size;
};

struct ExifIfd
{
	ExifEntry entries[24];
	int count = 0;

	ExifEntry *Add(WORD tag, WORD type, DWORD count, const void *data, DWORD size)
	{
		ExifEntry *e = &entries[this->count++];
		e->tag = tag;
		e->type = type;
		e->count = count;
		e->size = size;
		memset(e->data, 0, sizeof(e->data));
		memcpy(e->data, data, size);
		return e;
	}
	void Short(WORD tag, WORD value) { Add(tag, EXIF_SHORT, 1, &value, 2); }
	void Long(WORD tag, DWORD value) { Add(tag, EXIF_LONG, 1, &value, 4); }
	void Rational(WORD tag, DWORD numerator, DWORD denominator)
	{
		DWORD value[2] = { numerator, denominator };
		Add(tag, EXIF_RATIONAL, 1, value, 8);
	}
	void Ascii(WORD tag, const char *text)
	{
		char buffer[64];
		strncpy_s(buffer, sizeof(buffer), text, _TRUNCATE);
		DWORD length = (DWORD)strlen(buffer) + 1;
		Add(tag, EXIF_ASCII, length, buffer, length);
	}
	void Undefined(WORD tag, const char *bytes4) { Add(tag, EXIF_UNDEFINED, 4, bytes4, 4); }

	// The entries must be sorted by tag
	void Sort()
	{
		for (int i = 1; i < count; i++)
		{
			for (int j = i; j > 0 && entries[j - 1].tag > entries[j].tag; j--)
			{
				ExifEntry t = entries[j];
				entries[j] = entries[j - 1];
				entries[j - 1] = t;
			}
		}
	}
	DWORD Size() const
	{
		DWORD size = 2 + 12 * count + 4;
		for (int i = 0; i < count; i++)
		{
			if (entries[i].size > 4) size += (entries[i].size + 1) & ~1u;
		}
		return size;
	}
	// Writes the IFD at the TIFF offset 'offset' (out points to the start of the TIFF header)
	void Write(BYTE *tiff, DWORD offset) const
	{
		BYTE *p = tiff + offset;
		DWORD dataOffset = offset + 2 + 12 * count + 4;
		*(WORD *)p = (WORD)count;
		p += 2;
		for (int i = 0; i < count; i++)
		{
			const ExifEntry &e = entries[i];
			*(WORD *)p = e.tag;
			*(WORD *)(p + 2) = e.type;
			*(DWORD *)(p + 4) = e.count;
			if (e.size <= 4)
			{
				memset(p + 8, 0, 4);
				memcpy(p + 8, e.data, e.size);
			}
			else
			{
				*(DWORD *)(p + 8) = dataOffset;
				memcpy(tiff + dataOffset, e.data, e.size);
				if (e.size & 1) tiff[dataOffset + e.size] = 0;
				dataOffset += (e.size + 1) & ~1u;
			}
			p += 12;
		}
		*(DWORD *)p = 0; // no next IFD
	}
};

static void ReadRegistryString(const wchar_t *key, const wchar_t *value, char *out, size_t outSize, const char *fallback)
{
	strcpy_s(out, outSize, fallback);
	HKEY hKey = NULL;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS) return;
	wchar_t buffer[64] = {};
	DWORD type = 0, size = sizeof(buffer) - sizeof(wchar_t);
	if (RegQueryValueExW(hKey, value, nullptr, &type, (BYTE *)buffer, &size) == ERROR_SUCCESS && type == 1 /* REG_SZ */ &&
		buffer[0])
	{
		WideCharToMultiByte(CP_ACP, 0, buffer, -1, out, (int)outSize, nullptr, nullptr);
	}
	RegCloseKey(hKey);
}

// Builds the APP1 Exif segment (marker included) in 'segment', returns its size
static DWORD BuildExifSegment(BYTE *segment, DWORD capacity, UINT32 width, UINT32 height, INT64 exposure100ns,
	BOOL exposureAuto, UINT32 iso, BOOL isoAuto)
{
	char make[64], model[64], dateTime[20];
	ReadRegistryString(L"System\\Platform\\DeviceTargetingInfo", L"PhoneManufacturer", make, sizeof(make), "Unknown");
	ReadRegistryString(L"System\\Platform\\DeviceTargetingInfo", L"PhoneModelName", model, sizeof(model), "Windows Phone");
	SYSTEMTIME now;
	GetLocalTime(&now);
	sprintf_s(dateTime, sizeof(dateTime), "%04u:%02u:%02u %02u:%02u:%02u", now.wYear, now.wMonth, now.wDay, now.wHour,
		now.wMinute, now.wSecond);

	ExifIfd ifd0, exif;
	ifd0.Ascii(0x010F, make);
	ifd0.Ascii(0x0110, model);
	ifd0.Short(0x0112, 1);       // Orientation: top-left
	ifd0.Rational(0x011A, 72, 1); // XResolution
	ifd0.Rational(0x011B, 72, 1); // YResolution
	ifd0.Short(0x0128, 2);       // ResolutionUnit: inch
	ifd0.Ascii(0x0131, "wp81CamAgent");
	ifd0.Ascii(0x0132, dateTime);
	ifd0.Short(0x0213, 1);       // YCbCrPositioning: centered
	ExifEntry *exifPointer = ifd0.Add(0x8769, EXIF_LONG, 1, "\0\0\0\0", 4);

	if (exposure100ns > 0)
	{
		// 1/N when it is one (within 1%), else 100 ns units
		double n = 10000000.0 / (double)exposure100ns;
		DWORD rounded = (DWORD)(n + 0.5);
		if (n >= 1.0 && rounded > 0 && fabs(n - rounded) / n < 0.01) exif.Rational(0x829A, 1, rounded);
		else exif.Rational(0x829A, (DWORD)exposure100ns, 10000000);
	}
	BOOL manual = !exposureAuto || !isoAuto;
	exif.Short(0x8822, manual ? 1 : 2); // ExposureProgram: manual / normal program
	if (iso > 0)
	{
		exif.Short(0x8827, (WORD)(iso > 65535 ? 65535 : iso)); // ISOSpeedRatings
		exif.Short(0x8830, 3);                                 // SensitivityType: ISO speed
	}
	exif.Undefined(0x9000, "0230"); // ExifVersion
	exif.Ascii(0x9003, dateTime);   // DateTimeOriginal
	exif.Ascii(0x9004, dateTime);   // DateTimeDigitized
	exif.Undefined(0x9101, "\x01\x02\x03\x00"); // ComponentsConfiguration: YCbCr
	exif.Undefined(0xA000, "0100"); // FlashpixVersion
	exif.Short(0xA001, 1);          // ColorSpace: sRGB
	exif.Long(0xA002, width);       // PixelXDimension
	exif.Long(0xA003, height);      // PixelYDimension
	exif.Short(0xA402, manual ? 1 : 0); // ExposureMode: manual / auto
	ifd0.Sort();
	exif.Sort();

	DWORD ifd0Offset = 8;
	DWORD exifOffset = ifd0Offset + ifd0.Size();
	DWORD tiffSize = exifOffset + exif.Size();
	DWORD segmentSize = 4 + 6 + tiffSize; // FFE1 + length + "Exif\0\0" + TIFF
	if (segmentSize > capacity || segmentSize - 2 > 0xFFFF) return 0;
	for (int i = 0; i < ifd0.count; i++)
	{
		if (ifd0.entries[i].tag == 0x8769) memcpy(ifd0.entries[i].data, &exifOffset, 4);
	}
	(void)exifPointer;

	memset(segment, 0, segmentSize);
	segment[0] = 0xFF;
	segment[1] = 0xE1;
	segment[2] = (BYTE)((segmentSize - 2) >> 8);
	segment[3] = (BYTE)((segmentSize - 2) & 0xFF);
	memcpy(segment + 4, "Exif\0\0", 6);
	BYTE *tiff = segment + 10;
	memcpy(tiff, "II\x2A\x00", 4);
	*(DWORD *)(tiff + 4) = ifd0Offset;
	ifd0.Write(tiff, ifd0Offset);
	exif.Write(tiff, exifOffset);
	return segmentSize;
}

// Inserts an EXIF segment in the JPEG written by the camera (which has only a JFIF header):
// SOI, APP1 Exif, then the original segments without the JFIF APP0. Returns the new file size, 0 on failure.
UINT64 AddExifToJpeg(const wchar_t *path, UINT64 fileSize, UINT32 width, UINT32 height, INT64 exposure100ns,
	BOOL exposureAuto, UINT32 iso, BOOL isoAuto)
{
	if (fileSize < 4 || fileSize > 64 * 1024 * 1024) return 0;
	BYTE *jpeg = (BYTE *)malloc((size_t)fileSize);
	if (!jpeg) return 0;
	UINT64 result = 0;
	HANDLE hFile = CreateFile2(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING, NULL);
	DWORD read = 0;
	BOOL ok = hFile != INVALID_HANDLE_VALUE && ReadFile(hFile, jpeg, (DWORD)fileSize, &read, NULL) && read == fileSize;
	if (hFile != INVALID_HANDLE_VALUE) CloseHandle(hFile);
	if (ok && jpeg[0] == 0xFF && jpeg[1] == 0xD8)
	{
		// Skip the JFIF APP0 and an existing Exif APP1 right after SOI
		DWORD rest = 2;
		while (rest + 4 <= fileSize && jpeg[rest] == 0xFF && (jpeg[rest + 1] == 0xE0 || jpeg[rest + 1] == 0xE1))
		{
			rest += 2 + ((DWORD)jpeg[rest + 2] << 8 | jpeg[rest + 3]);
		}
		BYTE segment[2048];
		DWORD segmentSize = BuildExifSegment(segment, sizeof(segment), width, height, exposure100ns, exposureAuto, iso, isoAuto);
		if (segmentSize > 0 && rest < fileSize)
		{
			DWORD newSize = 2 + segmentSize + (DWORD)(fileSize - rest);
			BYTE *out = (BYTE *)malloc(newSize);
			if (out)
			{
				out[0] = 0xFF;
				out[1] = 0xD8;
				memcpy(out + 2, segment, segmentSize);
				memcpy(out + 2 + segmentSize, jpeg + rest, (size_t)(fileSize - rest));
				if (SUCCEEDED(WriteFileData(path, out, newSize))) result = newSize;
				free(out);
			}
		}
	}
	free(jpeg);
	if (result == 0) printf("Warning: cannot add the EXIF information to %ls\n", path);
	return result;
}

