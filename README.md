# Requiem Launcher (C++ / WebView2)

Краткая инструкция по установке зависимостей (NuGet), сборке и настройке.

## Требования
- Visual Studio 2022 (Workload: Desktop development with C++)
- Windows 10/11 SDK
- WebView2 Runtime (Evergreen) — у пользователя должен быть установлен: `https://developer.microsoft.com/microsoft-edge/webview2/`

## Зависимости (NuGet)
Проект использует NuGet-пакеты, уже прописанные в `packages.config`:
- Microsoft.Web.WebView2 — компонент WebView2
- Microsoft.Windows.ImplementationLibrary (WIL)

Они лежат в папке `packages/`. Если VS не подтянула пакеты автоматически, сделайте одно из:
1) В Visual Studio: Solution → правый клик → Restore NuGet Packages.
2) Package Manager Console (Tools → NuGet Package Manager → PMC):
   - `Update-Package -reinstall`

## Сборка
1) Откройте решение `Loaderc++.sln` в Visual Studio.
2) Выберите конфигурацию `Debug` или `Release`, платформа `x64`.
3) Build → Build Solution (Ctrl+Shift+B).
4) Исполняемый файл: `x64/Debug/Loaderc++.exe` или `x64/Release/Loaderc++.exe`.

## Запуск
- Интерфейс (HTML/CSS/JS) находится в папке `x64/Debug/ui/` или `x64/Release/ui/` рядом с `.exe`.
- Приложение открывает `ui/index.html`.
- Кеш WebView2 создаётся автоматически (папка `Loaderc++.exe.WebView2`).

## Настройка домена API
- Файл: `x64/Debug/ui/config.js` (или `x64/Release/ui/config.js` в релизе)
- Параметр: `window.API_BASE = 'https://acrondlc.xyz';`
Замените на нужный URL и перезапустите лаунчер.

## Логика авторизации
- Вход по токену: `POST {API_BASE}/api/subcheck` с JSON `{ token }`.
- UID для дашборда берётся с `GET {API_BASE}/api/uid` (при ошибке генерируется локальный UUID).
- После входа выполняется переход на `ui/dash.html`.

## Защита интерфейса
- `ui/lockdown.js` отключает контекстное меню, копирование/вставку, выделение, перетаскивание и горячие клавиши (F5, F12, Ctrl+R/P/S/U, Ctrl+Shift+I/C/J, Alt+←/→).
- В `main.cpp` установлен чёрный фон окна и WebView2 (через `ICoreWebView2Controller2::put_DefaultBackgroundColor`).

## Частые проблемы
- Failed to fetch / CORS:
  - Проверьте `window.API_BASE`.
  - Убедитесь, что сервер отвечает на `POST /api/subcheck` и `GET /api/uid`.
- Ошибка сборки про `put_DefaultBackgroundColor`:
  - Используйте вызов через `ICoreWebView2Controller2` (как в текущем `main.cpp`).
- Нет WebView2 Runtime:
  - Установите Evergreen Runtime (ссылка в разделе Требования).

## Релизная сборка
1) Переключите `Release | x64`.
2) Build → Rebuild Solution.
3) Убедитесь, что рядом с `.exe` есть папка `ui/`.

## Поддержка
Вопросы: `acrondlc@gmail.com` или Telegram (см. ссылки в интерфейсе).
