// TCP server of the live stream, from wp81vidcam.

#include "stdafx.h"
#include "TcpServer.h"

static SOCKET listenSocket = INVALID_SOCKET;
static SOCKET clientSocket = INVALID_SOCKET;
static volatile LONG clientGone = 0;
static UINT64 bytesSent = 0;
static SRWLOCK sendLock = SRWLOCK_INIT;
static BOOL started = FALSE;
static BOOL httpClient = FALSE;

static const DWORD SEND_TIMEOUT_MS = 10000;

static BOOL WaitReadable(SOCKET s, DWORD ms)
{
	fd_set readSet;
	FD_ZERO(&readSet);
	FD_SET(s, &readSet);
	timeval tv = { (long)(ms / 1000), (long)(ms % 1000) * 1000 };
	return select(0, &readSet, nullptr, nullptr, &tv) > 0;
}

// HTTP clients send their request at once; raw clients (ffplay tcp://, nc) send nothing.
// Waits up to 500 ms for "GET "/"HEAD", reads the request up to the empty line, answers with the headers of an endless
// MPEG-TS stream. Returns FALSE when there is nothing to stream.
static BOOL ReadRequest(SOCKET s)
{
	char request[4096];
	int used = 0;
	httpClient = FALSE;
	DWORD start = GetTickCount();
	DWORD timeout = 500;
	while (used < (int)sizeof(request) - 1)
	{
		DWORD elapsed = GetTickCount() - start;
		if (elapsed >= timeout || !WaitReadable(s, timeout - elapsed)) break;
		int n = recv(s, request + used, sizeof(request) - 1 - used, 0);
		if (n <= 0) return FALSE;	// left
		used += n;
		request[used] = 0;
		if (used >= 4 && strncmp(request, "GET ", 4) != 0 && strncmp(request, "HEAD", 4) != 0) return TRUE;
		if (strstr(request, "\r\n\r\n") || strstr(request, "\n\n")) break;
		timeout = 2000; // the rest of the request
	}
	if (used < 4) return TRUE;

	httpClient = TRUE;
	if (verbose) printf("HTTP request: %.*s\n", (int)strcspn(request, "\r\n"), request);
	if (strncmp(request, "GET /favicon", 12) == 0)
	{
		static const char notFound[] = "HTTP/1.0 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
		send(s, notFound, sizeof(notFound) - 1, 0);
		return FALSE;
	}
	static const char response[] =
		"HTTP/1.0 200 OK\r\n"
		"Content-Type: video/mp2t\r\n"
		"Cache-Control: no-cache\r\n"
		"Connection: close\r\n"
		"\r\n";
	send(s, response, sizeof(response) - 1, 0);
	return request[0] == 'G';
}

HRESULT TcpServer::Listen(USHORT port)
{
	WSADATA wsa;
	int err = WSAStartup(MAKEWORD(2, 2), &wsa);
	if (err != 0)
	{
		printf("WSAStartup failed %d\n", err);
		return HRESULT_FROM_WIN32(err);
	}
	started = TRUE;

	sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_ANY);
	addr.sin_port = htons(port);
	listenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (listenSocket != INVALID_SOCKET) SetHandleInformation((HANDLE)listenSocket, 1 /* INHERIT */, 0);
	BOOL reuse = TRUE;
	if (listenSocket != INVALID_SOCKET) setsockopt(listenSocket, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
	if (listenSocket == INVALID_SOCKET || bind(listenSocket, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(listenSocket, 1) != 0)
	{
		err = WSAGetLastError();
		printf("Cannot listen on TCP port %u, error %d\n", port, err);
		Close();
		return HRESULT_FROM_WIN32(err);
	}
	return S_OK;
}

BOOL TcpServer::Pending(DWORD waitMs)
{
	if (listenSocket != INVALID_SOCKET) return WaitReadable(listenSocket, waitMs);
	Sleep(waitMs);
	return FALSE;
}

BOOL TcpServer::Accept(char *peer, size_t peerSize)
{
	sockaddr_in addr = {};
	int addrSize = sizeof(addr);
	SOCKET s = accept(listenSocket, (sockaddr *)&addr, &addrSize);
	if (s == INVALID_SOCKET) return FALSE;
	const BYTE *a = (const BYTE *)&addr.sin_addr;
	sprintf_s(peer, peerSize, "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
	BOOL noDelay = TRUE;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&noDelay, sizeof(noDelay));
	// A client that vanished or is paused must not hold the camera
	DWORD timeout = SEND_TIMEOUT_MS;
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout));
	if (!ReadRequest(s))
	{
		shutdown(s, SD_SEND);
		closesocket(s);
		return FALSE;
	}
	SetHandleInformation((HANDLE)s, 1 /* INHERIT */, 1);
	clientSocket = s;
	bytesSent = 0;
	clientGone = 0;
	return TRUE;
}

BOOL TcpServer::Send(const BYTE *data, DWORD size)
{
	AcquireSRWLockExclusive(&sendLock);
	BOOL ok = !clientGone && clientSocket != INVALID_SOCKET;
	while (ok && size > 0)
	{
		int n = send(clientSocket, (const char *)data, size > 0x10000 ? 0x10000 : (int)size, 0);
		if (n <= 0)
		{
			if (verbose) printf("The client disconnected (send error %d)\n", WSAGetLastError());
			InterlockedExchange(&clientGone, 1);
			ok = FALSE;
			break;
		}
		data += n;
		size -= (DWORD)n;
		bytesSent += (UINT64)n;
	}
	ReleaseSRWLockExclusive(&sendLock);
	return ok;
}

BOOL TcpServer::IsHttp() { return httpClient; }
UINT_PTR TcpServer::ClientHandle() { return (UINT_PTR)clientSocket; }

// Only this process's handle: no shutdown, the connection goes on in the worker
void TcpServer::ReleaseClient()
{
	closesocket(clientSocket);
	clientSocket = INVALID_SOCKET;
}

HRESULT TcpServer::Attach(UINT_PTR socket, BOOL http)
{
	WSADATA wsa;
	int err = WSAStartup(MAKEWORD(2, 2), &wsa);
	if (err != 0) return HRESULT_FROM_WIN32(err);
	started = TRUE;
	clientSocket = (SOCKET)socket;
	httpClient = http;
	return S_OK;
}

BOOL TcpServer::ClientGone() { return clientGone != 0; }
UINT64 TcpServer::BytesSent() { return bytesSent; }

void TcpServer::CloseClient()
{
	AcquireSRWLockExclusive(&sendLock);
	if (clientSocket != INVALID_SOCKET)
	{
		shutdown(clientSocket, SD_SEND);
		closesocket(clientSocket);
		clientSocket = INVALID_SOCKET;
	}
	ReleaseSRWLockExclusive(&sendLock);
}

void TcpServer::Close()
{
	if (!started) return;
	CloseClient();
	if (listenSocket != INVALID_SOCKET) closesocket(listenSocket);
	listenSocket = INVALID_SOCKET;
	WSACleanup();
	started = FALSE;
}
