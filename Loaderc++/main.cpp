#include <windows.h>
#include <shellapi.h>
#include <wrl.h>
#include <string>
#include <wil/com.h>
#include <webview2.h>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

static const int kWindowWidth = 480;
static const int kWindowHeight = 360;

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
                                    COREWEBVIEW2_COLOR bg{ 255, 0, 0, 0 }; // A,R,G,B
                                    controller2->put_DefaultBackgroundColor(bg);
                                }
                            }

                            // JS bridge: window.api.launchJavaApp(), window.api.getHardwareId()
							webview->AddScriptToExecuteOnDocumentCreated(
								LR"JS((function(){
									window.api = {
										launchJavaApp: function(){
											return window.chrome.webview.postMessage({type:'launch-java'});
                                        },
                                        getHardwareId: function(){
                                            return window.chrome.webview.postMessage({type:'get-hwid'});
                                        }
									};
								})())JS",
								nullptr);

							webview->add_WebMessageReceived(Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                [hWnd, &webview](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
									wil::unique_cotaskmem_string message;
									args->TryGetWebMessageAsString(&message);
									std::wstring json = message.get() ? message.get() : L"";
									if (json.find(L"launch-java") != std::wstring::npos) {
										// Run the Java command similar to Electron version
										const wchar_t* cmd = L"java -jar Requiem.jar -XX:+UseParallelGC -XX:GCTimeRatio=4 -XX:AdaptiveSizePolicyWeight=90 -Dsun.zip.disableMemoryMapping=true -Xmx6G -Xms100m -Dfile.encoding=UTF-8 -Dsun.stdout.encoding=UTF-8 -Dsun.stderr.encoding=UTF-8 -Xlog:disable";
										SHELLEXECUTEINFOW sei{ sizeof(sei) };
										sei.fMask = SEE_MASK_NOCLOSEPROCESS;
										sei.lpVerb = L"open";
										sei.lpFile = L"cmd.exe";
										std::wstring params = L"/C ";
										params += cmd;
										sei.lpParameters = params.c_str();
										sei.nShow = SW_HIDE;
										if (ShellExecuteExW(&sei)) {
											// Optionally report success back
										}
                                    } else if (json.find(L"get-hwid") != std::wstring::npos) {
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


