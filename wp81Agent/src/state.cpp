// Configuration (registry Parameters) and state.json.

#include "agent.h"
#include <stdio.h>

static const wchar_t* STATE_PATH = AGENT_DIR L"\\state.json";
static const wchar_t* STATE_TMP = AGENT_DIR L"\\state.json.tmp";

Config g_cfg;
State g_state;

// ─── Configuration ────────────────────────────────────────────────────────────
void ReadConfig()
{
	std::wstring text;
	if (RegGetString(L"Id", text)) g_cfg.id.assign(text.begin(), text.end());
	if (RegGetString(L"Bucket", text) && !text.empty()) g_cfg.bucket = text;
	if (RegGetString(L"KeyPath", text) && !text.empty()) g_cfg.keyPath = text;
	if (RegGetString(L"Powertool", text) && !text.empty()) g_cfg.powertool = text;
	if (RegGetString(L"MarketTime", text))
	{
		unsigned h, m;
		if (swscanf_s(text.c_str(), L"%u:%u", &h, &m) == 2 && h < 24 && m < 60) g_cfg.marketMinute = h * 60 + m;
		else Log("Config: MarketTime \"%S\" is not HH:MM, ignored", text.c_str());
	}
	DWORD v;
	if (RegGetDword(L"PollSec", v) && v >= 10) g_cfg.pollSec = v;
	if (RegGetDword(L"CameraPort", v) && v <= 65535) g_cfg.cameraPort = v;
	if (RegGetDword(L"CameraMinBattery", v)) g_cfg.cameraMinBattery = v;
	if (RegGetDword(L"DebugTimeScale", v) && v >= 1) g_cfg.timeScale = v;
	if (RegGetDword(L"DebugMarketWeekend", v)) g_cfg.marketWeekend = v != 0;
}

DWORD Scaled(DWORD seconds)
{
	DWORD s = seconds / g_cfg.timeScale;
	return s < 30 ? 30 : s;
}

DWORD WakeWindowSec()
{
	DWORD s = Scaled(600);
	return s < 90 ? 90 : s;	// (scaled for tests: a few polls, and time to reach the phone over SSH)
}

// ─── State ────────────────────────────────────────────────────────────────────
static bool ReadFileText(const wchar_t* path, std::string& text)
{
	HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
	if (f == INVALID_HANDLE_VALUE) return false;
	char chunk[4096];
	DWORD read;
	while (ReadFile(f, chunk, sizeof(chunk), &read, nullptr) && read > 0) text.append(chunk, read);
	CloseHandle(f);
	return true;
}

static cJSON* DuplicateObject(const cJSON* json, const char* name)
{
	cJSON* item = cJSON_GetObjectItemCaseSensitive(json, name);
	return cJSON_IsObject(item) ? cJSON_Duplicate(item, true) : nullptr;
}

static void ReadText(const cJSON* json, const char* name, std::string& value)
{
	const char* s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, name));
	if (s) value = s;
}

static void ReadNumber(const cJSON* json, const char* name, DWORD& value)
{
	cJSON* n = cJSON_GetObjectItemCaseSensitive(json, name);
	if (cJSON_IsNumber(n)) value = (DWORD)n->valuedouble;
}

void LoadState()
{
	std::string text;
	if (!ReadFileText(STATE_PATH, text)) return;
	cJSON* json = cJSON_Parse(text.c_str());
	if (!json)
	{
		Log("State: state.json unreadable, starting idle");
		return;
	}
	g_state.command = DuplicateObject(json, "command");
	g_state.lastExit = DuplicateObject(json, "lastExit");
	g_state.lastInstall = DuplicateObject(json, "lastInstall");
	ReadNumber(json, "offlineStep", g_state.offlineStep);
	ReadNumber(json, "lastSuccessRtc", g_state.lastSuccessRtc);
	ReadNumber(json, "beaconRtc", g_state.beaconRtc);
	ReadText(json, "marketDone", g_state.marketDone);
	ReadText(json, "status", g_state.status);
	ReadText(json, "error", g_state.error);
	cJSON_Delete(json);
}

void SaveState()
{
	cJSON* json = cJSON_CreateObject();
	cJSON_AddItemToObject(json, "command", g_state.command ? cJSON_Duplicate(g_state.command, true) : cJSON_CreateNull());
	if (g_state.lastExit) cJSON_AddItemToObject(json, "lastExit", cJSON_Duplicate(g_state.lastExit, true));
	if (g_state.lastInstall) cJSON_AddItemToObject(json, "lastInstall", cJSON_Duplicate(g_state.lastInstall, true));
	cJSON_AddNumberToObject(json, "offlineStep", g_state.offlineStep);
	cJSON_AddNumberToObject(json, "lastSuccessRtc", g_state.lastSuccessRtc);
	if (g_state.beaconRtc) cJSON_AddNumberToObject(json, "beaconRtc", g_state.beaconRtc);
	if (!g_state.marketDone.empty()) cJSON_AddStringToObject(json, "marketDone", g_state.marketDone.c_str());
	cJSON_AddStringToObject(json, "status", g_state.status.c_str());
	if (g_state.error.empty()) cJSON_AddNullToObject(json, "error");
	else cJSON_AddStringToObject(json, "error", g_state.error.c_str());
	char* text = cJSON_Print(json);
	cJSON_Delete(json);
	// Written to a temporary file then renamed: a power off during the write keeps the previous state.
	HANDLE f = CreateFileW(STATE_TMP, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (f != INVALID_HANDLE_VALUE)
	{
		DWORD written;
		WriteFile(f, text, (DWORD)strlen(text), &written, nullptr);
		FlushFileBuffers(f);
		CloseHandle(f);
		if (!MoveFileExW(STATE_TMP, STATE_PATH, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
			Log("State: rename error %lu", GetLastError());
	}
	else
		Log("State: write error %lu", GetLastError());
	cJSON_free(text);
}

void SetStatus(const char* status, const std::string& error)
{
	if (g_state.status != status || g_state.error != error) Log("Status: %s%s%s", status, error.empty() ? "" : ": ", error.c_str());
	g_state.status = status;
	g_state.error = error;
}

void SetActiveCommand(cJSON* command)
{
	cJSON_Delete(g_state.command);
	g_state.command = command;
	cJSON_Delete(g_state.lastExit);	// it belonged to the previous command
	g_state.lastExit = nullptr;
}
