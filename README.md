# OPC DA Gateway (OPC UA -> OPC DA, localhost)

Шлюз для Windows XP SP3 .. Windows 10 (x86, 32-bit): подключается к удалённому
OPC UA серверу (без шифрования, `SecurityPolicy None`), публикует значения в
локальный OPC DA 2.05a сервер, доступный только на localhost. Управление —
веб-интерфейс `http://127.0.0.1:8081/`.

## Состав

| Файл | Назначение |
|------|------------|
| `build/UaGateway.exe` | OPC UA клиент + HTTP/веб-UI + IPC-клиент, запускает/перезапускает `LocalDaServer.exe` |
| `build/LocalDaServer.exe` | Out-of-proc COM сервер OPC DA 2.05a (localhost) + IPC-сервер |
| `web/` | Веб-интерфейс (ES5 + XHR/ActiveX fallback, совместим с IE6/7/8 на XP) |
| `register-com.cmd` | Регистрация COM-сервера: `LocalDaServer.exe /regserver` |
| `unregister-com.cmd` | Удаление регистрации COM-сервера: `LocalDaServer.exe /unregserver` |
| `start-gateway.cmd` | Запуск `UaGateway.exe` (из папки дистрибутива или из `build\`) |
| `package-release.ps1` | Сборка готового дистрибутива `dist\OpcDaGateway-<версия>-win32.zip` |
| `VERSION` | Версия текущего дистрибутива |
| `src/common.*` | Логирование, время, UTF-8/UTF-16, файлы, Named Pipe клиент |
| `src/uagateway.cpp` | UA клиент (open62541), подписки, HTTP API |
| `src/localda.cpp` | COM OPC DA сервер, хранилище тегов, IPC-сервер |
| `third_party/open62541/` | open62541 v1.5.11 (статические амальгамированные исходники, пропатчен под XP) |
| `third_party/json.hpp` | nlohmann/json v3.11.3 |

Для работы OPC DA клиентов требуется установленный **OPC Core Components Redistributable
(x86)** — см. раздел «Требования».

## Конфигурация

Рядом с `UaGateway.exe` (`config.json`; при отсутствии создаётся из значений по
умолчанию, пример — `config.example.json`):

```json
{
  "endpoint": "opc.tcp://192.168.0.10:4840",
  "username": "",
  "password": "",
  "reconnectMs": 5000,
  "webPort": 8081,
  "tags": [
    { "daName": "Line1.Temp", "uaNodeId": "ns=2;s=Channel1.Device1.Temp", "daType": "float", "access": "RO" }
  ]
}
```

- `daType`: `auto` (тип из значения UA), `bool`, `int8`, `uint8`, `int16`, `uint16`, `int32`, `uint32`, `int64`, `uint64`, `float`, `double`, `string`, `datetime`.
- `access`: `RO` (только чтение) или `RW` (разрешена запись из DA-клиента; на UA-сервер запись пока не транслируется — см. «Ограничения»).
- `webPort` меняется только с перезапуском `UaGateway.exe`.
- Логи: `logs/gateway.log` (UaGateway), `logs/localda.log` (LocalDaServer) с ротацией 2 МБ.

При первом запуске `UaGateway.exe` каталог `config.json` — каталог exe; `web/` ищется
в `<каталог exe>\web\` (скрипт `build.ps1` копирует `web/` в `build/web/`).

## Требования

- **OPC Core Components Redistributable (x86)** — обязательный компонент: маршалинг
  интерфейсов OPC DA между клиентом и `LocalDaServer.exe` выполняется через
  установленный в системе `opcproxy.dll` (собственный proxy/stub в составе шлюза не
  поставляется). Для Windows XP SP3 нужна версия Core Components, поддерживающая XP
  (например, 2.x/3.0 x86); на 64-битной Windows x86-версия нужна для 32-битных
  клиентов, а для 64-битных OPC DA клиентов дополнительно установите x64-версию Core
  Components.
- При установке Core Components должен быть зарегистрирован `ProxyStubClsid32` для
  интерфейсов `IOPCServer`, `IOPCCommon`, `IOPCBrowseServerAddressSpace`, `IOPCItemMgt`,
  `IOPCGroupStateMgt`, `IOPCSyncIO`, `IOPCAsyncIO2`, `IOPCDataCallback`. Проверка
  выполняется командой `LocalDaServer.exe /regserver` (см. ниже); при отсутствии
  выводится предупреждение с перечнем интерфейсов.
- Распространяемый пакет Microsoft Visual C++ для версии Core Components (обычно
  требуется соответствующая x86-runtime).

## Сборка

Требуется MinGW-w64 i686 с потоками POSIX (проверено на `i686-8.1.0-release-posix-dwarf-rt_v6-rev0.7z`
в `C:\tools\mingw32`) и Python 3 для `build.ps1` (только копирование файлов — при желании
можно обойтись без него).

```powershell
cd C:\Distr\OpenCode\opcua-opcda-gateway
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

`build.ps1` компилирует `open62541.c` (C99, `-D_WIN32_WINNT=0x0501`), `common.cpp`,
`localda.cpp`, `uagateway.cpp`, линкует оба exe со статическими `libgcc`/`libstdc++`
и копирует `web\` в `build\web\`. Флаги XP: `-D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600`.

Сборка готового дистрибутива (папка и zip в `dist\`):

```powershell
powershell -ExecutionPolicy Bypass -File .\package-release.ps1
```

`package-release.ps1` собирает `build\` (если не указан `-SkipBuild`) и формирует
`dist\OpcDaGateway-<версия>-win32.zip` (версия берётся из `VERSION`). В архив входят
`UaGateway.exe`, `LocalDaServer.exe`, `web\`, `config.example.json`, `README.md` и
`.cmd`-хелперы. Оба exe собраны со статической линковкой и требуют только системных
DLL Windows; **OPC Core Components Redistributable (x86) в архив не включается** —
он должен быть установлен в системе заранее (см. «Требования»).

Ручная сборка:

```powershell
$env:PATH = 'C:\tools\mingw32\bin;' + $env:PATH
gcc -c -O1 -std=c99 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600 -Ithird_party\open62541 third_party\open62541\open62541.c -o build\open62541.o
g++ -std=c++11 -O1 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600 -Isrc -Ithird_party -c src\common.cpp -o build\common.o
g++ -std=c++11 -O1 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600 -Isrc -Ithird_party -c src\localda.cpp -o build\localda.o
g++ -std=c++11 -O1 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600 -Isrc -Ithird_party -Ithird_party\open62541 -c src\uagateway.cpp -o build\uagateway.o
g++ -static -O1 build\localda.o build\common.o -o build\LocalDaServer.exe -lole32 -loleaut32 -ladvapi32 -luser32 -lws2_32 -luuid
g++ -static -O1 build\uagateway.o build\open62541.o build\common.o -o build\UaGateway.exe -lws2_32 -liphlpapi -lole32 -ladvapi32
```

## Регистрация COM и запуск

Порядок установки: **OPC Core Components Redistributable (x86) → регистрация COM
от имени администратора → запуск `UaGateway.exe`**.

COM-регистрация выполняется в `HKLM\Software\Classes` (machine-wide). Это обязательно:
`OPCEnum` работает как `LocalSystem` и не видит регистрацию в `HKCU`, поэтому Matrikon
OPC Explorer и другие OPC-клиенты не найдут сервер без HKLM.

```powershell
.\LocalDaServer.exe /regserver     # HKLM + проверка Core Components (нужен администратор)
.\LocalDaServer.exe /unregserver   # удалить регистрацию из HKLM и HKCU
```

В готовом дистрибутиве те же действия выполняют `register-com.cmd` и `unregister-com.cmd`
(запускать из папки с exe; на Vista/7/8/10 — «Запуск от имени администратора»), а запуск
шлюза — `start-gateway.cmd`. На Windows XP нужен вход под учётной записью администратора.

Для тестов без прав администратора можно использовать per-user режим:

```powershell
.\LocalDaServer.exe /regserver-user
.\LocalDaServer.exe /unregserver-user
```

Но HKCU-регистрация видна только процессам этого пользователя и **не видна
OPCEnum/Matrikon**.

CLSID: `{7B3A2F10-9C4E-4D6B-A1E2-5F8C3D7E9B21}`, ProgID `OpcDaGateway.LocalServer.1`.

`/regserver` записывает `CLSID\...\LocalServer32`, `ProgID`, `AppID`, `Implemented Categories`
с `CATID_OPCDAServer10` (`{63D5F430-CFE4-11D1-B2C8-0060083BA1FB}`) и
`CATID_OPCDAServer20` (`{63D5F432-CFE4-11D1-B2C8-0060083BA1FB}`), а также
`ProgID\OPC\Vendor`. Без `Implemented Categories` OPCEnum не показывает сервер.

На 64-битной Windows (WOW64) 32-битный `LocalDaServer.exe` записывает CLSID/ProgID в оба
представления реестра (32- и 64-битное); `/unregserver` удаляет оба. На 32-битной Windows
(включая XP) используется единственное представление без флагов. `/regserver` также
проверяет наличие proxy/stub OPC Core Components и печатает предупреждение при отсутствии
нужных интерфейсов.

### Если Matrikon не видит сервер

1. Убедитесь, что OPC Core Components Redistributable (x86) установлены.
2. Запустите `register-com.cmd` от имени администратора и проверьте, что в выводе есть
   `Registered (machine-wide HKLM)` и нет предупреждений про Core Components.
3. Проверьте реестр:
   `HKLM\Software\Classes\CLSID\{7B3A2F10-9C4E-4D6B-A1E2-5F8C3D7E9B21}\Implemented Categories\{63D5F432-CFE4-11D1-B2C8-0060083BA1FB}`.
4. Запустите `UaGateway.exe` — он поднимает `LocalDaServer.exe`.
5. Откройте Matrikon OPC Explorer; сервер должен быть виден как
   `OpcDaGateway Local OPC DA Server` / `OpcDaGateway.LocalServer.1`.
6. Если папка с exe перемещалась — зарегистрируйте COM заново.

Запуск шлюза:

```powershell
cd build
.\UaGateway.exe
```

`UaGateway.exe` сам запускает `LocalDaServer.exe` и перезапускает его при падении.
Веб-интерфейс: <http://127.0.0.1:8081/>. Он слушает только `127.0.0.1`.

### OPC DA клиент

Клиент создаёт COM-объект по CLSID (или ProgID) — Windows автоматически запустит
`LocalDaServer.exe` через `LocalServer32`; либо запустите вручную. Сервер поддерживает
`IOPCServer`, `IOPCCommon`, `IOPCBrowseServerAddressSpace` (плоское пространство имён
`OPC_NS_FLAT`), `IOPCItemMgt`, `IOPCGroupStateMgt`, `IOPCSyncIO`, `IOPCAsyncIO2`,
`IConnectionPointContainer`/`IOPCDataCallback`.

Пример подключения в OPC-клиенте (Matrikon OPC Explorer, OPC Quick Client, SCADA):
пространство имён `OPC_NS_FLAT` (сервер помечен как flat), теги — значения `daName`
из маппинга.

## HTTP API

Все ответы — JSON. Сервер слушает `127.0.0.1:<webPort>`.

| Метод | Путь | Описание |
|-------|------|----------|
| GET | `/api/status` | Состояние UA/IPC и текущие значения тегов (качество, время, статус) |
| GET | `/api/config` | Текущая конфигурация (включая пароль — только localhost) |
| POST | `/api/config` | Сохранить конфигурацию (`endpoint`, `username`, `password`, `reconnectMs`, `tags[]`), перезапустить UA-подключение, передать теги в `LocalDaServer` |
| POST | `/api/discover` | `UA_Client_getEndpoints` + `findServers` по `url` (или текущему endpoint) |
| POST | `/api/browse` | Обзор узлов UA (`{"nodeId": "..."}`; пусто — корень `Objects`) |
| POST | `/api/reconnect` | Принудительное переподключение UA |

## Протокол IPC (Named Pipe `\\.\pipe\OpcDaGatewayIpc`)

Newline-delimited JSON. `UaGateway.exe` (клиент) шлёт: `hello`, `set_config`,
`tag_update` (массив `updates`: `daName`, `vtype`, `value`, `quality`, `ts`), `status`
(`uaConnected`), `shutdown`. `LocalDaServer.exe` (сервер) отвечает: `hello_ack`, `ack`,
`heartbeat` каждые 1,5 с.

## Ограничения текущей версии

- Запись `IOPCSyncIO::Write`/`IOPCAsyncIO2::Write` в локальный DA-сервер обновляет
  значение тега только локально (в кэше DA); трансляция записи обратно на OPC UA сервер
  не реализована (требуется `UA_Client_writeValueAttribute` и привязка к подписке).
- Массивы и структуры UA не транслируются (публикуется строка/пустое значение, качество Uncertain).
- OPC DA 3.0 интерфейсы (`IOPCGroupStateMgt2`, `IOPCItemDeadbandMgt` и т.п.) не реализованы.
- `CreateGroupEnumerator`, `CloneGroup`, `CreateEnumerator` возвращают `E_NOTIMPL`
  (большинство клиентов их не используют).
- Шифрование и подписанные сессии UA не поддерживаются (`SecurityPolicy None`).
