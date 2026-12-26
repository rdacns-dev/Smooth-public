// AJAZZ Battery Tray — заряд мыши AJAZZ (2.4G / док-станция) батарейкой из 4 делений в трее Windows.
// Чистый Win32: без .NET и GDI+, значок рисуется попиксельно со сглаживанием.
// Сборка: build.cmd (LLVM-MinGW).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <setupapi.h>
#include <dbt.h>
#include <hidsdi.h>
#include <hidpi.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

// ---------------------------------------------------------------- утилиты

static std::wstring Fmt(const wchar_t* format, ...)
{
    wchar_t buf[2048];
    va_list args;
    va_start(args, format);
    vswprintf(buf, 2048, format, args);
    va_end(args);
    return buf;
}

static std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

static std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static std::wstring Trim(const std::wstring& s)
{
    size_t b = s.find_first_not_of(L" \t\r\n");
    if (b == std::wstring::npos) return L"";
    size_t e = s.find_last_not_of(L" \t\r\n");
    return s.substr(b, e - b + 1);
}

static std::wstring Lower(std::wstring s)
{
    CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}

static std::wstring Hex(const BYTE* p, size_t n)
{
    std::wstring s;
    for (size_t i = 0; i < n; i++)
    {
        if (i) s += L' ';
        s += Fmt(L"%02X", p[i]);
    }
    return s;
}

static bool WriteUtf8File(const std::wstring& path, const std::wstring& text)
{
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::string data = "\xEF\xBB\xBF" + WideToUtf8(text);
    DWORD written = 0;
    bool ok = WriteFile(f, data.data(), (DWORD)data.size(), &written, nullptr) && written == data.size();
    CloseHandle(f);
    return ok;
}

static std::wstring ExeDir()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring s = path;
    return s.substr(0, s.find_last_of(L'\\') + 1);
}

static std::wstring TimeNow(bool seconds)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    return seconds ? Fmt(L"%02d:%02d:%02d", t.wHour, t.wMinute, t.wSecond) : Fmt(L"%02d:%02d", t.wHour, t.wMinute);
}

static void OpenInNotepad(const std::wstring& path)
{
    ShellExecuteW(nullptr, L"open", L"notepad.exe", (L"\"" + path + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- состояние

struct BatteryState
{
    bool online = false;
    int percent = -1;  // 0..100; -1 = неизвестно
    bool charging = false;
    std::wstring detail;

    static BatteryState Offline(const std::wstring& detail)
    {
        BatteryState s;
        s.detail = detail;
        return s;
    }

    static BatteryState Ok(int percent, bool charging, const std::wstring& detail)
    {
        BatteryState s;
        s.online = true;
        s.percent = percent;
        s.charging = charging;
        s.detail = detail;
        return s;
    }
};

struct IBatterySource
{
    virtual ~IBatterySource() = default;
    virtual BatteryState Read() = 0;
};

// ---------------------------------------------------------------- config.ini

class Config
{
    std::map<std::wstring, std::wstring> values;  // ключи в нижнем регистре

public:
    explicit Config(const std::wstring& path)
    {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) return;
        std::string data;
        char buf[4096];
        DWORD n;
        while (ReadFile(f, buf, sizeof(buf), &n, nullptr) && n > 0) data.append(buf, n);
        CloseHandle(f);
        if (data.compare(0, 3, "\xEF\xBB\xBF") == 0) data.erase(0, 3);

        std::wstring text = Utf8ToWide(data);
        size_t pos = 0;
        while (pos <= text.size())
        {
            size_t end = text.find(L'\n', pos);
            if (end == std::wstring::npos) end = text.size();
            std::wstring line = text.substr(pos, end - pos);
            pos = end + 1;
            size_t comment = line.find_first_of(L";#");
            if (comment != std::wstring::npos) line.resize(comment);
            size_t eq = line.find(L'=');
            if (eq == std::wstring::npos || eq == 0) continue;
            values[Lower(Trim(line.substr(0, eq)))] = Trim(line.substr(eq + 1));
        }
    }

    std::wstring Str(const wchar_t* key, const wchar_t* def) const
    {
        auto it = values.find(key);
        return it != values.end() && !it->second.empty() ? it->second : def;
    }

    int Int(const wchar_t* key, int def) const
    {
        std::wstring v = Str(key, L"");
        wchar_t* end = nullptr;
        long r = wcstol(v.c_str(), &end, 10);
        return !v.empty() && end && *end == 0 ? (int)r : def;
    }

    bool Bool(const wchar_t* key, bool def) const
    {
        std::wstring v = Lower(Str(key, L""));
        if (v.empty()) return def;
        return v == L"1" || v == L"true" || v == L"yes";
    }

    std::vector<int> IntList(const wchar_t* key, const wchar_t* def, bool hex) const
    {
        std::vector<int> list;
        std::wstring s = Str(key, def);
        for (wchar_t& c : s)
            if (c == L',') c = L' ';
        size_t pos = 0;
        while (pos < s.size())
        {
            size_t b = s.find_first_not_of(L' ', pos);
            if (b == std::wstring::npos) break;
            size_t e = s.find(L' ', b);
            if (e == std::wstring::npos) e = s.size();
            std::wstring part = s.substr(b, e - b);
            if (hex && part.size() > 2 && part[0] == L'0' && (part[1] == L'x' || part[1] == L'X')) part = part.substr(2);
            wchar_t* end = nullptr;
            long v = wcstol(part.c_str(), &end, hex ? 16 : 10);
            if (end && *end == 0) list.push_back((int)v);
            pos = e;
        }
        return list;
    }
};

// ---------------------------------------------------------------- имитация

// Имитирует мышь: разряжается на 1% за шаг до 3%, потом «встаёт на док» и заряжается до 100%.
class MockSource : public IBatterySource
{
public:
    std::mutex lock;
    int percent = 100;
    bool charging = false;
    bool autoStep = true;
    bool offline = false;
    bool skipNextStep = false;

    BatteryState Read() override
    {
        std::lock_guard<std::mutex> guard(lock);
        if (offline) return BatteryState::Offline(L"Имитация: мышь не отвечает");
        if (autoStep && !skipNextStep)
        {
            if (charging)
            {
                if (percent >= 100) charging = false;
                else percent = std::min(100, percent + 3);
            }
            else
            {
                percent = std::max(0, percent - 1);
                if (percent <= 3) charging = true;
            }
        }
        skipNextStep = false;
        return BatteryState::Ok(percent, charging, L"Имитация");
    }
};

// ---------------------------------------------------------------- HID

struct HidInfo
{
    std::wstring path, product;
    int vid = 0, pid = 0, usagePage = 0, usage = 0, inLen = 0, outLen = 0, featLen = 0;

    std::wstring ToString() const
    {
        return Fmt(L"%04X:%04X  page %04X/%04X  in/out/feat %d/%d/%d  \"%ls\"",
                   vid, pid, usagePage, usage, inLen, outLen, featLen, product.c_str());
    }
};

static bool HidDescribe(const wchar_t* path, HidInfo& info)
{
    // access = 0: так читаются атрибуты даже у мышей и клавиатур, которые Windows держит эксклюзивно.
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    info.path = path;
    HIDD_ATTRIBUTES attr = {};
    attr.Size = sizeof(attr);
    if (HidD_GetAttributes(h, &attr))
    {
        info.vid = attr.VendorID;
        info.pid = attr.ProductID;
    }
    PHIDP_PREPARSED_DATA pd;
    if (HidD_GetPreparsedData(h, &pd))
    {
        HIDP_CAPS caps;
        if (HidP_GetCaps(pd, &caps) == HIDP_STATUS_SUCCESS)
        {
            info.usagePage = caps.UsagePage;
            info.usage = caps.Usage;
            info.inLen = caps.InputReportByteLength;
            info.outLen = caps.OutputReportByteLength;
            info.featLen = caps.FeatureReportByteLength;
        }
        HidD_FreePreparsedData(pd);
    }
    wchar_t product[128] = {};
    if (HidD_GetProductString(h, product, sizeof(product) - sizeof(wchar_t))) info.product = product;
    CloseHandle(h);
    return true;
}

static std::vector<HidInfo> HidEnumerate()
{
    std::vector<HidInfo> result;
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return result;
    SP_DEVICE_INTERFACE_DATA data = {};
    data.cbSize = sizeof(data);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &data); i++)
    {
        DWORD required = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &data, nullptr, 0, &required, nullptr);
        if (!required) continue;
        std::vector<BYTE> buf(required);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &data, detail, required, nullptr, nullptr)) continue;
        HidInfo info;
        if (HidDescribe(detail->DevicePath, info)) result.push_back(info);
    }
    SetupDiDestroyDeviceInfoList(set);
    return result;
}

// Асинхронный ReadFile/WriteFile с таймаутом: поток спит на событии и не тратит процессор. Возвращает число байт или -1.
static int HidIo(HANDLE h, bool write, BYTE* data, DWORD length, DWORD timeoutMs)
{
    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    BOOL ok = write ? WriteFile(h, data, length, nullptr, &ov) : ReadFile(h, data, length, nullptr, &ov);
    int result = -1;
    if (ok || GetLastError() == ERROR_IO_PENDING)
    {
        DWORD n = 0;
        if (WaitForSingleObject(ov.hEvent, timeoutMs) == WAIT_OBJECT_0)
        {
            if (GetOverlappedResult(h, &ov, &n, FALSE)) result = (int)n;
        }
        else
        {
            CancelIoEx(h, &ov);
            GetOverlappedResult(h, &ov, &n, TRUE);
        }
    }
    CloseHandle(ov.hEvent);
    return result;
}

// Две известные семьи приёмников AJAZZ:
//   A — VID 25A7 (AJ139 Pro и родственники): report 0x08, команда 0x04, ответ [04 .. .. .. .. pct charging].
//   B — VID 248A/249A (AJ139 V2, AJ159, AJ179…): кадр 32 байта, запрос 0x10, заряд в байте 13 ответа;
//       мышь сама шлёт [C0 charging pct] при подключении и при постановке/снятии с зарядки.
//   C — VID A8A4/A8A5 (AJ139 V2 MC, чип Nordic): интерфейс MI_02, кадр 64 байта, запрос [55 30 A5 2E 2E],
//       ответ [AA 30 A5 2E 0A 00 00 00 pct charging …] — снято с родного приложения AJAZZ.
class HidSource : public IBatterySource
{
    std::vector<int> vids;
    std::wstring protocol;
    bool lastCharging = false;

public:
    std::wstring* log = nullptr;

    explicit HidSource(const Config& cfg)
        : vids(cfg.IntList(L"vids", L"A8A5,A8A4,25A7,248A,249A", true)), protocol(Lower(cfg.Str(L"protocol", L"auto")))
    {
    }

    BatteryState Read() override
    {
        std::vector<HidInfo> candidates;
        for (const HidInfo& d : HidEnumerate())
            if (std::find(vids.begin(), vids.end(), d.vid) != vids.end() && d.usagePage >= 0xFF00) candidates.push_back(d);
        std::stable_sort(candidates.begin(), candidates.end(),
                         [](const HidInfo& a, const HidInfo& b) { return Score(a) > Score(b); });
        if (candidates.empty()) return BatteryState::Offline(L"Приёмник AJAZZ не найден");

        const auto cableInterface = [](const HidInfo& d) {
            return d.vid == 0xA8A4 && d.pid == 0x2255 && d.usagePage == 0xFF01 &&
                   d.usage == 0x0010 && d.inLen >= 65 && d.outLen >= 65;
        };
        bool cable = std::any_of(candidates.begin(), candidates.end(), cableInterface);
        // The receiver can still report "on battery" while the USB cable supplies power.
        // Cable percentages can jump straight to 100. Only use the receiver for the level.
        if (cable) return BatteryState::Ok(-1, true, L"AJAZZ, питание по USB");

        for (const HidInfo& d : candidates)
        {
            wchar_t family = protocol == L"a" || protocol == L"b" || protocol == L"c" ? (wchar_t)towupper(protocol[0])
                           : d.vid == 0x25A7                    ? L'A'
                           : d.vid == 0xA8A5 || d.vid == 0xA8A4 ? L'C'
                                                                : L'B';
            Say(L"→ " + d.ToString() + L"  протокол " + family);
            HANDLE h = CreateFileW(d.path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE)
            {
                Say(Fmt(L"  не удалось открыть (ошибка %lu)", GetLastError()));
                continue;
            }
            BatteryState state;
            bool ok = family == L'A' ? QueryA(h, d, state) : family == L'C' ? QueryC(h, d, state) : QueryB(h, d, state);
            CloseHandle(h);
            if (ok) return state;
        }
        return BatteryState::Offline(L"Мышь не отвечает — спит или выключена");
    }

private:
    void Say(const std::wstring& line)
    {
        if (log) *log += line + L"\r\n";
    }

    static int Score(const HidInfo& d)
    {
        int score = 0;
        if (d.usagePage == 0xFF04 && d.usage == 0x0002) score += 1000;
        if (d.usagePage == 0xFF01 && d.usage == 0x0010) score += 1000;
        if (d.outLen > 0) score += 100;
        if (d.inLen > 0) score += 50;
        return score;
    }

    bool Send(HANDLE h, const std::vector<BYTE>& payload, int length, bool feature)
    {
        std::vector<BYTE> report(length, 0);
        std::copy_n(payload.begin(), std::min<size_t>(payload.size(), length), report.begin());
        bool ok = feature
            ? HidD_SetFeature(h, report.data(), length) != FALSE
            : HidIo(h, true, report.data(), length, 500) == length || HidD_SetOutputReport(h, report.data(), length);
        Say(Fmt(L"  %ls %ls %ls", feature ? L"feature" : L"output", ok ? L"→" : L"✗", Hex(payload.data(), payload.size()).c_str()));
        return ok;
    }

    // Читает входные отчёты до 800 мс, пока handler не скажет «хватит».
    template <class Handler>
    bool Listen(HANDLE h, const HidInfo& d, Handler handler)
    {
        if (d.inLen <= 0) return false;
        ULONGLONG deadline = GetTickCount64() + 800;
        std::vector<BYTE> buf(d.inLen);
        for (;;)
        {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) return false;
            int n = HidIo(h, false, buf.data(), (DWORD)buf.size(), (DWORD)(deadline - now));
            if (n <= 0) return false;
            std::vector<BYTE> r(buf.begin(), buf.begin() + n);
            Say(L"  ← " + Hex(r.data(), r.size()));
            if (handler(r)) return true;
        }
    }

    bool QueryA(HANDLE h, const HidInfo& d, BatteryState& state)
    {
        std::vector<BYTE> req(17, 0);
        req[0] = 0x08;  // report id
        req[1] = 0x04;  // GetBatteryLevel
        int sum = 0;
        for (int i = 0; i < 16; i++) sum += req[i];
        req[16] = (BYTE)((0x55 - (sum & 0xFF)) & 0xFF);

        bool sent = false;
        if (d.outLen >= (int)req.size()) sent |= Send(h, req, d.outLen, false);
        if (d.featLen >= (int)req.size()) sent |= Send(h, req, d.featLen, true);
        if (!sent) return false;

        return Listen(h, d, [&](const std::vector<BYTE>& r) {
            for (size_t start : {1, 0})
            {
                if (r.size() <= start + 6 || r[start] != 0x04) continue;
                int pct = r[start + 5];
                if (pct < 1 || pct > 100) continue;
                state = BatteryState::Ok(pct, r[start + 6] != 0, L"AJAZZ, протокол A");
                return true;
            }
            return false;
        });
    }

    bool QueryB(HANDLE h, const HidInfo& d, BatteryState& state)
    {
        std::vector<BYTE> req(33, 0);  // [report id 0] + кадр 32 байта; контрольная сумма (байты 4..30) = 0
        req[1] = 0x10;                 // информация об устройстве, в ответе есть живой заряд
        if (d.outLen < (int)req.size() || !Send(h, req, d.outLen, false)) return false;

        int pushed = -1;
        bool found = Listen(h, d, [&](const std::vector<BYTE>& r) {
            for (size_t start : {1, 0})
            {
                if (r.size() <= start + 13) continue;
                if (r[start] == 0xC0)
                {
                    lastCharging = r[start + 1] != 0;
                    if (r[start + 2] >= 1 && r[start + 2] <= 100) pushed = r[start + 2];
                    return false;
                }
                if (r[start] == 0x10 && r[start + 2] == 0x01)
                {
                    int pct = r[start + 13];
                    if (pct < 1 || pct > 100) continue;
                    state = BatteryState::Ok(pct, lastCharging, L"AJAZZ, протокол B");
                    return true;
                }
            }
            return false;
        });
        if (found) return true;
        if (pushed < 0) return false;
        state = BatteryState::Ok(pushed, lastCharging, L"AJAZZ, протокол B");
        return true;
    }

    bool QueryC(HANDLE h, const HidInfo& d, BatteryState& state)
    {
        std::vector<BYTE> req = {0x00, 0x55, 0x30, 0xA5, 0x2E, 0x2E};  // [report id 0] + запрос заряда
        if (d.outLen < 65 || d.inLen < 65 || !Send(h, req, d.outLen, false)) return false;

        return Listen(h, d, [&](const std::vector<BYTE>& r) {
            if (r.size() < 11 || r[1] != 0xAA || r[2] != 0x30 || r[4] != 0x2E) return false;
            int pct = r[9];
            if (pct < 1 || pct > 100) return false;
            state = BatteryState::Ok(pct, r[10] != 0, L"AJAZZ, протокол C");
            return true;
        });
    }
};

// ---------------------------------------------------------------- уведомления

class Notifier
{
    std::vector<int> levels;
    bool notifyFull = true;
    std::set<int> fired;
    bool fullFired = false;

public:
    Notifier() = default;
    Notifier(std::vector<int> l, bool full) : levels(std::move(l)), notifyFull(full)
    {
        std::sort(levels.rbegin(), levels.rend());
    }

    // Возвращает порог, о котором пора предупредить; 0 — «заряжено полностью»; -1 — молчим.
    int Check(const BatteryState& s)
    {
        if (!s.online) return -1;
        if (s.percent < 95) fullFired = false;
        if (s.charging)
        {
            fired.clear();
            if (notifyFull && s.percent >= 100 && !fullFired)
            {
                fullFired = true;
                return 0;
            }
            return -1;
        }
        for (auto it = fired.begin(); it != fired.end();)  // запас 3%, чтобы не дёргаться на колебаниях
            it = s.percent > *it + 3 ? fired.erase(it) : std::next(it);

        int hit = -1;
        for (int t : levels)
            if (s.percent <= t && !fired.count(t)) hit = t;  // самый низкий пересечённый порог
        if (hit < 0) return -1;
        for (int t : levels)
            if (s.percent <= t) fired.insert(t);
        return hit;
    }
};

// ---------------------------------------------------------------- сколько осталось

// Оценка, на сколько хватит заряда (или сколько до 100% на зарядке). Скорость меряется между моментами смены
// процента: от первой смены в текущем цикле до последней — так точность не зависит от частоты опроса.
// Средняя скорость прошлых циклов запоминается и выручает, пока текущий цикл ещё короткий.
class RuntimeEstimator
{
public:
    struct Data
    {
        int64_t anchorTime = 0, lastChangeTime = 0;  // секунды, time()
        int anchorPct = -1, lastChangePct = -1;
        int charging = 0, aligned = 0;               // aligned — якорь стоит на моменте смены процента
        double learnedDischarge = 0, learnedCharge = 0;  // %/час; 0 — ещё не знаем
    } d;

    // AJ139 V2 MC гуляет ±5% от нагрузки, поэтому скорости верим только на длинном отрезке:
    // от 10% изменения и от 2 часов разряда (30 минут зарядки).
    static const int kMinDelta = 10;   // со скольки процентов текущего цикла верим его скорости
    static const int kLearnDelta = 10; // со скольки процентов цикл идёт в среднюю скорость
    static int MinSeconds(bool charging) { return charging ? 30 * 60 : 2 * 3600; }
    static const int kNoise = 5;       // откат против хода цикла до 5% — шум, не новый цикл

    void Update(int64_t now, int pct, bool charging)
    {
        bool restart = d.anchorPct < 0 || charging != (d.charging != 0) || (!charging && pct > d.anchorPct + kNoise) ||
                       (charging && pct < d.anchorPct - kNoise);  // зарядили кабелем / сняли с дока, пока нас не было
        if (restart)
        {
            Learn();
            d.anchorTime = d.lastChangeTime = now;
            d.anchorPct = d.lastChangePct = pct;
            d.charging = charging;
            d.aligned = 0;
            return;
        }
        // Процент «вернулся» против хода цикла дальше дрожания — в цикл попал выброс (мышь разок ответила 80% вместо 98%).
        // Начинаем цикл заново и в среднюю скорость его не пускаем.
        bool bounced = d.aligned && (charging ? pct < d.lastChangePct - kNoise : pct > d.lastChangePct + kNoise);
        if (bounced)
        {
            d.anchorTime = d.lastChangeTime = now;
            d.anchorPct = d.lastChangePct = pct;
            d.aligned = 0;
            return;
        }
        bool moved = charging ? pct > d.lastChangePct : pct < d.lastChangePct;  // дрожание назад не считаем
        if (!moved) return;
        if (!d.aligned)
        {
            d.aligned = 1;
            d.anchorTime = now;
            d.anchorPct = pct;
        }
        d.lastChangeTime = now;
        d.lastChangePct = pct;
    }

    // Часов до 0% (разряд) или до 100% (зарядка); -1 — пока не знаем.
    double Hours(int64_t now, int pct) const
    {
        double rate = CycleRate(now);
        if (rate <= 0) rate = d.charging ? d.learnedCharge : d.learnedDischarge;
        if (rate <= 0) return -1;
        return (d.charging ? 100 - pct : pct) / rate;
    }

private:
    int Delta() const { return d.aligned ? std::abs(d.lastChangePct - d.anchorPct) : 0; }

    double CycleRate(int64_t now) const
    {
        int delta = Delta();
        if (delta < kMinDelta || now - d.anchorTime < MinSeconds(d.charging)) return 0;
        // Если процент давно не менялся, мышь явно тратит медленнее: к «сейчас» ушло не больше delta+1.
        double secs = std::max<double>((double)(d.lastChangeTime - d.anchorTime),
                                       (double)(now - d.anchorTime) * delta / (delta + 1));
        return secs > 0 ? delta * 3600.0 / secs : 0;
    }

    void Learn()
    {
        if (Delta() < kLearnDelta || d.lastChangeTime - d.anchorTime < MinSeconds(d.charging)) return;
        double rate = Delta() * 3600.0 / (double)(d.lastChangeTime - d.anchorTime);
        double& learned = d.charging ? d.learnedCharge : d.learnedDischarge;
        learned = learned > 0 ? (learned + rate) / 2 : rate;
    }
};

static std::wstring FormatDuration(double hours)
{
    long minutes = std::lround(hours * 60);
    if (minutes < 1) return L"меньше минуты";
    if (minutes < 60) return Fmt(L"%ld мин", minutes);
    long h = minutes / 60, m = minutes % 60;
    if (h < 10) return m ? Fmt(L"%ld ч %ld мин", h, m) : Fmt(L"%ld ч", h);
    if (h < 48) return Fmt(L"%ld ч", h);
    return h % 24 ? Fmt(L"%ld дн %ld ч", h / 24, h % 24) : Fmt(L"%ld дн", h / 24);
}

// Вторая строка подсказки: на сколько хватит / сколько до полной.
static std::wstring RuntimeText(const RuntimeEstimator& e, int64_t now, const BatteryState& s)
{
    if (s.charging && s.percent >= 100) return L"заряжена полностью";
    double hours = e.Hours(now, s.percent);
    if (s.charging) return hours >= 0 ? L"до 100% ≈ " + FormatDuration(hours) : L"до 100%: считаю…";
    return hours >= 0 ? L"хватит примерно на " + FormatDuration(hours)
                      : Fmt(L"запас: считаю (нужно ~%d%% разряда и 2 ч)", RuntimeEstimator::kMinDelta);
}

// ---------------------------------------------------------------- значок

// Сколько делений из 4 горит: по одному за каждый пройденный порог bar_levels (по умолчанию 75/50/25) + одно всегда.
static int BarsFor(int percent, const std::vector<int>& barLevels)
{
    if (percent < 0) return 0;
    int bars = 1;
    for (size_t i = 0; i < barLevels.size() && i < 3; i++)
        if (percent >= barLevels[i]) bars++;
    return bars;
}

struct Rgba
{
    float r, g, b, a;
};

static Rgba C(int r, int g, int b, float a = 1.f)
{
    return {r / 255.f, g / 255.f, b / 255.f, a};
}

struct IconSpec
{
    int bars = 0;
    bool bolt = false;
    bool mouse = false;  // вместо батарейки — знак мыши (он стоит в трее рядом с батарейкой)
    Rgba outline, nub, slot, bar;
};

static bool TaskbarIsDark()
{
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return true;
    return value == 0;
}

static IconSpec MakeSpec(const BatteryState& s, bool dark, const std::vector<int>& barLevels, bool mouse = false)
{
    const Rgba green = C(52, 199, 89), yellow = C(255, 204, 0), red = C(255, 59, 48), gray = C(142, 142, 147);
    Rgba fg = dark ? C(255, 255, 255) : C(24, 24, 24);
    IconSpec spec;
    spec.mouse = mouse;
    spec.bars = BarsFor(s.percent, barLevels);
    spec.bolt = s.online && s.charging && !mouse;
    spec.outline = s.online ? fg : gray;
    spec.nub = spec.outline;
    spec.nub.a = 0.6f;
    spec.slot = fg;
    spec.slot.a = dark ? 0.22f : 0.15f;
    if (!s.online) spec.bar = gray;
    else if (s.charging || spec.bars >= 3) spec.bar = green;
    else spec.bar = spec.bars == 2 ? yellow : red;
    return spec;
}

static bool InRoundRect(float x, float y, float l, float t, float r, float b, float radius)
{
    if (x < l || x > r || y < t || y > b) return false;
    float cx = std::min(std::max(x, l + radius), r - radius);
    float cy = std::min(std::max(y, t + radius), b - radius);
    return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= radius * radius;
}

// Раскладка в целых пикселях для конкретного размера — чтобы деления были чёткими и при 20/24 px, а не размытыми.
struct Layout
{
    float bodyL, bodyT, bodyR, bodyB, stroke, radius;
    float nubL, nubR, nubT, nubB;
    float segX[4], segW, segT, segB;
    float bolt[7][2], boltOutline;
    // Знак мыши: жирный корпус-«таблетка» с колёсиком, прижат к правому краю — вплотную к своей батарейке справа.
    float msL, msT, msR, msB, msRadius, msStroke;
    float whL, whT, whR, whB, whRadius;
};

static Layout MakeLayout(int size)
{
    // Молния в единичном квадрате.
    static const float kBoltUnit[7][2] = {
        {0.70f, 0.00f}, {0.00f, 0.57f}, {0.43f, 0.57f}, {0.27f, 1.00f}, {1.00f, 0.42f}, {0.55f, 0.42f}, {0.85f, 0.00f}};
    float u = size / 16.f;
    int stroke = std::max(1, (int)std::floor(u + 0.25f));  // 16/20/24 px → 1, 32 px → 2
    int top = (int)std::lround(3 * u);
    int nubW = stroke;

    Layout l;
    l.stroke = (float)stroke;
    l.bodyL = 0;
    l.bodyT = (float)top;
    l.bodyR = (float)(size - nubW);
    l.bodyB = (float)(size - top);
    l.radius = std::max(1.5f, 2.5f * u);

    int nubH = std::max(2, (int)std::lround(4 * u));
    int mid = size / 2;
    l.nubL = l.bodyR;
    l.nubR = (float)size;
    l.nubT = (float)(mid - nubH / 2);
    l.nubB = (float)(mid - nubH / 2 + nubH);

    int pad = stroke, gap = stroke;
    int left = stroke + pad, right = size - nubW - stroke - pad;
    int segW = (right - left - 3 * gap) / 4;
    left += (right - left - (4 * segW + 3 * gap)) / 2;
    for (int i = 0; i < 4; i++) l.segX[i] = (float)(left + i * (segW + gap));
    l.segW = (float)segW;
    l.segT = (float)(top + stroke + pad);
    l.segB = (float)(size - top - stroke - pad);

    // Молния — значок в правом верхнем углу, деления под ней остаются видны.
    float boxL = size * 0.58f, boxT = 0.f, boxW = size * 0.42f, boxH = size * 0.62f;
    for (int i = 0; i < 7; i++)
    {
        l.bolt[i][0] = boxL + kBoltUnit[i][0] * boxW;
        l.bolt[i][1] = boxT + kBoltUnit[i][1] * boxH;
    }
    l.boltOutline = std::max(0.9f, 0.8f * u);

    l.msStroke = std::max(1.f, 2.f * u);
    l.msR = size - 0.2f * u;
    l.msL = l.msR - 10.8f * u;
    l.msT = 0.3f * u;
    l.msB = size - 0.3f * u;
    l.msRadius = 5.4f * u;
    float cx = (l.msL + l.msR) / 2;
    l.whL = cx - 1.f * u;
    l.whR = cx + 1.f * u;
    l.whT = 2.6f * u;
    l.whB = 6.2f * u;
    l.whRadius = 1.f * u;
    return l;
}

static bool InBolt(const Layout& l, float x, float y)
{
    bool inside = false;
    for (int i = 0, j = 6; i < 7; j = i++)
    {
        float xi = l.bolt[i][0], yi = l.bolt[i][1], xj = l.bolt[j][0], yj = l.bolt[j][1];
        if ((yi > y) != (yj > y) && x < (xj - xi) * (y - yi) / (yj - yi) + xi) inside = !inside;
    }
    return inside;
}

static float BoltDistance(const Layout& l, float x, float y)
{
    float best = 1e9f;
    for (int i = 0, j = 6; i < 7; j = i++)
    {
        float ax = l.bolt[j][0], ay = l.bolt[j][1], bx = l.bolt[i][0], by = l.bolt[i][1];
        float dx = bx - ax, dy = by - ay;
        float t = std::min(1.f, std::max(0.f, ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy)));
        float px = ax + t * dx - x, py = ay + t * dy - y;
        best = std::min(best, std::sqrt(px * px + py * py));
    }
    return best;
}

static void Blend(float acc[4], const Rgba& c)
{
    acc[0] = acc[0] * (1 - c.a) + c.r * c.a;
    acc[1] = acc[1] * (1 - c.a) + c.g * c.a;
    acc[2] = acc[2] * (1 - c.a) + c.b * c.a;
    acc[3] = acc[3] * (1 - c.a) + c.a;
}

// Корпус со скруглёнными углами, 4 деления, «носик» справа и (при зарядке) молния. Координаты — в пикселях.
static void Sample(float x, float y, const IconSpec& spec, const Layout& l, float acc[4])
{
    if (spec.mouse)
    {
        float w = l.msStroke;
        bool shell = InRoundRect(x, y, l.msL, l.msT, l.msR, l.msB, l.msRadius) &&
                     !InRoundRect(x, y, l.msL + w, l.msT + w, l.msR - w, l.msB - w, std::max(0.5f, l.msRadius - w));
        bool wheel = InRoundRect(x, y, l.whL, l.whT, l.whR, l.whB, l.whRadius);
        if (shell || wheel) Blend(acc, spec.outline);
        return;
    }
    float s = l.stroke;
    if (InRoundRect(x, y, l.bodyL, l.bodyT, l.bodyR, l.bodyB, l.radius) &&
        !InRoundRect(x, y, l.bodyL + s, l.bodyT + s, l.bodyR - s, l.bodyB - s, std::max(0.5f, l.radius - s)))
        Blend(acc, spec.outline);
    if (x >= l.nubL && x <= l.nubR && y >= l.nubT && y <= l.nubB) Blend(acc, spec.nub);
    for (int i = 0; i < 4; i++)
        if (x >= l.segX[i] && x <= l.segX[i] + l.segW && y >= l.segT && y <= l.segB)
            Blend(acc, i < spec.bars ? spec.bar : spec.slot);
    if (spec.bolt)
    {
        if (InBolt(l, x, y)) Blend(acc, C(255, 214, 10));
        else if (BoltDistance(l, x, y) < l.boltOutline) Blend(acc, C(28, 28, 30));
    }
}

// Возвращает пиксели BGRA (альфа не премультиплицирована — так ждёт CreateIconIndirect).
static std::vector<uint32_t> RenderPixels(const IconSpec& spec, int size)
{
    const int n = 4;  // 4×4 подвыборки на пиксель — сглаживание
    std::vector<uint32_t> px(size * size);
    Layout layout = MakeLayout(size);
    for (int py = 0; py < size; py++)
        for (int pxl = 0; pxl < size; pxl++)
        {
            float sum[4] = {0, 0, 0, 0};
            for (int sy = 0; sy < n; sy++)
                for (int sx = 0; sx < n; sx++)
                {
                    float acc[4] = {0, 0, 0, 0};
                    Sample(pxl + (sx + 0.5f) / n, py + (sy + 0.5f) / n, spec, layout, acc);
                    for (int k = 0; k < 4; k++) sum[k] += acc[k];
                }
            float a = sum[3] / (n * n);
            uint32_t pixel = 0;
            if (a > 0.001f)
            {
                auto ch = [&](float v) { return (uint32_t)std::lround(std::min(1.f, v / (n * n) / a) * 255); };
                pixel = ((uint32_t)std::lround(a * 255) << 24) | (ch(sum[0]) << 16) | (ch(sum[1]) << 8) | ch(sum[2]);
            }
            px[py * size + pxl] = pixel;
        }
    return px;
}

static HICON MakeIcon(const std::vector<uint32_t>& pixels, int size)
{
    BITMAPV5HEADER bi = {};
    bi.bV5Size = sizeof(bi);
    bi.bV5Width = size;
    bi.bV5Height = -size;  // сверху вниз
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;
    void* bits = nullptr;
    HDC dc = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(dc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, dc);
    if (!color) return nullptr;
    memcpy(bits, pixels.data(), pixels.size() * 4);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii = {TRUE, 0, 0, mask, color};
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return icon;
}

// Лист предпросмотра (BMP): все состояния × размеры × темы панели задач, увеличено для разглядывания.
static bool SavePreview(const std::wstring& path, const std::vector<int>& barLevels)
{
    struct Row
    {
        const wchar_t* name;
        BatteryState state;
        bool mouse = false;
    };
    BatteryState stale = BatteryState::Offline(L"");
    stale.percent = 55;
    Row rows[] = {
        {L"100%", BatteryState::Ok(100, false, L"")}, {L"74%", BatteryState::Ok(74, false, L"")},
        {L"49%", BatteryState::Ok(49, false, L"")},   {L"24%", BatteryState::Ok(24, false, L"")},
        {L"8%", BatteryState::Ok(8, false, L"")},     {L"60% зарядка", BatteryState::Ok(60, true, L"")},
        {L"нет связи (55%)", stale},                  {L"неизвестно", BatteryState::Offline(L"")},
        {L"знак мыши", BatteryState::Ok(60, false, L""), true}, {L"знак, нет связи", stale, true},
    };
    const int sizes[] = {16, 20, 24, 32};
    const int rowCount = sizeof(rows) / sizeof(rows[0]);
    const int cell = 104, zoom = 96, label = 140, header = 30;
    const int width = label + cell * 8, height = header + cell * rowCount;

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* raw = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &raw, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    uint32_t* sheet = static_cast<uint32_t*>(raw);
    std::fill(sheet, sheet + width * height, 0x808080u);

    for (int r = 0; r < rowCount; r++)
        for (int t = 0; t < 2; t++)
        {
            bool dark = t == 0;
            uint32_t bg = dark ? 0x202020u : 0xF3F3F3u;
            for (int c = 0; c < 4; c++)
            {
                int size = sizes[c];
                std::vector<uint32_t> icon = RenderPixels(MakeSpec(rows[r].state, dark, barLevels, rows[r].mouse), size);
                int x0 = label + (t * 4 + c) * cell + 4, y0 = header + r * cell + 4;
                for (int y = 0; y < zoom; y++)
                    for (int x = 0; x < zoom; x++)
                    {
                        uint32_t p = icon[(y * size / zoom) * size + (x * size / zoom)];
                        float a = (p >> 24) / 255.f;
                        uint32_t out = 0;
                        for (int k = 0; k < 3; k++)
                        {
                            float fgc = (p >> (k * 8)) & 0xFF, bgc = (bg >> (k * 8)) & 0xFF;
                            out |= (uint32_t)std::lround(fgc * a + bgc * (1 - a)) << (k * 8);
                        }
                        sheet[(y0 + y) * width + x0 + x] = out;
                    }
            }
        }

    HFONT font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    for (int t = 0; t < 2; t++)
        for (int c = 0; c < 4; c++)
        {
            std::wstring s = Fmt(L"%ls %dpx", t == 0 ? L"тёмная" : L"светлая", sizes[c]);
            TextOutW(dc, label + (t * 4 + c) * cell + 4, 6, s.c_str(), (int)s.size());
        }
    for (int r = 0; r < rowCount; r++)
        TextOutW(dc, 6, header + r * cell + cell / 2 - 10, rows[r].name, (int)wcslen(rows[r].name));
    GdiFlush();

    BITMAPFILEHEADER fh = {};
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(bi.bmiHeader);
    fh.bfSize = fh.bfOffBits + width * height * 4;
    BITMAPINFOHEADER ih = bi.bmiHeader;
    ih.biHeight = height;  // в файле — снизу вверх
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = f != INVALID_HANDLE_VALUE;
    if (ok)
    {
        DWORD w;
        WriteFile(f, &fh, sizeof(fh), &w, nullptr);
        WriteFile(f, &ih, sizeof(ih), &w, nullptr);
        for (int y = height - 1; y >= 0; y--) WriteFile(f, sheet + y * width, width * 4, &w, nullptr);
        CloseHandle(f);
    }
    SelectObject(dc, oldFont);
    SelectObject(dc, oldBmp);
    DeleteObject(font);
    DeleteObject(bmp);
    DeleteDC(dc);
    return ok;
}

// ---------------------------------------------------------------- автозапуск

static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kAppName = L"SmoothAjazzBatteryTray";

static std::wstring AutostartCommand()
{
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return L"\"" + std::wstring(path) + L"\"";
}

static bool AutostartEnabled()
{
    wchar_t value[MAX_PATH + 8] = {};
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kRunKey, kAppName, RRF_RT_REG_SZ, nullptr, value, &size) != ERROR_SUCCESS)
        return false;
    return lstrcmpiW(value, AutostartCommand().c_str()) == 0;
}

static void SetAutostart(bool on)
{
    if (on)
    {
        std::wstring cmd = AutostartCommand();
        RegSetKeyValueW(HKEY_CURRENT_USER, kRunKey, kAppName, REG_SZ, cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    }
    else
    {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, kAppName);
    }
}

// ---------------------------------------------------------------- значок рядом со стрелкой трея (Windows 11)

// Проводник заводит на каждый значок трея ключ HKCU\Control Panel\NotifyIconSettings\<id> с путём к exe.
// IsPromoted = 1 — значок показан на панели задач рядом со стрелкой, 0 — спрятан под ней.
// Это тот же переключатель, что в Параметры → Персонализация → Панель задач → Другие значки.
static const wchar_t* kIconSettingsKey = L"Control Panel\\NotifyIconSettings";

static std::wstring FindTrayIconKey()
{
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    HKEY root;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kIconSettingsKey, 0, KEY_READ, &root) != ERROR_SUCCESS) return L"";
    std::wstring found;
    wchar_t name[256];
    for (DWORD i = 0;; i++)
    {
        DWORD nameLen = ARRAYSIZE(name);
        if (RegEnumKeyExW(root, i, name, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        wchar_t path[MAX_PATH] = {};
        DWORD size = sizeof(path);
        if (RegGetValueW(root, name, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, path, &size) == ERROR_SUCCESS &&
            lstrcmpiW(path, exe) == 0)
        {
            found = std::wstring(kIconSettingsKey) + L"\\" + name;
            break;
        }
    }
    RegCloseKey(root);
    return found;
}

// 1 — закреплён, 0 — спрятан, -1 — пользователь ещё не выбирал, -2 — записи нет (не Windows 11 или Проводник ещё не создал).
static int TrayIconPinState()
{
    std::wstring key = FindTrayIconKey();
    if (key.empty()) return -2;
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"IsPromoted", RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS)
        return -1;
    return value ? 1 : 0;
}

// Сам переключатель программе недоступен: Параметры передают его Проводнику напрямую, а запись IsPromoted
// в реестр (даже с перезапуском Проводника) на Windows 11 25H2 не действует. Поэтому открываем нужную страницу.
static void OpenTrayIconSettings()
{
    ShellExecuteW(nullptr, L"open", L"ms-settings:taskbar", nullptr, nullptr, SW_SHOWNORMAL);
}

static const wchar_t* kPinHowTo =
    L"Параметры → Панель задач → разверни «Другие значки области уведомлений» и включи SmoothAjazzBatteryTray.";

// ---------------------------------------------------------------- собственные настройки (HKCU\Software\SmoothAjazzBatteryTray)

static const wchar_t* kAppKey = L"Software\\SmoothAjazzBatteryTray";

static DWORD GetAppDword(const wchar_t* name, DWORD def)
{
    DWORD value = 0, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kAppKey, name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) return def;
    return value;
}

static void SetAppDword(const wchar_t* name, DWORD value)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, kAppKey, name, REG_DWORD, &value, sizeof(value));
}

// Скорости разряда/зарядки копятся неделями — храним между запусками.
static void LoadRuntime(RuntimeEstimator::Data& data)
{
    RuntimeEstimator::Data value;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kAppKey, L"Runtime", RRF_RT_REG_BINARY, nullptr, &value, &size) == ERROR_SUCCESS &&
        size == sizeof(value))
        data = value;
}

static void SaveRuntime(const RuntimeEstimator::Data& data)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, kAppKey, L"Runtime", REG_BINARY, &data, sizeof(data));
}

// ---------------------------------------------------------------- диагностика

static std::wstring RunDiagnostics(const Config& cfg, std::wstring outPath)
{
    std::wstring text = L"AJAZZ Battery Tray — диагностика, " + TimeNow(true) + L"\r\n\r\n";
    std::vector<HidInfo> all = HidEnumerate();
    std::stable_sort(all.begin(), all.end(), [](const HidInfo& a, const HidInfo& b) {
        return a.vid != b.vid ? a.vid < b.vid : a.pid != b.pid ? a.pid < b.pid : a.usagePage < b.usagePage;
    });
    text += Fmt(L"Все HID-интерфейсы (%d):\r\n", (int)all.size());
    for (const HidInfo& d : all) text += L"  " + d.ToString() + L"\r\n      " + d.path + L"\r\n";

    text += L"\r\nОпрос заряда (VID из config.ini: " + cfg.Str(L"vids", L"A8A5,A8A4,25A7,248A,249A") +
            L", протокол: " + cfg.Str(L"protocol", L"auto") + L"):\r\n";
    HidSource source(cfg);
    std::wstring log;
    source.log = &log;
    BatteryState s = source.Read();
    text += log + L"\r\n";
    text += s.online ? Fmt(L"ИТОГ: %d%%, %ls (%ls)\r\n", s.percent, s.charging ? L"заряжается" : L"не заряжается", s.detail.c_str())
                     : L"ИТОГ: заряд не получен — " + s.detail + L"\r\n";

    if (!WriteUtf8File(outPath, text))
    {
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        outPath = std::wstring(temp) + L"SmoothAjazzBatteryTray-diag.txt";
        WriteUtf8File(outPath, text);
    }
    return outPath;
}

// Прогон имитации через уведомления без UI: проверка логики порогов и делений.
static void SelfTest(const Config& cfg, const std::wstring& outPath)
{
    MockSource mock;
    Notifier notifier(cfg.IntList(L"warn_levels", L"20,10", false), cfg.Bool(L"notify_full", true));
    std::vector<int> barLevels = cfg.IntList(L"bar_levels", L"75,50,25", false);
    std::sort(barLevels.rbegin(), barLevels.rend());
    RuntimeEstimator runtime;
    std::wstring text = L"Шаг = 30 мин: разряд 2%/ч, зарядка 6%/ч.\r\n";
    int alerts = 0;
    for (int step = 0; step < 260; step++)
    {
        BatteryState s = mock.Read();
        int64_t now = step * 1800;
        runtime.Update(now, s.percent, s.charging);
        int alert = notifier.Check(s);
        int bars = BarsFor(s.percent, barLevels);
        std::wstring line = Fmt(L"шаг %3d: %3d%% [%ls%ls] %ls", step, s.percent, std::wstring(bars, L'█').c_str(),
                                std::wstring(4 - bars, L'·').c_str(), s.charging ? L"заряжается" : L"          ");
        line += L"  " + RuntimeText(runtime, now, s);
        if (alert == 0) line += L"   >>> УВЕДОМЛЕНИЕ: заряжено полностью";
        else if (alert > 0) line += Fmt(L"   >>> УВЕДОМЛЕНИЕ: порог %d%%", alert);
        if (alert >= 0) alerts++;
        text += line + L"\r\n";
    }
    text += Fmt(L"Всего уведомлений: %d\r\n", alerts);
    WriteUtf8File(outPath, text);
}

// ---------------------------------------------------------------- приложение в трее

static const UINT WM_APP_TRAY = WM_APP + 1;
static const UINT WM_APP_RESULT = WM_APP + 2;
static const UINT WM_APP_PUSH = WM_APP + 3;  // мышь сама сообщила о постановке на док / снятии
enum { TIMER_POLL = 1, TIMER_DEVICE = 2, TIMER_HINT = 3 };
static const UINT kBatteryIconId = 1, kGlyphIconId = 2;
static const size_t kMedianWindow = 3;
enum
{
    ID_REFRESH = 100, ID_NOTIFY, ID_AUTOSTART, ID_PIN, ID_SETTINGS, ID_RELOAD, ID_DIAG, ID_EXIT,
    ID_MOCK_AUTO, ID_MOCK_CHARGING, ID_MOCK_OFFLINE, ID_MOCK_SET = 200
};
static const int kMockLevels[] = {100, 80, 74, 60, 49, 30, 24, 19, 11, 9, 3};

static struct App
{
    HWND hwnd = nullptr;
    UINT taskbarCreated = 0;
    NOTIFYICONDATAW nid = {}, glyphNid = {};
    HICON icon = nullptr, glyphIcon = nullptr;

    std::wstring dir;
    std::unique_ptr<Config> cfg;
    std::shared_ptr<IBatterySource> source;
    std::shared_ptr<MockSource> mock;
    Notifier notifier;
    RuntimeEstimator runtime;
    std::wstring deviceName;
    std::vector<int> barLevels;
    UINT pollMs = 0, offlinePollMs = 0;

    BatteryState state = BatteryState::Offline(L"Ожидание первого опроса");
    int lastGoodPercent = -1;
    bool lastGoodCharging = false;
    std::wstring lastGoodTime, lastPollTime;
    bool busy = false;
    bool pollAgain = false;  // пока шёл опрос, пришло уведомление — опросить ещё раз
    std::vector<int> recent;  // сырые проценты последних опросов текущего цикла (разряд или зарядка)
    bool notificationsOn = true;
} g;

static std::wstring ConfigPath()
{
    return g.dir + L"config.ini";
}

static void LoadConfig()
{
    g.cfg.reset(new Config(ConfigPath()));
    const Config& c = *g.cfg;
    g.deviceName = c.Str(L"device_name", L"Мышь AJAZZ");
    g.barLevels = c.IntList(L"bar_levels", L"75,50,25", false);
    std::sort(g.barLevels.rbegin(), g.barLevels.rend());
    g.notifier = Notifier(c.IntList(L"warn_levels", L"20,10", false), c.Bool(L"notify_full", true));
    g.runtime = RuntimeEstimator();
    if (Lower(c.Str(L"source", L"hid")) == L"mock")
    {
        g.mock = std::make_shared<MockSource>();
        g.mock->percent = std::min(100, std::max(0, c.Int(L"mock_start", 100)));
        g.mock->skipNextStep = true;
        g.source = g.mock;
        g.pollMs = g.offlinePollMs = std::max(1, c.Int(L"mock_step_seconds", 2)) * 1000;
    }
    else
    {
        g.mock.reset();
        g.source = std::make_shared<HidSource>(c);
        LoadRuntime(g.runtime.d);  // у имитации своя «скорость» — в реестр её не пускаем
        g.pollMs = std::clamp(c.Int(L"poll_seconds", 10), 1, 3600) * 1000;
        g.offlinePollMs = std::max(1, c.Int(L"offline_poll_minutes", 1)) * 60000;
    }
}

static std::wstring HeaderText()
{
    if (g.state.online)
        return Fmt(L"%ls: %d%%%ls", g.deviceName.c_str(), g.state.percent, g.state.charging ? L" ⚡ заряжается" : L"");
    return g.deviceName + L": нет связи";
}

static void SetNotifyIcon(NOTIFYICONDATAW& nid, HICON& slot, HICON icon, const std::wstring& tip)
{
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.hIcon = icon;
    lstrcpynW(nid.szTip, tip.c_str(), ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(NIM_MODIFY, &nid);
    if (slot) DestroyIcon(slot);
    slot = icon;
}

static void UpdateIcon()
{
    // The Smooth badge reads the live state on its timer.
}

static void AddNotifyIcon(NOTIFYICONDATAW& nid, UINT id)
{
    nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g.hwnd;
    nid.uID = id;
    nid.uFlags = NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    lstrcpynW(nid.szTip, g.deviceName.c_str(), ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(NIM_ADD, &nid);
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
}

// Мышь в трее — два значка рядом: знак мыши и батарейка (в 16 px оба в один значок не помещаются).
// У обоих одна подсказка и одно меню. Батарейка сохраняет uID 1 — Windows помнит по нему, что она закреплена.
static void AddTrayIcon()
{
    AddNotifyIcon(g.glyphNid, kGlyphIconId);  // знак первым — обычно встаёт слева от батарейки
    AddNotifyIcon(g.nid, kBatteryIconId);
    UpdateIcon();
}

static void ShowBalloon(const std::wstring& title, const std::wstring& text, DWORD flags)
{
    if (!g.notificationsOn) return;
    g.nid.uFlags = NIF_INFO;
    lstrcpynW(g.nid.szInfoTitle, title.c_str(), ARRAYSIZE(g.nid.szInfoTitle));
    lstrcpynW(g.nid.szInfo, text.c_str(), ARRAYSIZE(g.nid.szInfo));
    g.nid.dwInfoFlags = flags;
    Shell_NotifyIconW(NIM_MODIFY, &g.nid);
}

static DWORD WINAPI PollThread(LPVOID param)
{
    auto* source = static_cast<std::shared_ptr<IBatterySource>*>(param);
    auto* result = new BatteryState((*source)->Read());
    delete source;
    if (!PostMessageW(g.hwnd, WM_APP_RESULT, 0, reinterpret_cast<LPARAM>(result))) delete result;
    return 0;
}

static void Poll()
{
    if (g.busy)
    {
        g.pollAgain = true;
        return;
    }
    g.busy = true;
    HANDLE thread = CreateThread(nullptr, 64 * 1024, PollThread, new std::shared_ptr<IBatterySource>(g.source),
                                 STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread) CloseHandle(thread);
    else g.busy = false;
}

static void Apply(const BatteryState& raw)
{
    BatteryState s = raw;
    g.busy = false;
    if (g.pollAgain)
    {
        g.pollAgain = false;
        Poll();
    }
    // AJ139 V2 MC считает заряд по напряжению: под нагрузкой проседает (90%), в покое отходит (98%), изредка шлёт
    // мусор (80% посреди 98%). Поэтому показываем медиану последних опросов и монотонно: на разряде процент только
    // убывает, на зарядке только растёт. Постановка на док / снятие начинают всё заново.
    if (s.online && s.percent >= 0)
    {
        bool sameCycle = g.lastGoodPercent >= 0 && s.charging == g.lastGoodCharging;
        if (!sameCycle) g.recent.clear();
        g.recent.push_back(s.percent);
        if (g.recent.size() > kMedianWindow) g.recent.erase(g.recent.begin());
        std::vector<int> sorted = g.recent;
        std::sort(sorted.begin(), sorted.end());
        s.percent = sorted[sorted.size() / 2];
        // A transient low reading must not cap the display for the whole discharge cycle.
    }
    g.lastPollTime = TimeNow(false);
    g.state = s;
    if (s.online && s.percent >= 0)
    {
        g.lastGoodPercent = s.percent;
        g.lastGoodCharging = s.charging;
        g.lastGoodTime = g.lastPollTime;
        if (g.recent.size() >= kMedianWindow) g.runtime.Update(time(nullptr), s.percent, s.charging);  // медиана набралась
        if (!g.mock) SaveRuntime(g.runtime.d);
    }
    SetTimer(g.hwnd, TIMER_POLL, s.online ? g.pollMs : g.offlinePollMs, nullptr);
    UpdateIcon();

    int alert = s.percent >= 0 ? g.notifier.Check(s) : -1;
    if (alert == 0)
        ShowBalloon(g.deviceName + L": 100%", L"Заряжено полностью — можно снимать с док-станции.", NIIF_INFO);
    else if (alert > 0)
        ShowBalloon(Fmt(L"%ls: %d%%", g.deviceName.c_str(), s.percent),
                    s.percent <= 10 ? L"Заряд почти на нуле — поставь на док-станцию."
                                    : L"Заряд заканчивается — скоро нужно поставить на док-станцию.",
                    NIIF_WARNING);
}

// Протокол C: мышь сама шлёт [AA FA A5 .. .. .. .. .. pct charging] — раз в минуту и сразу при постановке на док
// или снятии. Поток держит интерфейс открытым и спит на ReadFile; при смене флага зарядки просит окно опросить мышь.
static DWORD WINAPI PushThread(LPVOID param)
{
    std::unique_ptr<std::vector<int>> vids(static_cast<std::vector<int>*>(param));
    std::vector<BYTE> buf(65);
    for (;;)
    {
        HANDLE h = INVALID_HANDLE_VALUE;
        for (const HidInfo& d : HidEnumerate())
            if ((d.vid == 0xA8A5 || d.vid == 0xA8A4) && d.usagePage == 0xFF01 && d.usage == 0x0010 && d.inLen == 65 &&
                std::find(vids->begin(), vids->end(), d.vid) != vids->end())
            {
                h = CreateFileW(d.path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
                if (h != INVALID_HANDLE_VALUE) break;
            }
        if (h == INVALID_HANDLE_VALUE)
        {
            Sleep(10000);  // приёмника нет — поискать позже
            continue;
        }
        int lastCharging = -1;
        for (;;)
        {
            int n = HidIo(h, false, buf.data(), (DWORD)buf.size(), INFINITE);
            if (n < 0) break;  // приёмник вынули
            if (n < 12 || buf[1] != 0xAA || buf[2] != 0xFA || buf[11] > 1) continue;
            int charging = buf[11] != 0;
            if (charging != lastCharging) PostMessageW(g.hwnd, WM_APP_PUSH, charging, 0);
            lastCharging = charging;
        }
        CloseHandle(h);
        Sleep(3000);
    }
}

static DWORD WINAPI DiagThread(LPVOID)
{
    Config cfg(ConfigPath());
    OpenInNotepad(RunDiagnostics(cfg, g.dir + L"diag.txt"));
    return 0;
}

static void ShowMenu()
{
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, HeaderText().c_str());
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, (g.state.detail + (g.lastPollTime.empty() ? L"" : L" · " + g.lastPollTime)).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_REFRESH, L"Обновить сейчас");
    if (g.mock)
    {
        HMENU sim = CreatePopupMenu();
        std::lock_guard<std::mutex> guard(g.mock->lock);
        AppendMenuW(sim, MF_STRING | (g.mock->autoStep ? MF_CHECKED : 0), ID_MOCK_AUTO, L"Авто: разряд → док → зарядка");
        AppendMenuW(sim, MF_SEPARATOR, 0, nullptr);
        for (int i = 0; i < (int)ARRAYSIZE(kMockLevels); i++)
            AppendMenuW(sim, MF_STRING, ID_MOCK_SET + i, Fmt(L"Заряд %d%%", kMockLevels[i]).c_str());
        AppendMenuW(sim, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(sim, MF_STRING | (g.mock->charging ? MF_CHECKED : 0), ID_MOCK_CHARGING, L"Стоит на док-станции (зарядка)");
        AppendMenuW(sim, MF_STRING | (g.mock->offline ? MF_CHECKED : 0), ID_MOCK_OFFLINE, L"Мышь не отвечает");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sim), L"Имитация");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING | (g.notificationsOn ? MF_CHECKED : 0), ID_NOTIFY, L"Уведомления о заряде");
    AppendMenuW(menu, MF_STRING, ID_PIN, L"Показывать рядом со стрелкой трея…");
    AppendMenuW(menu, MF_STRING | (AutostartEnabled() ? MF_CHECKED : 0), ID_AUTOSTART, L"Запускать вместе с Windows");
    AppendMenuW(menu, MF_STRING, ID_SETTINGS, L"Настройки (config.ini)");
    AppendMenuW(menu, MF_STRING, ID_RELOAD, L"Перечитать настройки");
    AppendMenuW(menu, MF_STRING, ID_DIAG, L"Диагностика HID…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_EXIT, L"Выход");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g.hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g.hwnd, nullptr);
    PostMessageW(g.hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

static void OnCommand(int id)
{
    if (id >= ID_MOCK_SET && id < ID_MOCK_SET + (int)ARRAYSIZE(kMockLevels) && g.mock)
    {
        {
            std::lock_guard<std::mutex> guard(g.mock->lock);
            g.mock->percent = kMockLevels[id - ID_MOCK_SET];
            g.mock->offline = false;
            g.mock->skipNextStep = true;
        }
        Poll();
        return;
    }
    switch (id)
    {
    case ID_REFRESH: Poll(); break;
    case ID_AUTOSTART: SetAutostart(!AutostartEnabled()); break;
    case ID_NOTIFY:
        g.notificationsOn = !g.notificationsOn;
        SetAppDword(L"Notifications", g.notificationsOn ? 1 : 0);
        break;
    case ID_PIN:
    {
        OpenTrayIconSettings();
        bool on = g.notificationsOn;
        g.notificationsOn = true;  // подсказка нужна, даже если уведомления о заряде выключены
        ShowBalloon(L"Значок рядом со стрелкой трея", kPinHowTo, NIIF_INFO);
        g.notificationsOn = on;
        break;
    }
    case ID_SETTINGS: OpenInNotepad(ConfigPath()); break;
    case ID_RELOAD:
        LoadConfig();
        UpdateIcon();
        Poll();
        break;
    case ID_DIAG:
    {
        HANDLE t = CreateThread(nullptr, 0, DiagThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        break;
    }
    case ID_EXIT: DestroyWindow(g.hwnd); break;
    case ID_MOCK_AUTO:
    case ID_MOCK_CHARGING:
    case ID_MOCK_OFFLINE:
        if (!g.mock) break;
        {
            std::lock_guard<std::mutex> guard(g.mock->lock);
            if (id == ID_MOCK_AUTO) g.mock->autoStep = !g.mock->autoStep;
            if (id == ID_MOCK_CHARGING) g.mock->charging = !g.mock->charging, g.mock->skipNextStep = true;
            if (id == ID_MOCK_OFFLINE) g.mock->offline = !g.mock->offline;
        }
        Poll();
        break;
    }
}

static bool readingAvailable() { return true; }
#include "../../smooth-badge.h"
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g.taskbarCreated && msg != 0)
    {

        return 0;
    }
    switch (msg)
    {
    case WM_APP_TRAY:
        switch (LOWORD(lp))
        {
        case NIN_SELECT:
        case NIN_KEYSELECT: Poll(); break;
        case WM_CONTEXTMENU: ShowMenu(); break;
        }
        return 0;
    case WM_APP_RESULT:
    {
        std::unique_ptr<BatteryState> s(reinterpret_cast<BatteryState*>(lp));
        Apply(*s);
        return 0;
    }
    case WM_APP_PUSH:
        if (!g.mock) {
            if (wp) { g.state.online = true; g.state.charging = true; PublishBattery(hwnd); }
            Poll();
        }
        return 0;
    case WM_APP + 410: ShowMenu(); return 0;
    case WM_TIMER:
        if (wp == smoothTimer) { PublishBattery(hwnd); return 0; }
        if (wp == TIMER_HINT)
        {
            // Первый запуск: значок спрятан под стрелкой — один раз подсказать, как его вынести.
            KillTimer(hwnd, TIMER_HINT);
            if (TrayIconPinState() != 1)
            {
                bool on = g.notificationsOn;
                g.notificationsOn = true;
                ShowBalloon(L"Батарейка мыши спрятана под стрелкой ^",
                            L"Чтобы она была всегда видна: правый клик по ней → «Показывать рядом со стрелкой трея…».",
                            NIIF_INFO);
                g.notificationsOn = on;
            }
            SetAppDword(L"HintShown", 1);
        }
        else if (wp == TIMER_DEVICE)
        {
            KillTimer(hwnd, TIMER_DEVICE);
            if (!g.mock) Poll();
        }
        else
        {
            Poll();
        }
        return 0;
    case WM_DEVICECHANGE:
        if (wp == DBT_DEVNODES_CHANGED) SetTimer(hwnd, TIMER_DEVICE, 350, nullptr);  // приёмник вставили/вынули
        return TRUE;
    case WM_SETTINGCHANGE:
        UpdateIcon();  // смена темы панели задач
        return 0;
    case WM_COMMAND:
        OnCommand(LOWORD(wp));
        return 0;
    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &g.nid);
        Shell_NotifyIconW(NIM_DELETE, &g.glyphNid);
        if (g.icon) DestroyIcon(g.icon);
        if (g.glyphIcon) DestroyIcon(g.glyphIcon);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    SetProcessDPIAware();
    g.dir = ExeDir();

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring cmd = argc > 1 ? Lower(argv[1]) : L"";
    if (cmd == L"--diag")
    {
        Config cfg(ConfigPath());
        std::wstring path = RunDiagnostics(cfg, argc > 2 ? argv[2] : g.dir + L"diag.txt");
        if (argc == 2) OpenInNotepad(path);
        return 0;
    }
    if (cmd == L"--render" && argc > 2)
    {
        Config cfg(ConfigPath());
        std::vector<int> levels = cfg.IntList(L"bar_levels", L"75,50,25", false);
        std::sort(levels.rbegin(), levels.rend());
        return SavePreview(argv[2], levels) ? 0 : 1;
    }
    if (cmd == L"--selftest" && argc > 2)
    {
        SelfTest(Config(ConfigPath()), argv[2]);
        return 0;
    }
    LocalFree(argv);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\SmoothAjazzBatteryTray");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        MessageBoxW(nullptr, L"AJAZZ Battery Tray уже запущен — значок в трее.", L"AJAZZ Battery Tray", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    LoadConfig();
    g.notificationsOn = GetAppDword(L"Notifications", 1) != 0;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"SmoothAjazzBatteryTrayWindow";
    RegisterClassExW(&wc);
    // Обычное (не message-only) скрытое окно: только такие получают широковещательные WM_DEVICECHANGE и WM_SETTINGCHANGE.
    g.hwnd = CreateWindowExW(0, wc.lpszClassName, L"AJAZZ Battery Tray", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    Poll();
    if (!g.mock)
    {
        HANDLE push = CreateThread(nullptr, 64 * 1024, PushThread, new std::vector<int>(g.cfg->IntList(L"vids", L"A8A5,A8A4,25A7,248A,249A", true)),
                                   STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (push) CloseHandle(push);
    }


    if (!StartBadge(instance, g.hwnd)) return 1;
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CloseHandle(mutex);
    return 0;
}
