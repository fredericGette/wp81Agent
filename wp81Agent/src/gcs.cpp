// GCS client: OAuth 2.0 token of the service account (signed JWT, from wp81GoogleToken) cached 55 min,
// objects through the XML API.

#include "common.h"
#include "gcs.h"
#include "rsa_key.h"
#include "cJSON/cJSON.h"
#include <stdio.h>

static const wchar_t* TOKEN_HOST = L"oauth2.googleapis.com";
static const char* TOKEN_AUD = "https://oauth2.googleapis.com/token";
static const char* SCOPE = "https://www.googleapis.com/auth/devstorage.read_write";
static const wchar_t* STORAGE_HOST = L"storage.googleapis.com";

static std::wstring g_bucket;
static std::string g_email;
static std::string g_pem;
static std::string g_token;
static ULONGLONG g_tokenExpiryTick = 0;
static SRWLOCK g_tokenLock = SRWLOCK_INIT;

bool GcsInit(const std::wstring& bucket, const std::wstring& keyPath)
{
	g_bucket = bucket;
	HANDLE f = CreateFileW(keyPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE)
	{
		Log("GCS: cannot open %S (error %lu)", keyPath.c_str(), GetLastError());
		return false;
	}
	ByteBuffer text;
	char chunk[4096];
	DWORD read;
	while (ReadFile(f, chunk, sizeof(chunk), &read, nullptr) && read > 0) text.Append(chunk, read);
	CloseHandle(f);
	cJSON* key = text.size ? cJSON_Parse(text.data) : nullptr;
	const char* email = key ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(key, "client_email")) : nullptr;
	const char* pem = key ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(key, "private_key")) : nullptr;
	bool ok = email && pem;
	if (ok)
	{
		g_email = email;
		g_pem = pem;
		Log("GCS: bucket %S, service account %s", bucket.c_str(), email);
	}
	else
		Log("GCS: %S is not a service account key", keyPath.c_str());
	cJSON_Delete(key);
	SecureZeroMemory(text.data, text.size);
	return ok;
}

// ─── JWT ──────────────────────────────────────────────────────────────────────
static void AppendBase64Url(std::string& out, const void* data, size_t size)
{
	static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
	const unsigned char* p = (const unsigned char*)data;
	for (size_t i = 0; i < size; i += 3)
	{
		size_t left = size - i;
		unsigned v = (p[i] << 16) | (left > 1 ? p[i + 1] << 8 : 0) | (left > 2 ? p[i + 2] : 0);
		char quad[4] = { ALPHABET[(v >> 18) & 63], ALPHABET[(v >> 12) & 63], ALPHABET[(v >> 6) & 63], ALPHABET[v & 63] };
		out.append(quad, left > 2 ? 4 : left + 1);
	}
}

static bool SignRs256(const std::string& input, std::string& out)
{
	BCRYPT_ALG_HANDLE rsa = nullptr, sha = nullptr;
	BCRYPT_KEY_HANDLE key = nullptr;
	BCRYPT_HASH_HANDLE hash = nullptr;
	UCHAR digest[32];
	UCHAR signature[512];
	ULONG signatureSize = 0;
	char error[128] = "";
	NTSTATUS status = BCryptOpenAlgorithmProvider(&rsa, BCRYPT_RSA_ALGORITHM, nullptr, 0);
	bool ok = BCRYPT_SUCCESS(status) && ImportRsaPrivateKey(rsa, g_pem.c_str(), &key, error, sizeof(error));
	ok = ok && BCRYPT_SUCCESS(status = BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
		BCRYPT_SUCCESS(status = BCryptCreateHash(sha, &hash, nullptr, 0, nullptr, 0, 0)) &&
		BCRYPT_SUCCESS(status = BCryptHashData(hash, (PUCHAR)input.data(), (ULONG)input.size(), 0)) &&
		BCRYPT_SUCCESS(status = BCryptFinishHash(hash, digest, sizeof(digest), 0));
	BCRYPT_PKCS1_PADDING_INFO padding = { BCRYPT_SHA256_ALGORITHM };
	ok = ok && BCRYPT_SUCCESS(status = BCryptSignHash(key, &padding, digest, sizeof(digest), signature, sizeof(signature), &signatureSize, BCRYPT_PAD_PKCS1));
	if (ok) AppendBase64Url(out, signature, signatureSize);
	else Log("GCS: signing failed: %s 0x%08lX", error, status);
	if (hash) BCryptDestroyHash(hash);
	if (sha) BCryptCloseAlgorithmProvider(sha, 0);
	if (key) BCryptDestroyKey(key);
	if (rsa) BCryptCloseAlgorithmProvider(rsa, 0);
	return ok;
}

static std::string UrlEncode(const std::string& s, bool keepSlash)
{
	std::string out;
	char hex[4];
	for (unsigned char c : s)
	{
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~' ||
			(keepSlash && c == '/'))
			out += (char)c;
		else
		{
			_snprintf_s(hex, _TRUNCATE, "%%%02X", c);
			out += hex;
		}
	}
	return out;
}

static std::wstring Wide(const std::string& s)
{
	return std::wstring(s.begin(), s.end());
}

// Learns the server time when it isn't known yet: the JWT must be dated with it.
static void LearnClock()
{
	if (ClockKnown()) return;
	HttpRequestInfo r;
	r.method = L"HEAD";
	r.host = STORAGE_HOST;
	r.path = L"/";
	r.timeoutMs = 15000;
	HttpResult result;
	HttpSend(r, &result);
}

static bool FetchToken()
{
	LearnClock();
	if (!ClockKnown()) return false;	// no network
	__int64 now = ClockNowUnix();
	char claims[512];
	_snprintf_s(claims, _TRUNCATE, "{\"iss\":\"%s\",\"scope\":\"%s\",\"aud\":\"%s\",\"iat\":%lld,\"exp\":%lld}", g_email.c_str(), SCOPE,
		TOKEN_AUD, now - 30, now + 3600 - 30);
	static const char HEADER[] = "{\"alg\":\"RS256\",\"typ\":\"JWT\"}";
	std::string jwt;
	AppendBase64Url(jwt, HEADER, sizeof(HEADER) - 1);
	jwt += '.';
	AppendBase64Url(jwt, claims, strlen(claims));
	std::string signature;
	if (!SignRs256(jwt, signature)) return false;
	jwt += '.' + signature;

	std::string body = "grant_type=urn%3Aietf%3Aparams%3Aoauth%3Agrant-type%3Ajwt-bearer&assertion=" + jwt;
	HttpRequestInfo r;
	r.method = L"POST";
	r.host = TOKEN_HOST;
	r.path = L"/token";
	r.headers = L"Content-Type: application/x-www-form-urlencoded\r\nAccept: application/json\r\n";
	r.body = body.data();
	r.bodySize = (DWORD)body.size();
	HttpResult result;
	if (!HttpSend(r, &result))
	{
		Log("GCS: token request failed: %s (%lu)", HttpErrorText(result.error), result.error);
		return false;
	}
	cJSON* json = result.body.size ? cJSON_Parse(result.body.data) : nullptr;
	const char* token = json ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "access_token")) : nullptr;
	cJSON* expires = json ? cJSON_GetObjectItemCaseSensitive(json, "expires_in") : nullptr;
	bool ok = result.status == 200 && token;
	if (ok)
	{
		g_token = token;
		int lifetime = cJSON_IsNumber(expires) ? (int)expires->valuedouble : 3600;
		int cached = lifetime > 600 ? lifetime - 300 : lifetime / 2;	// 55 min for the usual 1 h
		g_tokenExpiryTick = GetTickCount64() + (ULONGLONG)cached * 1000;
		Log("GCS: new token, valid %d s, cached %d s", lifetime, cached);
	}
	else
		Log("GCS: token refused, HTTP %lu: %.300s", result.status, result.body.size ? result.body.data : "");
	cJSON_Delete(json);
	return ok;
}

bool GcsToken(std::string* token)
{
	AcquireSRWLockExclusive(&g_tokenLock);
	bool ok = (!g_token.empty() && GetTickCount64() < g_tokenExpiryTick) || FetchToken();
	if (ok && token) *token = g_token;
	ReleaseSRWLockExclusive(&g_tokenLock);
	return ok;
}

static void ForgetToken()
{
	AcquireSRWLockExclusive(&g_tokenLock);
	g_token.clear();
	ReleaseSRWLockExclusive(&g_tokenLock);
}

static DWORD Send(HttpRequestInfo& r, const std::string& object, const std::wstring& extraHeaders, HttpResult* result)
{
	for (int attempt = 0; attempt < 2; attempt++)
	{
		std::string token;
		if (!GcsToken(&token))
		{
			result->status = 0;
			if (!result->error) result->error = ERROR_NOT_AUTHENTICATED;
			return 0;
		}
		r.host = STORAGE_HOST;
		r.path = L"/" + g_bucket + L"/" + Wide(UrlEncode(object, true));
		r.headers = L"Authorization: Bearer " + Wide(token) + L"\r\n" + extraHeaders;
		HttpSend(r, result);
		if (result->status != 401) break;
		ForgetToken();	// expired or revoked: one more try with a new token
		result->body.size = 0;
	}
	return result->status;
}

DWORD GcsGet(const std::string& object, HttpResult* result)
{
	HttpRequestInfo r;
	r.method = L"GET";
	return Send(r, object, L"", result);
}

DWORD GcsGetToFile(const std::string& object, HANDLE file, HttpResult* result)
{
	HttpRequestInfo r;
	r.method = L"GET";
	r.outFile = file;
	r.timeoutMs = 120000;
	return Send(r, object, L"", result);
}

DWORD GcsPut(const std::string& object, const void* data, DWORD size, const char* contentType, HttpResult* result)
{
	HttpRequestInfo r;
	r.method = L"PUT";
	r.body = data;
	r.bodySize = size;
	return Send(r, object, L"Content-Type: " + Wide(contentType) + L"\r\n", result);
}

DWORD GcsPutFile(const std::string& object, HANDLE file, DWORD size, const char* contentType, HttpResult* result)
{
	HttpRequestInfo r;
	r.method = L"PUT";
	r.bodyFile = file;
	r.bodySize = size;
	r.timeoutMs = 120000;
	// The file is read again from the start on the retry with a new token.
	SetFilePointer(file, 0, nullptr, FILE_BEGIN);
	return Send(r, object, L"Content-Type: " + Wide(contentType) + L"\r\n", result);
}

DWORD GcsDelete(const std::string& object, const std::string& generation, HttpResult* result)
{
	HttpRequestInfo r;
	r.method = L"DELETE";
	std::wstring headers;
	if (!generation.empty()) headers = L"x-goog-if-generation-match: " + Wide(generation) + L"\r\n";
	return Send(r, object, headers, result);
}
