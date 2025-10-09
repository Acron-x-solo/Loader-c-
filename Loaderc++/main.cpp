#include <windows.h>
#include <shellapi.h>
#include <wrl.h>
#include <string>
#include <vector>
#include <sstream>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <iomanip>
#include <wil/com.h>
#include <webview2.h>
#include <winhttp.h>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

static const int kWindowWidth = 480;
static const int kWindowHeight = 360;

#pragma comment(lib, "winhttp.lib")

static std::wstring GetMachineGuid() {
    HKEY hKey = NULL;
    std::wstring result;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0, KEY_READ | KEY_WOW64_64KEY, &hKey) == ERROR_SUCCESS) {
        wchar_t buf[256]{};
        DWORD bufSize = sizeof(buf);
        DWORD type = 0;
        if (RegGetValueW(hKey, nullptr, L"MachineGuid", RRF_RT_REG_SZ, &type, buf, &bufSize) == ERROR_SUCCESS) {
            result.assign(buf);
        }
        RegCloseKey(hKey);
    }
    return result;
}

static void WriteLog(const std::wstring &/*line*/) { /* logging disabled per request */ }

static bool FileExistsW(const std::wstring &path) {
	DWORD attrs = GetFileAttributesW(path.c_str());
	return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring Trim(const std::wstring &s) {
    size_t b = 0; while (b < s.size() && iswspace(s[b])) ++b;
    size_t e = s.size(); while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

static bool StartsWithI(const std::wstring &s, const std::wstring &prefix) {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i) {
        wchar_t a = towlower(s[i]); wchar_t b = towlower(prefix[i]);
        if (a != b) return false;
    }
    return true;
}

static bool ParseUrl(const std::wstring &url, bool &https, std::wstring &host, INTERNET_PORT &port, std::wstring &path) {
    https = false; host.clear(); path.clear(); port = 0;
    std::wstring u = Trim(url);
    if (StartsWithI(u, L"https://")) { https = true; u = u.substr(8); }
    else if (StartsWithI(u, L"http://")) { https = false; u = u.substr(7); }
    else { return false; }
    size_t slash = u.find(L"/");
    std::wstring hostPort = (slash == std::wstring::npos) ? u : u.substr(0, slash);
    path = (slash == std::wstring::npos) ? L"/" : u.substr(slash);
    size_t colon = hostPort.find(L":");
    if (colon != std::wstring::npos) {
        host = hostPort.substr(0, colon);
        port = (INTERNET_PORT)std::stoi(hostPort.substr(colon + 1));
    } else {
        host = hostPort;
        port = https ? INTERNET_DEFAULT_HTTPS_PORT : INTERNET_DEFAULT_HTTP_PORT;
    }
    return !host.empty() && !path.empty();
}

static std::string WideToUtf8(const std::wstring &w) {
    if (w.empty()) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string s; s.resize(len);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], len, NULL, NULL);
    return s;
}

static std::wstring Utf8ToWide(const std::string &s) {
    if (s.empty()) return std::wstring();
    int wlen = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w; w.resize(wlen);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wlen);
    return w;
}

static bool HttpPostJson(const std::wstring &url, const std::wstring &jsonBody, DWORD timeoutMs, std::wstring &outResponse, DWORD &outHttpCode) {
    outResponse.clear(); outHttpCode = 0;
    bool https = false; std::wstring host; INTERNET_PORT port = 0; std::wstring path;
    if (!ParseUrl(url, https, host, port, path)) return false;

    HINTERNET hSession = WinHttpOpen(L"RequiemLauncher/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return false;
    if (timeoutMs) {
        WinHttpSetTimeouts(hSession, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    }
    HINTERNET hConnect = WinHttpConnect(hSession, host.c_str(), port, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return false; }
    DWORD flags = https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", path.c_str(), NULL, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false;
    }

    std::wstring headers = L"Content-Type: application/json; charset=utf-8\r\n";
    std::string bodyUtf8 = WideToUtf8(jsonBody);
    BOOL sent = WinHttpSendRequest(hRequest,
        headers.c_str(), (DWORD)headers.size(),
        (LPVOID)(bodyUtf8.empty() ? NULL : bodyUtf8.data()), (DWORD)bodyUtf8.size(),
        (DWORD)bodyUtf8.size(), 0);
    if (!sent) { WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false; }
    if (!WinHttpReceiveResponse(hRequest, NULL)) { WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return false; }

    DWORD statusCode = 0; DWORD len = sizeof(statusCode);
    WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &len, WINHTTP_NO_HEADER_INDEX);
    outHttpCode = statusCode;

    std::string resp8;
    for (;;) {
        DWORD dwSize = 0;
        if (!WinHttpQueryDataAvailable(hRequest, &dwSize)) break;
        if (!dwSize) break;
        std::string buf; buf.resize(dwSize);
        DWORD dwRead = 0;
        if (!WinHttpReadData(hRequest, buf.data(), dwSize, &dwRead)) break;
        if (dwRead) resp8.append(buf.data(), buf.data() + dwRead);
    }

    WinHttpCloseHandle(hRequest); WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession);

    outResponse = Utf8ToWide(resp8);
    return true;
}

static bool JsonGetBool(const std::wstring &json, const std::wstring &key, bool defVal) {
    std::wstring k = L"\"" + key + L"\"";
    size_t p = json.find(k);
    if (p == std::wstring::npos) return defVal;
    p = json.find(L":", p);
    if (p == std::wstring::npos) return defVal;
    size_t t = json.find_first_not_of(L" \t\r\n", p + 1);
    if (t == std::wstring::npos) return defVal;
    if (json.compare(t, 4, L"true") == 0) return true;
    if (json.compare(t, 5, L"false") == 0) return false;
    return defVal;
}

static std::wstring JsonGetString(const std::wstring &json, const std::wstring &key, const std::wstring &defVal) {
    std::wstring k = L"\"" + key + L"\"";
    size_t p = json.find(k);
    if (p == std::wstring::npos) return defVal;
    p = json.find(L":", p);
    if (p == std::wstring::npos) return defVal;
    size_t q1 = json.find(L"\"", p + 1);
    if (q1 == std::wstring::npos) return defVal;
    size_t q2 = json.find(L"\"", q1 + 1);
    if (q2 == std::wstring::npos) return defVal;
    return json.substr(q1 + 1, q2 - q1 - 1);
}

static int JsonGetInt(const std::wstring &json, const std::wstring &key, int defVal) {
    std::wstring k = L"\"" + key + L"\"";
    size_t p = json.find(k);
    if (p == std::wstring::npos) return defVal;
    p = json.find(L":", p);
    if (p == std::wstring::npos) return defVal;
    size_t t = json.find_first_of(L"-0123456789", p + 1);
    if (t == std::wstring::npos) return defVal;
    size_t e = t;
    while (e < json.size() && iswdigit(json[e])) ++e;
    try { return std::stoi(json.substr(t, e - t)); } catch (...) { return defVal; }
}

static std::wstring BuildJsonKV(const std::wstring &k, const std::wstring &v) {
    return L"\"" + k + L"\":\"" + v + L"\"";
}

static std::wstring BuildJsonKV(const std::wstring &k, int v) {
    return L"\"" + k + L"\":" + std::to_wstring(v);
}

static void HandleAuthLogin(const std::wstring &baseUrl, const std::wstring &username, const std::wstring &password, ICoreWebView2* sender) {
    std::wstring loginUrl = baseUrl + L"/api/login";
    std::wstring body = L"{" + BuildJsonKV(L"username", username) + L"," + BuildJsonKV(L"password", password) + L"}";
    std::wstring resp; DWORD code = 0;
    if (!HttpPostJson(loginUrl, body, 10000, resp, code)) {
        std::wstring msg = L"{\"type\":\"auth-result\",\"success\":false,\"message\":\"Ошибка сети (login)\"}";
        sender->PostWebMessageAsString(msg.c_str());
        return;
    }
    bool ok = JsonGetBool(resp, L"success", false);
    if (!ok) {
        std::wstring m = JsonGetString(resp, L"message", L"Неверный логин или пароль");
        std::wstring out = L"{\"type\":\"auth-result\",\"success\":false,\"message\":\"" + m + L"\"}";
        sender->PostWebMessageAsString(out.c_str());
        return;
    }
    std::wstring token = JsonGetString(resp, L"token", L"");
    int userId = JsonGetInt(resp, L"user_id", -1);

    // subcheck
    std::wstring subUrl = baseUrl + L"/api/subcheck";
    std::wstring subBody = L"{" + BuildJsonKV(L"token", token) + L"}";
    std::wstring subResp; DWORD subCode = 0;
    if (!HttpPostJson(subUrl, subBody, 10000, subResp, subCode) || !JsonGetBool(subResp, L"success", false)) {
        std::wstring msg = L"{\"type\":\"auth-result\",\"success\":false,\"message\":\"Ошибка проверки подписки\"}";
        sender->PostWebMessageAsString(msg.c_str());
        return;
    }
    std::wstring plan = JsonGetString(subResp, L"plan", L"free");
    if (_wcsicmp(plan.c_str(), L"Beta") != 0) {
        std::wstring msg = L"{\"type\":\"auth-result\",\"success\":false,\"message\":\"У вас нету подписки\"}";
        sender->PostWebMessageAsString(msg.c_str());
        return;
    }

    // Шаг проверки HWID отключён по требованию

    // success
    std::wstring out = L"{\"type\":\"auth-result\",\"success\":true,\"token\":\"" + token + L"\",\"user_id\":" + std::to_wstring(userId) + L",\"plan\":\"" + plan + L"\"}";
    sender->PostWebMessageAsString(out.c_str());
}
static std::wstring Quote(const std::wstring &s) {
	std::wstring q = L"\""; q += s; q += L"\""; return q;
}

static std::wstring BuildClassPath(const std::wstring &root) {
	std::vector<std::wstring> jars;
	std::error_code ec;
	for (auto it = std::filesystem::recursive_directory_iterator(root, std::filesystem::directory_options::skip_permission_denied, ec);
 		it != std::filesystem::recursive_directory_iterator(); ++it) {
 		if (it->is_regular_file(ec)) {
 			std::wstring p = it->path().wstring();
 			std::wstring lower = p; for (auto &ch : lower) ch = (wchar_t)towlower(ch);
 			if (lower.size() >= 4 && lower.substr(lower.size() - 4) == L".jar") {
 				jars.push_back(p);
 			}
 		}
 	}
	std::wstringstream ss;
	for (size_t i = 0; i < jars.size(); ++i) {
 		if (i) ss << L";"; // Windows path separator for classpath
 		ss << jars[i];
 	}
	return ss.str();
}

static void LaunchFabricClient(int ramGb) {
	WriteLog(L"LaunchFabricClient: start");
	const std::wstring projectDir = L"C:\\AcronDLC";
	const std::wstring jvmDir = projectDir + L"\\runtime";
	const std::wstring gameDir = projectDir + L"\\game";
	const std::wstring nativesDir = projectDir + L"\\natives";

	std::wstring javaExe = jvmDir + L"\\bin\\java.exe";
	if (!FileExistsW(javaExe)) {
		wchar_t* envJavaHome = nullptr;
		size_t envLen = 0;
		if (_wdupenv_s(&envJavaHome, &envLen, L"JAVA_HOME") == 0 && envJavaHome) {
			javaExe = std::wstring(envJavaHome) + L"\\bin\\java.exe";
			free(envJavaHome);
		}
		if (!FileExistsW(javaExe)) javaExe = L"java"; // надеемся в PATH
	}
	WriteLog(L"javaExe=" + javaExe);

	std::wstring classPath = BuildClassPath(projectDir);
	if (classPath.empty()) {
		WriteLog(L"ERROR: classpath empty in C:\\AcronDLC");
		MessageBoxW(nullptr, L"Не найден ни один .jar в C:\\AcronDLC", L"Launcher", MB_ICONERROR);
 		return;
 	}
	WriteLog(L"classpath length=" + std::to_wstring(classPath.size()));

	const std::wstring versionName = L"1.21.4-fabric-acron";

    // Собираем classpath рекурсивно по всему C:\AcronDLC (как в вашем примере)
    std::wstring effectiveClassPath = classPath;
    // Выбор основного класса: если нет fabric-loader — запускаем ванильный Main
    std::wstring mainClass = L"net.fabricmc.loader.impl.launch.knot.KnotClient";
    {
        std::wstring lower = effectiveClassPath; for (auto &ch : lower) ch = (wchar_t)towlower(ch);
        if (lower.find(L"fabric-loader") == std::wstring::npos) {
            mainClass = L"net.minecraft.client.main.Main";
        }
    }
    // Не оборачиваем весь classpath в кавычки внутри argfile: Java читает его целиком как один аргумент

    // Собираем аргументы напрямую, без @args файла
    if (ramGb < 1) ramGb = 1; if (ramGb > 32) ramGb = 32;
    int xms = ramGb / 2; if (xms < 1) xms = 1;
    std::vector<std::wstring> args;
    args.push_back(L"-Xmx" + std::to_wstring(ramGb) + L"G");
    args.push_back(L"-Xms" + std::to_wstring(xms) + L"G");
    args.push_back(L"-Dfile.encoding=UTF-8");
    args.push_back(L"-Djava.library.path=" + nativesDir);
    args.push_back(L"-Dorg.lwjgl.librarypath=" + nativesDir);
    args.push_back(L"-cp");
    args.push_back(effectiveClassPath); // один токен со всеми JAR, разделёнными ;
    args.push_back(mainClass);
    args.push_back(L"--version"); args.push_back(versionName);
    args.push_back(L"--gameDir"); args.push_back(gameDir);
    args.push_back(L"--assetsDir"); args.push_back(gameDir + L"\\assets");
    args.push_back(L"--assetIndex"); args.push_back(L"19");
    args.push_back(L"--userType"); args.push_back(L"mojang");
    args.push_back(L"--versionType"); args.push_back(L"release");

    auto needsQuote = [](const std::wstring &s){ for (wchar_t c : s) { if (c==L' ' || c==L'\t') return true; } return false; };
    std::wstring fullCmd = Quote(javaExe);
    for (const auto &a : args) {
        fullCmd += L" ";
        if (needsQuote(a)) fullCmd += Quote(a); else fullCmd += a;
    }
    WriteLog(L"cmdLine= " + fullCmd.substr(0, fullCmd.size() > 1024 ? 1024 : fullCmd.size()));

    std::vector<wchar_t> cmdBuf(fullCmd.begin(), fullCmd.end());
    cmdBuf.push_back(L'\0');
    STARTUPINFOW si2{ sizeof(si2) }; si2.dwFlags = STARTF_USESHOWWINDOW; si2.wShowWindow = SW_SHOWDEFAULT;
    PROCESS_INFORMATION pi2{};
    std::wstring workDir = gameDir;
    // Создаём процесс без новой консоли, чтобы не показывать окно cmd
    DWORD flags = CREATE_NO_WINDOW;
    if (CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, flags, nullptr, workDir.c_str(), &si2, &pi2)) {
        // Закрываем себя после успешного старта Minecraft
        CloseHandle(pi2.hThread); CloseHandle(pi2.hProcess);
        PostQuitMessage(0);
    } else {
        DWORD err2 = GetLastError();
        (void)err2; // логирование отключено по требованию
        // В случае ошибки просто остаёмся, чтобы окно не пропадало мгновенно
    }
}

LRESULT CALLBACK WndProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
	switch (message) {
	case WM_DESTROY:
		PostQuitMessage(0);
		return 0;
	}
	return DefWindowProc(hWnd, message, wParam, lParam);
}

static void CenterWindowOnScreen(HWND hWnd) {
	RECT rc;
	GetWindowRect(hWnd, &rc);
	int winW = rc.right - rc.left;
	int winH = rc.bottom - rc.top;
	RECT work{};
	SystemParametersInfo(SPI_GETWORKAREA, 0, &work, 0);
	int x = work.left + ((work.right - work.left) - winW) / 2;
	int y = work.top + ((work.bottom - work.top) - winH) / 2;
	SetWindowPos(hWnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

int APIENTRY wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int nCmdShow) {
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

	const wchar_t kClassName[] = L"RequiemLauncherWnd";
    WNDCLASSEX wc{ sizeof(WNDCLASSEX) };
	wc.style = CS_HREDRAW | CS_VREDRAW;
	wc.lpfnWndProc = WndProc;
	wc.hInstance = hInstance;
	wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
	wc.lpszClassName = kClassName;
	RegisterClassEx(&wc);

	DWORD style = WS_POPUP; // frameless
	RECT r{ 0, 0, kWindowWidth, kWindowHeight };
	AdjustWindowRect(&r, style, FALSE);
	HWND hWnd = CreateWindowEx(
		WS_EX_LAYERED, kClassName, L"Requiem Launcher",
		style, CW_USEDEFAULT, CW_USEDEFAULT,
		r.right - r.left, r.bottom - r.top,
		nullptr, nullptr, hInstance, nullptr);

	if (!hWnd) return 0;

	// Rounded corners
	HRGN hRgn = CreateRoundRectRgn(0, 0, kWindowWidth, kWindowHeight, 25, 25);
	SetWindowRgn(hWnd, hRgn, TRUE);

	CenterWindowOnScreen(hWnd);
	ShowWindow(hWnd, nCmdShow);
	UpdateWindow(hWnd);

	// Create WebView2 environment
	ComPtr<ICoreWebView2Environment> env;
	wil::com_ptr<ICoreWebView2Controller> controller;
	wil::com_ptr<ICoreWebView2> webview;

	HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
		nullptr, nullptr, nullptr,
		Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
			[hWnd, &controller, &webview](HRESULT result, ICoreWebView2Environment* createdEnv) -> HRESULT {
				if (FAILED(result)) return result;
				return createdEnv->CreateCoreWebView2Controller(
					hWnd,
					Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
						[hWnd, &controller, &webview](HRESULT result, ICoreWebView2Controller* createdController) -> HRESULT {
							if (FAILED(result)) return result;
                            controller = createdController;
							controller->get_CoreWebView2(webview.put());
							RECT bounds{}; GetClientRect(hWnd, &bounds);
							controller->put_Bounds(bounds);
                            // Убираем белые края — ставим чёрный фон у контроллера (ICoreWebView2Controller2)
                            {
                                ComPtr<ICoreWebView2Controller2> controller2;
                                if (SUCCEEDED(controller->QueryInterface(IID_PPV_ARGS(&controller2))) && controller2) {
                                    COREWEBVIEW2_COLOR bg{ 0, 0, 0, 0 }; // A,R,G,B
                                    controller2->put_DefaultBackgroundColor(bg);
                                }
                            }

                            // JS bridge: window.api.launchJavaApp(), window.api.getHardwareId()
							webview->AddScriptToExecuteOnDocumentCreated(
								LR"JS((function(){
									window.api = {
									launchJavaApp: function(options){
										try {
											var ramGb = 6;
											if (options && typeof options.ramGb === 'number') ramGb = options.ramGb|0;
											return window.chrome.webview.postMessage({type:'launch-java', ramGb: ramGb});
										} catch(e) { /* noop */ }
									},
                                        login: function(username, password, base){
                                            try {
                                                return window.chrome.webview.postMessage({type:'auth-login', username: String(username||''), password: String(password||''), base: String(base||'')});
                                            } catch(e) { /* noop */ }
                                        },
                                        getHardwareId: function(){
                                            return window.chrome.webview.postMessage({type:'get-hwid'});
                                        }
									};
								})())JS",
								nullptr);

                            webview->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                [hWnd, &webview](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                                    // Получаем JSON, т.к. postMessage отправляет объект
                                    wil::unique_cotaskmem_string jsonMessage;
                                    if (FAILED(args->get_WebMessageAsJson(&jsonMessage))) {
                                        args->TryGetWebMessageAsString(&jsonMessage);
                                    }
                                    std::wstring json = jsonMessage.get() ? jsonMessage.get() : L"";
                                    WriteLog(L"WebMessage received: " + json);
                                    if (json.find(L"\"type\":\"launch-java\"") != std::wstring::npos) {
                                        // Извлекаем ramGb
                                        int ramGb = JsonGetInt(json, L"ramGb", 6);
                                        LaunchFabricClient(ramGb);
                                    } else if (json.find(L"\"type\":\"auth-login\"") != std::wstring::npos) {
                                        // Вытаскиваем поля base/username/password (наивный парс)
                                        auto getStr = [&](const std::wstring &k){ return JsonGetString(json, k, L""); };
                                        std::wstring base = getStr(L"base");
                                        if (base.empty()) base = L"https://acrondlc.xyz";
                                        std::wstring user = getStr(L"username");
                                        std::wstring pass = getStr(L"password");
                                        HandleAuthLogin(base, user, pass, sender);
                                    } else if (json.find(L"\"type\":\"get-hwid\"") != std::wstring::npos || json.find(L"get-hwid") != std::wstring::npos) {
                                        std::wstring hwid = GetMachineGuid();
                                        if (hwid.empty()) hwid = L"unknown";
                                        std::wstring payload = L"{\"type\":\"hwid\",\"value\":\"" + hwid + L"\"}";
                                        sender->PostWebMessageAsString(payload.c_str());
                                    }
                                    return S_OK;
                                }).Get(), nullptr);

						// Locate and load local HTML (index.html)
						wchar_t exePath[MAX_PATH];
						GetModuleFileNameW(nullptr, exePath, MAX_PATH);
						std::wstring exeDir(exePath);
						size_t pos = exeDir.find_last_of(L"\\/");
						if (pos != std::wstring::npos) exeDir = exeDir.substr(0, pos);

						auto fileExists = [](const std::wstring& path) -> bool {
							DWORD attrs = GetFileAttributesW(path.c_str());
							return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
						};

                        // Self-contained UI next to exe in 'ui' folder
                        std::wstring html = exeDir + L"\\ui\\index.html";

                        std::wstring uri = L"file:///" + html;
                        for (auto &ch : uri) if (ch == L'\\') ch = L'/';

                        webview->Navigate(uri.c_str());
							return S_OK;
						}).Get());
				return S_OK;
			}).Get());

	MSG msg{};
	while (GetMessage(&msg, nullptr, 0, 0)) {
		TranslateMessage(&msg);
		DispatchMessage(&msg);
	}

	CoUninitialize();
	return 0;
}


