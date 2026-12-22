# OPC DA Gateway (OPC UA -> OPC DA, localhost)

Шлюз для Windows XP SP3 .. Windows 10 (x86, 32-bit): подключается к удалённым
OPC UA серверам (без шифрования, `SecurityPolicy None`) и публикует выбранные
значения в локальные OPC DA 2.05a серверы на `localhost`.

Начиная с 0.3.0 шлюз работает в модели **связок (bundles)**:

- одна связка = один OPC UA endpoint + один OPC DA сервер со своим именем,
  ProgID, CLSID, набором тегов, web-портом, IPC-каналом и (опционально) службой Windows;
- связок может быть сколько угодно, все они видны и управляются из одного
  web-интерфейса менеджера `http://127.0.0.1:8081/`;
- каждая связка имеет собственный web-интерфейс (по умолчанию 8082, 8083, ...)
  для настройки UA, дерева тегов и маппинга;
- конфигурация и логи хранятся рядом с программой: `conf\` и `logs\`.

## Состав

| Файл | Назначение |
|------|------------|
| `UaGateway.exe` | OPC UA клиент + HTTP/веб-UI + IPC-клиент; в режиме менеджера запускает связки, в режиме службы работает как Windows-служба одной связки |
| `LocalDaServer.exe` | Out-of-proc COM сервер OPC DA 2.05a (localhost) + IPC-сервер; запускается COM-активацией (или вручную для отладки) |
| `web\` | Web-интерфейс менеджера и связки (ES5 + XHR/ActiveX fallback, совместим с IE6/7/8 на XP) |
| `conf\manager.json` | Настройки менеджера (`managerPort`, по умолчанию 8081) |
| `conf\<id>\bundle.json` | Настройки связки: UA, DA-идентичность, порт, служба, pipe |
| `conf\<id>\tags.json` | Маппинг тегов `daName` <-> `uaNodeId` |
| `logs\manager.log` | Лог менеджера |
| `logs\<id>\gateway.log` | Лог процесса `UaGateway.exe` связки |
| `logs\<id>\localdaserver.log` | Лог COM-сервера `LocalDaServer.exe` связки |
| `register-com.cmd` | Регистрация COM-сервера связки в HKLM: `LocalDaServer.exe /regserver --config ...` |
| `unregister-com.cmd` | Удаление COM-регистрации связки из HKLM/HKCU |
| `start-gateway.cmd` | Запуск менеджера (без аргументов) или одной связки в консольном режиме |
| `install-service.cmd` | Установка Windows-службы связки (`auto` или `demand`) |
| `uninstall-service.cmd` | Удаление Windows-службы связки |
| `start-service.cmd` | Запуск службы связки |
| `stop-service.cmd` | Остановка службы связки |
| `config.example.json` | Пример `bundle.json` (обычно создаётся менеджером) |
| `VERSION` | Версия дистрибутива |
| `package-release.ps1` | Сборка `dist\OpcDaGateway-<версия>-win32.zip` |

Для работы OPC DA клиентов требуется установленный **OPC Core Components
Redistributable (x86)** — см. раздел «Требования». В архив он не входит.

## Быстрый старт

1. Установите **OPC Core Components Redistributable (x86)** (см. «Требования»).
2. Распакуйте архив в папку без ограничений на запись, например `C:\OpcDaGateway\`.
3. Запустите `UaGateway.exe` (или `start-gateway.cmd`) от имени администратора.
   При первом запуске создаётся `conf\manager.json` и связка `default`
   (`conf\default\bundle.json`, web-порт 8082).
4. Откройте менеджер: <http://127.0.0.1:8081/>.
5. Создайте связку («+ Новая связка»): задайте название, endpoint OPC UA,
   имя OPC DA сервера (как его увидят OPC-клиенты) и при необходимости web-порт.
   ID связки, CLSID, ProgID, имя службы и pipe назначаются автоматически.
6. Запустите связку кнопкой «Запустить» и откройте её web-интерфейс.
7. В web-интерфейсе связки:
   - укажите endpoint/логин/пароль и нажмите «Сохранить и подключить»;
   - при необходимости нажмите `Discover`;
   - раскройте дерево OPC UA, выберите переменную (кнопка `→ тег` или клик по имени);
   - задайте имя DA-тега, тип (`auto` обычно подходит) и доступ `RO`/`RW`;
   - нажмите «Добавить тег», затем «Применить маппинг».
8. Вернитесь в менеджер и нажмите «Регистрация COM (HKLM)» для этой связки
   (нужны права администратора). После этого сервер виден OPC-клиентам.
9. Установите службу Windows кнопкой «Установить службу (авто)» или через
   `install-service.cmd <id>`, затем запустите её.
10. В OPC DA клиенте (Matrikon OPC Explorer, OPC Quick Client, SCADA) выберите
    сервер по имени/ProgID связки; теги — значения `daName`.

> Важно: сервер OPC DA активируется COM-слоем Windows в сеансе пользователя, где
> работает OPC-клиент. Служба `UaGateway.exe` сама `LocalDaServer.exe` не запускает,
> а подключается к его IPC-каналу. Если OPC-клиент ещё не создавал COM-объект,
> `DA: offline` в менеджере — это нормально; после первого подключения клиента
> состояние станет `DA: ok`.

## Модель связки

Каждая связка полностью изолирована:

| Параметр | Назначение |
|----------|------------|
| `id` | Короткий идентификатор, также имя папки `conf\<id>` и `logs\<id>` |
| `name` | Отображаемое имя связки в менеджере |
| `ua.endpoint` | OPC UA endpoint, например `opc.tcp://192.168.0.10:4840` |
| `ua.username`, `ua.password` | Учётные данные UA (пусто — анонимно) |
| `ua.reconnectMs` | Интервал переподключения UA, мс (минимум 500) |
| `da.displayName` | Имя OPC DA сервера для клиентов |
| `da.progId` | ProgID, например `OpcDaGateway.line1.1` |
| `da.clsid` | Уникальный CLSID сервера в реестре |
| `da.vendor` | Vendor string в `IOPCServer::GetStatus` |
| `webPort` | Порт web-интерфейса связки (только `127.0.0.1`) |
| `serviceName` | Имя службы Windows, например `OpcDaGateway_line1` |
| `pipeName` | Базовое имя IPC-канала, например `OpcDaGatewayIpc_line1` |
| `tagsFile` | Имя файла тегов рядом с `bundle.json` (обычно `tags.json`) |

Пример `bundle.json` — в `config.example.json`. Обычно менеджер создаёт и
изменяет эти файлы сам; ручное редактирование допустимо при остановленной связке.

`tags.json`:

```json
{
  "tags": [
    { "daName": "Line1.Temp", "uaNodeId": "ns=2;s=Channel1.Device1.Temp", "daType": "float", "access": "RO" },
    { "daName": "Line1.Run",  "uaNodeId": "ns=2;s=Channel1.Device1.Run",  "daType": "bool",  "access": "RO" }
  ]
}
```

- `daType`: `auto` (тип из значения UA), `bool`, `int8`, `uint8`, `int16`,
  `uint16`, `int32`, `uint32`, `int64`, `uint64`, `float`, `double`, `string`,
  `datetime`.
- `access`: `RO` (только чтение) или `RW` (разрешена запись из DA-клиента;
  запись на UA-сервер пока не транслируется — см. «Ограничения»).
- `tags.json` читается и `LocalDaServer.exe` при старте, поэтому COM-клиент может
  вызвать `AddItems` сразу после активации, ещё до подключения шлюза к IPC.

### Перенос со старого `config.json`

Если рядом с `UaGateway.exe` найден старый `config.json`, а папок связок ещё нет,
менеджер при первом запуске автоматически создаёт из него связку `default`
(`conf\default\bundle.json` + `conf\default\tags.json`) и больше `config.json`
не использует. Старый `webPort` 8081 (единый web-интерфейс версии 0.2.x)
заменяется на 8082, потому что порт 8081 теперь занят менеджером. Старый файл
можно сохранить как резервную копию.

## Требования

- **OPC Core Components Redistributable (x86)** — обязательный компонент:
  маршалинг интерфейсов OPC DA между клиентом и `LocalDaServer.exe` выполняется
  через установленный в системе `opcproxy.dll` (собственный proxy/stub в составе
  шлюза не поставляется). Для Windows XP SP3 нужна версия Core Components,
  поддерживающая XP (например, 2.x/3.0 x86); на 64-битной Windows x86-версия
  нужна для 32-битных клиентов, а для 64-битных OPC DA клиентов дополнительно
  установите x64-версию Core Components.
- При установке Core Components должен быть зарегистрирован `ProxyStubClsid32`
  для интерфейсов `IOPCServer`, `IOPCCommon`, `IOPCBrowseServerAddressSpace`,
  `IOPCItemMgt`, `IOPCGroupStateMgt`, `IOPCSyncIO`, `IOPCAsyncIO2`,
  `IOPCDataCallback`. Проверка выполняется командой
  `LocalDaServer.exe /regserver --config <bundle.json>`; при отсутствии выводится
  предупреждение с перечнем интерфейсов.
- Распространяемый пакет Microsoft Visual C++ для версии Core Components
  (обычно требуется соответствующая x86-runtime).
- Права администратора — для регистрации COM в HKLM и установки служб Windows.

## Сборка

Требуется MinGW-w64 i686 с потоками POSIX (проверено на
`i686-8.1.0-release-posix-dwarf-rt_v6-rev0.7z` в `C:\tools\mingw32`).

```powershell
cd C:\Distr\OpenCode\opcua-opcda-gateway
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

`build.ps1` компилирует `open62541.c` (C99), `common.cpp`, `localda.cpp`,
`uagateway.cpp`, линкует оба exe со статическими `libgcc`/`libstdc++` и копирует
`web\` в `build\web\`. Флаги XP:
`-D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600`.

Сборка готового дистрибутива:

```powershell
powershell -ExecutionPolicy Bypass -File .\package-release.ps1
```

Результат: `dist\OpcDaGateway-<версия>-win32.zip` (версия берётся из `VERSION`).
В архив входят `UaGateway.exe`, `LocalDaServer.exe`, `web\`, `config.example.json`,
`README.md` и `.cmd`-хелперы. Оба exe собраны со статической линковкой и требуют
только системных DLL Windows; **OPC Core Components Redistributable (x86) в архив
не включается** — он должен быть установлен в системе заранее.

Ручная сборка:

```powershell
$env:PATH = 'C:\tools\mingw32\bin;' + $env:PATH
gcc -c -O1 -std=c99 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600 -Ithird_party\open62541 third_party\open62541\open62541.c -o build\open62541.o
g++ -std=c++11 -O1 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600 -Isrc -Ithird_party -c src\common.cpp -o build\common.o
g++ -std=c++11 -O1 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600 -Isrc -Ithird_party -c src\localda.cpp -o build\localda.o
g++ -std=c++11 -O1 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -D_WIN32_IE=0x0600 -Isrc -Ithird_party -Ithird_party\open62541 -c src\uagateway.cpp -o build\uagateway.o
g++ -static -O1 build\localda.o build\common.o -o build\LocalDaServer.exe -lole32 -loleaut32 -ladvapi32 -luser32 -lws2_32 -luuid
g++ -static -O1 build\uagateway.o build\open62541.o build\common.o -o build\UaGateway.exe -lws2_32 -liphlpapi -lole32 -ladvapi32 -luuid
```

## Регистрация COM и запуск

Порядок установки: **OPC Core Components (x86) → первый запуск менеджера →
создание связки → регистрация COM связки → запуск связки/службы**.

COM-регистрация выполняется в `HKLM\Software\Classes` (machine-wide) и должна
содержать путь к `bundle.json`:

```powershell
.\LocalDaServer.exe /regserver --config .\conf\line1\bundle.json
.\LocalDaServer.exe /unregserver --config .\conf\line1\bundle.json
.\LocalDaServer.exe /regstatus --config .\conf\line1\bundle.json
```

Для каждой связки используется свой CLSID/ProgID. `LocalServer32` указывает на
`LocalDaServer.exe --config <...\bundle.json>`, поэтому COM-активация сразу
поднимает сервер с нужной идентичностью, тегами и IPC-каналом. В менеджере те же
действия выполняют кнопки «Регистрация COM (HKLM)» / «Снять COM».

В готовом дистрибутиве те же действия выполняют `.cmd`-хелперы; они принимают
id связки (по умолчанию `default`) или путь к `bundle.json`:

```powershell
.\register-com.cmd line1
.\unregister-com.cmd line1
.\start-gateway.cmd              # менеджер, http://127.0.0.1:8081/
.\start-gateway.cmd line1        # одна связка в консольном режиме
```

На Vista/7/8/10 запускайте регистрацию от имени администратора; на Windows XP —
из-под учётной записи администратора.

Для тестов без прав администратора можно использовать per-user режим:

```powershell
.\LocalDaServer.exe /regserver-user --config .\conf\line1\bundle.json
.\LocalDaServer.exe /unregserver-user --config .\conf\line1\bundle.json
```

Но HKCU-регистрация видна только процессам этого пользователя и **не видна
OPCEnum/Matrikon**.

`/regserver` записывает `CLSID\...\LocalServer32`, `ProgID`, `AppID`, `Implemented
Categories` с `CATID_OPCDAServer10` (`{63D5F430-CFE4-11D1-B2C8-0060083BA1FB}`) и
`CATID_OPCDAServer20` (`{63D5F432-CFE4-11D1-B2C8-0060083BA1FB}`), а также
`ProgID\OPC\Vendor`. Без `Implemented Categories` OPCEnum не показывает сервер.

На 64-битной Windows (WOW64) 32-битный `LocalDaServer.exe` записывает CLSID/ProgID
в оба представления реестра (32- и 64-битное); `/unregserver` удаляет оба. На
32-битной Windows (включая XP) используется единственное представление без
флагов. `/regserver` также проверяет наличие proxy/stub OPC Core Components и
печатает предупреждение при отсутствии нужных интерфейсов.

### Если OPC-клиент не видит сервер

1. Убедитесь, что OPC Core Components Redistributable (x86) установлены.
2. Запустите `register-com.cmd <id>` от имени администратора и проверьте, что в
   выводе есть `Registered (machine-wide HKLM)` и нет предупреждений про Core
   Components.
3. Проверьте реестр:
   `HKLM\Software\Classes\CLSID\<CLSID связки>\Implemented Categories\{63D5F432-CFE4-11D1-B2C8-0060083BA1FB}`.
4. Убедитесь, что связка запущена (web-интерфейс отвечает, `UA: connected`).
5. Откройте Matrikon OPC Explorer; сервер должен быть виден под именем
   `da.displayName` / ProgID связки.
6. Если папка с exe перемещалась — зарегистрируйте COM заново.
7. В менеджере проверьте `COM: HKLM` и `DA: ok`; журналы — `logs\<id>\*.log`.

## Службы Windows

Каждая связка может работать как отдельная служба Windows:

```powershell
.\install-service.cmd line1 auto      # автозапуск (по умолчанию)
.\install-service.cmd line1 demand    # ручной запуск
.\start-service.cmd line1
.\stop-service.cmd line1
.\uninstall-service.cmd line1
```

Те же действия доступны в менеджере. Служба запускается с командной строкой:

```
UaGateway.exe --service --config "<...>\conf\<id>\bundle.json" --service-name "<serviceName>"
```

Служба работает в сеансе 0 и **не запускает** `LocalDaServer.exe`: COM-сервер
создаётся Windows при активации из OPC-клиента в интерактивном сеансе. Так как
сеансы Windows изолированы, `LocalDaServer.exe` добавляет к имени pipe суффикс
`_s<sessionId>` (например, `OpcDaGatewayIpc_line1_s1`). `UaGateway.exe` сканирует
каналы всех сеансов (`_s0 ... _s15` и базовый) и транслирует обновления во все
подключённые DA-серверы.

Если OPC-клиент работает на другой машине, опубликуйте сервер через DCOM
(`dcomcnfg`) с учётом прав; по умолчанию web-интерфейс и IPC доступны только
локально.

## Несколько связок

- Web-порты не должны пересекаться; менеджер назначает следующий свободный
  начиная с 8082 (8081 — менеджер). Порт можно изменить при создании связки.
- CLSID, ProgID, имена служб и pipe-каналы уникальны и генерируются автоматически;
  после создания CLSID/ProgID не меняются (COM-идентичность).
- Остановленная связка остаётся в списке менеджера; её можно запустить без службы
  (отдельный процесс `UaGateway.exe --config ...`) или как службу.
- Удаление связки сначала требует остановить её и удалить службу; менеджер сам
  снимает COM-регистрацию и удаляет `conf\<id>`.

## HTTP API

Все ответы — JSON. Web-сервер слушает только `127.0.0.1`.

### Web-интерфейс связки (`http://127.0.0.1:<webPort>/`)

| Метод | Путь | Описание |
|-------|------|----------|
| GET | `/api/status` | Состояние UA/IPC, текущие значения тегов (качество, время, статус), `bundle`, `managerUrl` |
| GET | `/api/config` | Конфигурация связки (включая пароль — только localhost) |
| POST | `/api/config` | Сохранить `endpoint`, `username`, `password`, `reconnectMs`, `tags[]`; перезапустить UA и передать теги в `LocalDaServer` |
| POST | `/api/discover` | `UA_Client_getEndpoints` + `findServers` по `url` (или текущему endpoint) |
| POST | `/api/browse` | Обзор узлов UA (`{"nodeId": "..."}`; пусто — корень `Objects`) |
| POST | `/api/reconnect` | Принудительное переподключение UA |
| POST | `/api/shutdown` | Остановить процесс связки (используется менеджером) |

### Менеджер (`http://127.0.0.1:8081/`)

| Метод | Путь | Описание |
|-------|------|----------|
| GET | `/api/manager/status` | Список связок, состояние процессов/служб/COM, пути, права администратора |
| POST | `/api/manager/bundles` | Создать или изменить связку (`name`, `endpoint`, `username`, `password`, `reconnectMs`, `webPort`, `da.displayName`, `da.vendor`; для изменения — `id`) |
| POST | `/api/manager/delete` | Удалить связку (`{"id": "..."}`) |
| POST | `/api/manager/action` | Действие: `register-com`, `unregister-com`, `install-service`, `uninstall-service`, `start-service`, `stop-service`, `start`, `stop` (`{"id":"...","action":"..."}`; для установки службы — `startType`: `auto`/`demand`) |
| GET | `/api/manager/log?id=<id>&which=gateway\|localda\|manager&tail=200` | Последние строки журнала |

## Протокол IPC

Для каждой связки используется собственный Named Pipe:

```
\\.\pipe\<pipeName>_s<sessionId>
```

`LocalDaServer.exe` создаёт канал в своём сеансе; `UaGateway.exe` сканирует
`_s0 ... _s15` и базовое имя (совместимость со старыми версиями) и подключается ко
всем найденным серверам. Формат — newline-delimited JSON.

`UaGateway.exe` (клиент) шлёт:

- `hello`;
- `set_config` — список тегов и их типы;
- `tag_update` — массив `updates`: `daName`, `vtype`, `value`, `quality`, `ts`;
- `status` — `uaConnected`;
- `shutdown`.

`LocalDaServer.exe` (сервер) отвечает: `hello_ack`, `ack`, `heartbeat` каждые 1,5 с.
При подключении клиента и на `SetActiveState`/`Refresh2` сервер отдаёт начальный
snapshot через `IOPCDataCallback::OnDataChange`; `hGroup` в callback — клиентский
group handle, как требует OPC DA.

## OPC DA клиент

Клиент создаёт COM-объект по CLSID (или ProgID) — Windows запускает
`LocalDaServer.exe` через `LocalServer32`. Сервер поддерживает `IOPCServer`,
`IOPCCommon`, `IOPCBrowseServerAddressSpace` (плоское пространство имён
`OPC_NS_FLAT`), `IOPCItemMgt`, `IOPCGroupStateMgt`, `IOPCSyncIO`,
`IOPCAsyncIO2`, `IConnectionPointContainer`/`IOPCDataCallback`.

Пространство имён — `OPC_NS_FLAT`; теги — значения `daName` из маппинга.
Начальный snapshot отдаётся с качеством `BAD`, пока шлюз не получил значения из
UA; после подключения приходят обновления с качеством `GOOD` (192).

## Логи

- `logs\manager.log` — запуск/остановка связок, операции менеджера.
- `logs\<id>\gateway.log` — UA-подключение, IPC, web, ошибки связки.
- `logs\<id>\localdaserver.log` — COM-активация, `AddItems`, callback-и, IPC.
- Ротация — 2 МБ на файл; в менеджере доступен просмотр последних строк.

## Ограничения текущей версии

- Запись `IOPCSyncIO::Write`/`IOPCAsyncIO2::Write` обновляет значение только в
  кэше DA-сервера; трансляция записи обратно на OPC UA сервер не реализована
  (требуется `UA_Client_writeValueAttribute` и привязка к подписке).
- Массивы и структуры UA не транслируются (публикуется строка/пустое значение,
  качество Uncertain).
- OPC DA 3.0 интерфейсы (`IOPCGroupStateMgt2`, `IOPCItemDeadbandMgt` и т.п.) не
  реализованы.
- `CreateGroupEnumerator`, `CloneGroup`, `CreateEnumerator` возвращают `E_NOTIMPL`
  (большинство клиентов их не используют).
- Шифрование и подписанные сессии UA не поддерживаются (`SecurityPolicy None`).
- Web-интерфейс и IPC слушают только localhost; для удалённых OPC DA клиентов
  требуется настройка DCOM.
