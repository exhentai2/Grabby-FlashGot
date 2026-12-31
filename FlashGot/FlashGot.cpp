/***** BEGIN LICENSE BLOCK *****
    FlashGot - a Firefox extension for external download managers integration
    Copyright (C) 2004-2013 Giorgio Maone - g.maone@informaction.com
    
    contributors:
    Max Velasques (wxDownload Fast support)
    Zhang Ji (BitComet support)
    YuanHongYe (new Thunder support)

    
    This program is free software; you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation; either version 2 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program; if not, write to the Free Software
    Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA

***** END LICENSE BLOCK *****/

#include "stdafx.h"
#include "FlashGot.h"
#include "base64.hpp"
#include <sstream>
#include <winsock.h>
#include <oleauto.h>
#include <tlhelp32.h>
#include <servprov.h>
#include <shlguid.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <shldisp.h>
#include <string.h>
#include <wchar.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "uuid.lib")

using namespace std;
using namespace ggicci;
using namespace base64;

FGCOMGuard *FGCOMGuard::instance = NULL;
int FGCOMGuard::refCount = 0;


#define BUF_SIZE 16384

char g_buf[BUF_SIZE];
wchar_t g_wbuf[BUF_SIZE];

static std::wstring fgTrim(const std::wstring &value)
{
	size_t first = value.find_first_not_of(L" \t\r\n");
	if(first == std::wstring::npos) return L"";

	size_t last = value.find_last_not_of(L" \t\r\n");
	return value.substr(first, last - first + 1);
}

static bool fgReadFileBytes(const std::wstring &path, std::string *data)
{
	HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if(file == INVALID_HANDLE_VALUE) return false;

	data->clear();
	char buffer[4096];
	DWORD bytesRead = 0;
	while(ReadFile(file, buffer, sizeof(buffer), &bytesRead, NULL) && bytesRead > 0)
	{
		data->append(buffer, bytesRead);
	}
	CloseHandle(file);
	return true;
}

static std::wstring fgDecodeText(const std::string &bytes)
{
	if(bytes.size() >= 2 &&
		static_cast<unsigned char>(bytes[0]) == 0xff &&
		static_cast<unsigned char>(bytes[1]) == 0xfe)
	{
		size_t characters = (bytes.size() - 2) / sizeof(wchar_t);
		std::wstring result(characters, L'\0');
		if(characters)
		{
			memcpy(&result[0], bytes.data() + 2, characters * sizeof(wchar_t));
		}
		return result;
	}

	size_t offset = 0;
	if(bytes.size() >= 3 &&
		static_cast<unsigned char>(bytes[0]) == 0xef &&
		static_cast<unsigned char>(bytes[1]) == 0xbb &&
		static_cast<unsigned char>(bytes[2]) == 0xbf)
	{
		offset = 3;
	}

	const char *start = bytes.data() + offset;
	int size = static_cast<int>(bytes.size() - offset);
	if(size <= 0) return L"";

	int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, start, size, NULL, 0);
	UINT codePage = CP_UTF8;
	if(length <= 0)
	{
		codePage = CP_ACP;
		length = MultiByteToWideChar(codePage, 0, start, size, NULL, 0);
		if(length <= 0) return L"";
	}

	std::wstring result(length, L'\0');
	MultiByteToWideChar(codePage, codePage == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0,
		start, size, &result[0], length);
	return result;
}

std::wstring getConfiguredDownloaderPath(const char *displayName)
{
	if(!displayName || !*displayName) return L"";

	wchar_t modulePath[MAX_PATH];
	DWORD length = GetModuleFileNameW(NULL, modulePath, MAX_PATH);
	if(length == 0 || length >= MAX_PATH) return L"";

	std::wstring configPath(modulePath, length);
	size_t separator = configPath.find_last_of(L"\\/");
	if(separator == std::wstring::npos) return L"";
	configPath = configPath.substr(0, separator + 1) + L"FlashGot.ini";

	std::string bytes;
	if(!fgReadFileBytes(configPath, &bytes)) return L"";
	std::wstring text = fgDecodeText(bytes);
	std::wstring targetName = utf8::widen(displayName);

	bool inSection = false;
	size_t position = 0;
	while(position < text.size())
	{
		size_t lineEnd = text.find_first_of(L"\r\n", position);
		std::wstring line = (lineEnd == std::wstring::npos)
			? text.substr(position)
			: text.substr(position, lineEnd - position);
		if(lineEnd == std::wstring::npos)
		{
			position = text.size();
		}
		else
		{
			position = lineEnd + 1;
			if(text[lineEnd] == L'\r' && position < text.size() && text[position] == L'\n')
			{
				position++;
			}
		}

		std::wstring trimmed = fgTrim(line);
		if(trimmed.empty() || trimmed[0] == L';' || trimmed[0] == L'#') continue;

		if(trimmed[0] == L'[')
		{
			size_t close = trimmed.find(L']');
			if(close != std::wstring::npos)
			{
				std::wstring section = fgTrim(trimmed.substr(1, close - 1));
				inSection = (_wcsicmp(section.c_str(), L"Downloaders") == 0);
			}
			continue;
		}
		if(!inSection) continue;

		size_t equals = trimmed.find(L'=');
		if(equals == std::wstring::npos) continue;

		std::wstring key = fgTrim(trimmed.substr(0, equals));
		std::wstring value = fgTrim(trimmed.substr(equals + 1));
		if(value.size() >= 2 &&
			((value[0] == L'"' && value[value.size() - 1] == L'"') ||
			 (value[0] == L'\'' && value[value.size() - 1] == L'\'')))
		{
			value = fgTrim(value.substr(1, value.size() - 2));
		}
		if(!value.empty() && _wcsicmp(key.c_str(), targetName.c_str()) == 0)
		{
			return value;
		}
	}
	return L"";
}


// ---------------------------------------------------------------------------
// Launching downloaders at the shell's integrity level
//
// Firefox lowers itself to medium integrity on startup, while Explorer (and
// therefore the taskbar) can run at a higher level (for example with the
// built-in Administrator account and UAC enabled).  Processes created with
// ShellExecuteExW inherit the caller's lower level, and UIPI then blocks their
// Shell_NotifyIcon calls (tray icon never appears) and window messages to
// higher-level windows.  When such a mismatch is detected, the downloaders are
// started through the shell's own Shell.Application object instead, which runs
// them with Explorer's integrity level - just like double-clicking the
// executable.  On machines where the levels already match nothing changes.
// ---------------------------------------------------------------------------

#ifndef FG_PROCESS_QUERY_LIMITED_INFORMATION
#define FG_PROCESS_QUERY_LIMITED_INFORMATION 0x1000
#endif

struct FgTokenMandatoryLabel
{
	SID_AND_ATTRIBUTES Label;
};

static DWORD fgProcessIntegrityRid(HANDLE process)
{
	HANDLE token = NULL;
	if(!OpenProcessToken(process, TOKEN_QUERY, &token)) return 0;

	const TOKEN_INFORMATION_CLASS integrityClass = static_cast<TOKEN_INFORMATION_CLASS>(25);
	DWORD rid = 0;
	DWORD size = 0;
	GetTokenInformation(token, integrityClass, NULL, 0, &size);
	if(size > 0)
	{
		std::vector<unsigned char> buffer(size);
		if(GetTokenInformation(token, integrityClass, &buffer[0], size, &size))
		{
			FgTokenMandatoryLabel *label = reinterpret_cast<FgTokenMandatoryLabel *>(&buffer[0]);
			PSID sid = label->Label.Sid;
			PUCHAR count = sid ? GetSidSubAuthorityCount(sid) : NULL;
			if(count && *count > 0)
			{
				PDWORD sub = GetSidSubAuthority(sid, static_cast<DWORD>(*count - 1));
				if(sub) rid = *sub;
			}
		}
	}
	CloseHandle(token);
	return rid;
}

static DWORD fgShellIntegrityRid()
{
	HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
	if(!tray) return 0;
	DWORD pid = 0;
	GetWindowThreadProcessId(tray, &pid);
	if(!pid) return 0;
	HANDLE process = OpenProcess(FG_PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
	if(!process) return 0;
	DWORD rid = fgProcessIntegrityRid(process);
	CloseHandle(process);
	return rid;
}

static bool fgNeedsShellLaunch()
{
	static int cached = -1;
	if(cached < 0)
	{
		DWORD own = fgProcessIntegrityRid(GetCurrentProcess());
		DWORD shell = fgShellIntegrityRid();
		cached = (own != 0 && shell != 0 && own < shell) ? 1 : 0;
	}
	return cached == 1;
}

#ifndef SVGIO_BACKGROUND
#define SVGIO_BACKGROUND 0
#endif

// Runs ShellExecute on the desktop's IShellDispatch2, i.e. inside Explorer,
// so the launched process inherits Explorer's integrity level.  Creating
// "Shell.Application" directly would instantiate the dispatch object in this
// process and keep our own (lower) level, hence the walk through ShellWindows.
static bool fgShellLaunch(const std::wstring &executable, const std::wstring &arguments,
	int showCommand)
{
	HRESULT initialized = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	bool uninitialize = SUCCEEDED(initialized);
	bool launched = false;

	CComPtr<IShellWindows> windows;
	if(SUCCEEDED(windows.CoCreateInstance(CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER)))
	{
		VARIANT location;
		VariantInit(&location);
		location.vt = VT_I4;
		location.lVal = CSIDL_DESKTOP;
		VARIANT root;
		VariantInit(&root);
		long windowHandle = 0;
		CComPtr<IDispatch> desktop;
		if(SUCCEEDED(windows->FindWindowSW(&location, &root, SWC_DESKTOP, &windowHandle,
			SWFO_NEEDDISPATCH, &desktop)) && desktop)
		{
			CComPtr<IServiceProvider> provider;
			if(SUCCEEDED(desktop->QueryInterface(IID_IServiceProvider,
				reinterpret_cast<void **>(&provider))) && provider)
			{
				CComPtr<IShellBrowser> browser;
				if(SUCCEEDED(provider->QueryService(SID_STopLevelBrowser, IID_IShellBrowser,
					reinterpret_cast<void **>(&browser))) && browser)
				{
					CComPtr<IShellView> view;
					if(SUCCEEDED(browser->QueryActiveShellView(&view)) && view)
					{
						CComPtr<IDispatch> background;
						if(SUCCEEDED(view->GetItemObject(SVGIO_BACKGROUND, IID_IDispatch,
							reinterpret_cast<void **>(&background))) && background)
						{
							CComPtr<IShellFolderViewDual> folderView;
							if(SUCCEEDED(background->QueryInterface(IID_IShellFolderViewDual,
								reinterpret_cast<void **>(&folderView))) && folderView)
							{
								CComPtr<IDispatch> application;
								if(SUCCEEDED(folderView->get_Application(&application)) && application)
								{
									CComPtr<IShellDispatch2> dispatch;
									if(SUCCEEDED(application->QueryInterface(IID_IShellDispatch2,
										reinterpret_cast<void **>(&dispatch))) && dispatch)
									{
										std::wstring directory;
										size_t separator = executable.find_last_of(L"\\/");
										if(separator != std::wstring::npos)
										{
											directory = executable.substr(0, separator);
										}

										BSTR file = SysAllocString(executable.c_str());
										BSTR argsText = SysAllocString(arguments.c_str());
										BSTR directoryText = SysAllocString(directory.c_str());
										BSTR operation = SysAllocString(L"open");

										VARIANT vArgs;
										VariantInit(&vArgs);
										vArgs.vt = VT_BSTR;
										vArgs.bstrVal = argsText;
										VARIANT vDir;
										VariantInit(&vDir);
										vDir.vt = VT_BSTR;
										vDir.bstrVal = directoryText;
										VARIANT vOperation;
										VariantInit(&vOperation);
										vOperation.vt = VT_BSTR;
										vOperation.bstrVal = operation;
										VARIANT vShow;
										VariantInit(&vShow);
										vShow.vt = VT_I4;
										vShow.lVal = showCommand;

										if(SUCCEEDED(dispatch->ShellExecute(file, vArgs, vDir,
											vOperation, vShow)))
										{
											launched = true;
										}

										SysFreeString(file);
										SysFreeString(argsText);
										SysFreeString(directoryText);
										SysFreeString(operation);
									}
								}
							}
						}
					}
				}
			}
		}
	}

	if(uninitialize) CoUninitialize();
	return launched;
}

static bool fgProcessRunning(const wchar_t *executableName)
{
	HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if(snapshot == INVALID_HANDLE_VALUE) return false;

	bool found = false;
	PROCESSENTRY32W entry;
	ZeroMemory(&entry, sizeof(entry));
	entry.dwSize = sizeof(entry);
	if(Process32FirstW(snapshot, &entry))
	{
		do
		{
			if(_wcsicmp(entry.szExeFile, executableName) == 0)
			{
				found = true;
				break;
			}
		}
		while(Process32NextW(snapshot, &entry));
	}
	CloseHandle(snapshot);
	return found;
}


// Run a command line, capture its combined stdout/stderr, and wait (up to
// timeoutMs) for it to exit. Shared by the CLI-based download manager adapters.
static bool fgRunAndCapture(const std::wstring &executable, const std::wstring &arguments,
	DWORD timeoutMs, std::string *output, DWORD *exitCode, bool *timedOut)
{
	output->clear();
	*exitCode = static_cast<DWORD>(-1);
	*timedOut = false;

	SECURITY_ATTRIBUTES security;
	ZeroMemory(&security, sizeof(security));
	security.nLength = sizeof(security);
	security.bInheritHandle = TRUE;

	HANDLE outputRead = INVALID_HANDLE_VALUE;
	HANDLE outputWrite = INVALID_HANDLE_VALUE;
	if(!CreatePipe(&outputRead, &outputWrite, &security, 0)) return false;
	if(!SetHandleInformation(outputRead, HANDLE_FLAG_INHERIT, 0))
	{
		CloseHandle(outputRead);
		CloseHandle(outputWrite);
		return false;
	}

	HANDLE nullInput = CreateFileW(L"NUL", GENERIC_READ,
		FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, NULL);
	if(nullInput == INVALID_HANDLE_VALUE)
	{
		CloseHandle(outputRead);
		CloseHandle(outputWrite);
		return false;
	}

	STARTUPINFOW startupInfo;
	PROCESS_INFORMATION processInfo;
	ZeroMemory(&startupInfo, sizeof(startupInfo));
	ZeroMemory(&processInfo, sizeof(processInfo));
	startupInfo.cb = sizeof(startupInfo);
	startupInfo.dwFlags = STARTF_USESTDHANDLES;
	startupInfo.hStdInput = nullInput;
	startupInfo.hStdOutput = outputWrite;
	startupInfo.hStdError = outputWrite;

	// Browsers pass the calling origin as argv[1]; an empty argv makes the
	// host print its help text instead of relaying, so pass a fake one.
	std::wstring commandLine = L"\"" + executable + L"\" " + arguments;
	std::vector<wchar_t> command(commandLine.begin(), commandLine.end());
	command.push_back(L'\0');

	BOOL created = CreateProcessW(NULL, &command[0], NULL, NULL, TRUE,
		CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, NULL, NULL,
		&startupInfo, &processInfo);
	CloseHandle(nullInput);
	CloseHandle(outputWrite);
	if(!created)
	{
		CloseHandle(outputRead);
		return false;
	}

	DWORD startTick = GetTickCount();
	bool finished = false;
	char buffer[2048];
	for(;;)
	{
		DWORD available = 0;
		while(PeekNamedPipe(outputRead, NULL, 0, NULL, &available, NULL) && available > 0)
		{
			DWORD bytesRead = 0;
			DWORD requested = min<DWORD>(available, sizeof(buffer));
			if(!ReadFile(outputRead, buffer, requested, &bytesRead, NULL) || bytesRead == 0)
			{
				break;
			}
			output->append(buffer, bytesRead);
		}

		if(WaitForSingleObject(processInfo.hProcess, 0) == WAIT_OBJECT_0)
		{
			finished = true;
			for(;;)
			{
				DWORD available = 0;
				if(!PeekNamedPipe(outputRead, NULL, 0, NULL, &available, NULL) || available == 0) break;
				DWORD bytesRead = 0;
				DWORD requested = min<DWORD>(available, sizeof(buffer));
				if(!ReadFile(outputRead, buffer, requested, &bytesRead, NULL) || bytesRead == 0) break;
				output->append(buffer, bytesRead);
			}
			break;
		}
		if(GetTickCount() - startTick >= timeoutMs)
		{
			TerminateProcess(processInfo.hProcess, 1);
			WaitForSingleObject(processInfo.hProcess, 1000);
			*timedOut = true;
			break;
		}
		Sleep(25);
	}

	DWORD code = 0;
	if(GetExitCodeProcess(processInfo.hProcess, &code)) *exitCode = code;
	CloseHandle(outputRead);
	CloseHandle(processInfo.hThread);
	CloseHandle(processInfo.hProcess);
	return finished;
}

// ---------------------------------------------------------------------------
// FluxDown Native Messaging (fluxdown_nmh.exe). The host relays framed JSON
// (4-byte little-endian length + UTF-8 payload) between stdin/stdout and the
// FluxDown app's IPC pipe, launching the app itself when it is not running.
// Going through it needs none of the API service switches and works for
// portable copies; external captures land in the app's confirm dialog unless
// its "免打扰下载" preference is enabled.

static bool fgWriteFrame(HANDLE file, const std::string &payload)
{
	unsigned char header[4];
	header[0] = (unsigned char)(payload.size() & 0xff);
	header[1] = (unsigned char)((payload.size() >> 8) & 0xff);
	header[2] = (unsigned char)((payload.size() >> 16) & 0xff);
	header[3] = (unsigned char)((payload.size() >> 24) & 0xff);
	DWORD written = 0;
	if(!WriteFile(file, header, sizeof(header), &written, NULL) || written != sizeof(header))
	{
		return false;
	}
	return WriteFile(file, payload.data(), (DWORD)payload.size(), &written, NULL) &&
		written == payload.size();
}

// Read one frame from a pipe, giving up once deadlineTick (an absolute
// GetTickCount() value) has passed.
static bool fgReadFrame(HANDLE pipe, unsigned long deadlineTick, std::string *payload)
{
	payload->clear();
	std::string buffer;
	size_t needed = 4;
	while(buffer.size() < needed)
	{
		if((int)(GetTickCount() - deadlineTick) >= 0) return false;

		DWORD available = 0;
		if(!PeekNamedPipe(pipe, NULL, 0, NULL, &available, NULL)) return false;
		if(available == 0)
		{
			Sleep(20);
			continue;
		}

		char chunk[4096];
		DWORD requested = min<DWORD>(available, sizeof(chunk));
		DWORD bytesRead = 0;
		if(!ReadFile(pipe, chunk, requested, &bytesRead, NULL) || bytesRead == 0) return false;
		buffer.append(chunk, bytesRead);

		if(needed == 4 && buffer.size() >= 4)
		{
			unsigned long length = (unsigned long)(unsigned char)buffer[0] |
				((unsigned long)(unsigned char)buffer[1] << 8) |
				((unsigned long)(unsigned char)buffer[2] << 16) |
				((unsigned long)(unsigned char)buffer[3] << 24);
			if(length == 0 || length > 1024u * 1024u) return false;
			needed = 4 + length;
		}
	}
	payload->assign(buffer, 4, buffer.size() - 4);
	return true;
}

// Start fluxdown_nmh.exe, send one request frame, and read the answer frame.
static bool fgNmhExchange(const std::wstring &nmh, const std::string &request,
	DWORD timeoutMs, std::string *response)
{
	response->clear();

	SECURITY_ATTRIBUTES security;
	ZeroMemory(&security, sizeof(security));
	security.nLength = sizeof(security);
	security.bInheritHandle = TRUE;

	HANDLE stdinRead = INVALID_HANDLE_VALUE;
	HANDLE stdinWrite = INVALID_HANDLE_VALUE;
	HANDLE stdoutRead = INVALID_HANDLE_VALUE;
	HANDLE stdoutWrite = INVALID_HANDLE_VALUE;
	if(!CreatePipe(&stdinRead, &stdinWrite, &security, 0) ||
		!SetHandleInformation(stdinWrite, HANDLE_FLAG_INHERIT, 0))
	{
		if(stdinRead != INVALID_HANDLE_VALUE) CloseHandle(stdinRead);
		if(stdinWrite != INVALID_HANDLE_VALUE) CloseHandle(stdinWrite);
		return false;
	}
	if(!CreatePipe(&stdoutRead, &stdoutWrite, &security, 0) ||
		!SetHandleInformation(stdoutRead, HANDLE_FLAG_INHERIT, 0))
	{
		CloseHandle(stdinRead);
		CloseHandle(stdinWrite);
		if(stdoutRead != INVALID_HANDLE_VALUE) CloseHandle(stdoutRead);
		if(stdoutWrite != INVALID_HANDLE_VALUE) CloseHandle(stdoutWrite);
		return false;
	}

	HANDLE nullError = CreateFileW(L"NUL", GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, NULL);

	STARTUPINFOW startupInfo;
	PROCESS_INFORMATION processInfo;
	ZeroMemory(&startupInfo, sizeof(startupInfo));
	ZeroMemory(&processInfo, sizeof(processInfo));
	startupInfo.cb = sizeof(startupInfo);
	startupInfo.dwFlags = STARTF_USESTDHANDLES;
	startupInfo.hStdInput = stdinRead;
	startupInfo.hStdOutput = stdoutWrite;
	startupInfo.hStdError = nullError;

	// Browsers pass the calling origin as argv[1]; an empty argv makes the
	// host print its help text instead of relaying, so pass a fake one.
	// Browsers pass the calling origin as argv[1]; an empty argv makes the
	// host print its help text instead of relaying, so pass a fake one.
	std::wstring commandLine = L"\"" + nmh + L"\" moz-extension://00000000-0000-0000-0000-000000000000/";
	std::vector<wchar_t> command(commandLine.begin(), commandLine.end());
	command.push_back(L'\0');

	BOOL created = CreateProcessW(NULL, &command[0], NULL, NULL, TRUE,
		CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, NULL, NULL,
		&startupInfo, &processInfo);
	CloseHandle(stdinRead);
	CloseHandle(stdoutWrite);
	if(nullError != INVALID_HANDLE_VALUE) CloseHandle(nullError);
	if(!created)
	{
		CloseHandle(stdoutRead);
		return false;
	}

	bool exchanged = false;
	unsigned long deadline = GetTickCount() + timeoutMs;
	if(fgWriteFrame(stdinWrite, request))
	{
		exchanged = fgReadFrame(stdoutRead, deadline, response);
	}

	CloseHandle(stdinWrite);
	if(!exchanged)
	{
		TerminateProcess(processInfo.hProcess, 1);
	}
	CloseHandle(stdoutRead);
	WaitForSingleObject(processInfo.hProcess, 2000);
	CloseHandle(processInfo.hThread);
	CloseHandle(processInfo.hProcess);
	return exchanged;
}

// POST a JSON body to a local HTTP endpoint (WinINet, direct, no proxy).
static bool fgPostJson(int port, const std::string &token, const std::string &body,
	DWORD timeoutMs, std::string *response, DWORD *statusCode)
{
	response->clear();
	*statusCode = 0;

	HINTERNET session = InternetOpenW(L"Grabby FlashGot",
		INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
	if(!session) return false;

	DWORD timeout = timeoutMs;
	InternetSetOption(session, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
	InternetSetOption(session, INTERNET_OPTION_SEND_TIMEOUT, &timeout, sizeof(timeout));
	InternetSetOption(session, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));
	InternetSetOption(session, INTERNET_OPTION_DATA_SEND_TIMEOUT, &timeout, sizeof(timeout));
	InternetSetOption(session, INTERNET_OPTION_DATA_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));

	HINTERNET connection = InternetConnectW(session, L"127.0.0.1",
		static_cast<INTERNET_PORT>(port), NULL, NULL, INTERNET_SERVICE_HTTP, 0, 0);
	if(!connection)
	{
		InternetCloseHandle(session);
		return false;
	}

	const wchar_t *acceptTypes[] = { L"application/json", NULL };
	HINTERNET request = HttpOpenRequestW(connection, L"POST", L"/jsonrpc", NULL, NULL,
		acceptTypes, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
	if(!request)
	{
		InternetCloseHandle(connection);
		InternetCloseHandle(session);
		return false;
	}

	std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n"
		L"Accept: application/json\r\n";
	if(!token.empty())
	{
		headers += L"X-FluxDown-Token: " + utf8::widen(token) + L"\r\n";
	}

	BOOL sent = HttpSendRequestW(request, headers.c_str(),
		static_cast<DWORD>(headers.size()),
		const_cast<char *>(body.data()), static_cast<DWORD>(body.size()));

	bool success = false;
	if(sent)
	{
		DWORD code = 0;
		DWORD codeSize = sizeof(code);
		if(HttpQueryInfoW(request, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER,
			&code, &codeSize, NULL))
		{
			*statusCode = code;
			char buffer[4096];
			DWORD bytesRead = 0;
			while(InternetReadFile(request, buffer, sizeof(buffer), &bytesRead) && bytesRead > 0)
			{
				response->append(buffer, bytesRead);
			}
			success = true;
		}
	}

	InternetCloseHandle(request);
	InternetCloseHandle(connection);
	InternetCloseHandle(session);
	return success;
}

// Parse a JSON-RPC reply: true when it carries a result and no error.
static bool fgParseRpcResponse(const std::string &response, std::string *error)
{
	try
	{
		Json parsed = Json::Parse(response.c_str());
		if(!parsed.IsObject())
		{
			*error = "invalid JSON-RPC response";
			return false;
		}
		if(parsed.Contains("error"))
		{
			std::string message = "request rejected";
			if(parsed["error"].IsObject() && parsed["error"].Contains("message") &&
				parsed["error"]["message"].IsString())
			{
				message = parsed["error"]["message"].AsString();
			}
			*error = message;
			return false;
		}
		if(!parsed.Contains("result"))
		{
			*error = "missing result in JSON-RPC response";
			return false;
		}
		return true;
	}
	catch(...)
	{
		*error = "invalid JSON-RPC response";
		return false;
	}
}

extern void fail(const char *msg, int code)
{
	fprintf(stderr, "%s\n", msg ? msg : "");
	ExitProcess(code);
}

class DMSAddUrlFamily :
	public DMSupportCOM
{
protected:
	void dispatch(const JobInfo *jobInfo)
	{
		CookieManager cm(jobInfo);
		HELPER(h);
		int linksCount=jobInfo->dlcount;
		if(linksCount>0)
		{
			if(linksCount<2) {
				LinkInfo link=jobInfo->links[0];
				VARIANT v[3];
				v[2].vt=v[1].vt=v[0].vt=VT_BSTR;
				v[2].bstrVal=link.url;
				v[1].bstrVal=link.desc;
				v[0].bstrVal=jobInfo->referer;
				h.invoke("AddUrl", v, 3);
			} 
			else 
			{
				FGArray fgArray(jobInfo);
				h.invoke("AddUrlList", fgArray.asVariant(), 1);
			}
		}
	}
};


class DMSEagleGet : 
	public DMSupportNativeHost
{
protected:

	char * getRegPath(){ 
		return "Software\\Mozilla\\NativeMessagingHosts\\eagleget"; 
	}

public:

	const char * getName() { 
		return "EagleGet"; 
	}

	void dispatch(const JobInfo *jobInfo)
	{
		int lc = jobInfo->dlcount;
		std::string referer = utf8::narrow(jobInfo->referer);
		std::string refCookies = utf8::narrow(jobInfo->dlpageCookies);
		std::string useragent = utf8::narrow(jobInfo->useragent);

		Json params = Json::Parse("{}");

		params.AddProperty("agent", Json(useragent));
		params.AddProperty("contentLength", Json(""));
		params.AddProperty("contentType", Json(""));
		params.AddProperty("disposition", Json(""));
		params.AddProperty("reffer", Json(referer));

		if(lc == 1)
		{
			LinkInfo link = jobInfo->links[0];
			params.AddProperty("cookie", Json(utf8::narrow(link.cookies)));
			params.AddProperty("fileName", Json(utf8::narrow(link.filename)));
			params.AddProperty("postData", Json(utf8::narrow(link.postdata)));
			params.AddProperty("url", Json(utf8::narrow(link.url)));
		}
		else if(lc > 1)
		{
			params.AddProperty("cookie", Json(refCookies));
			params.AddProperty("fileName", Json(""));
			params.AddProperty("postData", Json(""));

			std::string urls = "\\\\F ";
			for(int i=0; i<lc; i++)
			{
				urls.append(utf8::narrow(jobInfo->links[i].url));
				urls.append("|");
				urls.append(utf8::narrow(jobInfo->links[i].filename));
				urls.append("\\n");
			}
			urls.append("|");
			urls.append(referer);
			urls.append("|");
			params.AddProperty("url", Json(urls));
		}

		Json jsonMsg = Json::Parse("{}");
		jsonMsg.AddProperty("name", Json("download"));
		jsonMsg.AddProperty("paramters", params);

		NativeHost host(getManifestPath(), "eagleget_ffext@eagleget.com");

		if(host.init())
		{
			const char* exit = "{\"name\":\"exit\",\"paramters\":[]}";
			host.sendMessage(jsonMsg.ToString().c_str(), 100);
			host.sendMessage(exit, 100);
		}

		host.close();

	}
};


class DMSFlareGet : 
	public DMSupportNativeHost
{
protected:

	char * getRegPath(){ 
		return "SOFTWARE\\Mozilla\\NativeMessagingHosts\\com.flareget.flareget"; 
	}

public:

	const char * getName() { 
		return "FlareGet"; 
	}

	void dispatch(const JobInfo *jobInfo){


		long lc = jobInfo->dlcount;

		//doesn't not support more than one link
		if(lc>1)
		{ 
			return; 
		}

		std::string referer = utf8::narrow(jobInfo->referer);
		std::string refCookies = utf8::narrow(jobInfo->dlpageCookies);
		std::string useragent = utf8::narrow(jobInfo->useragent);

		Json *dlMessages = new Json[lc];

		for(int i=0; i<lc; i++){
			Json jsonMsg = Json::Parse("{}");
			jsonMsg.AddProperty("url", Json(utf8::narrow(jobInfo->links[i].url)));
			jsonMsg.AddProperty("cookies", Json(utf8::narrow(jobInfo->links[i].cookies)));
			jsonMsg.AddProperty("useragent", Json(useragent));
			jsonMsg.AddProperty("filename", Json(utf8::narrow(jobInfo->links[i].filename)));
			jsonMsg.AddProperty("filesize", Json(""));
			jsonMsg.AddProperty("referrer", Json(referer));
			jsonMsg.AddProperty("postdata", Json(utf8::narrow(jobInfo->links[i].postdata)));
			jsonMsg.AddProperty("vid", Json(""));
			jsonMsg.AddProperty("status", Json("OK"));
			dlMessages[i] = jsonMsg;
		}

		NativeHost host(getManifestPath(), "support@flareget.com");

		for(int i=0; i<lc; i++)
		{
			if(host.init()){
				std::string msg = dlMessages[i].ToStringOrderedTrimmed();
				host.sendMessage(msg.c_str());
			}
			host.close();
		}

		delete [] dlMessages;

	}
};


class DMSFlashGet :
	public DMSAddUrlFamily
{

protected:
	
	const char * getProgId() { return "JetCar.Netscape"; }
	
public:
	
	const char * getName() { return "FlashGet"; }

};

class DMSFlashGet2X :
	public DMSupportCOM
{

protected:
	
	const char * getProgId() { return "BHO.IFlashGetNetscapeEx"; }
	
public:
	
	const char * getName() { return "FlashGet 2.x"; }
	
	void dispatch(const JobInfo *jobInfo)
	{
		CookieManager cm(jobInfo);
		HELPER(h);
		int linksCount=jobInfo->dlcount;
		if( linksCount >0 ) try
		{
			
			if(linksCount<2) {
				LinkInfo link = jobInfo->links[0];
				VARIANT v[7];
				try
				{
					v[6].vt = v[5].vt = v[4].vt = v[3].vt = v[2].vt = v[1].vt = v[0].vt = VT_BSTR;
					v[6].bstrVal = link.url;
					v[5].bstrVal = link.desc.length() > 0 ? link.url : link.desc;
					v[4].bstrVal = jobInfo->referer;
					v[3].bstrVal = SysAllocString(L"FlashGet3");
					v[2].bstrVal = link.cookies;
					v[1].bstrVal = SysAllocString(L"0");
					v[0].bstrVal = SysAllocString(L"3");
					try 
					{
						h.invoke("AddUrlEx", v, 7); // v >= 3.7
					} catch(...)
					{
						// shift left and cut at 6
						for (size_t j = 0; j < 6;) v[j].bstrVal = v[++j].bstrVal; 
						h.invoke("AddUrlEx", v, 6); // v < 3.7
					}
				} catch(...)
				{
                    v[2].bstrVal = SysAllocString(L"FlashGet"); // v < 3
					try
					{
						h.invoke("AddUrlEx", v, 6);
					} catch(...)
					{
						VARIANT v[5];
						v[4].vt = v[3].vt = v[2].vt = v[1].vt = v[0].vt = VT_BSTR;
						v[4].bstrVal = link.url;
						v[3].bstrVal = link.desc.length() > 0 ? link.url : link.desc;
						v[2].bstrVal = jobInfo->referer;
						v[1].bstrVal = SysAllocString(L"FlashGet");
						v[0].bstrVal =  SysAllocString(L"0");
						h.invoke("AddUrlEx", v, 5);
					}
				}
			} 
			else 
			{
				FGArray fgArray(jobInfo);
				VARIANT v[5];
				try
				{
					fgArray.asVariant(&v[4]);
					v[3].vt = v[2].vt = v[1].vt = v[0].vt = VT_BSTR;
					v[3].bstrVal = jobInfo->referer;
					v[2].bstrVal = SysAllocString(L"FlashGet3");
					v[1].bstrVal = SysAllocString(L"");
					v[0].bstrVal = SysAllocString(L"0");
					h.invoke("AddAll", v, 5);
					
				} catch(...)
				{
					v[2].bstrVal = SysAllocString(L"FlashGet");
					v[1].bstrVal = jobInfo->dlpageCookies;
					try
					{
						h.invoke("AddAll", v, 5);
					} catch(...)
					{
						VARIANT v[4];
						
						fgArray.asVariant(&v[3]);
						v[2].vt = v[1].vt = v[0].vt = VT_BSTR;
						v[2].bstrVal = jobInfo->referer;
						v[1].bstrVal = SysAllocString(L"FlashGet");
						v[0].bstrVal = SysAllocString(L"0");
						
						h.invoke("AddAll", v, 4);
					}
			}
			}
		} catch(...)
		{
			LinkInfo link = jobInfo->links[0];
			char buf[4096];
			sprintf_s(buf, 4096, "%s\n%s\n%s", (char *)link.url, (char *)link.desc, (char *)jobInfo->referer);
			fail(buf, ERR_GENERAL);
		}
	}
};

class DMSFlashGet2 :
	public DMSAddUrlFamily
{

protected:
	
	const char * getProgId() { return "FG2CatchUrl.Netscape"; }
	
public:
	
	const char * getName() { return "FlashGet 2"; }

	void dispatch(const JobInfo *jobInfo)
	{
		try
		{
		  DMSAddUrlFamily::dispatch(jobInfo);
		} catch(...)
		{
			DMSFlashGet2X dms;
			dms.dispatch(jobInfo);
		}
	}
};


class DMSFreeDownloadManager :
	public DMSupportNativeHost
{

protected:

	char * getRegPath(){ 
		return "Software\\Mozilla\\NativeMessagingHosts\\org.freedownloadmanager.fdm5.cnh"; 
	}

public:

	const char * getName() { 
		return "Free Download Manager"; 
	}

	void dispatch(const JobInfo *jobInfo){

		long lc = jobInfo->dlcount;
		if(lc<1) return;

		std::string referer = utf8::narrow(jobInfo->referer);
		std::string useragent = utf8::narrow(jobInfo->useragent);

		Json jsonMsg = Json::Parse("{}");
		jsonMsg.AddProperty("id", Json("4"));
		jsonMsg.AddProperty("type", Json("create_downloads"));
		Json create_downloads = Json::Parse("{}");
		Json downloads = Json::Parse("[]");
		for(int i=0; i<lc; i++){
			//todo: add post data
			std::string cookie = utf8::narrow(jobInfo->links[i].cookies);
			std::string url = utf8::narrow(jobInfo->links[i].url);
			Json dl = Json::Parse("{}");
			dl.AddProperty("url", Json(url));
			dl.AddProperty("originalUrl", Json(url));
			dl.AddProperty("httpReferer", Json(referer));
			dl.AddProperty("userAgent", Json(useragent));
			dl.AddProperty("httpCookies", Json(cookie));
			dl.AddProperty("youtubeChannelVideosDownload", Json(0));
			downloads.Push(dl);
		}
		create_downloads.AddProperty("downloads", downloads);
		jsonMsg.AddProperty("create_downloads", create_downloads);

		NativeHost host(getManifestPath(), "fdm_ffext2@freedownloadmanager.org");

		if(host.init())
		{
			const char* init1 = "{\"id\":\"1\",\"type\":\"handshake\",\"handshake\":{\"api_version\":\"1\",\"browser\":\"Firefox\"}}";
			const char* init2 = "{\"id\":\"2\",\"type\":\"ui_strings\"}";
			const char* init3 = "{\"id\":\"3\",\"type\":\"query_settings\"}";

			//sending the init messages appears to have solved the crash issues 
			//but just for safety...
			Sleep(200);

			//don't attempt to send the message if any of the inits failed
			if(
				host.sendMessage(init1) &&
				host.sendMessage(init2) &&
				host.sendMessage(init3)
			){
				host.sendMessage(jsonMsg.ToString().c_str(), 20000);
			}

		}

		host.close();

	}

};


class DMSFreeDownloadManager3 :
	public DMSupportCOM
{

protected:

	const char * getProgId() { return "WG.WGUrlListReceiver"; }

public:
	
	const char * getName() { return "Free Download Manager 3"; }

	void dispatch(const JobInfo *jobInfo )
	{
		
		int linksCount=jobInfo->dlcount;
		if(linksCount>0)
		{
			CookieManager cm(jobInfo);
			const char *progId;
			char *methodName;

			if(linksCount<2)
			{
				progId="WG.WGUrlReceiver";
				methodName="AddDownload";
			} else {
				progId=getProgId();
				methodName="AddURLToList";
			}

			FGCOMHelper fdm(progId);
			fdm.set("Referer",jobInfo->referer);
			for(int j=0; j< linksCount; j++) {
				LinkInfo l = jobInfo->links[j];
				fdm.set("Url",l.url);
				fdm.set("Comment",l.desc);
				fdm.invoke(methodName);
			}
			if(linksCount>1) fdm.invoke("ShowAddUrlListDialog");
			
		}
	}
	
};


class DMSBitComet :
	public DMSupportCOM
{
	protected:
		const char * getProgId() { return "BitCometAgent.BcAgent.1"; }

	public:
		const char * getName() { return "BitComet"; }

		void dispatch(const JobInfo *jobInfo)
		{
			HELPER(h);

			int linksCount = jobInfo->dlcount;
			if (linksCount > 0)
			{
				if (linksCount < 2)
				{
					VARIANT v[5];

					// write title to param array
					v[0].vt = VT_NULL;
					
					// write ref URL to param array
					v[1].vt = VT_BSTR;
					v[1].bstrVal = jobInfo->referer;

					// write URL title to param array
					v[2].vt = VT_BSTR;
					v[2].bstrVal = jobInfo->links[0].desc;

					// write target URL to param array
					v[3].vt = VT_BSTR;
					v[3].bstrVal = jobInfo->links[0].url;

					// write html content to param array
					v[4].vt = VT_NULL;

					h.invoke("AddLink", v, 5);
				}
				else
				{
					VARIANT v[5];

					HRESULT hResult = S_OK;

					SAFEARRAY			*pSA_URL = NULL;
					SAFEARRAY			*pSA_FLASH = NULL;
					SAFEARRAYBOUND		bound_url[1];
					SAFEARRAYBOUND		bound_flash[1];

					bound_url[0].lLbound = 0;
					bound_url[0].cElements = 2 * linksCount;

					bound_flash[0].lLbound = 0;
					bound_flash[0].cElements = 0;

					// write Flash URL link list to param array
					if ( NULL == (pSA_FLASH = SafeArrayCreate(VT_VARIANT, 1, bound_flash)) )
					{
						return;
					}

					v[0].vt = VT_ARRAY | VT_BYREF | VT_VARIANT;
					v[0].pparray = &pSA_FLASH;

					// write <URL, link title> pair list to param array
					if ( NULL == (pSA_URL = SafeArrayCreate(VT_VARIANT, 1, bound_url)) )
					{
						return;
					}
					long index[1];
					index[0] = 0;

					VARIANT  varStr;

					varStr.vt = VT_BSTR;

					for (int i=0; i < linksCount; i++)
					{
						varStr.bstrVal = jobInfo->links[i].url;
						hResult = SafeArrayPutElement(pSA_URL, index, &varStr);
						if (hResult != S_OK)
						{
							return;
						}
						index[0]++;

						varStr.bstrVal = jobInfo->links[i].desc;
						hResult = SafeArrayPutElement(pSA_URL, index, &varStr);
						if (hResult != S_OK)
						{
							return;
						}
						index[0]++;
					}

					v[1].vt = VT_ARRAY | VT_BYREF | VT_VARIANT;
					v[1].pparray = &pSA_URL;

					// write page title to param array
					BSTR page_title = SysAllocString(L"title");
					v[2].vt = VT_BSTR;
					v[2].bstrVal = page_title;

					// write refer url to param array
					BSTR refer_url = SysAllocString(L"unknown");
					v[3].vt = VT_BSTR;
					v[3].bstrVal = refer_url;//jobInfo->referer;

					// write html content to param array
					BSTR html_content = SysAllocString(L"unkown");
					v[4].vt = VT_BSTR;
					v[4].bstrVal = html_content;

					// invoke AddLinkList()
					h.invoke("AddLinkList", v, 5);

					// cleanup
					SafeArrayDestroy(pSA_URL);
					SafeArrayDestroy(pSA_FLASH);
					SysFreeString(page_title);
					SysFreeString(refer_url);
					SysFreeString(html_content);
				}
			}
		}
};



class DMSFreshDownload :
	public DMSupportCOM
{


protected:
	
	const char * getProgId() { return "fdcatch.fdnscatcher"; }
	
public:
	
	const char * getName() { return "FreshDownload"; }

	void dispatch(const JobInfo *jobInfo)
	{
		HELPER(h);
		CookieManager cm(jobInfo);
		if(jobInfo->optype==OP_ONE) 
		{
			LinkInfo l=jobInfo->links[0];
			VARIANT v[3];
			v[2].vt=v[1].vt=VT_BSTR;
			v[2].bstrVal=l.url; // URL
			v[1].bstrVal=jobInfo->referer; // referer
			v[0].vt=VT_INT;
			v[0].intVal=0; // quiet (0 means "show dialog")
			h.invoke("AddURL",v,3);
		} 
		else
		{
			h.invoke("AddUrlList",FGArray(jobInfo).asVariant(),1);
		}
	}
};


class DMSGetGo : 
	public DMSupportNativeHost
{
private:
	static std::string jsonStringLiteral(const std::string &value)
	{
		static const char hex[] = "0123456789abcdef";
		std::string result;
		result.reserve(value.size() + 2);
		result.push_back('"');
		for(size_t i=0; i<value.size(); i++)
		{
			unsigned char ch = static_cast<unsigned char>(value[i]);
			switch(ch)
			{
				case '"': result.append("\\\""); break;
				case '\\': result.append("\\\\"); break;
				case '\b': result.append("\\b"); break;
				case '\f': result.append("\\f"); break;
				case '\n': result.append("\\n"); break;
				case '\r': result.append("\\r"); break;
				case '\t': result.append("\\t"); break;
				default:
					if(ch < 0x20)
					{
						result.append("\\u00");
						result.push_back(hex[(ch >> 4) & 0x0f]);
						result.push_back(hex[ch & 0x0f]);
					}
					else
					{
						result.push_back(static_cast<char>(ch));
					}
					break;
			}
		}
		result.push_back('"');
		return result;
	}

	static std::string percentEncode(const std::string &value)
	{
		static const char hex[] = "0123456789ABCDEF";
		std::string result;
		result.reserve(value.size() * 3);
		for(size_t i=0; i<value.size(); i++)
		{
			unsigned char ch = static_cast<unsigned char>(value[i]);
			result.push_back('%');
			result.push_back(hex[(ch >> 4) & 0x0f]);
			result.push_back(hex[ch & 0x0f]);
		}
		return result;
	}

	static int hexValue(char value)
	{
		if(value >= '0' && value <= '9') return value - '0';
		if(value >= 'a' && value <= 'f') return value - 'a' + 10;
		if(value >= 'A' && value <= 'F') return value - 'A' + 10;
		return -1;
	}

	static std::string percentDecode(const std::string &value)
	{
		std::string result;
		result.reserve(value.size());
		for(size_t i=0; i<value.size(); i++)
		{
			if(value[i] == '%' && i + 2 < value.size())
			{
				int high = hexValue(value[i + 1]);
				int low = hexValue(value[i + 2]);
				if(high >= 0 && low >= 0)
				{
					result.push_back(static_cast<char>((high << 4) | low));
					i += 2;
					continue;
				}
			}
			result.push_back(value[i]);
		}
		return result;
	}

	static std::string fileNameFromURL(std::string url)
	{
		size_t suffixOffset = url.find_first_of("?#");
		if(suffixOffset != std::string::npos)
		{
			url.resize(suffixOffset);
		}

		size_t pathOffset = 0;
		size_t schemeOffset = url.find("://");
		if(schemeOffset != std::string::npos)
		{
			pathOffset = url.find_first_of("/\\", schemeOffset + 3);
			if(pathOffset == std::string::npos)
			{
				return "download";
			}
		}

		size_t separatorOffset = url.find_last_of("/\\");
		if(separatorOffset == std::string::npos || separatorOffset < pathOffset)
		{
			separatorOffset = pathOffset == 0 ? std::string::npos : pathOffset;
		}
		std::string filename = separatorOffset == std::string::npos
			? url : url.substr(separatorOffset + 1);
		filename = percentDecode(filename);
		return filename.empty() ? "download" : filename;
	}

	static void splitFileName(const LinkInfo &link, std::string *title,
		std::string *extension)
	{
		std::string fullname = utf8::narrow(link.filename);
		if(fullname.empty())
		{
			fullname = fileNameFromURL(utf8::narrow(link.url));
		}
		size_t separatorOffset = fullname.find_last_of("/\\");
		if(separatorOffset != std::string::npos)
		{
			fullname = fullname.substr(separatorOffset + 1);
		}
		if(fullname.empty())
		{
			fullname = "download";
		}

		size_t extensionOffset = fullname.find_last_of('.');
		if(extensionOffset != std::string::npos && extensionOffset > 0 &&
			extensionOffset + 1 < fullname.size())
		{
			*title = fullname.substr(0, extensionOffset);
			*extension = fullname.substr(extensionOffset + 1);
			return;
		}

		*title = fullname;
		*extension = utf8::narrow(link.extension);
		while(!extension->empty() && (*extension)[0] == '.')
		{
			extension->erase(0, 1);
		}
	}

	static void requireProtocolValue(const std::string &value)
	{
		if(value.find("||") != std::string::npos)
		{
			throw "GetGo download data contains its protocol delimiter";
		}
	}

	void dispatchSingle(const std::string &manifestPath, const LinkInfo &link)
	{
		std::string url = utf8::narrow(link.url);
		std::string title;
		std::string extension;
		splitFileName(link, &title, &extension);
		requireProtocolValue(url);
		requireProtocolValue(extension);

		std::string data = "type:download||url:";
		data.append(url);
		data.append("||title:");
		// GetGo URL-decodes titles into an unterminated buffer. Encoding every
		// byte both preserves UTF-8 and leaves zeroed space after the result.
		data.append(percentEncode(title));
		data.append("||extension:");
		data.append(extension);
		data.append("||data:||");
		std::string message = jsonStringLiteral(data);

		NativeHost host(manifestPath, "dev@getgosoft.com");
		if(!host.init())
		{
			host.close();
			throw "GetGo native host could not be started";
		}

		std::string response;
		bool sent = host.sendMessage(message.c_str(), MSG_RESPONSE_TIMEOUT, &response);
		// GetGo acknowledges before its native host finishes handing off the task.
		host.close(!sent);
		if(!sent)
		{
			throw "GetGo native host did not respond";
		}
		if(response != "\"successful\"" && response != "successful")
		{
			throw "GetGo native host rejected the download";
		}
	}

protected:

	char * getRegPath(){ 
		return "SOFTWARE\\Mozilla\\NativeMessagingHosts\\GetGoExtensionNative"; 
	}

public:

	const char * getName() { 
		return "GetGo"; 
	}

	void dispatch(const JobInfo *jobInfo)
	{
		std::string manifestPath = getManifestPath();
		for(int i=0; i<jobInfo->dlcount; i++)
		{
			dispatchSingle(manifestPath, jobInfo->links[i]);
		}
	}
};

class DMSGetRight :
	public DMSupport
{
private:
	static std::wstring trimPath(std::wstring path)
	{
		size_t first = path.find_first_not_of(L" \t\r\n\"");
		if(first == std::wstring::npos) return L"";

		size_t last = path.find_last_not_of(L" \t\r\n\"");
		return path.substr(first, last - first + 1);
	}

	static bool fileExists(const std::wstring &path)
	{
		DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES &&
			!(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	static bool readInstallDir(HKEY baseKey, const wchar_t *keyPath,
		REGSAM view, std::wstring *installDir)
	{
		HKEY key = NULL;
		if(RegOpenKeyExW(baseKey, keyPath, 0, KEY_QUERY_VALUE | view, &key) != ERROR_SUCCESS)
		{
			return false;
		}

		DWORD type = 0;
		DWORD size = 0;
		LONG result = RegQueryValueExW(key, L"InstallDir", NULL, &type, NULL, &size);
		if(result != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || size == 0)
		{
			RegCloseKey(key);
			return false;
		}

		std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
		result = RegQueryValueExW(key, L"InstallDir", NULL, &type,
			reinterpret_cast<LPBYTE>(&buffer[0]), &size);
		RegCloseKey(key);
		if(result != ERROR_SUCCESS) return false;

		std::wstring value(&buffer[0]);
		if(type == REG_EXPAND_SZ)
		{
			DWORD expandedLength = ExpandEnvironmentStringsW(value.c_str(), NULL, 0);
			if(expandedLength > 0)
			{
				std::vector<wchar_t> expanded(expandedLength, L'\0');
				if(ExpandEnvironmentStringsW(value.c_str(), &expanded[0], expandedLength))
				{
					value.assign(&expanded[0]);
				}
			}
		}

		value = trimPath(value);
		if(value.empty()) return false;
		*installDir = value;
		return true;
	}

	static std::wstring findInstallDir()
	{
		struct RegistryLocation
		{
			HKEY root;
			const wchar_t *path;
		};
		const RegistryLocation locations[] = {
			{ HKEY_CURRENT_USER, L"Software\\Headlight\\GetRight\\Config" },
			{ HKEY_LOCAL_MACHINE, L"Software\\Headlight\\GetRight" }
		};
		const REGSAM views[] = { 0, KEY_WOW64_64KEY, KEY_WOW64_32KEY };

		for(size_t i = 0; i < sizeof(locations) / sizeof(locations[0]); i++)
		{
			for(size_t j = 0; j < sizeof(views) / sizeof(views[0]); j++)
			{
				std::wstring installDir;
				if(readInstallDir(locations[i].root, locations[i].path, views[j], &installDir))
				{
					return installDir;
				}
			}
		}

		throw "Can't find GetRight installation";
	}

	static std::wstring findProgram(const wchar_t *name)
	{
		std::wstring path = findInstallDir();
		if(path[path.size() - 1] != L'\\' && path[path.size() - 1] != L'/')
		{
			path += L"\\";
		}
		path += name;
		if(fileExists(path)) return path;
		throw "Can't find GetRight executable";
	}

	// Quote one command-line argument using the escaping rules understood by
	// CommandLineToArgvW and the Microsoft C runtime.
	static std::wstring quoteArgument(const std::wstring &value)
	{
		if(value.empty()) return L"\"\"";

		bool needsQuotes = value.find_first_of(L" \t\"") != std::wstring::npos;
		if(!needsQuotes) return value;

		std::wstring quoted = L"\"";
		size_t backslashes = 0;
		for(size_t i = 0; i < value.size(); i++)
		{
			wchar_t ch = value[i];
			if(ch == L'\\')
			{
				backslashes++;
				continue;
			}

			if(ch == L'\"')
			{
				quoted.append(backslashes * 2 + 1, L'\\');
				quoted += L'\"';
			}
			else
			{
				quoted.append(backslashes, L'\\');
				quoted += ch;
			}
			backslashes = 0;
		}
		quoted.append(backslashes * 2, L'\\');
		quoted += L'\"';
		return quoted;
	}

	static std::wstring asWString(const bstr_t &value)
	{
		const wchar_t *text = value;
		return text ? std::wstring(text) : std::wstring();
	}

	static bool launch(const std::wstring &executable, const std::wstring &arguments)
	{
		std::wstring commandLine = L"\"" + executable + L"\"";
		if(!arguments.empty()) commandLine += L" " + arguments;
		std::vector<wchar_t> command(commandLine.begin(), commandLine.end());
		command.push_back(L'\0');

		STARTUPINFOW startupInfo;
		PROCESS_INFORMATION processInfo;
		ZeroMemory(&startupInfo, sizeof(startupInfo));
		ZeroMemory(&processInfo, sizeof(processInfo));
		startupInfo.cb = sizeof(startupInfo);

		BOOL created = CreateProcessW(NULL, &command[0], NULL, NULL, FALSE, 0,
			NULL, NULL, &startupInfo, &processInfo);
		if(!created) return false;
		CloseHandle(processInfo.hThread);
		CloseHandle(processInfo.hProcess);
		return true;
	}

public:
	const char * getName() { return "GetRight"; }

	void check()
	{
		findProgram(L"getright.exe");
	}

	void dispatch(const JobInfo *jobInfo)
	{
		if(jobInfo->dlcount < 1)
		{
			std::wstring page = asWString(jobInfo->referer);
			if(page.empty()) page = asWString(jobInfo->dlpageReferer);
			if(page.empty()) return;

			if(!launch(findProgram(L"getright.exe"), quoteArgument(page)))
			{
				throw "Can't launch GetRight";
			}
			return;
		}

		std::wstring executable = findProgram(L"togetright.exe");
		std::wstring pageReferer = asWString(jobInfo->referer);
		if(pageReferer.empty()) pageReferer = asWString(jobInfo->dlpageReferer);

		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			const LinkInfo &link = jobInfo->links[i];
			if(!asWString(link.postdata).empty())
			{
				throw "GetRight does not support POST download data";
			}

			std::wstring cookies = asWString(link.cookies);
			if(cookies.empty()) cookies = asWString(jobInfo->dlpageCookies);

			std::wstring arguments = L"/referer=" + quoteArgument(pageReferer);
			arguments += L" /cookie=" + quoteArgument(cookies);
			arguments += L" /url=" + quoteArgument(asWString(link.url));
			if(!launch(executable, arguments))
			{
				throw "Can't launch GetRight";
			}
		}
	}
};

class DMSHiDownload :
	public DMSupportCOM
{


protected:
	
	const char * getProgId() { return "NetMoles.NetMoles"; }
	
public:
	
	const char * getName() { return "HiDownload"; }

	
	void dispatch(const JobInfo *jobInfo)
	{
		CookieManager cm(jobInfo);
		
		
		HELPER(h);
		
		
		if(jobInfo->dlcount == 1 && !FindWindow("HiDownload", NULL))
		{
			VARIANT v[2];
			v[1].vt = v[0].vt = VT_BSTR;
			LinkInfo l = jobInfo->links[0];
			v[1].bstrVal = l.url;
			v[0].bstrVal = l.desc;
			h.invoke("NMAddUrl", v, 2);
		} else
		{
			FGArray fgArray(jobInfo);
			VARIANT v;
			v.vt = VT_BYREF | VT_VARIANT;
			v.pvarVal = fgArray.asVariant();
			h.invoke("NMAddAllUrl", &v, 1);
		}
		
	}
};

class DMSInstantGet :
	public DMSAddUrlFamily
{
protected:
	const char * getProgId() { return "InstantGet.AddUrl"; }
public:
	const char * getName() { return "InstantGet"; }
};


#include "IDManTypeInfo.h"

class DMSInternetDownloadManager :
	public DMSupportCOM
{


protected:
	
	const char * getProgId() { return "IDMGetAll.IDMAllLinksProcessor"; }
	
public:
	
	const char * getName() { return "Internet Download Manager"; }

	void check()
	{
		char *path = DMSupport::findProgram(HKEY_CLASSES_ROOT, 
			"CLSID\\{AC746233-E9D3-49CD-862F-068F7B7CCCA4}\\LocalServer32");
		if(!path) throw "Can't find Internet Download Manager executable";
	}

	void dispatch(const JobInfo *jobInfo)
	{
		long lc = jobInfo->dlcount;
		if(lc<1) return;

		LinkInfo l;

		ICIDMLinkTransmitter2* pIDM;
		HRESULT hr = CoCreateInstance(__uuidof(CIDMLinkTransmitter), NULL, CLSCTX_LOCAL_SERVER,
					__uuidof(ICIDMLinkTransmitter2), (void**)&pIDM);
		if (S_OK != hr) return;

		if(lc < 2)
		{
			VARIANT reserved;
			reserved.vt=VT_EMPTY;
			l = jobInfo->links[0];
			
			pIDM->SendLinkToIDM2(l.url, jobInfo->referer, l.cookies, l.postdata,
					NULL, NULL, NULL, NULL, 0,
					reserved, reserved);
		} 
		else 
		{
			
			SAFEARRAY *pSA = NULL;
			SAFEARRAYBOUND bound[2];
			bound[0].lLbound = 0;
			bound[0].cElements = lc;
			bound[1].lLbound = 0;
			bound[1].cElements = 4;
			if ( pSA = SafeArrayCreate(VT_BSTR, 2, bound) )
			{
				long index[2];
				CComBSTR url, cookie, comment;

				for(long j = 0; j < lc; j++)
				{
					index[0] = j;
					l = jobInfo->links[j];
					
					index[1] = 0;

					url = (LPCOLESTR)l.url;
					cookie = (LPCOLESTR)l.cookies;
					comment = (LPCOLESTR)l.desc;

					SafeArrayPutElement(pSA, index, url);
			
					index[1] = 1;
					SafeArrayPutElement(pSA, index, cookie);
			
					index[1] = 2;
					SafeArrayPutElement(pSA, index, comment);
			
					index[1] = 3;
					SafeArrayPutElement(pSA, index, NULL);
				}
				VARIANT array;
			    VariantInit(&array);
				array.vt = VT_ARRAY | VT_BSTR;
			    array.parray = pSA;
				pIDM->SendLinksArray(jobInfo->referer, &array);
				SafeArrayDestroy(pSA);
			}
		}
		pIDM->Release();
	}
};


class DMSABDownloadManager :
	public DMSupport
{
private:

	static const int INTEGRATION_DISABLED = -1;
	static const int INTEGRATION_UNKNOWN = -2;
	static const DWORD INTEGRATION_START_TIMEOUT = 10000;
	static const DWORD INTEGRATION_POLL_DELAY = 250;

	static std::wstring trimPath(std::wstring path)
	{
		size_t first = path.find_first_not_of(L" \t\r\n\"");
		if(first == std::wstring::npos) return L"";

		size_t last = path.find_last_not_of(L" \t\r\n\"");
		return path.substr(first, last - first + 1);
	}

	static bool fileExists(const std::wstring &path)
	{
		DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES &&
			!(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	static bool readRegistryString(HKEY baseKey, const wchar_t *keyPath,
		const wchar_t *valueName, std::wstring *value)
	{
		const REGSAM views[] = { 0, KEY_WOW64_64KEY, KEY_WOW64_32KEY };
		for(size_t i = 0; i < sizeof(views) / sizeof(views[0]); i++)
		{
			HKEY key = NULL;
			if(RegOpenKeyExW(baseKey, keyPath, 0, KEY_QUERY_VALUE | views[i], &key) != ERROR_SUCCESS)
			{
				continue;
			}

			DWORD type = 0;
			DWORD size = 0;
			LONG result = RegQueryValueExW(key, valueName, NULL, &type, NULL, &size);
			if(result == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > 0)
			{
				std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
				result = RegQueryValueExW(key, valueName, NULL, &type,
					reinterpret_cast<LPBYTE>(&buffer[0]), &size);
				if(result == ERROR_SUCCESS)
				{
					std::wstring candidate(&buffer[0]);
					if(type == REG_EXPAND_SZ)
					{
						DWORD expandedLength = ExpandEnvironmentStringsW(candidate.c_str(), NULL, 0);
						if(expandedLength > 0)
						{
							std::vector<wchar_t> expanded(expandedLength, L'\0');
							if(ExpandEnvironmentStringsW(candidate.c_str(), &expanded[0], expandedLength))
							{
								candidate.assign(&expanded[0]);
							}
						}
					}
					candidate = trimPath(candidate);
					RegCloseKey(key);
					if(!candidate.empty())
					{
						*value = candidate;
						return true;
					}
					continue;
				}
			}
			RegCloseKey(key);
		}
		return false;
	}

	static std::wstring executableFromInstallPath(std::wstring path)
	{
		path = trimPath(path);
		if(path.empty()) return L"";
		if(fileExists(path)) return path;

		if(path[path.size() - 1] != L'\\' && path[path.size() - 1] != L'/')
		{
			path += L"\\";
		}
		path += L"ABDownloadManager.exe";
		return fileExists(path) ? path : L"";
	}

	static std::wstring findProgram()
	{
		std::wstring installPath;
		if(readRegistryString(HKEY_CURRENT_USER, L"Software\\ABDownloadManager",
			L"InstallPath", &installPath))
		{
			std::wstring executable = executableFromInstallPath(installPath);
			if(!executable.empty()) return executable;
		}

		const wchar_t *uninstallKey =
			L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\ABDownloadManager";
		const HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
		for(size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); i++)
		{
			if(readRegistryString(roots[i], uninstallKey, L"InstallLocation", &installPath))
			{
				std::wstring executable = executableFromInstallPath(installPath);
				if(!executable.empty()) return executable;
			}
		}

		DWORD localAppDataLength = GetEnvironmentVariableW(L"LOCALAPPDATA", NULL, 0);
		if(localAppDataLength > 0)
		{
			std::vector<wchar_t> localAppData(localAppDataLength, L'\0');
			if(GetEnvironmentVariableW(L"LOCALAPPDATA", &localAppData[0], localAppDataLength))
			{
				std::wstring executable = executableFromInstallPath(
					std::wstring(&localAppData[0]) + L"\\ABDownloadManager");
				if(!executable.empty()) return executable;
			}
		}

		throw "Can't find AB Download Manager executable";
	}

	static bool runAndCapture(const std::wstring &executable, const wchar_t *arguments,
		DWORD timeout, std::string *output, DWORD *exitCode)
	{
		output->clear();
		*exitCode = static_cast<DWORD>(-1);

		SECURITY_ATTRIBUTES security;
		ZeroMemory(&security, sizeof(security));
		security.nLength = sizeof(security);
		security.bInheritHandle = TRUE;

		HANDLE outputRead = INVALID_HANDLE_VALUE;
		HANDLE outputWrite = INVALID_HANDLE_VALUE;
		if(!CreatePipe(&outputRead, &outputWrite, &security, 0)) return false;
		if(!SetHandleInformation(outputRead, HANDLE_FLAG_INHERIT, 0))
		{
			CloseHandle(outputRead);
			CloseHandle(outputWrite);
			return false;
		}

		HANDLE nullInput = CreateFileW(L"NUL", GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, NULL);
		if(nullInput == INVALID_HANDLE_VALUE)
		{
			CloseHandle(outputRead);
			CloseHandle(outputWrite);
			return false;
		}

		STARTUPINFOW startupInfo;
		PROCESS_INFORMATION processInfo;
		ZeroMemory(&startupInfo, sizeof(startupInfo));
		ZeroMemory(&processInfo, sizeof(processInfo));
		startupInfo.cb = sizeof(startupInfo);
		startupInfo.dwFlags = STARTF_USESTDHANDLES;
		startupInfo.hStdInput = nullInput;
		startupInfo.hStdOutput = outputWrite;
		startupInfo.hStdError = outputWrite;

		std::wstring commandLine = L"\"" + executable + L"\" " + arguments;
		std::vector<wchar_t> command(commandLine.begin(), commandLine.end());
		command.push_back(L'\0');

		BOOL created = CreateProcessW(NULL, &command[0], NULL, NULL, TRUE,
			CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, NULL, NULL,
			&startupInfo, &processInfo);
		CloseHandle(nullInput);
		CloseHandle(outputWrite);
		if(!created)
		{
			CloseHandle(outputRead);
			return false;
		}

		CloseHandle(processInfo.hThread);
		DWORD waitResult = WaitForSingleObject(processInfo.hProcess, timeout);
		if(waitResult != WAIT_OBJECT_0)
		{
			TerminateProcess(processInfo.hProcess, 1);
			WaitForSingleObject(processInfo.hProcess, 1000);
		}

		char buffer[256];
		DWORD bytesRead = 0;
		while(ReadFile(outputRead, buffer, sizeof(buffer), &bytesRead, NULL) && bytesRead > 0)
		{
			output->append(buffer, bytesRead);
		}
		CloseHandle(outputRead);

		bool success = waitResult == WAIT_OBJECT_0 &&
			GetExitCodeProcess(processInfo.hProcess, exitCode) && *exitCode == 0;
		CloseHandle(processInfo.hProcess);
		return success;
	}

	static int queryIntegrationPort(const std::wstring &executable)
	{
		std::string output;
		DWORD exitCode = 0;
		if(!runAndCapture(executable, L"--get-integration-port", 5000, &output, &exitCode))
		{
			return INTEGRATION_UNKNOWN;
		}

		size_t first = output.find_first_not_of(" \t\r\n");
		if(first == std::string::npos) return INTEGRATION_UNKNOWN;
		size_t last = output.find_last_not_of(" \t\r\n");
		output = output.substr(first, last - first + 1);

		char *end = NULL;
		long port = strtol(output.c_str(), &end, 10);
		if(!end || *end != '\0') return INTEGRATION_UNKNOWN;
		if(port == INTEGRATION_DISABLED) return INTEGRATION_DISABLED;
		if(port < 1 || port > 65535) return INTEGRATION_UNKNOWN;
		return static_cast<int>(port);
	}

	static bool startIfNotStarted(const std::wstring &executable)
	{
		SHELLEXECUTEINFOW executeInfo;
		ZeroMemory(&executeInfo, sizeof(executeInfo));
		executeInfo.cbSize = sizeof(executeInfo);
		executeInfo.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
		executeInfo.lpFile = executable.c_str();
		executeInfo.lpParameters = L"--start-if-not-started";
		executeInfo.nShow = SW_HIDE;

		BOOL started = ShellExecuteExW(&executeInfo);
		if(started && executeInfo.hProcess) CloseHandle(executeInfo.hProcess);
		return started != FALSE;
	}

	static int getReadyIntegrationPort(const std::wstring &executable)
	{
		int port = queryIntegrationPort(executable);
		if(port == INTEGRATION_DISABLED)
		{
			throw "AB Download Manager browser integration is disabled";
		}
		if(port > 0) return port;
		if(!startIfNotStarted(executable))
		{
			throw "Can't start AB Download Manager";
		}

		DWORD startTick = GetTickCount();
		while(GetTickCount() - startTick < INTEGRATION_START_TIMEOUT)
		{
			Sleep(INTEGRATION_POLL_DELAY);
			port = queryIntegrationPort(executable);
			if(port > 0) return port;
		}

		if(port == INTEGRATION_DISABLED)
		{
			throw "AB Download Manager browser integration is disabled";
		}
		throw "AB Download Manager integration did not become ready";
	}

	static std::string effectiveReferer(const JobInfo *jobInfo)
	{
		std::string referer = utf8::narrow(jobInfo->referer);
		if(referer.empty()) referer = utf8::narrow(jobInfo->dlpageReferer);
		return referer;
	}

	static std::string effectiveFileName(const LinkInfo &link)
	{
		std::string filename = utf8::narrow(link.filename);
		std::string extension = utf8::narrow(link.extension);
		if(!filename.empty() && !extension.empty() &&
			filename.find_last_of('.') == std::string::npos)
		{
			if(extension[0] != '.') filename += ".";
			filename += extension;
		}
		return filename;
	}

	static Json createRequest(const JobInfo *jobInfo)
	{
		Json items = Json::Parse("[]");
		std::string referer = effectiveReferer(jobInfo);
		std::string userAgent = utf8::narrow(jobInfo->useragent);
		std::string pageCookies = utf8::narrow(jobInfo->dlpageCookies);

		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			const LinkInfo &link = jobInfo->links[i];
			std::string cookies = utf8::narrow(link.cookies);
			if(cookies.empty()) cookies = pageCookies;

			Json headers = Json::Parse("{}");
			if(!referer.empty()) headers.AddProperty("Referer", Json(referer));
			if(!cookies.empty()) headers.AddProperty("Cookie", Json(cookies));
			if(!userAgent.empty()) headers.AddProperty("User-Agent", Json(userAgent));

			Json item = Json::Parse("{}");
			item.AddProperty("link", Json(utf8::narrow(link.url)));
			item.AddProperty("downloadPage", referer.empty() ? Json() : Json(referer));
			item.AddProperty("headers", headers.IsEmpty() ? Json() : headers);
			std::string filename = effectiveFileName(link);
			item.AddProperty("suggestedName", filename.empty() ? Json() : Json(filename));
			item.AddProperty("type", Json("http"));
			items.Push(item);
		}

		bool quiet = jobInfo->optype == OP_QET;
		Json options = Json::Parse("{}");
		options.AddProperty("silentAdd", Json(quiet));
		options.AddProperty("silentStart", Json(quiet));

		Json request = Json::Parse("{}");
		request.AddProperty("items", items);
		request.AddProperty("options", options);
		return request;
	}

	static bool postAddRequest(int port, const std::string &json)
	{
		HINTERNET session = InternetOpenW(L"Grabby FlashGot",
			INTERNET_OPEN_TYPE_DIRECT, NULL, NULL, 0);
		if(!session) return false;

		DWORD timeout = 5000;
		InternetSetOption(session, INTERNET_OPTION_CONNECT_TIMEOUT, &timeout, sizeof(timeout));
		InternetSetOption(session, INTERNET_OPTION_SEND_TIMEOUT, &timeout, sizeof(timeout));
		InternetSetOption(session, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));

		HINTERNET connection = InternetConnectW(session, L"localhost",
			static_cast<INTERNET_PORT>(port), NULL, NULL, INTERNET_SERVICE_HTTP, 0, 0);
		if(!connection)
		{
			InternetCloseHandle(session);
			return false;
		}

		const wchar_t *acceptTypes[] = { L"text/plain", NULL };
		HINTERNET request = HttpOpenRequestW(connection, L"POST", L"/add", NULL, NULL,
			acceptTypes, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
		if(!request)
		{
			InternetCloseHandle(connection);
			InternetCloseHandle(session);
			return false;
		}

		const wchar_t *headers = L"Content-Type: application/json; charset=utf-8\r\n";
		BOOL sent = HttpSendRequestW(request, headers, static_cast<DWORD>(wcslen(headers)),
			const_cast<char *>(json.data()), static_cast<DWORD>(json.size()));
		DWORD statusCode = 0;
		DWORD statusCodeSize = sizeof(statusCode);
		BOOL hasStatus = sent && HttpQueryInfoW(request,
			HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER,
			&statusCode, &statusCodeSize, NULL);

		InternetCloseHandle(request);
		InternetCloseHandle(connection);
		InternetCloseHandle(session);
		return hasStatus && statusCode == HTTP_STATUS_OK;
	}

public:

	const char * getName() { return "AB Download Manager"; }

	void check()
	{
		findProgram();
	}

	void dispatch(const JobInfo *jobInfo)
	{
		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			if(!utf8::narrow(jobInfo->links[i].postdata).empty())
			{
				throw "AB Download Manager does not support POST download data";
			}
		}
		if(jobInfo->dlcount < 1) return;

		std::wstring executable = findProgram();
		int port = getReadyIntegrationPort(executable);
		Json request = createRequest(jobInfo);
		if(!postAddRequest(port, request.ToStringOrderedTrimmed()))
		{
			throw "AB Download Manager rejected the download request";
		}
	}
};


static char g_fluxDownError[1024];

class DMSFluxDown :
	public DMSupport
{
private:

	static const DWORD READY_TIMEOUT_MS = 20000;
	static const DWORD READY_POLL_DELAY_MS = 250;

	static std::wstring trimPath(const std::wstring &path)
	{
		size_t first = path.find_first_not_of(L" \t\r\n\"");
		if(first == std::wstring::npos) return L"";

		size_t last = path.find_last_not_of(L" \t\r\n\"");
		return path.substr(first, last - first + 1);
	}

	static bool fileExists(const std::wstring &path)
	{
		DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES &&
			!(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	static std::wstring environmentValue(const wchar_t *name)
	{
		DWORD length = GetEnvironmentVariableW(name, NULL, 0);
		if(length == 0) return L"";
		std::vector<wchar_t> buffer(length, L'\0');
		DWORD got = GetEnvironmentVariableW(name, &buffer[0], length);
		if(got == 0 || got >= length) return L"";
		return std::wstring(&buffer[0], got);
	}

	static bool readRegistryString(HKEY baseKey, const wchar_t *keyPath,
		const wchar_t *valueName, std::wstring *value)
	{
		const REGSAM views[] = { 0, KEY_WOW64_64KEY, KEY_WOW64_32KEY };
		for(size_t i = 0; i < sizeof(views) / sizeof(views[0]); i++)
		{
			HKEY key = NULL;
			if(RegOpenKeyExW(baseKey, keyPath, 0, KEY_QUERY_VALUE | views[i], &key) != ERROR_SUCCESS)
			{
				continue;
			}

			DWORD type = 0;
			DWORD size = 0;
			LONG result = RegQueryValueExW(key, valueName, NULL, &type, NULL, &size);
			if(result == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > 0)
			{
				std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
				result = RegQueryValueExW(key, valueName, NULL, &type,
					reinterpret_cast<LPBYTE>(&buffer[0]), &size);
				if(result == ERROR_SUCCESS)
				{
					std::wstring candidate(&buffer[0]);
					if(type == REG_EXPAND_SZ)
					{
						DWORD expandedLength = ExpandEnvironmentStringsW(candidate.c_str(), NULL, 0);
						if(expandedLength > 0)
						{
							std::vector<wchar_t> expanded(expandedLength, L'\0');
							if(ExpandEnvironmentStringsW(candidate.c_str(), &expanded[0], expandedLength))
							{
								candidate.assign(&expanded[0]);
							}
						}
					}
					candidate = trimPath(candidate);
					RegCloseKey(key);
					if(!candidate.empty())
					{
						*value = candidate;
						return true;
					}
					continue;
				}
			}
			RegCloseKey(key);
		}
		return false;
	}

	static std::wstring directoryOf(const std::wstring &path)
	{
		size_t separator = path.find_last_of(L"\\/");
		if(separator == std::wstring::npos) return L"";
		return path.substr(0, separator);
	}

	static std::wstring displayIconExecutable(const std::wstring &value)
	{
		std::wstring path = trimPath(value);
		if(path.empty()) return L"";

		if(path[0] == L'"')
		{
			size_t end = path.find(L'"', 1);
			path = (end == std::wstring::npos) ? path.substr(1) : path.substr(1, end - 1);
		}
		size_t comma = path.find(L',');
		if(comma != std::wstring::npos) path = path.substr(0, comma);
		path = trimPath(path);
		return fileExists(path) ? path : L"";
	}

	static bool hasInstallationIn(const std::wstring &directory)
	{
		if(directory.empty()) return false;
		return fileExists(directory + L"\\fluxdown-agent.exe") ||
			fileExists(directory + L"\\fluxdown-desktop.exe");
	}

	static std::wstring resolveConfiguredInstallDir()
	{
		std::wstring candidate = trimPath(getConfiguredDownloaderPath("FluxDown"));
		if(candidate.empty()) return L"";
		if(fileExists(candidate))
		{
			std::wstring directory = directoryOf(candidate);
			return hasInstallationIn(directory) ? directory : L"";
		}
		while(candidate.size() > 3 &&
			(candidate[candidate.size() - 1] == L'\\' || candidate[candidate.size() - 1] == L'/'))
		{
			candidate.erase(candidate.size() - 1);
		}
		return hasInstallationIn(candidate) ? candidate : L"";
	}

	static std::wstring findInstallDir()
	{
		std::wstring configured = resolveConfiguredInstallDir();
		if(!configured.empty()) return configured;

		const wchar_t *uninstallKeys[] = {
			L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\{B7E3F2A1-5C4D-4E8F-9A6B-1D2E3F4A5B6C}_is1",
			L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\FluxDown",
			L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\FluxDown_is1"
		};
		const HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
		for(size_t r = 0; r < sizeof(roots) / sizeof(roots[0]); r++)
		{
			for(size_t k = 0; k < sizeof(uninstallKeys) / sizeof(uninstallKeys[0]); k++)
			{
				std::wstring location;
				if(readRegistryString(roots[r], uninstallKeys[k], L"InstallLocation", &location))
				{
					location = trimPath(location);
					if(hasInstallationIn(location)) return location;
				}

				std::wstring icon;
				if(readRegistryString(roots[r], uninstallKeys[k], L"DisplayIcon", &icon))
				{
					std::wstring executable = displayIconExecutable(icon);
					if(!executable.empty())
					{
						std::wstring directory = directoryOf(executable);
						if(hasInstallationIn(directory)) return directory;
					}
				}
			}
		}

		std::wstring localAppData = environmentValue(L"LOCALAPPDATA");
		if(!localAppData.empty())
		{
			std::wstring directory = localAppData + L"\\Programs\\FluxDown";
			if(hasInstallationIn(directory)) return directory;
		}

		const wchar_t *programVariables[] = { L"ProgramFiles", L"ProgramW6432" };
		for(size_t i = 0; i < sizeof(programVariables) / sizeof(programVariables[0]); i++)
		{
			std::wstring base = environmentValue(programVariables[i]);
			if(!base.empty())
			{
				std::wstring directory = base + L"\\FluxDown";
				if(hasInstallationIn(directory)) return directory;
			}
		}

		throw "Can't find FluxDown installation";
	}

	static bool launchExecutable(const std::wstring &executable, const wchar_t *arguments,
		int showCommand = SW_HIDE)
	{
		if(fgNeedsShellLaunch() &&
			fgShellLaunch(executable, arguments ? arguments : L"", showCommand))
		{
			return true;
		}

		SHELLEXECUTEINFOW executeInfo;
		ZeroMemory(&executeInfo, sizeof(executeInfo));
		executeInfo.cbSize = sizeof(executeInfo);
		executeInfo.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
		executeInfo.lpFile = executable.c_str();
		executeInfo.lpParameters = arguments;
		executeInfo.nShow = showCommand;

		BOOL started = ShellExecuteExW(&executeInfo);
		if(started && executeInfo.hProcess) CloseHandle(executeInfo.hProcess);
		return started != FALSE;
	}

	static void throwFluxError(const std::string &detail)
	{
		if(detail == "Unauthorized")
		{
			sprintf_s(g_fluxDownError, sizeof(g_fluxDownError),
				"FluxDown rejected the request: invalid or missing access token "
				"(check gatewayUserToken in FluxDown's agent-state.json)");
		}
		else
		{
			sprintf_s(g_fluxDownError, sizeof(g_fluxDownError), "FluxDown: %s", detail.c_str());
		}
		throw (const char *)g_fluxDownError;
	}

	static bool fgNmhSuccess(const std::string &response, std::string *error)
	{
		size_t first = response.find('{');
		size_t last = response.rfind('}');
		if(first == std::string::npos || last == std::string::npos || last < first)
		{
			*error = "invalid response from the FluxDown Native Messaging host";
			return false;
		}
		try
		{
			Json parsed = Json::Parse(response.substr(first, last - first + 1).c_str());
			if(parsed.IsObject() && parsed.Contains("success") &&
				parsed["success"].IsBool())
			{
				if(parsed["success"].AsBool()) return true;
				std::string message = "request failed";
				if(parsed.Contains("message") && parsed["message"].IsString())
				{
					message = parsed["message"].AsString();
				}
				*error = message;
				return false;
			}
		}
		catch(...)
		{
		}
		*error = "invalid response from the FluxDown Native Messaging host";
		return false;
	}

	static Json createNmhItem(const JobInfo *jobInfo, const LinkInfo &link)
	{
		std::string referer = effectiveReferer(jobInfo);
		std::string userAgent = utf8::narrow(jobInfo->useragent);
		std::string cookies = utf8::narrow(link.cookies);
		if(cookies.empty()) cookies = utf8::narrow(jobInfo->dlpageCookies);
		std::string filename = effectiveFileName(link);
		std::string directory = utf8::narrow(jobInfo->directory);

		Json item = Json::Parse("{}");
		item.AddProperty("url", Json(utf8::narrow(link.url)));
		if(!filename.empty()) item.AddProperty("filename", Json(filename));
		if(!directory.empty()) item.AddProperty("saveDir", Json(directory));
		if(!referer.empty()) item.AddProperty("referrer", Json(referer));
		if(!cookies.empty()) item.AddProperty("cookies", Json(cookies));
		if(!userAgent.empty())
		{
			Json headers = Json::Parse("{}");
			headers.AddProperty("User-Agent", Json(userAgent));
			item.AddProperty("headers", headers);
		}
		return item;
	}

	static std::string createNmhRequest(const JobInfo *jobInfo)
	{
		// The app deserializes the whole frame with a flattened payload: the
		// DownloadRequest fields sit at the top level of the message (and
		// batch_download carries an "items" array the same way).
		if(jobInfo->dlcount == 1)
		{
			Json request = createNmhItem(jobInfo, jobInfo->links[0]);
			request.AddProperty("action", Json("download"));
			request.AddProperty("msg_id", Json(1));
			return request.ToStringOrderedTrimmed();
		}

		Json request = Json::Parse("{}");
		request.AddProperty("action", Json("batch_download"));
		request.AddProperty("msg_id", Json(1));
		Json items = Json::Parse("[]");
		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			items.Push(createNmhItem(jobInfo, jobInfo->links[i]));
		}
		request.AddProperty("items", items);
		return request.ToStringOrderedTrimmed();
	}

	static std::string effectiveReferer(const JobInfo *jobInfo)
	{
		std::string referer = utf8::narrow(jobInfo->referer);
		if(referer.empty()) referer = utf8::narrow(jobInfo->dlpageReferer);
		return referer;
	}

	static std::string effectiveFileName(const LinkInfo &link)
	{
		std::string filename = utf8::narrow(link.filename);
		std::string extension = utf8::narrow(link.extension);
		if(!filename.empty() && !extension.empty() &&
			filename.find_last_of('.') == std::string::npos)
		{
			if(extension[0] != '.') filename += ".";
			filename += extension;
		}
		return filename;
	}

	static Json createAddUriRequest(int id, const JobInfo *jobInfo, const LinkInfo &link)
	{
		std::string referer = effectiveReferer(jobInfo);
		std::string userAgent = utf8::narrow(jobInfo->useragent);
		std::string cookies = utf8::narrow(link.cookies);
		if(cookies.empty()) cookies = utf8::narrow(jobInfo->dlpageCookies);
		std::string filename = effectiveFileName(link);
		std::string directory = utf8::narrow(jobInfo->directory);

		Json options = Json::Parse("{}");
		if(!filename.empty()) options.AddProperty("out", Json(filename));
		if(!directory.empty()) options.AddProperty("dir", Json(directory));
		if(!referer.empty()) options.AddProperty("referer", Json(referer));
		if(!userAgent.empty()) options.AddProperty("user-agent", Json(userAgent));
		if(!cookies.empty())
		{
			Json headers = Json::Parse("[]");
			headers.Push(Json("Cookie: " + cookies));
			options.AddProperty("header", headers);
		}

		Json uris = Json::Parse("[]");
		uris.Push(Json(utf8::narrow(link.url)));

		Json params = Json::Parse("[]");
		params.Push(uris);
		params.Push(options);

		Json request = Json::Parse("{}");
		request.AddProperty("jsonrpc", Json("2.0"));
		request.AddProperty("id", Json(id));
		request.AddProperty("method", Json("aria2.addUri"));
		request.AddProperty("params", params);
		return request;
	}

public:

	const char * getName() { return "FluxDown"; }

	void check()
	{
		findInstallDir();
	}

	void dispatch(const JobInfo *jobInfo)
	{
		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			if(!utf8::narrow(jobInfo->links[i].postdata).empty())
			{
				throw "FluxDown does not support POST download data";
			}
		}
		if(jobInfo->dlcount < 1) return;

		std::wstring installDir = findInstallDir();
		std::wstring nmh = installDir + L"\\fluxdown_nmh.exe";
		std::wstring agent = installDir + L"\\fluxdown-agent.exe";
		if(!fileExists(nmh))
		{
			throw "Can't find the FluxDown Native Messaging host (fluxdown_nmh.exe)";
		}

		// Pre-launch the app through the shell so it runs at Explorer's
		// integrity level; if the NMH spawned it itself it would inherit our
		// (lower) level and UIPI would hide its tray icon. Readiness is probed
		// with a no-launch NMH ping: the NMH discovers the app's IPC endpoint
		// on its own and answers once the app is up.
		bool launched = false;
		DWORD startTick = GetTickCount();
		for(;;)
		{
			std::string response;
			std::string pingError;
			if(fgNmhExchange(nmh, "{\"action\":\"ping\",\"msg_id\":1}", 8000, &response) &&
				fgNmhSuccess(response, &pingError))
			{
				break;
			}
			if(!launched && fileExists(agent))
			{
				launched = true;
				if(!launchExecutable(agent, L"--autostart", SW_HIDE))
				{
					throw "Can't start FluxDown";
				}
			}
			if(GetTickCount() - startTick >= READY_TIMEOUT_MS)
			{
				throw "FluxDown did not become ready";
			}
			Sleep(READY_POLL_DELAY_MS);
		}

		// Hand the links over through Native Messaging: the app opens its
		// quick download dialog (unless 免打扰下载 is enabled) instead of
		// starting the download right away.
		std::string response;
		if(!fgNmhExchange(nmh, createNmhRequest(jobInfo), 60000, &response))
		{
			throw "FluxDown did not answer the download request";
		}
		std::string error;
		if(!fgNmhSuccess(response, &error))
		{
			throwFluxError(error);
		}
	}
};


static char g_ghostDownloaderError[1024];

class DMSGhostDownloader :
	public DMSupport
{
private:

	static std::wstring trimPath(const std::wstring &path)
	{
		size_t first = path.find_first_not_of(L" \t\r\n\"");
		if(first == std::wstring::npos) return L"";

		size_t last = path.find_last_not_of(L" \t\r\n\"");
		return path.substr(first, last - first + 1);
	}

	static bool fileExists(const std::wstring &path)
	{
		DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES &&
			!(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	static std::wstring environmentValue(const wchar_t *name)
	{
		DWORD length = GetEnvironmentVariableW(name, NULL, 0);
		if(length == 0) return L"";
		std::vector<wchar_t> buffer(length, L'\0');
		DWORD got = GetEnvironmentVariableW(name, &buffer[0], length);
		if(got == 0 || got >= length) return L"";
		return std::wstring(&buffer[0], got);
	}

	static bool readRegistryString(HKEY baseKey, const wchar_t *keyPath,
		const wchar_t *valueName, std::wstring *value)
	{
		const REGSAM views[] = { 0, KEY_WOW64_64KEY, KEY_WOW64_32KEY };
		for(size_t i = 0; i < sizeof(views) / sizeof(views[0]); i++)
		{
			HKEY key = NULL;
			if(RegOpenKeyExW(baseKey, keyPath, 0, KEY_QUERY_VALUE | views[i], &key) != ERROR_SUCCESS)
			{
				continue;
			}

			DWORD type = 0;
			DWORD size = 0;
			LONG result = RegQueryValueExW(key, valueName, NULL, &type, NULL, &size);
			if(result == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) && size > 0)
			{
				std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
				result = RegQueryValueExW(key, valueName, NULL, &type,
					reinterpret_cast<LPBYTE>(&buffer[0]), &size);
				if(result == ERROR_SUCCESS)
				{
					std::wstring candidate(&buffer[0]);
					if(type == REG_EXPAND_SZ)
					{
						DWORD expandedLength = ExpandEnvironmentStringsW(candidate.c_str(), NULL, 0);
						if(expandedLength > 0)
						{
							std::vector<wchar_t> expanded(expandedLength, L'\0');
							if(ExpandEnvironmentStringsW(candidate.c_str(), &expanded[0], expandedLength))
							{
								candidate.assign(&expanded[0]);
							}
						}
					}
					candidate = trimPath(candidate);
					RegCloseKey(key);
					if(!candidate.empty())
					{
						*value = candidate;
						return true;
					}
					continue;
				}
			}
			RegCloseKey(key);
		}
		return false;
	}

	static std::wstring directoryOf(const std::wstring &path)
	{
		size_t separator = path.find_last_of(L"\\/");
		if(separator == std::wstring::npos) return L"";
		return path.substr(0, separator);
	}

	static std::wstring resolveExecutablePath(const std::wstring &candidate)
	{
		std::wstring path = trimPath(candidate);
		if(path.empty()) return L"";
		if(fileExists(path)) return path;

		DWORD attributes = GetFileAttributesW(path.c_str());
		if(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
		{
			std::wstring directory = path;
			if(directory[directory.size() - 1] != L'\\' && directory[directory.size() - 1] != L'/')
			{
				directory += L"\\";
			}
			std::wstring executable = directory + L"Ghost-Downloader-3.exe";
			if(fileExists(executable)) return executable;
		}
		return L"";
	}

	static std::wstring executableFromCommand(const std::wstring &command)
	{
		std::wstring value = trimPath(command);
		if(value.empty()) return L"";

		if(value[0] == L'"')
		{
			size_t end = value.find(L'"', 1);
			if(end == std::wstring::npos) return L"";
			return resolveExecutablePath(value.substr(1, end - 1));
		}

		std::wstring lower = value;
		CharLowerBuffW(&lower[0], static_cast<DWORD>(lower.size()));
		size_t exePosition = lower.find(L".exe");
		if(exePosition != std::wstring::npos)
		{
			return resolveExecutablePath(value.substr(0, exePosition + 4));
		}

		size_t space = value.find_first_of(L" \t");
		if(space != std::wstring::npos) value = value.substr(0, space);
		return resolveExecutablePath(value);
	}

	static std::wstring findExecutable()
	{
		std::wstring configured = resolveExecutablePath(
			getConfiguredDownloaderPath("Ghost Downloader"));
		if(!configured.empty()) return configured;

		const wchar_t *commandKeys[] = {
			L"Software\\Classes\\ghostdownloader\\shell\\open\\command",
			L"Software\\Classes\\GhostDownloader\\shell\\open\\command"
		};
		const HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
		for(size_t r = 0; r < sizeof(roots) / sizeof(roots[0]); r++)
		{
			for(size_t k = 0; k < sizeof(commandKeys) / sizeof(commandKeys[0]); k++)
			{
				std::wstring command;
				if(readRegistryString(roots[r], commandKeys[k], L"", &command))
				{
					std::wstring executable = executableFromCommand(command);
					if(!executable.empty()) return executable;
				}
			}
		}

		throw "Can't find Ghost Downloader installation";
	}

	static std::string effectiveReferer(const JobInfo *jobInfo)
	{
		std::string referer = utf8::narrow(jobInfo->referer);
		if(referer.empty()) referer = utf8::narrow(jobInfo->dlpageReferer);
		return referer;
	}

	static std::string effectiveFileName(const LinkInfo &link)
	{
		std::string filename = utf8::narrow(link.filename);
		std::string extension = utf8::narrow(link.extension);
		if(!filename.empty() && !extension.empty() &&
			filename.find_last_of('.') == std::string::npos)
		{
			if(extension[0] != '.') filename += ".";
			filename += extension;
		}
		return filename;
	}

	// Settings from GhostDownloader's UserConfig.json (flat by section): the
	// draft dialog on received downloads is governed by
	// Browser.EnableRaiseWindowWhenReceiveMsg, and submissions go through the
	// aria2 RPC compatibility endpoint (Aria2Rpc.Enabled / Port / Token).
	static bool jsonValueIsTrue(const Json &value)
	{
		if(value.IsBool()) return value.AsBool();
		if(value.IsString())
		{
			std::string text = value.AsString();
			for(size_t i = 0; i < text.size(); i++)
			{
				text[i] = (char)tolower((unsigned char)text[i]);
			}
			return text == "true" || text == "1" || text == "yes" || text == "on";
		}
		return false;
	}

	struct GhostConfig
	{
		bool aria2Enabled;
		int port;
		std::string token;
		bool raiseWindow;
		bool found;

		GhostConfig() : aria2Enabled(false), port(16800), token(""),
			raiseWindow(true), found(false) {}
	};

	static GhostConfig loadGhostConfig(const std::wstring &appExecutable)
	{
		GhostConfig config;

		std::wstring appData = environmentValue(L"APPDATA");
		std::wstring localAppData = environmentValue(L"LOCALAPPDATA");
		std::wstring candidates[] = {
			directoryOf(appExecutable) + L"\\GhostDownloader\\UserConfig.json",
			appData.empty() ? L"" : appData + L"\\GhostDownloader\\UserConfig.json",
			localAppData.empty() ? L"" : localAppData + L"\\GhostDownloader\\UserConfig.json"
		};

		for(size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++)
		{
			if(candidates[i].empty() || !fileExists(candidates[i])) continue;

			HANDLE file = CreateFileW(candidates[i].c_str(), GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
				FILE_ATTRIBUTE_NORMAL, NULL);
			if(file == INVALID_HANDLE_VALUE) continue;

			std::string text;
			char buffer[4096];
			DWORD bytesRead = 0;
			while(ReadFile(file, buffer, sizeof(buffer), &bytesRead, NULL) && bytesRead > 0)
			{
				text.append(buffer, bytesRead);
			}
			CloseHandle(file);

			try
			{
				Json root = Json::Parse(text.c_str());
				if(!root.IsObject()) continue;

				if(root.Contains("Aria2Rpc") && root["Aria2Rpc"].IsObject())
				{
					const Json &aria2 = root["Aria2Rpc"];
					if(aria2.Contains("Enabled"))
					{
						config.aria2Enabled = jsonValueIsTrue(aria2["Enabled"]);
					}
					if(aria2.Contains("Port") && aria2["Port"].IsNumber())
					{
						int port = aria2["Port"].AsInt();
						if(port > 0 && port < 65536) config.port = port;
					}
					if(aria2.Contains("Token") && aria2["Token"].IsString())
					{
						config.token = aria2["Token"].AsString();
					}
				}
				if(root.Contains("Browser") && root["Browser"].IsObject() &&
					root["Browser"].Contains("EnableRaiseWindowWhenReceiveMsg"))
				{
					config.raiseWindow = jsonValueIsTrue(
						root["Browser"]["EnableRaiseWindowWhenReceiveMsg"]);
				}
				config.found = true;
				break;
			}
			catch(...)
			{
			}
		}
		return config;
	}

	static Json createAddUriRequest(const JobInfo *jobInfo, const LinkInfo &link,
		const std::string &token)
	{
		std::string referer = effectiveReferer(jobInfo);
		std::string userAgent = utf8::narrow(jobInfo->useragent);
		std::string cookies = utf8::narrow(link.cookies);
		if(cookies.empty()) cookies = utf8::narrow(jobInfo->dlpageCookies);
		std::string filename = effectiveFileName(link);
		std::string directory = utf8::narrow(jobInfo->directory);

		Json options = Json::Parse("{}");
		if(!filename.empty()) options.AddProperty("out", Json(filename));
		if(!directory.empty()) options.AddProperty("dir", Json(directory));
		if(!referer.empty()) options.AddProperty("referer", Json(referer));
		if(!userAgent.empty()) options.AddProperty("user-agent", Json(userAgent));
		if(!cookies.empty())
		{
			Json headers = Json::Parse("[]");
			headers.Push(Json("Cookie: " + cookies));
			options.AddProperty("header", headers);
		}

		Json uris = Json::Parse("[]");
		uris.Push(Json(utf8::narrow(link.url)));

		Json params = Json::Parse("[]");
		if(!token.empty()) params.Push(Json("token:" + token));
		params.Push(uris);
		params.Push(options);

		Json request = Json::Parse("{}");
		request.AddProperty("jsonrpc", Json("2.0"));
		request.AddProperty("id", Json(1));
		request.AddProperty("method", Json("aria2.addUri"));
		request.AddProperty("params", params);
		return request;
	}

	static bool launchExecutable(const std::wstring &executable, const wchar_t *arguments,
		int showCommand)
	{
		if(fgNeedsShellLaunch() &&
			fgShellLaunch(executable, arguments ? arguments : L"", showCommand))
		{
			return true;
		}

		SHELLEXECUTEINFOW executeInfo;
		ZeroMemory(&executeInfo, sizeof(executeInfo));
		executeInfo.cbSize = sizeof(executeInfo);
		executeInfo.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
		executeInfo.lpFile = executable.c_str();
		executeInfo.lpParameters = arguments;
		executeInfo.nShow = showCommand;

		BOOL started = ShellExecuteExW(&executeInfo);
		if(started && executeInfo.hProcess) CloseHandle(executeInfo.hProcess);
		return started != FALSE;
	}

public:

	const char * getName() { return "Ghost Downloader"; }

	void check()
	{
		findExecutable();
	}

	void dispatch(const JobInfo *jobInfo)
	{
		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			if(!utf8::narrow(jobInfo->links[i].postdata).empty())
			{
				throw "Ghost Downloader does not support POST download data";
			}
		}
		if(jobInfo->dlcount < 1) return;

		std::wstring executable = findExecutable();
		GhostConfig config = loadGhostConfig(executable);
		if(config.found && !config.aria2Enabled)
		{
			throw "Ghost Downloader's aria2 RPC compatibility is disabled "
				"(enable it in Ghost Downloader's settings; dialog mode submits "
				"through that endpoint so its task window can open)";
		}
		if(config.found && !config.raiseWindow)
		{
			throw "Ghost Downloader is set to receive downloads silently "
				"(enable its task window option for dialog mode)";
		}

		const std::wstring imageName =
			executable.substr(executable.find_last_of(L"\\/") + 1);
		if(!fgProcessRunning(imageName.c_str()))
		{
			// Start through the shell so the app runs at Explorer's integrity
			// level and keeps its tray icon; the launch also opens the window,
			// which the incoming draft dialog attaches to.
			if(!launchExecutable(executable, NULL, SW_SHOWNORMAL))
			{
				throw "Can't start Ghost Downloader";
			}
		}

		// Wait until the aria2 RPC endpoint answers (any HTTP status means the
		// port is alive; the service answers 400 to a bare getVersion).
		const std::string versionBody =
			"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"aria2.getVersion\",\"params\":[]}";
		DWORD startTick = GetTickCount();
		for(;;)
		{
			std::string response;
			DWORD statusCode = 0;
			if(fgPostJson(config.port, std::string(), versionBody, 1500, &response, &statusCode))
			{
				break;
			}
			if(GetTickCount() - startTick >= 20000)
			{
				throw "Ghost Downloader did not become ready";
			}
			Sleep(250);
		}

		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			Json request = createAddUriRequest(jobInfo, jobInfo->links[i], config.token);
			std::string response;
			DWORD statusCode = 0;
			if(!fgPostJson(config.port, std::string(), request.ToStringOrderedTrimmed(),
				20000, &response, &statusCode))
			{
				throw "Ghost Downloader's aria2 RPC port is not reachable";
			}
			if(statusCode != 200)
			{
				sprintf_s(g_ghostDownloaderError, sizeof(g_ghostDownloaderError),
					"Ghost Downloader rejected the download request (HTTP %lu)",
					static_cast<unsigned long>(statusCode));
				throw (const char *)g_ghostDownloaderError;
			}
			std::string rpcError;
			if(!fgParseRpcResponse(response, &rpcError))
			{
				sprintf_s(g_ghostDownloaderError, sizeof(g_ghostDownloaderError),
					"Ghost Downloader rejected download link %d: %s", i + 1, rpcError.c_str());
				throw (const char *)g_ghostDownloaderError;
			}
		}
	}
};


static char g_mdmError[1024];

class DMSMisterDownloadManager :
	public DMSupport
{
private:

	static bool fileExists(const std::wstring &path)
	{
		DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES &&
			!(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	static std::wstring directoryOf(const std::wstring &path)
	{
		size_t separator = path.find_last_of(L"\\/");
		if(separator == std::wstring::npos) return L"";
		return path.substr(0, separator);
	}

	static std::wstring trimPath(const std::wstring &path)
	{
		size_t first = path.find_first_not_of(L" \t\r\n\"");
		if(first == std::wstring::npos) return L"";

		size_t last = path.find_last_not_of(L" \t\r\n\"");
		return path.substr(first, last - first + 1);
	}

	static std::wstring singleLine(const std::wstring &value)
	{
		std::wstring result;
		result.reserve(value.size());
		for(size_t i = 0; i < value.size(); i++)
		{
			if(value[i] != L'\r' && value[i] != L'\n') result.push_back(value[i]);
		}
		return result;
	}

	static std::wstring quoteArgument(const std::wstring &argument)
	{
		if(argument.empty()) return L"\"\"";
		if(argument.find_first_of(L" \t\n\v\"") == std::wstring::npos) return argument;

		std::wstring result = L"\"";
		size_t backslashes = 0;
		for(size_t i = 0; i < argument.size(); i++)
		{
			wchar_t ch = argument[i];
			if(ch == L'\\')
			{
				backslashes++;
			}
			else if(ch == L'"')
			{
				result.append(backslashes * 2 + 1, L'\\');
				result.push_back(L'"');
				backslashes = 0;
			}
			else
			{
				result.append(backslashes, L'\\');
				backslashes = 0;
				result.push_back(ch);
			}
		}
		result.append(backslashes * 2, L'\\');
		result.push_back(L'"');
		return result;
	}

	static bool isInstallationIn(const std::wstring &directory)
	{
		return !directory.empty() &&
			fileExists(directory + L"\\misterdownloadmanager-cli.exe");
	}

	static std::wstring directoryFromCandidate(const std::wstring &candidate)
	{
		std::wstring value = trimPath(candidate);
		if(value.empty()) return L"";

		if(fileExists(value))
		{
			std::wstring directory = directoryOf(value);
			return isInstallationIn(directory) ? directory : L"";
		}

		while(value.size() > 3 &&
			(value[value.size() - 1] == L'\\' || value[value.size() - 1] == L'/'))
		{
			value.erase(value.size() - 1);
		}
		return isInstallationIn(value) ? value : L"";
	}

	static std::wstring findInstallDir()
	{
		std::wstring directory = directoryFromCandidate(
			getConfiguredDownloaderPath("Mister"));
		if(!directory.empty()) return directory;

		const HKEY bases[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
		const REGSAM views[] = { 0, KEY_WOW64_64KEY, KEY_WOW64_32KEY };
		for(size_t b = 0; b < sizeof(bases) / sizeof(bases[0]); b++)
		{
			for(size_t v = 0; v < sizeof(views) / sizeof(views[0]); v++)
			{
				HKEY uninstall = NULL;
				if(RegOpenKeyExW(bases[b],
					L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
					0, KEY_READ | views[v], &uninstall) != ERROR_SUCCESS)
				{
					continue;
				}

				DWORD index = 0;
				wchar_t keyName[256];
				for(;;)
				{
					DWORD nameLength = sizeof(keyName) / sizeof(keyName[0]);
					if(RegEnumKeyExW(uninstall, index, keyName, &nameLength,
						NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
					index++;

					wchar_t lowered[256];
					wcscpy_s(lowered, keyName);
					CharLowerBuffW(lowered, nameLength);
					if(wcsstr(lowered, L"misterdownloadmanager") == NULL) continue;

					HKEY key = NULL;
					if(RegOpenKeyExW(uninstall, keyName, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
					{
						continue;
					}

					wchar_t value[1024];
					DWORD size = sizeof(value);
					std::wstring location;
					if(RegQueryValueExW(key, L"InstallLocation", NULL, NULL,
						reinterpret_cast<LPBYTE>(value), &size) == ERROR_SUCCESS &&
						value[0] != L'\0')
					{
						location = value;
					}
					else
					{
						size = sizeof(value);
						if(RegQueryValueExW(key, L"DisplayIcon", NULL, NULL,
							reinterpret_cast<LPBYTE>(value), &size) == ERROR_SUCCESS &&
							value[0] != L'\0')
						{
							location = directoryOf(value);
						}
					}
					RegCloseKey(key);

					directory = directoryFromCandidate(location);
					if(!directory.empty())
					{
						RegCloseKey(uninstall);
						return directory;
					}
				}
				RegCloseKey(uninstall);
			}
		}

		throw "Can't find Mister Download Manager installation";
	}

	static std::string effectiveReferer(const JobInfo *jobInfo)
	{
		std::string referer = utf8::narrow(jobInfo->referer);
		if(referer.empty()) referer = utf8::narrow(jobInfo->dlpageReferer);
		return referer;
	}

	static std::string effectiveFileName(const LinkInfo &link)
	{
		std::string filename = utf8::narrow(link.filename);
		std::string extension = utf8::narrow(link.extension);
		if(!filename.empty() && !extension.empty() &&
			filename.find_last_of('.') == std::string::npos)
		{
			if(extension[0] != '.') filename += ".";
			filename += extension;
		}
		return filename;
	}

	static std::wstring buildAddArguments(const JobInfo *jobInfo, const LinkInfo &link)
	{
		std::string referer = effectiveReferer(jobInfo);
		std::string cookies = utf8::narrow(link.cookies);
		if(cookies.empty()) cookies = utf8::narrow(jobInfo->dlpageCookies);
		std::string userAgent = utf8::narrow(jobInfo->useragent);
		std::string filename = effectiveFileName(link);
		std::string directory = utf8::narrow(jobInfo->directory);

		std::wstring arguments = L"--json add " + quoteArgument(utf8::widen(utf8::narrow(link.url)));
		if(!directory.empty())
		{
			arguments += L" -o " + quoteArgument(singleLine(utf8::widen(directory)));
		}
		if(!filename.empty())
		{
			arguments += L" -f " + quoteArgument(singleLine(utf8::widen(filename)));
		}
		if(!referer.empty())
		{
			arguments += L" -r " + quoteArgument(singleLine(utf8::widen(referer)));
		}
		if(!userAgent.empty())
		{
			arguments += L" --user-agent " + quoteArgument(singleLine(utf8::widen(userAgent)));
		}
		if(!cookies.empty())
		{
			arguments += L" -c " + quoteArgument(singleLine(utf8::widen(cookies)));
		}
		// No -s (silent) and no -l (queue without starting): with both off the
		// app opens its Download File Info dialog with these values pre-filled
		// (start now / download later / cancel) and adds nothing until the
		// user decides there.
		return arguments;
	}

	static bool parseCliResult(const std::string &output, DWORD exitCode, std::string *error)
	{
		size_t first = output.find('{');
		size_t last = output.rfind('}');
		if(first != std::string::npos && last != std::string::npos && last > first)
		{
			try
			{
				Json parsed = Json::Parse(output.substr(first, last - first + 1).c_str());
				if(parsed.IsObject() && parsed.Contains("error"))
				{
					std::string message = "request failed";
					const Json &jsonError = parsed["error"];
					if(jsonError.IsString())
					{
						message = jsonError.AsString();
					}
					else if(jsonError.IsObject() && jsonError.Contains("message") &&
						jsonError["message"].IsString())
					{
						message = jsonError["message"].AsString();
					}
					*error = message;
					return false;
				}
			}
			catch(...)
			{
				// fall through to the exit-code based handling below
			}
		}

		if(exitCode != 0)
		{
			std::string trimmed = output;
			while(!trimmed.empty() &&
				(trimmed[trimmed.size() - 1] == '\r' ||
				 trimmed[trimmed.size() - 1] == '\n' ||
				 trimmed[trimmed.size() - 1] == ' '))
			{
				trimmed.erase(trimmed.size() - 1);
			}
			*error = trimmed.empty() ? "command failed" : trimmed;
			return false;
		}
		return true;
	}

	static bool launchExecutable(const std::wstring &executable, int showCommand)
	{
		if(fgNeedsShellLaunch() && fgShellLaunch(executable, L"", showCommand))
		{
			return true;
		}

		SHELLEXECUTEINFOW executeInfo;
		ZeroMemory(&executeInfo, sizeof(executeInfo));
		executeInfo.cbSize = sizeof(executeInfo);
		executeInfo.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
		executeInfo.lpFile = executable.c_str();
		executeInfo.nShow = showCommand;

		BOOL started = ShellExecuteExW(&executeInfo);
		if(started && executeInfo.hProcess) CloseHandle(executeInfo.hProcess);
		return started != FALSE;
	}

	// Make sure the app is running and its automation API is on. Returns true
	// when this dispatch started the app itself (so the caller can skip the
	// final window activation, which the startup already performed).
	static bool ensureAppReady(const std::wstring &cli, const std::wstring &app)
	{
		bool launchedApp = false;
		bool apiTurnedOn = false;

		DWORD startTick = GetTickCount();
		for(;;)
		{
			std::string output;
			DWORD exitCode = 0;
			bool timedOut = false;
			bool finished = fgRunAndCapture(cli, L"status --json", 8000,
				&output, &exitCode, &timedOut);
			if(finished && !timedOut)
			{
				std::string error;
				if(parseCliResult(output, exitCode, &error))
				{
					return launchedApp;
				}

				if(output.find("api-off") != std::string::npos && !apiTurnedOn)
				{
					apiTurnedOn = true;
					std::string apiOutput;
					DWORD apiExit = 0;
					bool apiTimedOut = false;
					if(fgRunAndCapture(cli, L"api on", 8000, &apiOutput, &apiExit, &apiTimedOut) &&
						!apiTimedOut && parseCliResult(apiOutput, apiExit, &error))
					{
						continue;
					}
					parseCliResult(apiOutput, apiExit, &error);
					sprintf_s(g_mdmError, sizeof(g_mdmError),
						"Can't turn on the automation API: %s", error.c_str());
					throw (const char *)g_mdmError;
				}

				if(!launchedApp && output.find("isn't running") != std::string::npos)
				{
					launchedApp = true;
					if(!launchExecutable(app, SW_SHOWNORMAL))
					{
						throw "Can't start Mister Download Manager";
					}
				}
			}

			if(GetTickCount() - startTick >= 25000)
			{
				throw "Mister Download Manager did not become ready";
			}
			Sleep(400);
		}
	}

public:

	const char * getName() { return "Mister"; }

	void check()
	{
		findInstallDir();
	}

	void dispatch(const JobInfo *jobInfo)
	{
		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			if(!utf8::narrow(jobInfo->links[i].postdata).empty())
			{
				throw "Mister Download Manager does not support POST download data";
			}
		}
		if(jobInfo->dlcount < 1) return;

		std::wstring installDir = findInstallDir();
		std::wstring cli = installDir + L"\\misterdownloadmanager-cli.exe";
		std::wstring app = installDir + L"\\misterdownloadmanager.exe";
		if(!fileExists(cli)) throw "Can't find the Mister Download Manager CLI";

		bool launchedApp = ensureAppReady(cli, app);

		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			std::wstring arguments = buildAddArguments(jobInfo, jobInfo->links[i]);
			std::string output;
			DWORD exitCode = 0;
			bool timedOut = false;
			bool finished = fgRunAndCapture(cli, arguments, 600000,
				&output, &exitCode, &timedOut);
			if(timedOut) throw "Mister Download Manager did not confirm the download in time";
			if(!finished) throw "Mister Download Manager CLI did not respond";

			std::string error;
			if(!parseCliResult(output, exitCode, &error))
			{
				sprintf_s(g_mdmError, sizeof(g_mdmError),
					"Mister Download Manager rejected download link %d: %s",
					i + 1, error.c_str());
				throw (const char *)g_mdmError;
			}
		}

		if(!launchedApp)
		{
			// The app was already running: bring its window up like the other
			// download managers do. A second launch forwards to the running
			// instance; if it does not, nothing breaks.
			try
			{
				launchExecutable(app, SW_SHOWNORMAL);
			}
			catch(...)
			{
			}
		}
	}
};


class DMSNeatDownloadManager :
	public DMSupport
{
private:

	static bool fileExists(const char *path)
	{
		struct stat statbuf;
		return path && !stat(path, &statbuf);
	}

	static char *copyString(const char *value)
	{
		size_t len = strlen(value) + 1;
		char *copy = new char[len];
		strcpy_s(copy, len, value);
		return copy;
	}

	static char *findFromUninstall(HKEY baseKey, const char *leafPath)
	{
		HKEY hk;
		char *exe = NULL;
		long res = RegOpenKeyEx(baseKey, leafPath, 0, KEY_QUERY_VALUE, &hk);
		if(res != ERROR_SUCCESS)
		{
			res = RegOpenKeyEx(baseKey, leafPath, 0, KEY_QUERY_VALUE | KEY_WOW64_64KEY, &hk);
		}
		if(res == ERROR_SUCCESS)
		{
			long pathLen = 0;
			if(RegQueryValueEx(hk, "InstallLocation", 0, NULL, NULL, (LPDWORD)&pathLen) == ERROR_SUCCESS)
			{
				char *installPath = new char[pathLen + MAX_PATH + 1];
				if(RegQueryValueEx(hk, "InstallLocation", 0, NULL, (LPBYTE)installPath, (LPDWORD)&pathLen) == ERROR_SUCCESS)
				{
					size_t installPathLen = strlen(installPath);
					if(installPathLen > 0 && installPath[installPathLen - 1] != '\\')
					{
						strcat_s(installPath, pathLen + MAX_PATH + 1, "\\");
					}
					strcat_s(installPath, pathLen + MAX_PATH + 1, "NeatDM.exe");
					if(fileExists(installPath))
					{
						exe = installPath;
						installPath = NULL;
					}
				}
				delete [] installPath;
			}
			RegCloseKey(hk);
		}
		return exe;
	}

	static char *findProgram()
	{
		char *path = NULL;
		if((path = findFromUninstall(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Neat Download Manager_is1")) ||
			(path = findFromUninstall(HKEY_LOCAL_MACHINE, "Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Neat Download Manager_is1")) ||
			(path = findFromUninstall(HKEY_LOCAL_MACHINE, "Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Neat Download Manager_is1")))
		{
			return path;
		}

		char candidate[MAX_PATH];
		if(GetEnvironmentVariable("ProgramFiles(x86)", candidate, MAX_PATH))
		{
			strcat_s(candidate, MAX_PATH, "\\Neat Download Manager\\NeatDM.exe");
			if(fileExists(candidate)) return copyString(candidate);
		}
		if(GetEnvironmentVariable("ProgramFiles", candidate, MAX_PATH))
		{
			strcat_s(candidate, MAX_PATH, "\\Neat Download Manager\\NeatDM.exe");
			if(fileExists(candidate)) return copyString(candidate);
		}

		throw "Can't find Neat Download Manager executable";
	}

	static char *createCmdLine(char *path, bstr_t url)
	{
		char *urlChars = url;
		size_t len = strlen(path) + strlen(urlChars) + 8;
		char *cmdLine = new char[len];
		sprintf_s(cmdLine, len, "\"%s\" \"%s\"", path, urlChars);
		return cmdLine;
	}

	static std::string bstrToString(bstr_t value)
	{
		char *chars = value;
		return chars ? std::string(chars) : std::string("");
	}

	static int hexValue(char c)
	{
		if(c >= '0' && c <= '9') return c - '0';
		if(c >= 'a' && c <= 'f') return c - 'a' + 10;
		if(c >= 'A' && c <= 'F') return c - 'A' + 10;
		return -1;
	}

	static std::string urlDecode(std::string value)
	{
		std::string decoded;
		for(size_t i = 0; i < value.size(); i++)
		{
			if(value[i] == '%' && i + 2 < value.size())
			{
				int hi = hexValue(value[i + 1]);
				int lo = hexValue(value[i + 2]);
				if(hi >= 0 && lo >= 0)
				{
					decoded.push_back((char)((hi << 4) | lo));
					i += 2;
					continue;
				}
			}
			decoded.push_back(value[i]);
		}
		return decoded;
	}

	static std::string stripFragment(std::string url)
	{
		size_t fragment = url.find('#');
		size_t query = url.find('?');
		if(fragment != std::string::npos && (query == std::string::npos || fragment > query))
		{
			url = url.substr(0, fragment);
		}
		return url;
	}

	static std::string getOrigin(const std::string &url)
	{
		size_t scheme = url.find("://");
		if(scheme == std::string::npos) return "";

		size_t originEnd = url.find('/', scheme + 3);
		if(originEnd == std::string::npos) return url;
		return url.substr(0, originEnd);
	}

	static std::string getFileNameFromUrl(std::string url)
	{
		url = stripFragment(url);
		size_t query = url.find('?');
		if(query != std::string::npos)
		{
			url = url.substr(0, query);
		}

		size_t slash = url.find_last_of("/\\");
		std::string filename = slash == std::string::npos ? url : url.substr(slash + 1);
		filename = urlDecode(filename);
		return filename.empty() ? "download" : filename;
	}

	static std::string getEffectiveFileName(const LinkInfo &link, const std::string &url)
	{
		std::string filename = bstrToString(link.filename);
		std::string extension = bstrToString(link.extension);
		if(!filename.empty())
		{
			if(!extension.empty() && filename.find_last_of('.') == std::string::npos)
			{
				if(extension[0] != '.') filename += ".";
				filename += extension;
			}
			return filename;
		}
		return getFileNameFromUrl(url);
	}

	static std::string createDownloadMessage(const JobInfo *jobInfo, const LinkInfo &link)
	{
		std::string url = bstrToString(link.url);
		std::string referer = stripFragment(bstrToString(jobInfo->referer));
		if(referer.empty())
		{
			referer = stripFragment(bstrToString(jobInfo->dlpageReferer));
		}
		std::string cookies = bstrToString(link.cookies);
		if(cookies.empty())
		{
			cookies = bstrToString(jobInfo->dlpageCookies);
		}
		std::string postdata = bstrToString(link.postdata);
		std::string desc = bstrToString(link.desc);
		if(desc.empty())
		{
			desc = getEffectiveFileName(link, url);
		}

		std::string msg = "1:";
		msg += postdata.empty() ? "GET" : "POST";
		msg += "\r\n2:";
		msg += url;
		msg += "\r\n6:normal\r\n";

		msg += "4:";
		msg += desc;
		msg += "\r\n";
		if(!referer.empty())
		{
			std::string origin = getOrigin(referer);
			if(!origin.empty())
			{
				msg += "Origin: ";
				msg += origin;
				msg += "\r\n";
			}
			msg += "Referer: ";
			msg += referer;
			msg += "\r\n5:";
			msg += referer;
			msg += "\r\n";
		}
		if(!cookies.empty())
		{
			msg += "Cookie: ";
			msg += cookies;
			msg += "\r\n";
		}
		if(!postdata.empty())
		{
			msg += "__0NeatPostData9__:";
			msg += postdata;
		}
		return msg;
	}

	static bool sendAll(SOCKET sock, const char *data, int len)
	{
		int sent = 0;
		while(sent < len)
		{
			int ret = send(sock, data + sent, len - sent, 0);
			if(ret <= 0) return false;
			sent += ret;
		}
		return true;
	}

	static bool websocketHandshake(SOCKET sock)
	{
		const char *request =
			"GET /download HTTP/1.1\r\n"
			"Host: 127.0.0.1:10007\r\n"
			"Upgrade: websocket\r\n"
			"Connection: Upgrade\r\n"
			"Origin: moz-extension://64d3e6d6-8a71-4443-b60b-a9b12ff1ec14\r\n"
			"Sec-WebSocket-Key: Rmxhc2hHb3RORE1LZXkxMg==\r\n"
			"Sec-WebSocket-Version: 13\r\n"
			"Sec-WebSocket-Protocol: neatextension.v1\r\n\r\n";

		if(!sendAll(sock, request, (int)strlen(request))) return false;

		char response[1024];
		int len = recv(sock, response, sizeof(response) - 1, 0);
		if(len <= 0) return false;
		response[len] = '\0';
		return strstr(response, " 101 ") != NULL;
	}

	static bool sendWebSocketText(SOCKET sock, const std::string &message)
	{
		if(message.size() > 118784) return false;

		std::string frame;
		frame.push_back((char)0x81);
		if(message.size() <= 125)
		{
			frame.push_back((char)(0x80 | message.size()));
		}
		else if(message.size() <= 65535)
		{
			frame.push_back((char)(0x80 | 126));
			frame.push_back((char)((message.size() >> 8) & 0xff));
			frame.push_back((char)(message.size() & 0xff));
		}
		else
		{
			unsigned __int64 payloadLen = (unsigned __int64)message.size();
			frame.push_back((char)(0x80 | 127));
			for(int i = 7; i >= 0; i--)
			{
				frame.push_back((char)((payloadLen >> (i * 8)) & 0xff));
			}
		}

		unsigned char mask[4] = { 0x46, 0x47, 0x4e, 0x44 };
		frame.append((char *)mask, 4);
		for(size_t i = 0; i < message.size(); i++)
		{
			frame.push_back((char)(message[i] ^ mask[i % 4]));
		}

		return sendAll(sock, frame.c_str(), (int)frame.size());
	}

	static bool dispatchByWebSocket(const JobInfo *jobInfo)
	{
		WSADATA wsaData;
		if(WSAStartup(MAKEWORD(1, 1), &wsaData) != 0) return false;

		bool ok = false;
		SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if(sock != INVALID_SOCKET)
		{
			sockaddr_in addr;
			memset(&addr, 0, sizeof(addr));
			addr.sin_family = AF_INET;
			addr.sin_port = htons(10007);
			addr.sin_addr.s_addr = inet_addr("127.0.0.1");

			if(connect(sock, (sockaddr *)&addr, sizeof(addr)) == 0 && websocketHandshake(sock))
			{
				ok = true;
				for(int i = 0; i < jobInfo->dlcount; i++)
				{
					ok = sendWebSocketText(sock, createDownloadMessage(jobInfo, jobInfo->links[i])) && ok;
				}
			}
			closesocket(sock);
		}

		WSACleanup();
		return ok;
	}

	static bool waitAndDispatchByWebSocket(const JobInfo *jobInfo)
	{
		for(int elapsed = 0; elapsed < DMS_POLL_TIMEOUT; elapsed += DMS_POLL_DELAY)
		{
			if(dispatchByWebSocket(jobInfo)) return true;
			Sleep(DMS_POLL_DELAY);
		}
		return dispatchByWebSocket(jobInfo);
	}

	static void launchProgram()
	{
		char *path = findProgram();
		SHELLEXECUTEINFO sei;
		ZeroMemory(&sei, sizeof(sei));
		sei.cbSize = sizeof(sei);
		sei.fMask = SEE_MASK_NOCLOSEPROCESS;
		sei.lpFile = path;
		sei.nShow = SW_SHOWNORMAL;

		BOOL ret = ShellExecuteEx(&sei);
		if(ret && sei.hProcess) CloseHandle(sei.hProcess);
		delete [] path;
		if(!ret) throw "Can't launch Neat Download Manager";
	}

	static void dispatchByCommandLine(const JobInfo *jobInfo)
	{
		char *path = findProgram();
		BOOL ret = TRUE;

		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			char *cmdLine = createCmdLine(path, jobInfo->links[i].url);
			ret = createProcess(cmdLine, NULL) && ret;
			delete [] cmdLine;
		}

		delete [] path;
		if(!ret) throw "Can't launch Neat Download Manager";
	}

public:

	const char * getName() { return "Neat Download Manager"; }

	void check()
	{
		char *path = findProgram();
		delete [] path;
	}

	void dispatch(const JobInfo *jobInfo)
	{
		if(jobInfo->dlcount < 1) return;

		if(!dispatchByWebSocket(jobInfo))
		{
			launchProgram();
			if(!waitAndDispatchByWebSocket(jobInfo))
			{
				dispatchByCommandLine(jobInfo);
			}
		}
	}
};


class DMSLeechGetBase :
	public DMSupportCOM
{

public:
	
	
	void dispatch(const JobInfo *jobInfo) 
	{	
		HELPER(h);
		CookieManager cm(jobInfo);
		if(jobInfo->dlcount>0) 
		{
			h.invoke(jobInfo->optype==OP_ONE?"AddURL":"Wizard", jobInfo->links[0].url);
		} 
		else 
		{
			h.invoke("Parse",jobInfo->referer);
		}
	}
};

class DMSLeechGet2002 :
	public DMSLeechGetBase
{
	
protected:
	const char * getProgId() 
	{
		return "LeechGetIE.AddURL";
	}
public:
	const char * getName() { return "LeechGet 2002"; }
};

class DMSLeechGet :
	public DMSLeechGetBase
{
protected:
	const char * getProgId() 
	{
		return "LeechGetIE.LeechIE";
	}
public:
	const char * getName() { return "LeechGet"; }
};

class DMSMass_Downloader :
	public DMSupportCOM
{


protected:
	
	const char * getProgId() { return "MassDown.AddUrl.1"; }
	
public:
	
	const char * getName() { return "Mass Downloader"; }

	void dispatch(const JobInfo *jobInfo)
	{
		
		
		int linksCount=jobInfo->dlcount;
		if(linksCount<1) return;
		{
			VARIANT v[3];
			v[2].vt=v[1].vt=v[0].vt=VT_BSTR;
			HELPER(h);
			CookieManager cg(jobInfo);
			DISPID di_AddUrlWithReferer;
			h.getMemberID("AddUrlWithReferer",&di_AddUrlWithReferer);
			
			if(linksCount>1) {
				v[1].bstrVal=v[0].bstrVal=bstr_t("Begin.");
				h.invoke("AddUrl",v,2);
			}
			v[0].bstrVal=jobInfo->referer;
			for(int j=0; j<linksCount; j++) {
				LinkInfo l = jobInfo->links[j];
				v[2].bstrVal=l.url;
				v[1].bstrVal=l.desc;
				h.invoke(&di_AddUrlWithReferer,v,3);
			}
			if(linksCount>1) {
				v[1].bstrVal=v[0].bstrVal=bstr_t("End.");
				h.invoke("AddUrl",v,2);
			}
		}
	}
};

class DMSNetAnts :
	public DMSAddUrlFamily
{
protected:
	const char * getProgId() { return "NetAnts.API"; }
public:
	const char * getName() { return "NetAnts"; }
};

class DMSWestByte :
	public DMSupportCOM
{

public:


	void dispatch(const JobInfo *jobInfo)
	{
		int linksCount=jobInfo->dlcount;
		
		if(linksCount>0)
		{
			
			VARIANT v[2];
			v[0].vt = VT_BSTR ;
			v[0].bstrVal=jobInfo->referer; // referer
			HELPER(h);
			CookieManager cm(jobInfo);
			if(linksCount==1) 
			{
				v[1].vt = VT_BSTR;
				v[1].bstrVal=jobInfo->links[0].url;
				
				h.invoke("AddURL",v,2);
			} 
			else 
			{ 

				FGArray fgArray(linksCount * 2);
				for (int j=0; j < linksCount; j++) {
					LinkInfo l = jobInfo->links[j];
					fgArray.addString(l.url);
					fgArray.addString(l.desc);
				}
				
				fgArray.asVariant(&v[1]);
				
				h.invoke("AddURLs",v,2);

			}
		}
	}
	
};



class DMSOrbit :
	public DMSupportCOM
{
protected:
	const char * getProgId() { return "Orbitmxt.Orbit"; }
	
public:
	const char * getName() { return "Orbit"; }

	void dispatch(const JobInfo *jobInfo)
	{
		CookieManager cm(jobInfo);

		HELPER(h);
		int linksCount=jobInfo->dlcount;
		if(linksCount>0)
		{
			if(linksCount<2)
			{
				LinkInfo link=jobInfo->links[0];
				VARIANT v[4];
				
				v[3].vt=v[2].vt=v[1].vt=v[0].vt=VT_BSTR;
				
				v[0].bstrVal=link.cookies;
				v[1].bstrVal=jobInfo->referer;
				v[2].bstrVal=link.desc;
				v[3].bstrVal=link.url;

				h.invoke("download",v,4);
			}
			else 
			{
				VARIANT v[4];
				FGArray urlArray(linksCount);
				FGArray txtArray(linksCount);
				for(int i = 0; i < linksCount; i++) 
				{
					urlArray.addString( jobInfo->links[i].url );
					txtArray.addString( jobInfo->links[i].desc );
				}

				urlArray.asVariant(&v[3]);
				txtArray.asVariant(&v[2]);
				v[1].vt=v[0].vt=VT_BSTR;
				v[1].bstrVal=jobInfo->referer;
				v[0].bstrVal=jobInfo->links[0].cookies;
				
				h.invoke("downloadList",v, 4);
			}
		}
	}
};


class DMSwxDownloadFast :
	public DMSupport
{

private:
	
	
	static char *findProgram() 
	{
		char *path;
		char *leafPath = "Software\\wxWidgets Program\\wxDownload Fast";
		char *leafName = "ExePath";
		if(	(path = DMSupport::findProgram(HKEY_CURRENT_USER, leafPath, leafName)) ||
			(path = DMSupport::findProgram(HKEY_LOCAL_MACHINE, leafPath, leafName)) // Ma1 20061510
		) return path;
		
		throw "Can't find wxDownload Fast executable";
	}

	static char *createCmdLine(char *path, char *arg) {
		size_t len = strlen(path)+strlen(arg)+8;
		char *cmdLine=new char[len];
		sprintf_s(cmdLine, len, "\"%s\" %s ", path, arg);
		return cmdLine;
	}

public:
	
	const char * getName() { return "wxDownload Fast"; }

	void check() 
	{
		delete findProgram();
	}
	void dispatch(const JobInfo *jobInfo) 
	{
		char *cmdLine=NULL;
		char *path=NULL;
		char *arg;
		char *tgargs=NULL;
		BOOL ret = false;
		if(jobInfo->dlcount)
		{
			char *referer=jobInfo->referer;

			if (jobInfo->dlcount == 1)
			{
				char *pattern="--reference=%s \"%s\"";
				char *url=jobInfo->links[0].url;
				size_t tgargsLen = strlen(referer)+
					strlen(url)+
					strlen(pattern);
				arg = tgargs = new char[tgargsLen];
				sprintf_s(tgargs, tgargsLen, pattern, referer, url);
			}
			else
			{
				char *pattern="--reference=%s --list=\"%s\"";
				FILE * fp; 
				char tmppath[MAX_PATH];
				if (GetTempPath(MAX_PATH, tmppath) == 0)
				{
					strcpy_s(tmppath, MAX_PATH, "c:");
				}
				strcat_s(tmppath, MAX_PATH, "TEMPURL.LST");
				
				if(fopen_s(&fp, tmppath, "w") != 0) 
				{ 
					throw "FlashGot can't create file TEMPURL.LST for wxDownload Fast";
				} 
				for(int j=0,count=jobInfo->dlcount; j<count; j++)
				{
					fputs(jobInfo->links[j].url,fp);
					fputc('\n',fp);
				}
				fclose(fp);
				size_t tgargsLen = strlen(referer)+
					strlen(tmppath)+
					strlen(pattern);
				arg=tgargs=new char[tgargsLen];

				sprintf_s(tgargs, tgargsLen, pattern,referer,tmppath);
			}
			ret=createProcess(cmdLine=createCmdLine(path=findProgram(),
				arg),NULL);
		}

		if(tgargs) delete [] tgargs;
		if(cmdLine)	delete [] cmdLine;
		if(path) delete [] path;

		if(!ret) throw "Can't launch wxDownload Fast";
	}
};



class DMSDownloadAcceleratorManager : 
	public DMSupportNativeHost
{
protected:

	char * getRegPath(){ 
		return "Software\\Mozilla\\NativeMessagingHosts\\com.tensons.dam"; 
	}

public:

	const char * getName() { 
		return "Download Accelerator Manager"; 
	}

	void dispatch(const JobInfo *jobInfo){

		long lc = jobInfo->dlcount;

		std::string referer = utf8::narrow(jobInfo->referer);
		std::string refCookies = utf8::narrow(jobInfo->dlpageCookies);
		std::string useragent = utf8::narrow(jobInfo->useragent);

		Json jsonMsg = Json::Parse("{}");

		if(lc == 1)
		{
			jsonMsg.AddProperty("t", Json(2));
			jsonMsg.AddProperty("u", Json(utf8::narrow(jobInfo->links[0].url)));
			jsonMsg.AddProperty("c", Json(refCookies));
			jsonMsg.AddProperty("r", Json(referer));
			jsonMsg.AddProperty("p", Json(utf8::narrow(jobInfo->links[0].postdata)));
			jsonMsg.AddProperty("i", Json(utf8::narrow(jobInfo->links[0].desc)));
			jsonMsg.AddProperty("a", Json(""));
		}
		else if(lc > 1)
		{
			jsonMsg.AddProperty("t", Json(3));
			std::string urlsStr = "";
			for(int i=0; i<lc; i++)
			{
				urlsStr.append(utf8::narrow(jobInfo->links[i].url));
				urlsStr.append("\\n");
				urlsStr.append(utf8::narrow(jobInfo->links[i].desc));
				//the last url should not have a new line
				if(lc-i>1){
					urlsStr.append("\\n");
				}
			}
			jsonMsg.AddProperty("u", Json(urlsStr));
			jsonMsg.AddProperty("c", Json(refCookies));
			jsonMsg.AddProperty("r", Json(referer));
			jsonMsg.AddProperty("p", Json(""));
			jsonMsg.AddProperty("a", Json(""));
		}

		NativeHost host(getManifestPath(), "dam@tensons.com");

		if(host.init())
		{
			host.waitForOutput(5000);
			std::string init = "{\"t\":1,\"a\":\"" + useragent + "\"}";
			if(host.sendMessage(init.c_str())){
				host.sendMessage(jsonMsg.ToStringOrderedTrimmed().c_str());
			}
		}

		host.close();

	}
};


class DMSDownloadMasterLegacy :
	public DMSWestByte
{
protected:
	const char * getProgId() { return "DMIE.MoveURL"; }
public:
	const char * getName() { return "Download Master"; }
};

static std::string trimDownloadMasterCookiePart(const std::string &value)
{
	std::string::size_type first = value.find_first_not_of(" \t");
	if(first == std::string::npos){
		return "";
	}
	std::string::size_type last = value.find_last_not_of(" \t");
	return value.substr(first, last - first + 1);
}

static Json downloadMasterCookies(const std::string &header)
{
	Json cookies = Json::Parse("[]");
	std::string::size_type start = 0;
	while(start <= header.length())
	{
		std::string::size_type end = header.find(';', start);
		std::string part = header.substr(start,
			end == std::string::npos ? std::string::npos : end - start);
		std::string::size_type equals = part.find('=');
		if(equals != std::string::npos)
		{
			std::string name = trimDownloadMasterCookiePart(part.substr(0, equals));
			std::string value = trimDownloadMasterCookiePart(part.substr(equals + 1));
			if(!name.empty())
			{
				Json cookie = Json::Parse("{}");
				cookie.AddProperty("name", Json(name));
				cookie.AddProperty("value", Json(value));
				cookies.Push(cookie);
			}
		}
		if(end == std::string::npos){
			break;
		}
		start = end + 1;
	}
	return cookies;
}

static std::string downloadMasterCookieHeader(const LinkInfo &link, const JobInfo *jobInfo)
{
	std::string cookies = utf8::narrow(link.cookies);
	if(cookies.empty()){
		cookies = utf8::narrow(jobInfo->dlpageCookies);
	}
	return cookies;
}

static std::string downloadMasterReferer(const JobInfo *jobInfo)
{
	std::string referer = utf8::narrow(jobInfo->referer);
	if(referer.empty()){
		referer = utf8::narrow(jobInfo->dlpageReferer);
	}
	return referer;
}

static Json downloadMasterAddUrlsMessage(const JobInfo *jobInfo,
	const std::vector<int> &linkIndexes, const std::string &referer,
	const std::string &cookies)
{
	Json message = Json::Parse("{}");
	Json urls = Json::Parse("[]");
	Json urlsData = Json::Parse("[]");
	for(std::vector<int>::const_iterator it = linkIndexes.begin(); it != linkIndexes.end(); ++it)
	{
		const LinkInfo &link = jobInfo->links[*it];
		urls.Push(Json(utf8::narrow(link.url)));
		Json data = Json::Parse("{}");
		std::string title = utf8::narrow(link.desc);
		if(title.empty()){
			title = utf8::narrow(link.filename);
		}
		data.AddProperty("title", Json(title));
		urlsData.Push(data);
	}
	message.AddProperty("method", Json("addUrls"));
	message.AddProperty("urls", urls);
	message.AddProperty("urlsdata", urlsData);
	message.AddProperty("referrer", Json(referer));
	message.AddProperty("cookies", downloadMasterCookies(cookies));
	return message;
}

static Json downloadMasterDownloadFileMessage(const LinkInfo &link,
	const std::string &referer,
	const std::string &cookies)
{
	Json message = Json::Parse("{}");
	bool nameSelected = link.filename.length() > 0;
	message.AddProperty("method", Json("downloadFile"));
	message.AddProperty("url", Json(utf8::narrow(link.url)));
	message.AddProperty("referrer", Json(referer));
	message.AddProperty("cookies", downloadMasterCookies(cookies));
	message.AddProperty("isNameSelected", Json(nameSelected));
	if(nameSelected)
	{
		message.AddProperty("filename", Json(utf8::narrow(link.filename)));
		message.AddProperty("extension", Json(utf8::narrow(link.extension)));
	}
	return message;
}

static bool downloadMasterResponseAccepted(const std::string &response,
	const char *property, const char *expectedValue)
{
	try
	{
		Json json = Json::Parse(response.c_str());
		return json.IsObject() && json.Contains(property) && json[property].IsString() &&
			json[property].AsString() == expectedValue;
	}
	catch(...)
	{
		return false;
	}
}

static void sendDownloadMasterNativeMessage(const std::string &manifestPath,
	const Json &message, const char *responseProperty, const char *expectedValue)
{
	NativeHost host(manifestPath, "dm@westbyte.com");
	if(!host.init())
	{
		throw "Can't start Download Master native host";
	}
	std::string response;
	bool sent = host.sendMessage(message.ToStringOrderedTrimmed().c_str(),
		MSG_RESPONSE_TIMEOUT, &response);
	// The host acknowledges before it asynchronously hands the task to Download Master.
	host.close(!sent);
	if(!sent)
	{
		throw "Download Master native host did not respond";
	}
	if(!downloadMasterResponseAccepted(response, responseProperty, expectedValue))
	{
		throw "Download Master rejected the download";
	}
}

class DMSDownloadMaster :
	public DMSupportNativeHost
{
private:
	DMSDownloadMasterLegacy legacy;

	void dispatchSingle(const JobInfo *jobInfo, int linkIndex,
		const std::string &referer)
	{
		const LinkInfo &link = jobInfo->links[linkIndex];
		std::string cookies = downloadMasterCookieHeader(link, jobInfo);
		Json message = downloadMasterDownloadFileMessage(link, referer, cookies);
		sendDownloadMasterNativeMessage(getManifestPath(), message,
			"downloadState", "DOWNLOAD_ACCEPTED");
	}

	void dispatchNative(const JobInfo *jobInfo)
	{
		if(jobInfo->dlcount < 1){
			return;
		}
		for(int i=0; i<jobInfo->dlcount; i++)
		{
			if(jobInfo->links[i].postdata.length() > 0)
			{
				throw "Download Master native host does not support POST data";
			}
		}

		std::string referer = downloadMasterReferer(jobInfo);
		std::string firstCookies = downloadMasterCookieHeader(jobInfo->links[0], jobInfo);
		bool sameCookies = true;
		for(int i=1; i<jobInfo->dlcount; i++)
		{
			if(downloadMasterCookieHeader(jobInfo->links[i], jobInfo) != firstCookies)
			{
				sameCookies = false;
				break;
			}
		}

		if(jobInfo->dlcount == 1 || !sameCookies)
		{
			for(int i=0; i<jobInfo->dlcount; i++)
			{
				dispatchSingle(jobInfo, i, referer);
			}
			return;
		}

		std::vector<int> indexes;
		for(int i=0; i<jobInfo->dlcount; i++)
		{
			indexes.push_back(i);
		}
		Json message = downloadMasterAddUrlsMessage(jobInfo, indexes, referer, firstCookies);
		sendDownloadMasterNativeMessage(getManifestPath(), message, "result", "OK");
	}

protected:
	char * getRegPath()
	{
		return "Software\\Mozilla\\NativeMessagingHosts\\com.westbyte.downloadmaster";
	}

public:
	const char * getName() { return "Download Master"; }

	void check()
	{
		if(getManifestPath().empty())
		{
			legacy.check();
		}
	}

	void dispatch(const JobInfo *jobInfo)
	{
		if(getManifestPath().empty())
		{
			legacy.dispatch(jobInfo);
			return;
		}
		dispatchNative(jobInfo);
	}
};

class DMSXDown :
	public DMSupport
{
private:
	struct Integration
	{
		std::string manifestPath;
		std::string extensionId;
	};

	struct RegistryCandidate
	{
		const wchar_t *keyPath;
		const char *extensionId;
	};

	static std::wstring trimPath(const std::wstring &value)
	{
		std::wstring::size_type first = value.find_first_not_of(L" \t\r\n\"");
		if(first == std::wstring::npos) return L"";
		std::wstring::size_type last = value.find_last_not_of(L" \t\r\n\"");
		return value.substr(first, last - first + 1);
	}

	static bool fileExists(const std::wstring &path)
	{
		DWORD attributes = GetFileAttributesW(path.c_str());
		return attributes != INVALID_FILE_ATTRIBUTES &&
			!(attributes & FILE_ATTRIBUTE_DIRECTORY);
	}

	static bool readRegistryString(HKEY baseKey, const wchar_t *keyPath,
		const wchar_t *valueName, REGSAM view, std::wstring *value)
	{
		HKEY key = NULL;
		if(RegOpenKeyExW(baseKey, keyPath, 0, KEY_QUERY_VALUE | view, &key) != ERROR_SUCCESS)
		{
			return false;
		}

		DWORD type = 0;
		DWORD size = 0;
		LONG result = RegQueryValueExW(key, valueName, NULL, &type, NULL, &size);
		if(result != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || size == 0)
		{
			RegCloseKey(key);
			return false;
		}

		std::vector<wchar_t> buffer(size / sizeof(wchar_t) + 1, L'\0');
		result = RegQueryValueExW(key, valueName, NULL, &type,
			reinterpret_cast<LPBYTE>(&buffer[0]), &size);
		RegCloseKey(key);
		if(result != ERROR_SUCCESS) return false;

		std::wstring candidate(&buffer[0]);
		if(type == REG_EXPAND_SZ)
		{
			DWORD expandedLength = ExpandEnvironmentStringsW(candidate.c_str(), NULL, 0);
			if(expandedLength == 0) return false;
			std::vector<wchar_t> expanded(expandedLength, L'\0');
			if(!ExpandEnvironmentStringsW(candidate.c_str(), &expanded[0], expandedLength))
			{
				return false;
			}
			candidate.assign(&expanded[0]);
		}

		candidate = trimPath(candidate);
		if(candidate.empty()) return false;
		*value = candidate;
		return true;
	}

	static bool normalizePath(const std::wstring &path, std::wstring *normalized)
	{
		DWORD length = GetFullPathNameW(path.c_str(), 0, NULL, NULL);
		if(length == 0) return false;
		std::vector<wchar_t> buffer(length, L'\0');
		if(!GetFullPathNameW(path.c_str(), length, &buffer[0], NULL)) return false;
		normalized->assign(&buffer[0]);
		return true;
	}

	static std::wstring directoryName(const std::wstring &path)
	{
		std::wstring::size_type separator = path.find_last_of(L"/\\");
		return separator == std::wstring::npos ? L"" : path.substr(0, separator + 1);
	}

	static bool isAbsolutePath(const std::wstring &path)
	{
		return (path.size() >= 3 && path[1] == L':' &&
			(path[2] == L'\\' || path[2] == L'/')) ||
			(path.size() >= 2 &&
			(path[0] == L'\\' || path[0] == L'/') &&
			(path[1] == L'\\' || path[1] == L'/'));
	}

	static bool manifestHasValidHost(const std::wstring &manifestPath)
	{
		std::ifstream file(manifestPath.c_str(), std::ios::in | std::ios::binary);
		if(!file) return false;

		std::string manifest;
		std::string line;
		while(std::getline(file, line)) manifest.append(line);
		if(manifest.empty()) return false;

		try
		{
			Json json = Json::Parse(manifest.c_str());
			if(!json.IsObject() || !json.Contains("path") || !json["path"].IsString())
			{
				return false;
			}

			std::wstring hostPath = utf8::widen(json["path"].AsString());
			if(hostPath.empty()) return false;
			if(!isAbsolutePath(hostPath))
			{
				hostPath = directoryName(manifestPath) + hostPath;
			}
			std::wstring normalizedHostPath;
			return normalizePath(hostPath, &normalizedHostPath) && fileExists(normalizedHostPath);
		}
		catch(...)
		{
			return false;
		}
	}

	static bool tryIntegration(const std::wstring &manifestPath,
		const char *extensionId, Integration *integration)
	{
		std::wstring normalizedManifestPath;
		if(!normalizePath(trimPath(manifestPath), &normalizedManifestPath) ||
			!fileExists(normalizedManifestPath) ||
			!manifestHasValidHost(normalizedManifestPath))
		{
			return false;
		}

		integration->manifestPath = utf8::narrow(normalizedManifestPath);
		integration->extensionId = extensionId;
		return true;
	}

	static bool findRegisteredIntegration(Integration *integration)
	{
		static const RegistryCandidate candidates[] = {
			{ L"Software\\Google\\Chrome\\NativeMessagingHosts\\org.xdown.xmsg",
				"kebpgmmmoiggnchlpamiefihdjiaikaf" },
			{ L"Software\\Microsoft\\Edge\\NativeMessagingHosts\\org.xdown.xmsg",
				"fihplhchkdjhgelockhmbapcignjcfhc" },
			{ L"Software\\Mozilla\\NativeMessagingHosts\\org.xdown.xmsg",
				"gatebyebye@outlook.com" }
		};
		static const HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
		static const REGSAM views[] = { 0, KEY_WOW64_64KEY, KEY_WOW64_32KEY };

		for(size_t rootIndex = 0; rootIndex < sizeof(roots) / sizeof(roots[0]); rootIndex++)
		{
			for(size_t candidateIndex = 0;
				candidateIndex < sizeof(candidates) / sizeof(candidates[0]); candidateIndex++)
			{
				for(size_t viewIndex = 0; viewIndex < sizeof(views) / sizeof(views[0]); viewIndex++)
				{
					std::wstring manifestPath;
					if(readRegistryString(roots[rootIndex], candidates[candidateIndex].keyPath,
						NULL, views[viewIndex], &manifestPath) &&
						tryIntegration(manifestPath,
							candidates[candidateIndex].extensionId, integration))
					{
						return true;
					}
				}
			}
		}
		return false;
	}

	static bool findFallbackIntegration(Integration *integration)
	{
		static const REGSAM views[] = { 0, KEY_WOW64_64KEY, KEY_WOW64_32KEY };
		for(size_t viewIndex = 0; viewIndex < sizeof(views) / sizeof(views[0]); viewIndex++)
		{
			std::wstring applicationPath;
			if(!readRegistryString(HKEY_CURRENT_USER, L"Software\\XDown\\setup",
				L"APP_PATH", views[viewIndex], &applicationPath))
			{
				continue;
			}

			std::wstring manifestPath = directoryName(applicationPath) + L"XDownHosts.json";
			if(tryIntegration(manifestPath, "kebpgmmmoiggnchlpamiefihdjiaikaf", integration))
			{
				return true;
			}
		}
		return false;
	}

	static Integration findIntegration()
	{
		Integration integration;
		if(findRegisteredIntegration(&integration) || findFallbackIntegration(&integration))
		{
			return integration;
		}
		throw "Can't find XDown native messaging host";
	}

	static std::string effectiveReferer(const JobInfo *jobInfo)
	{
		std::string referer = utf8::narrow(jobInfo->referer);
		if(referer.empty()) referer = utf8::narrow(jobInfo->dlpageReferer);
		return referer;
	}

	static std::string effectiveFileName(const LinkInfo &link)
	{
		std::string filename = utf8::narrow(link.filename);
		std::string extension = utf8::narrow(link.extension);
		while(!extension.empty() && extension[0] == '.') extension.erase(0, 1);
		if(filename.empty() || extension.empty()) return filename;

		std::string::size_type separator = filename.find_last_of("/\\");
		std::string::size_type dot = filename.find_last_of('.');
		std::string::size_type nameStart = separator == std::string::npos ? 0 : separator + 1;
		bool hasExtension = dot != std::string::npos && dot > nameStart && dot + 1 < filename.size();
		if(!hasExtension)
		{
			filename.append(".");
			filename.append(extension);
		}
		return filename;
	}

	static Json createDownloadsRequest(const JobInfo *jobInfo)
	{
		Json downloads = Json::Parse("[]");
		std::string referer = effectiveReferer(jobInfo);
		std::string userAgent = utf8::narrow(jobInfo->useragent);
		std::string pageCookies = utf8::narrow(jobInfo->dlpageCookies);

		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			const LinkInfo &link = jobInfo->links[i];
			std::string url = utf8::narrow(link.url);
			std::string cookies = utf8::narrow(link.cookies);
			if(cookies.empty()) cookies = pageCookies;

			Json download = Json::Parse("{}");
			download.AddProperty("url", Json(url));
			download.AddProperty("originalUrl", Json(url));
			download.AddProperty("httpReferer", Json(referer));
			download.AddProperty("userAgent", Json(userAgent));
			download.AddProperty("httpCookies", Json(cookies));
			download.AddProperty("httpContentType", Json(""));
			download.AddProperty("httpContentLength", Json("0"));
			download.AddProperty("httpFileName", Json(effectiveFileName(link)));
			downloads.Push(download);
		}

		Json createDownloads = Json::Parse("{}");
		createDownloads.AddProperty("downloads", downloads);

		Json request = Json::Parse("{}");
		request.AddProperty("id", Json("2"));
		request.AddProperty("type", Json("create_downloads"));
		request.AddProperty("create_downloads", createDownloads);
		return request;
	}

	static bool handshakeAccepted(const std::string &response)
	{
		try
		{
			Json json = Json::Parse(response.c_str());
			return json.IsObject() && json.Contains("id") && json["id"].IsString() &&
				json["id"].AsString() == "1" && json.Contains("type") &&
				json["type"].IsString() && json["type"].AsString() == "handshake" &&
				json.Contains("error") && json["error"].IsNumber() &&
				json["error"].AsInt() == 0;
		}
		catch(...)
		{
			return false;
		}
	}

	static bool downloadsAccepted(const std::string &response)
	{
		try
		{
			Json json = Json::Parse(response.c_str());
			return json.IsObject() && json.Contains("id") && json["id"].IsString() &&
				json["id"].AsString() == "2" && json.Contains("result") &&
				json["result"].IsNumber() && json["result"].AsInt() == 1;
		}
		catch(...)
		{
			return false;
		}
	}

public:
	const char * getName() { return "XDown"; }

	void check()
	{
		findIntegration();
	}

	void dispatch(const JobInfo *jobInfo)
	{
		for(int i = 0; i < jobInfo->dlcount; i++)
		{
			if(jobInfo->links[i].postdata.length() > 0)
			{
				throw "XDown native host does not support POST data";
			}
		}
		if(jobInfo->dlcount < 1) return;

		Integration integration = findIntegration();
		NativeHost host(integration.manifestPath, integration.extensionId);
		if(!host.init())
		{
			host.close();
			throw "Can't start XDown native host";
		}

		const char *handshake =
			"{\"id\":\"1\",\"type\":\"handshake\",\"api_version\":\"1\",\"browser\":\"chrome\"}";
		std::string response;
		if(!host.sendMessage(handshake, MSG_RESPONSE_TIMEOUT, &response))
		{
			host.close(true);
			throw "XDown native host did not respond to handshake";
		}
		if(!handshakeAccepted(response))
		{
			host.close(true);
			throw "XDown native host rejected the handshake";
		}

		Json request = createDownloadsRequest(jobInfo);
		std::string requestJson = request.ToStringOrderedTrimmed();
		if(!host.sendMessage(requestJson.c_str(),
			MSG_RESPONSE_TIMEOUT, &response))
		{
			host.close(true);
			throw "XDown native host did not respond to the download request";
		}
		if(!downloadsAccepted(response))
		{
			host.close(true);
			throw "XDown rejected the download request";
		}
		host.close(true);
	}
};

class DMSInternetDownloadAccelerator :
	public DMSWestByte
{
protected:
	const char * getProgId() { return "IDAIE.MoveURLIDA"; }
public:
	const char * getName() { return "Internet Download Accelerator"; }
};

class DMSReGet :
	public DMSupportCOM
{


protected:

	const char * getProgId() { return "ReGetDx.ReGetDownloadApi.1"; }
	
public:
	
	const char * getName() { return "ReGet"; }

	void dispatch(const JobInfo *jobInfo)
	{
		CookieManager cm(jobInfo);
		HELPER(h);

		int linksCount = jobInfo->dlcount;
		if(linksCount == 1){
			LinkInfo l = jobInfo->links[0];
			VARIANT conf;
			conf.vt = VT_BOOL;
			conf.boolVal = VARIANT_TRUE;
			h.set("Url", l.url);
			h.set("Referer", jobInfo->referer);
			h.set("Cookie", l.cookies);
			h.set("Info", l.desc);
			h.set("PostData", l.postdata);
			h.set("Confirmation", &conf);
			h.invoke("AddDownload");
		}
		else
		{
			VARIANT v[5];
			v[4].vt = v[3].vt = v[2].vt = v[1].vt = v[0].vt = VT_BSTR;
			for (long j=0, len=jobInfo->dlcount; j<len ; j++) 
			{ 
				v[4].bstrVal=jobInfo->links[j].url;
				v[3].bstrVal=jobInfo->referer;
				v[2].bstrVal=jobInfo->links[j].cookies;
				v[1].bstrVal=jobInfo->links[j].desc;
				v[0].bstrVal=jobInfo->links[j].postdata;
				h.invoke("AddDownloadToList",v,5);
			}

			h.invoke("FlushDownloadList");
		}
	}
};


class DMSReGet_Legacy :
	public DMSupportCOM
{
	
protected:
	const char * getProgId() 
	{
		return "ClickCatcher.DownloadAllFromContextMenu";
	}
public:
	const char * getName() { return "ReGet(Legacy)"; }
	
	void dispatch(const JobInfo *jobInfo) 
	{	
		int linksCount=jobInfo->dlcount;
		
		VARIANT v[5];
		v[0].vt=v[1].vt=v[2].vt=v[3].vt=v[4].vt=VT_BSTR;
		bstr_t referer=jobInfo->referer; // referer
		
		FGCOMHelper *regetAll=NULL;
		DISPID di_AddDownload;
	
		if(linksCount>1) {
			regetAll=new FGCOMHelper(getProgId());
			regetAll->getMemberID("AddDownloadToList",&di_AddDownload);
		} else if(linksCount==1) {
			LinkInfo l=jobInfo->links[0];
			if(strlen(l.postdata)) {
				try 
				{
					FGCOMHelper dl("ReGetDx.RegetDownloadApi");
					dl.set("Url",l.url);
					dl.set("Referer",referer);
					dl.set("Cookie",l.cookies);
					dl.set("Info",l.desc);
					dl.set("PostData",l.postdata);
					dl.invoke("AddDownload");
					return;
				} catch(...) {}
			}
		}
		CookieManager cm(jobInfo);
		for(int j=0; j<linksCount; j++) 
		{	
			LinkInfo l=jobInfo->links[j];
			
			for(int attempts=120; attempts-->0;) 
			{ // we give ReGet 2mins to wake up
				try 
				{
					FGCOMHelper dl("ClickCatcher.DownloadFromContextMenu");
					
					dl.set("Url",l.url);
					dl.set("Referer",referer);
					dl.set("Info",l.desc);
					dl.set("Cookie",l.cookies); // -- it seems a dummy property, we use CookieManager which works
					if(regetAll) {
						VARIANT vdl;
						vdl.vt=VT_DISPATCH;
						vdl.pdispVal=dl.getIDispatch();
						regetAll->invoke(&di_AddDownload,&vdl,1);
					} else {
						dl.invoke("AddDownload");
					}

					break;
				} 
				catch(_com_error ce)
				{
					Sleep(1000);
					if(attempts==0) throw "ReGet timeout";
				}
			}
		}

		if(regetAll) try 
		{ 
			regetAll->invoke("UrlList",NULL,0);
			delete regetAll;
		} catch(...) {}
	}
};


class DMSStarDownloader :
	public DMSupportCOM
{


protected:
	
	const char * getProgId() { return "SDExt.StarDownExt"; }
	
public:
	
	const char * getName() { return "Star Downloader"; }

	void dispatch(const JobInfo *jobInfo)
	{
		
		HELPER(downloader);
		DISPID di_DownloadURL;
		downloader.getMemberID("DownloadURL",&di_DownloadURL);
		
		VARIANT v[2];
		v[0].vt = v[1].vt = VT_BSTR;
		v[0].bstrVal = jobInfo->referer; // referrer
		for (long j=0, len=jobInfo->dlcount; j < len ; j++) { 
			v[1].bstrVal=jobInfo->links[j].url;
			downloader.invoke(&di_DownloadURL,v,2);
		}
	}
};

class DMSThunder :
	public DMSupportCOM
{


protected:

	const char * getProgId() { return "ThunderAgent.Agent"; }
	
public:
	
	const char * getName() { return "Thunder"; }

	void dispatch(const JobInfo *jobInfo)
	{
		CookieManager cm(jobInfo);
		HELPER(h);
		VARIANT v[9];
		v[8].vt = v[7].vt = v[6].vt = v[5].vt = v[4].vt = v[0].vt = VT_BSTR;
		v[3].vt = v[2].vt = v[1].vt = VT_INT;

		for (long j=0, len=jobInfo->dlcount; j<len ; j++) 
		{ 
			v[8].bstrVal=jobInfo->links[j].url;
			v[7].bstrVal=jobInfo->links[j].filename;
			v[6].bstrVal=_bstr_t("");
			v[5].bstrVal=jobInfo->links[j].desc;
			v[4].bstrVal=jobInfo->referer;
			v[3].intVal=-1;
			v[2].intVal=0;
			v[1].intVal=-1;
			v[0].bstrVal=jobInfo->links[j].cookies;
			h.invoke("AddTask2",v,9);
		}

		h.invoke("CommitTasks");
	}
};

class DMSGigaGet : 
	public DMSupportCOM
{
	
protected:
	const char * getProgId() { return "GigaGetBho.CatchRightClick.1"; }
	
public:
	const char * getName() { return "GigaGet"; }

	void dispatch(const JobInfo *jobInfo)
	{
		CookieManager cm(jobInfo);
		HELPER(h);
		VARIANT v[2];
		v[0].vt= VT_BYREF;

		FGArray fgArray(jobInfo);
		v[1].vt=VT_BYREF | VT_VARIANT;
		v[1].pvarVal=fgArray.asVariant();
		h.get("AddAllUrl",v,1);
	}
};

class DMSThunderOld :
	public DMSGigaGet
{


protected:

	const char * getProgId() { return "Xunleibho.CatchRightClick.1"; }
	
public:
	
	const char * getName() { return "Thunder (Old)"; }

};


class DMSTrueDownloader :
	public DMSupportCOM
{


protected:
	const char * getProgId() { return "TrueDownloaderProject.TrueDownloader"; }
	
public:
	const char * getName() { return "TrueDownloader"; }

	void dispatch(const JobInfo *jobInfo)
	{
		
		HELPER(downloader);
		DISPID di_MenuURL;
		downloader.getMemberID("MenuURL",&di_MenuURL);
		
		VARIANT v[3];
		v[0].vt = v[1].vt = v[2].vt = VT_BSTR;
		v[1].bstrVal = jobInfo->referer; // referrer
		for (long j=0, len=jobInfo->dlcount; j < len ; j++) 
		{ 
			v[2].bstrVal=jobInfo->links[j].url;
			v[0].bstrVal=jobInfo->links[j].cookies;
			downloader.invoke(&di_MenuURL,v,3);
		}
	}
};

class DMSWellGet :
	public DMSupport
{
	
	const char * getProgId() { return "NxApi.myComponent"; }
	
public:
	
	const char * getName() { return "WellGet"; }
	
	void check() {
		dispatch(NULL);
	}

	void dispatch(const JobInfo *jobInfo)
	{
		
	
		HKEY hk = NULL;
		BOOL ok = false;
		char app_path[MAX_PATH];
		if(RegOpenKeyEx(HKEY_CURRENT_USER,_T("Software\\WellGet"),0,KEY_QUERY_VALUE,&hk)==ERROR_SUCCESS)
		{	
			DWORD dwDisposition = 1023;
			BYTE szpath[1024];
			DWORD type_1=REG_SZ ; 
			if(RegQueryValueEx(hk, NULL, NULL,&type_1, szpath, &dwDisposition)==ERROR_SUCCESS)
			{	
				sprintf_s(app_path, MAX_PATH, "%s\\WellGet.exe", szpath);
			}
			RegCloseKey(hk);
		}
		
		// check WellGet path
		struct stat statbuf;
		if(stat(app_path,&statbuf))  throw "Can't find WellGet executable";
		
		if(jobInfo && jobInfo->dlcount > 0)
		{
			CookieManager cm(jobInfo);
			char cmdLine[32767];
			//todo: what is this op_one? it doesn't work with dlgrab
			if(jobInfo->optype==OP_ONE) 
			{
				try // try COM first, to overcome command line bug in latest (1.25 - 0118) build
				{
					HELPER(h);
	
					LinkInfo l=jobInfo->links[0];
					VARIANT v[3];
					v[2].vt=v[1].vt=v[0].vt=VT_BSTR;
					v[2].bstrVal=l.url; // URL
					v[1].bstrVal=l.desc;
					v[0].bstrVal=jobInfo->referer; // referer
					h.invoke("AddURL", v, 3);
					return;
				} catch(...)
				{ // fall back to command line
					LinkInfo l=jobInfo->links[0];
					
					sprintf_s(cmdLine, sizeof(cmdLine), "%s wget -r:\"%s\" -c:\"%s\" \"%s\"",
						app_path,
						(char *)jobInfo->referer,
						(char *)l.desc, (char *)l.url);
				} 
			}
			else 
			{				
				FILE * fp; 
				char path[MAX_PATH];
				if (GetTempPath(MAX_PATH, path)==0)
				{
					strcpy_s(path, MAX_PATH, "c:");
				}
				strcat_s(path, MAX_PATH, "TEMPURL.TXT");

				if(fopen_s(&fp, path, "w") != 0) 
				{ 
					throw "FlasGot can't create file TEMPURL.TXT for WellGet";
				} 
				fputs(jobInfo->referer,fp);
				fputc('\n',fp);
				for(int j=0,count=jobInfo->dlcount; j<count; j++) {
					LinkInfo l = jobInfo->links[j];
					fputs(l.url,fp);
					fputc('\n',fp);
					fputs(l.desc,fp);
					fputc('\n',fp);
				}
				fclose(fp);
				sprintf_s(cmdLine, sizeof(cmdLine), "%s -u addlist", app_path);
			}

			createProcess(cmdLine, NULL);
		}

	}
		
	
	
};


// [END DOWNLOAD MANAGER SUPPORT CLASSES]

DMSFactory * DMSFactory::instance=NULL;
void DMSFactory::registerAll()
{
	add(new DMSABDownloadManager());
	add(new DMSBitComet());
	add(new DMSDownloadAcceleratorPlus());
	add(new DMSDownloadAcceleratorManager());
	add(new DMSDownloadMaster());
	add(new DMSEagleGet());
	add(new DMSFlareGet());
	add(new DMSFluxDown());
	add(new DMSFlashGet());
	add(new DMSFlashGet2());
	add(new DMSFlashGet2X());
	add(new DMSFreeDownloadManager());
	add(new DMSFreeDownloadManager3());
	add(new DMSFreshDownload());
	add(new DMSGetGo());
	add(new DMSGetRight());
	add(new DMSGhostDownloader());
	add(new DMSMisterDownloadManager());
	add(new DMSGigaGet());
	//add(new DMSHiDownload());
	add(new DMSInstantGet());
	add(new DMSInternetDownloadAccelerator());
	add(new DMSInternetDownloadManager());
	add(new DMSLeechGet2002());
	add(new DMSLeechGet());
	add(new DMSMass_Downloader());
	add(new DMSNetAnts());
	add(new DMSNeatDownloadManager());
	//add(new DMSNet_Transport());
	//add(new DMSNet_Transport2());
	//add(new DMSOrbit());
	add(new DMSReGet());
	add(new DMSReGet_Legacy());
	add(new DMSStarDownloader());
	add(new DMSTrueDownloader());
	add(new DMSThunder());
	add(new DMSThunderOld());
	//add(new DMSWellGet());
	add(new DMSwxDownloadFast());
	add(new DMSXDown());
}



DMSupport* createDMS(const char *name) {
	DMSupport *res=DMSFactory::getInstance()->getDMS(name);
	if(res) return res;
	sprintf_s(g_buf, BUF_SIZE, "Unsupported Download Manager %s", name);
	throw g_buf;
}

wchar_t *UTF8toUnicode(const char *src) {
	return src && (
		MultiByteToWideChar(CP_UTF8,0,src,-1,  g_wbuf, BUF_SIZE) 
		|| MultiByteToWideChar(CP_ACP,0,src,-1,g_wbuf, BUF_SIZE)
		)
		? g_wbuf : L""
		;
}

void performTest()
{
	DMSFactory::getInstance()->checkAll();
}

string readStdin()
{
	const int BUFSIZE = 1024;
	char buf[BUFSIZE];
	unsigned long bytesRead = 0;
	unsigned long totalRead = 0;
	BOOL bSuccess = FALSE;
	vector<char> data;

	while(true)
	{
		data.reserve(BUFSIZE);
		bytesRead = fread(buf, sizeof(char), BUFSIZE, stdin);
		if(bytesRead <= 0)
		{
			break;
		}
		data.insert(data.end(), buf, buf+bytesRead);
		totalRead += bytesRead;
	}

	string input = "";

	if(totalRead > 0)
	{
		input = string(data.begin(), data.end());
	}

	return input;
}

std::wstring commandLinePath(const char *path)
{
	if(!path) return L"";

	int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
	UINT codePage = CP_UTF8;
	if(!length)
	{
		codePage = CP_ACP;
		length = MultiByteToWideChar(codePage, 0, path, -1, NULL, 0);
	}
	if(!length) return L"";

	std::wstring result(length, L'\0');
	if(!MultiByteToWideChar(codePage, codePage == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0,
		path, -1, &result[0], length))
	{
		return L"";
	}
	result.resize(length - 1);
	return result;
}

bool readUtf8File(const char *path, std::string *data)
{
	std::wstring widePath = commandLinePath(path);
	if(widePath.empty()) return false;

	HANDLE file = CreateFileW(widePath.c_str(), GENERIC_READ, FILE_SHARE_READ,
		NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if(file == INVALID_HANDLE_VALUE) return false;

	LARGE_INTEGER fileSize;
	if(!GetFileSizeEx(file, &fileSize) || fileSize.QuadPart < 0 ||
		static_cast<unsigned long long>(fileSize.QuadPart) > static_cast<size_t>(-1))
	{
		CloseHandle(file);
		return false;
	}

	try
	{
		data->clear();
		data->resize(static_cast<size_t>(fileSize.QuadPart));
		size_t offset = 0;
		while(offset < data->size())
		{
			DWORD requested = static_cast<DWORD>(min<size_t>(data->size() - offset, 1024 * 1024));
			DWORD bytesRead = 0;
			if(!ReadFile(file, &(*data)[offset], requested, &bytesRead, NULL) || bytesRead == 0)
			{
				CloseHandle(file);
				return false;
			}
			offset += bytesRead;
		}
	}
	catch(...)
	{
		CloseHandle(file);
		return false;
	}

	CloseHandle(file);
	if(data->size() >= 3 && static_cast<unsigned char>((*data)[0]) == 0xef &&
		static_cast<unsigned char>((*data)[1]) == 0xbb &&
		static_cast<unsigned char>((*data)[2]) == 0xbf)
	{
		data->erase(0, 3);
	}
	return true;
}

bool writeUtf8File(const char *path, const std::string &data)
{
	std::wstring widePath = commandLinePath(path);
	if(widePath.empty()) return false;

	HANDLE file = CreateFileW(widePath.c_str(), GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
		FILE_ATTRIBUTE_NORMAL, NULL);
	if(file == INVALID_HANDLE_VALUE) return false;

	size_t offset = 0;
	bool success = true;
	while(offset < data.size())
	{
		DWORD requested = static_cast<DWORD>(min<size_t>(data.size() - offset, 1024 * 1024));
		DWORD bytesWritten = 0;
		if(!WriteFile(file, data.data() + offset, requested, &bytesWritten, NULL) ||
			bytesWritten == 0)
		{
			success = false;
			break;
		}
		offset += bytesWritten;
	}

	if(success && !FlushFileBuffers(file)) success = false;
	if(!CloseHandle(file)) success = false;
	return success;
}

bool hasStringProperty(const Json &object, const char *name)
{
	return object.IsObject() && object.Contains(name) && object[name].IsString();
}

int performJob(const Json &job)
{
	DMSupport *dms = NULL;
	BOOL completed = FALSE;
	g_buf[0] = '\0';

	try 
	{
		if(!job.IsObject() || !job.Contains("dlcount") || !job["dlcount"].IsNumber() ||
			!job.Contains("links") || !job["links"].IsArray())
		{
			throw "Invalid download job JSON";
		}

		JobInfo jobInfo;

		jobInfo.dlcount = job["dlcount"].AsInt();
		if(jobInfo.dlcount < 0 || job["links"].Size() != jobInfo.dlcount)
		{
			throw "Invalid download link count";
		}
		if(!hasStringProperty(job, "dmName") || !job.Contains("optype") ||
			!job["optype"].IsNumber() || !hasStringProperty(job, "referer") ||
			!hasStringProperty(job, "dlpageReferer") || !hasStringProperty(job, "dlpageCookies") ||
			!hasStringProperty(job, "useragent"))
		{
			throw "Invalid download job fields";
		}

		jobInfo.dmName = job["dmName"].AsString();
		int typeId = job["optype"].AsInt();
		jobInfo.optype = (typeId<OP_MIN||typeId>OP_MAX)? OP_ALL : (OpType) typeId;
		jobInfo.referer = utf8::widen(job["referer"].AsString()).c_str();
		jobInfo.dlpageReferer = utf8::widen(job["dlpageReferer"].AsString()).c_str();
		jobInfo.dlpageCookies = utf8::widen(job["dlpageCookies"].AsString()).c_str();
		jobInfo.useragent = utf8::widen(job["useragent"].AsString()).c_str();
		if(hasStringProperty(job, "directory"))
		{
			jobInfo.directory = utf8::widen(job["directory"].AsString()).c_str();
		}
			
		for(int i=0; i<jobInfo.dlcount; i++)
		{
			if(!job["links"][i].IsObject() ||
				!hasStringProperty(job["links"][i], "url") ||
				!hasStringProperty(job["links"][i], "desc") ||
				!hasStringProperty(job["links"][i], "cookies") ||
				!hasStringProperty(job["links"][i], "postdata") ||
				!hasStringProperty(job["links"][i], "filename") ||
				!hasStringProperty(job["links"][i], "extension"))
			{
				throw "Invalid download link fields";
			}
			LinkInfo info;
			info.url = utf8::widen(job["links"][i]["url"].AsString()).c_str();
			info.desc = utf8::widen(job["links"][i]["desc"].AsString()).c_str();
			info.cookies = utf8::widen(job["links"][i]["cookies"].AsString()).c_str();
			info.postdata = utf8::widen(job["links"][i]["postdata"].AsString()).c_str();
			info.filename = utf8::widen(job["links"][i]["filename"].AsString()).c_str();
			info.extension = utf8::widen(job["links"][i]["extension"].AsString()).c_str();
			jobInfo.links.push_back(info);
		}

		(dms=createDMS(jobInfo.dmName.c_str()))->dispatch(&jobInfo);
		completed=TRUE;
	} 
	catch(_com_error ce)
	{
		sprintf_s(g_buf, BUF_SIZE, "COM Error%s", ce.ErrorMessage());
	}
	catch(const char *ex) {
		std::string exceptionMessage = ex ? ex : "";
		sprintf_s(g_buf, BUF_SIZE, "Exception: %s", exceptionMessage.c_str());
	} 
	catch(...) {
		sprintf_s(g_buf, BUF_SIZE, "An unknown error occured%s", "");
	}
	
	if(dms) delete dms;

	if(!completed)
	{
		if(!g_buf[0]) sprintf_s(g_buf, BUF_SIZE, "Download manager call failed");
		fprintf(stderr, "%s\n", g_buf);
		return ERR_JOB_FAILED;
	}
	return 0;
}

int main(int argc, char* argv[])
{
	//if we don't have any arguments just do the test (check for all download managers)
    if(argc == 1)
	{
		performTest();
		return 0;
	}

	if(argc == 3 && strcmp(argv[1], "--list-json") == 0)
	{
		string json;
		DMSFactory::getInstance()->checkAll(&json);
		if(!writeUtf8File(argv[2], json))
		{
			fprintf(stderr, "failed to write downloader list JSON\n");
			return ERR_GENERAL;
		}
		return 0;
	}

	if(argc == 3 && strcmp(argv[1], "--job-json") == 0)
	{
		try
		{
			string jsonStr;
			if(!readUtf8File(argv[2], &jsonStr)) throw "failed to read download data";
			Json job = Json::Parse(jsonStr.c_str());
			return performJob(job);
		}
		catch(const char *error)
		{
			fprintf(stderr, "%s\n", error);
			return ERR_GENERAL;
		}
		catch(...)
		{
			fprintf(stderr, "failed to read download data\n");
			return ERR_GENERAL;
		}
	}

	// Keep the legacy stdin protocol for callers that pass one non-option argument,
	// and also accept an explicit "-" argument (used by scripts that pipe JSON to stdin).
	if(argc == 2 && (argv[1][0] != '-' || strcmp(argv[1], "-") == 0))
	{
		try
		{
			string jsonStr = readStdin();
			Json job = Json::Parse(jsonStr.c_str());
			return performJob(job);
		}
		catch(...)
		{
			fprintf(stderr, "failed to read download data\n");
			return ERR_GENERAL;
		}
	}

	fprintf(stderr, "usage: FlashGot.exe [--list-json <output-file> | --job-json <input-file> | -]\n");
	return ERR_GENERAL;
}

int WINAPI
WinMain(HINSTANCE inst, HINSTANCE previnst, LPSTR cmdline, int cmdshow)
{
    return main(__argc, __argv); 
}
