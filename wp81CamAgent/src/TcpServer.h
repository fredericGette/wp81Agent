#pragma once

// TCP server of the live stream: one client at a time, the next one waits in the backlog.
namespace TcpServer
{
	// WSAStartup + listen on 0.0.0.0:<port>
	HRESULT Listen(USHORT port);
	// Waits up to waitMs for a client to connect (it isn't accepted yet). Only a pause when there is no listening socket.
	BOOL Pending(DWORD waitMs);
	// Accepts the pending client. A client sending an HTTP request (VLC, browser...) gets an HTTP response, then MPEG-TS
	// (IsHttp() TRUE); a client sending nothing (ffplay tcp://...) gets the raw H.264 stream.
	// FALSE if it has already left, or asked only for something else than the stream (HEAD, /favicon.ico).
	BOOL Accept(char *peer, size_t peerSize);
	BOOL IsHttp();
	// The accepted client goes to a worker process, which inherits the socket: its value there, then ReleaseClient() here
	// once the worker is started, and Attach() in the worker.
	UINT_PTR ClientHandle();
	void ReleaseClient();
	HRESULT Attach(UINT_PTR socket, BOOL http);
	// Sends all the bytes (blocking). FALSE on error: the client is gone (or reads nothing for 10 s)
	BOOL Send(const BYTE *data, DWORD size);
	BOOL ClientGone();
	UINT64 BytesSent();
	void CloseClient();
	void Close();
}
