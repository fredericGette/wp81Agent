#pragma once

#include "http.h"

// Google Cloud Storage (XML API, storage.googleapis.com/<bucket>/<object>) with a service account token.
// Every call returns the HTTP status, or 0 when no response was received (network error, see HttpResult::error).
bool GcsInit(const std::wstring& bucket, const std::wstring& keyPath);
DWORD GcsGet(const std::string& object, HttpResult* result);
DWORD GcsGetToFile(const std::string& object, HANDLE file, HttpResult* result);
DWORD GcsPut(const std::string& object, const void* data, DWORD size, const char* contentType, HttpResult* result);
DWORD GcsPutFile(const std::string& object, HANDLE file, DWORD size, const char* contentType, HttpResult* result);
// generation: deletes only that generation of the object (empty: any).
DWORD GcsDelete(const std::string& object, const std::string& generation, HttpResult* result);
// Gets a token now (or uses the cached one). For tests.
bool GcsToken(std::string* token);
