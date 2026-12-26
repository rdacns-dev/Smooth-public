// Razer Barracuda Tray — заряд наушников Razer Barracuda X (2.4G-приёмник) в трее Windows: знак наушников и батарейка из 4 делений.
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
#include <objbase.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

// Наушники Razer Barracuda X через приёмник на мосте YS-Tech: 1532:054E, так же 1532:0550
// (протокол — github.com/mehdibouchami/razer-barracuda-x-battery, свойства 21/2A — github.com/leag/razer-barracuda).
//   Запрос: [02 80 len crc_lo crc_hi] + RACE «50 41 группа seq тело»; CRC-16/XMODEM по всему кадру с нулями на месте CRC.
//   Приём приёмник подтверждает входным отчётом 02, который читается HidD_GetInputReport: байт 1 'O' — принято, 'F' — занят.
//   Ответ приходит обычным входным отчётом: [02 len] + «50 49 семейство seq id×4 len16 данные».
// Опрос: E1 01 (связь с наушниками) → 21 (процент) → 2A (кабель) → 31 (напряжение, мВ) → E1 00 (вернуть как было).
class HeadsetSource : public IBatterySource
{
    std::vector<int> pids;
    BYTE seq = 0;
    // Зарядка — по напряжению: флаг кабеля 2A у Barracuda X (054E) на кабеле остаётся 0, а напряжение сразу
    // подскакивает (у полной батареи 4134 → 4212 мВ, шум между опросами ±6 мВ). Порог — с запасом от шума.
    static const int kChargeJumpMv = 40, kChargeFullMv = 4180;
    bool charging = false;
    int lastMv = -1, peakMv = -1;  // напряжение прошлого опроса; максимум за текущую зарядку
    int lastPct = -1;              // процент прошлого опроса

public:
    std::wstring* log = nullptr;

    explicit HeadsetSource(const Config& cfg) : pids(cfg.IntList(L"headset_pids", L"054E,0550", true)) {}

    BatteryState Read() override
    {
        HidInfo dev;
        bool found = false;
        for (const HidInfo& d : HidEnumerate())
            if (d.vid == 0x1532 && std::find(pids.begin(), pids.end(), d.pid) != pids.end() && d.usagePage == 0xFF00 &&
                d.inLen >= 64 && d.outLen >= 64)
            {
                dev = d;
                found = true;
                break;
            }
        if (!found) return BatteryState::Offline(L"Приёмник наушников не найден");
        Say(L"→ " + dev.ToString());

        // Подтверждение приёма читается синхронно (HidD_GetInputReport), ответы — асинхронно с таймаутом.
        HANDLE h = CreateFileW(dev.path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        HANDLE hs = CreateFileW(dev.path.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, 0, nullptr);
        BatteryState state = h != INVALID_HANDLE_VALUE && hs != INVALID_HANDLE_VALUE
            ? Query(h, hs, dev)
            : BatteryState::Offline(Fmt(L"Приёмник наушников не открылся (ошибка %lu)", GetLastError()));
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (hs != INVALID_HANDLE_VALUE) CloseHandle(hs);
        return state;
    }

    // Запасной путь, если наушники не дали процент: кривая разряда из того же проекта (3300 мВ — 0%, 4150 мВ — 100%).
    static int VoltsToPercent(int mv)
    {
        static const int curve[] = {3300, 3680, 3750, 3790, 3830, 3870, 3910, 3960, 4020, 4080, 4150};
        if (mv <= curve[0]) return 0;
        for (int i = 1; i < 11; i++)
            if (mv < curve[i]) return (int)std::lround(10 * (i - 1) + 10.0 * (mv - curve[i - 1]) / (curve[i] - curve[i - 1]));
        return 100;
    }

private:
    void Say(const std::wstring& line)
    {
        if (log) *log += line + L"\r\n";
    }

    BatteryState Query(HANDLE h, HANDLE hs, const HidInfo& d)
    {
        std::vector<BYTE> f;
        if (!Race(h, hs, d, 0x0E, {0x02, 0xE1, 0x01}, f)) return BatteryState::Offline(L"Приёмник наушников не отвечает");
        int pct = -1, cable = -1, mv = -1;
        bool answered = Race(h, hs, d, 0x08, {0x03, 0x21, 0x00, 0x00}, f);
        if (answered && f[13] <= 100) pct = f[13];
        // Выключенные наушники на 08 не отвечают (каждый запрос — 0,8 с таймаута): кабель тогда не спрашиваем,
        // напряжение спрашиваем — на него приёмник отвечает сразу, хоть и мусором (~100 мВ).
        if (answered && Race(h, hs, d, 0x08, {0x03, 0x2A, 0x00, 0x00}, f) && f[13] <= 1) cable = f[13];
        if (Race(h, hs, d, 0x06, {0x01, 0x00, 0x31}, f) && f.size() >= 15 && f[12] == 0x00)
        {
            int v = f[13] | f[14] << 8;
            if (v >= 2500 && v <= 4500) mv = v;
        }
        Race(h, hs, d, 0x0E, {0x02, 0xE1, 0x00}, f);
        if (pct < 0 && mv > 0) pct = VoltsToPercent(mv);
        if (pct < 0)
        {
            lastMv = peakMv = lastPct = -1;  // после включения сравнивать не с чем
            charging = false;
            return BatteryState::Offline(L"Наушники выключены или вне связи");
        }
        UpdateCharging(mv, cable == 1, pct);
        return BatteryState::Ok(pct, charging, mv > 0 ? Fmt(L"Razer Barracuda X, %d мВ", mv) : L"Razer Barracuda X");
    }

    // Два признака кабеля. Процент: на кабеле наушники сначала держат прежний, а с выходом на 4,2 В говорят 100%;
    // после отключения сразу называют настоящий. Поэтому «меньше 95% → 100%» — на зарядке, «100% → меньше» — кабель вынули.
    // Напряжение: на кабеле прыгает вверх на kChargeJumpMv или выше полного, без кабеля падает от пика.
    void UpdateCharging(int mv, bool cableFlag, int pct)
    {
        bool byPercent = lastPct >= 0 && ((!charging && lastPct < 95 && pct == 100) || (charging && lastPct == 100 && pct < 100));
        if (cableFlag) charging = true;  // вдруг у другой ревизии флаг работает
        else if (byPercent)
        {
            charging = !charging;
            peakMv = mv;
        }
        else if (mv > 0)
        {
            if (!charging && (mv >= kChargeFullMv || (lastMv > 0 && mv >= lastMv + kChargeJumpMv)))
            {
                charging = true;
                peakMv = mv;
            }
            else if (charging)
            {
                peakMv = std::max(peakMv, mv);
                if (mv < kChargeFullMv && mv <= peakMv - kChargeJumpMv) charging = false;
            }
        }
        if (mv > 0) lastMv = mv;
        lastPct = pct;
        Say(Fmt(L"  зарядка: %ls (мВ %d, пик %d, флаг кабеля %d)", charging ? L"да" : L"нет", mv, peakMv, cableFlag ? 1 : 0));
    }

    static uint16_t Crc16Xmodem(const std::vector<BYTE>& data)
    {
        uint16_t crc = 0;
        for (BYTE b : data)
        {
            crc ^= (uint16_t)(b << 8);
            for (int i = 0; i < 8; i++) crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
        }
        return crc;
    }

    // Отправляет RACE-команду и ждёт до 800 мс ответа на неё; ответ — кадр «50 49 …» без заголовка отчёта.
    bool Race(HANDLE h, HANDLE hs, const HidInfo& d, BYTE group, const std::vector<BYTE>& body, std::vector<BYTE>& reply)
    {
        seq = (BYTE)(seq % 127 + 1);
        std::vector<BYTE> frame(d.outLen, 0);
        frame[0] = 0x02;
        frame[1] = 0x80;
        frame[2] = (BYTE)(4 + body.size());
        frame[5] = 0x50;
        frame[6] = 0x41;
        frame[7] = group;
        frame[8] = seq;
        std::copy(body.begin(), body.end(), frame.begin() + 9);
        uint16_t crc = Crc16Xmodem(frame);
        frame[3] = (BYTE)crc;
        frame[4] = (BYTE)(crc >> 8);

        std::vector<BYTE> status(d.inLen);
        for (int attempt = 0; attempt < 5; attempt++)
        {
            bool sent = HidIo(h, true, frame.data(), (DWORD)frame.size(), 500) == (int)frame.size();
            std::fill(status.begin(), status.end(), 0);
            status[0] = 0x02;
            bool got = HidD_GetInputReport(hs, status.data(), (ULONG)status.size()) != FALSE;
            Say(Fmt(L"  %ls %ls  · приём: %ls", sent ? L"→" : L"✗", Hex(frame.data(), 9 + body.size()).c_str(),
                    got ? std::wstring(1, status[1] >= 0x20 && status[1] < 0x7F ? (wchar_t)status[1] : L'?').c_str() : L"нет"));
            if (!sent) return false;
            if (!got || status[1] != 'F') break;
            Sleep(50);  // приёмник занят — повторить
        }

        ULONGLONG deadline = GetTickCount64() + 800;
        std::vector<BYTE> buf(d.inLen);
        for (;;)
        {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) return false;
            int n = HidIo(h, false, buf.data(), (DWORD)buf.size(), (DWORD)(deadline - now));
            if (n <= 0) return false;
            if (n < 2 || buf[0] != 0x02 || buf[1] > n - 2) continue;
            // В одном отчёте бывает несколько кадров подряд ([10 байт заголовка + len16 данных] × N) — смотрим все.
            for (int i = 2; i + 10 <= 2 + buf[1] && buf[i] == 0x50 && buf[i + 1] == 0x49;)
            {
                int len = buf[i + 8] | buf[i + 9] << 8;
                int end = std::min(i + 10 + len, 2 + (int)buf[1]);
                std::vector<BYTE> f(buf.begin() + i, buf.begin() + end);
                i += 10 + len;
                Say(L"  ← " + Hex(f.data(), f.size()));
                if (f.size() < 13) continue;
                bool match = group == 0x08 ? f.size() >= 14 && f[2] == 0x08 && f[10] == body[1] && f[11] == 0x01 && f[12] == 0x01
                                           : f[10] == group && f[11] == (0x80 | seq);
                if (match)
                {
                    reply = f;
                    return true;
                }
            }
        }
    }
};

// ---------------------------------------------------------------- устройство вывода звука

// PKEY_Device_FriendlyName («Динамики (Razer Barracuda X)») — свой экземпляр, чтобы не тянуть INITGUID и functiondiscoverykeys.
static const PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

// Имя текущего устройства вывода по умолчанию (то, что выбирают в «Аудиовыход» быстрых настроек); "" — нет.
static std::wstring DefaultOutputName(IMMDeviceEnumerator* e)
{
    std::wstring name;
    IMMDevice* device = nullptr;
    if (!e || FAILED(e->GetDefaultAudioEndpoint(eRender, eConsole, &device))) return name;
    IPropertyStore* props = nullptr;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props)))
    {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR) name = v.pwszVal;
        PropVariantClear(&v);
        props->Release();
    }
    device->Release();
    return name;
}

// Windows сам сообщает о смене устройства вывода — без опроса. Колбэки приходят в чужом потоке: просто будим окно.
class AudioWatcher final : public IMMNotificationClient
{
    LONG refs = 1;
    HWND target;
    UINT message;

public:
    AudioWatcher(HWND hwnd, UINT msg) : target(hwnd), message(msg) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        LONG n = InterlockedDecrement(&refs);
        if (!n) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override
    {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient))
        {
            *out = static_cast<IMMNotificationClient*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole, LPCWSTR) override
    {
        if (flow == eRender) PostMessageW(target, message, 0, 0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return Wake(); }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return Wake(); }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return Wake(); }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    HRESULT Wake()
    {
        PostMessageW(target, message, 0, 0);
        return S_OK;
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

    // Заряд меряется ступеньками и может гулять от нагрузки, поэтому скорости верим только на длинном отрезке:
    // от 10% изменения и от 2 часов разряда (30 минут зарядки).
    static const int kMinDelta = 10;   // со скольки процентов текущего цикла верим его скорости
    static const int kLearnDelta = 10; // со скольки процентов цикл идёт в среднюю скорость
    static int MinSeconds(bool charging) { return charging ? 30 * 60 : 2 * 3600; }
    static const int kNoise = 5;       // откат против хода цикла до 5% — шум, не новый цикл

    void Update(int64_t now, int pct, bool charging)
    {
        bool restart = d.anchorPct < 0 || charging != (d.charging != 0) || (!charging && pct > d.anchorPct + kNoise) ||
                       (charging && pct < d.anchorPct - kNoise);  // зарядили / отключили кабель, пока нас не было
        if (restart)
        {
            Learn();
            d.anchorTime = d.lastChangeTime = now;
            d.anchorPct = d.lastChangePct = pct;
            d.charging = charging;
            d.aligned = 0;
            return;
        }
        // Процент «вернулся» против хода цикла дальше дрожания — в цикл попал выброс (устройство разок ответило 80% вместо 98%).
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
        // Если процент давно не менялся, устройство явно тратит медленнее: к «сейчас» ушло не больше delta+1.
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
    bool headset = false;  // вместо батарейки — знак наушников (он стоит в трее рядом с батарейкой наушников)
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

static IconSpec MakeSpec(const BatteryState& s, bool dark, const std::vector<int>& barLevels, bool headset = false)
{
    const Rgba green = C(52, 199, 89), yellow = C(255, 204, 0), red = C(255, 59, 48), gray = C(142, 142, 147);
    Rgba fg = dark ? C(255, 255, 255) : C(24, 24, 24);
    IconSpec spec;
    spec.headset = headset;
    spec.bars = BarsFor(s.percent, barLevels);
    spec.bolt = s.online && s.charging && !headset;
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
    float seg[4][4];  // деления: левый, верхний, правый, нижний край; [0] — то, что горит всегда
    float bolt[7][2], boltOutline;
    // Знак наушников: дуга оголовья (верхняя половина эллипса) и две чашки.
    float hpCx, hpCy, hpRx, hpRy, hpStroke;
    float cupL[2], cupW, cupT, cupB, cupRadius;
};

static Layout MakeLayout(int size, bool headset)
{
    // Молния в единичном квадрате.
    static const float kBoltUnit[7][2] = {
        {0.70f, 0.00f}, {0.00f, 0.57f}, {0.43f, 0.57f}, {0.27f, 1.00f}, {1.00f, 0.42f}, {0.55f, 0.42f}, {0.85f, 0.00f}};
    float u = size / 16.f;
    int stroke = std::max(1, (int)std::floor(u + 0.25f));  // 16/20/24 px → 1, 32 px → 2
    int pad = stroke, gap = stroke;
    Layout l;
    l.stroke = (float)stroke;
    float boxL, boxT, boxW, boxH;

    if (!headset)
    {
        // Батарейка: горизонтальная во всю ширину, «носик» справа, деления слева направо.
        int top = (int)std::lround(3 * u), bottom = size - top;
        int nubW = stroke;
        l.bodyL = 0;
        l.bodyT = (float)top;
        l.bodyR = (float)(size - nubW);
        l.bodyB = (float)bottom;
        l.radius = std::max(1.5f, 2.5f * u);

        int nubH = std::max(2, (int)std::lround(4 * u));
        int mid = size / 2;
        l.nubL = l.bodyR;
        l.nubR = (float)size;
        l.nubT = (float)(mid - nubH / 2);
        l.nubB = (float)(mid - nubH / 2 + nubH);

        int left = stroke + pad, right = size - nubW - stroke - pad;
        int segW = (right - left - 3 * gap) / 4;
        left += (right - left - (4 * segW + 3 * gap)) / 2;
        for (int i = 0; i < 4; i++)
        {
            l.seg[i][0] = (float)(left + i * (segW + gap));
            l.seg[i][1] = (float)(top + stroke + pad);
            l.seg[i][2] = l.seg[i][0] + segW;
            l.seg[i][3] = (float)(bottom - stroke - pad);
        }

        // Молния — значок в правом верхнем углу, деления под ней остаются видны.
        boxL = size * 0.58f;
        boxT = 0.f;
        boxW = size * 0.42f;
        boxH = size * 0.62f;
    }
    else
    {
        // Знак наушников во весь значок; батарейка — соседний значок.
        l.bodyL = l.bodyT = l.bodyR = l.bodyB = l.radius = 0;
        l.nubL = l.nubR = l.nubT = l.nubB = 0;
        for (auto& s : l.seg) s[0] = s[1] = s[2] = s[3] = 0;
        float x0 = 0.5f * u, x1 = size - 0.5f * u;
        l.cupW = 3.6f * u;
        l.cupL[0] = x0;
        l.cupL[1] = x1 - l.cupW;
        l.hpCx = size / 2.f;
        l.hpCy = 8.7f * u;
        l.hpRx = (x1 - x0) / 2 - l.cupW / 2;
        l.hpRy = l.hpCy - 1.f * u;
        l.hpStroke = 1.7f * u;
        l.cupT = l.hpCy - 0.5f * u;
        l.cupB = 15.f * u;
        l.cupRadius = 1.f * u;
        boxL = boxT = boxW = boxH = 0;
    }

    for (int i = 0; i < 7; i++)
    {
        l.bolt[i][0] = boxL + kBoltUnit[i][0] * boxW;
        l.bolt[i][1] = boxT + kBoltUnit[i][1] * boxH;
    }
    l.boltOutline = std::max(0.9f, 0.8f * u);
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

static bool InEllipse(float x, float y, float cx, float cy, float rx, float ry)
{
    float dx = (x - cx) / rx, dy = (y - cy) / ry;
    return dx * dx + dy * dy <= 1;
}

// Корпус со скруглёнными углами, 4 деления, «носик» и (при зарядке) молния — или знак наушников. Координаты — в пикселях.
static void Sample(float x, float y, const IconSpec& spec, const Layout& l, float acc[4])
{
    if (spec.headset)
    {
        float h = l.hpStroke / 2;
        bool arc = y <= l.hpCy && InEllipse(x, y, l.hpCx, l.hpCy, l.hpRx + h, l.hpRy + h) &&
                   !InEllipse(x, y, l.hpCx, l.hpCy, l.hpRx - h, l.hpRy - h);
        bool cup = InRoundRect(x, y, l.cupL[0], l.cupT, l.cupL[0] + l.cupW, l.cupB, l.cupRadius) ||
                   InRoundRect(x, y, l.cupL[1], l.cupT, l.cupL[1] + l.cupW, l.cupB, l.cupRadius);
        if (arc || cup) Blend(acc, spec.outline);
        return;
    }
    float s = l.stroke;
    if (InRoundRect(x, y, l.bodyL, l.bodyT, l.bodyR, l.bodyB, l.radius) &&
        !InRoundRect(x, y, l.bodyL + s, l.bodyT + s, l.bodyR - s, l.bodyB - s, std::max(0.5f, l.radius - s)))
        Blend(acc, spec.outline);
    if (x >= l.nubL && x <= l.nubR && y >= l.nubT && y <= l.nubB) Blend(acc, spec.nub);
    for (int i = 0; i < 4; i++)
        if (x >= l.seg[i][0] && x <= l.seg[i][2] && y >= l.seg[i][1] && y <= l.seg[i][3])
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
    Layout layout = MakeLayout(size, spec.headset);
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
        bool headset;
    };
    BatteryState stale = BatteryState::Offline(L"");
    stale.percent = 55;
    Row rows[] = {
        {L"100%", BatteryState::Ok(100, false, L""), false}, {L"74%", BatteryState::Ok(74, false, L""), false},
        {L"49%", BatteryState::Ok(49, false, L""), false},   {L"24%", BatteryState::Ok(24, false, L""), false},
        {L"8%", BatteryState::Ok(8, false, L""), false},     {L"60% зарядка", BatteryState::Ok(60, true, L""), false},
        {L"нет связи (55%)", stale, false},                  {L"неизвестно", BatteryState::Offline(L""), false},
        {L"знак наушников", BatteryState::Ok(60, false, L""), true}, {L"знак, нет связи", stale, true},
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
                std::vector<uint32_t> icon = RenderPixels(MakeSpec(rows[r].state, dark, barLevels, rows[r].headset), size);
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
static const wchar_t* kAppName = L"SmoothRazerBarracudaTray";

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
    L"Параметры → Панель задач → разверни «Другие значки области уведомлений» и включи SmoothRazerBarracudaTray (оба значка).";

// ---------------------------------------------------------------- собственные настройки (HKCU\Software\SmoothRazerBarracudaTray)

static const wchar_t* kAppKey = L"Software\\SmoothRazerBarracudaTray";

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

// Скорости разряда/зарядки копятся неделями — храним между запусками (у каждого устройства своё значение).
static void LoadRuntime(const wchar_t* name, RuntimeEstimator::Data& data)
{
    RuntimeEstimator::Data value;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, kAppKey, name, RRF_RT_REG_BINARY, nullptr, &value, &size) == ERROR_SUCCESS &&
        size == sizeof(value))
        data = value;
}

static void SaveRuntime(const wchar_t* name, const RuntimeEstimator::Data& data)
{
    RegSetKeyValueW(HKEY_CURRENT_USER, kAppKey, name, REG_BINARY, &data, sizeof(data));
}

// ---------------------------------------------------------------- диагностика

static std::wstring RunDiagnostics(const Config& cfg, std::wstring outPath)
{
    std::wstring text = L"Razer Barracuda Tray — диагностика, " + TimeNow(true) + L"\r\n\r\n";
    std::vector<HidInfo> all = HidEnumerate();
    std::stable_sort(all.begin(), all.end(), [](const HidInfo& a, const HidInfo& b) {
        return a.vid != b.vid ? a.vid < b.vid : a.pid != b.pid ? a.pid < b.pid : a.usagePage < b.usagePage;
    });
    text += Fmt(L"Все HID-интерфейсы (%d):\r\n", (int)all.size());
    for (const HidInfo& d : all) text += L"  " + d.ToString() + L"\r\n      " + d.path + L"\r\n";

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IMMDeviceEnumerator* audio = nullptr;
    std::wstring output = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                                     reinterpret_cast<void**>(&audio)))
        ? DefaultOutputName(audio) : L"";
    if (audio) audio->Release();
    std::wstring match = cfg.Str(L"audio_device", L"Razer Barracuda X");
    text += L"\r\nУстройство вывода звука: «" + output + L"» — " +
            (Lower(output).find(Lower(match)) != std::wstring::npos ? L"это наушники" : L"не наушники") +
            L" (ищем «" + match + L"»)\r\n";

    text += L"\r\nОпрос наушников (PID из config.ini: " + cfg.Str(L"headset_pids", L"054E,0550") + L"):\r\n";
    HeadsetSource headset(cfg);
    std::wstring hlog;
    headset.log = &hlog;
    BatteryState hs = headset.Read();
    text += hlog + L"\r\n";
    text += hs.online ? Fmt(L"ИТОГ: %d%%, %ls (%ls)\r\n", hs.percent, hs.charging ? L"заряжается" : L"не заряжается", hs.detail.c_str())
                      : L"ИТОГ: заряд не получен — " + hs.detail + L"\r\n";

    if (!WriteUtf8File(outPath, text))
    {
        wchar_t temp[MAX_PATH];
        GetTempPathW(MAX_PATH, temp);
        outPath = std::wstring(temp) + L"SmoothRazerBarracudaTray-diag.txt";
        WriteUtf8File(outPath, text);
    }
    return outPath;
}

// ---------------------------------------------------------------- приложение в трее

static const UINT WM_APP_TRAY = WM_APP + 1;
static const UINT WM_APP_RESULT = WM_APP + 2;
static const UINT WM_APP_AUDIO = WM_APP + 3;  // сменилось устройство вывода звука
static const UINT WM_APP_LINK = WM_APP + 4;   // приёмник сообщил о связи с наушниками: wParam 1 — есть, 0 — пропала
enum { TIMER_POLL = 1, TIMER_DEVICE = 2, TIMER_HINT = 3 };
enum { ID_REFRESH = 100, ID_NOTIFY, ID_AUTOSTART, ID_PIN, ID_SETTINGS, ID_RELOAD, ID_DIAG, ID_EXIT };

// Наушники в трее — два значка рядом: знак наушников и батарейка (в 16 px оба в один значок не помещаются).
// У обоих одна подсказка и одно меню; щелчок по любому опрашивает наушники сразу.
static const UINT kBatteryIconId = 2, kGlyphIconId = 3;

static struct App
{
    HWND hwnd = nullptr;
    UINT taskbarCreated = 0;
    NOTIFYICONDATAW nid = {}, glyphNid = {};
    HICON icon = nullptr, glyphIcon = nullptr;
    bool added = false;

    std::wstring dir;
    std::unique_ptr<Config> cfg;
    std::shared_ptr<IBatterySource> source;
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
    bool pollAgain = false;   // пока шёл опрос, попросили ещё — опросить ещё раз
    std::vector<int> recent;  // сырые проценты последних опросов текущего цикла (разряд или зарядка)
    bool notificationsOn = true;

    // Значки видны, только когда звук идёт в наушники и они включены (hide_when_unused = 1).
    bool hideUnused = true;
    std::wstring audioMatch;  // часть имени устройства вывода, по которой узнаём наушники
    bool audioOk = false;     // звук сейчас идёт в наушники
    bool visible = false;
    int fastRetries = 0;  // сразу после переключения звука на наушники — частые повторы, пока не ответят

    // На кабеле наушники врут: сначала держат прежний процент, потом говорят 100% (замер: на кабеле «100%»,
    // сразу после отключения — 82%), поэтому процент зарядки оцениваем по времени от последнего настоящего значения.
    bool charging = false;      // последний ответ — «на зарядке» (сохраняется, пока наушники выключены)
    int chargeFrom = -1;        // настоящий процент перед подключением кабеля; -1 — неизвестен
    time_t chargeStart = 0;
    int chargeEstimate = -1;    // последняя оценка на кабеле
    double chargeRate = 45;     // %/ч; уточняется после каждой зарядки
    bool assumedCharging = false;  // после перезапуска на кабеле: зарядка восстановлена из реестра
    IMMDeviceEnumerator* audio = nullptr;
    AudioWatcher* watcher = nullptr;
} g;

// Процент считают сами наушники — короткой медианы хватает против случайного выброса.
static void UpdateVisibility();

static const size_t kMedianWindow = 3;
static const wchar_t* kRuntimeKey = L"Runtime";

static std::wstring ConfigPath()
{
    return g.dir + L"config.ini";
}

static void LoadConfig()
{
    g.cfg.reset(new Config(ConfigPath()));
    const Config& c = *g.cfg;
    g.deviceName = c.Str(L"device_name", L"Наушники Razer");
    g.barLevels = c.IntList(L"bar_levels", L"75,50,30", false);
    std::sort(g.barLevels.rbegin(), g.barLevels.rend());
    g.notifier = Notifier(c.IntList(L"warn_levels", L"30,15", false), c.Bool(L"notify_full", true));
    g.runtime = RuntimeEstimator();
    LoadRuntime(kRuntimeKey, g.runtime.d);
    g.source = std::make_shared<HeadsetSource>(c);
    // Опрос частый, чтобы ⚡ появлялась почти сразу: пять пакетов по 64 байта, ~0,1 с ожидания ответа.
    g.pollMs = std::max(3, c.Int(L"poll_seconds", 10)) * 1000;
    g.offlinePollMs = std::max(3, c.Int(L"offline_poll_seconds", 5)) * 1000;  // чтобы значки появлялись почти сразу после включения
    g.hideUnused = c.Bool(L"hide_when_unused", true);
    g.audioMatch = Lower(c.Str(L"audio_device", L"Razer Barracuda X"));
    g.chargeRate = GetAppDword(L"ChargeRate", 450) / 10.0;
}

static std::wstring HeaderText()
{
    if (g.state.online)
        return Fmt(L"%ls: %ls%d%%%ls", g.deviceName.c_str(), g.chargeEstimate >= 0 ? L"≈" : L"", g.state.percent,
                   g.state.charging ? L" ⚡ заряжается" : L"");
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
    nid.uFlags = NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP | NIF_STATE;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.dwState = nid.dwStateMask = NIS_HIDDEN;  // показываем, когда станет ясно, что наушниками пользуются
    lstrcpynW(nid.szTip, g.deviceName.c_str(), ARRAYSIZE(nid.szTip));
    Shell_NotifyIconW(NIM_ADD, &nid);
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
}

static void AddTrayIcons()
{
    // Порядок значков решает Проводник: место каждого значка (exe + uID) он помнит в HKCU\Control Panel\NotifyIconSettings\UIOrderList,
    // от порядка добавления оно почти не зависит. Поставить знак слева от батарейки — один раз перетащить мышью.
    AddNotifyIcon(g.nid, kBatteryIconId);
    AddNotifyIcon(g.glyphNid, kGlyphIconId);
    g.added = true;
    g.visible = false;
    UpdateIcon();
    UpdateVisibility();
}

static void RemoveTrayIcons()
{
    if (!g.added) return;
    Shell_NotifyIconW(NIM_DELETE, &g.nid);
    Shell_NotifyIconW(NIM_DELETE, &g.glyphNid);
    if (g.icon) DestroyIcon(g.icon);
    if (g.glyphIcon) DestroyIcon(g.glyphIcon);
    g.icon = g.glyphIcon = nullptr;
    g.added = false;
}

static void SetHidden(NOTIFYICONDATAW& nid, bool hidden)
{
    nid.uFlags = NIF_STATE;
    nid.dwState = hidden ? NIS_HIDDEN : 0;
    nid.dwStateMask = NIS_HIDDEN;
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// Прячет значки (место в трее остаётся за ними), пока наушниками не пользуются: звук идёт не в них или они выключены.
static void UpdateVisibility()
{
    bool visible = !g.hideUnused || (g.audioOk && g.state.online);
    if (!g.added || visible == g.visible) return;
    g.visible = visible;
    // Показанный последним значок Проводник ставит левее — знак наушников показываем вторым, чтобы он был слева от батарейки.
    SetHidden(g.nid, !visible);
    SetHidden(g.glyphNid, !visible);
    if (visible && !GetAppDword(L"HintShown", 0)) SetTimer(g.hwnd, TIMER_HINT, 3000, nullptr);
}

static void Poll();

// Звук переключили: на наушники — сразу спросить, включены ли; с наушников — спрятать и не опрашивать зря.
static void CheckAudio()
{
    std::wstring name = DefaultOutputName(g.audio);
    bool ok = Lower(name).find(g.audioMatch) != std::wstring::npos;
    if (ok == g.audioOk) return;
    g.audioOk = ok;
    if (ok)
    {
        if (g.state.online) g.state = BatteryState::Offline(L"Проверяю, включены ли наушники…");  // старое «включены» не в счёт
        g.fastRetries = 5;  // сразу после переключения звука приёмник не отвечает ~1 с — повторяем через 3 с, а не через минуту
        Poll();
    }
    else
    {
        KillTimer(g.hwnd, TIMER_POLL);
    }
    UpdateVisibility();
}

static void ShowBalloon(const std::wstring& title, const std::wstring& text, DWORD flags)
{
    if (!g.notificationsOn || !g.added || !g.visible) return;
    g.nid.uFlags = NIF_INFO;
    lstrcpynW(g.nid.szInfoTitle, title.c_str(), ARRAYSIZE(g.nid.szInfoTitle));
    lstrcpynW(g.nid.szInfo, text.c_str(), ARRAYSIZE(g.nid.szInfo));
    g.nid.dwInfoFlags = flags;
    Shell_NotifyIconW(NIM_MODIFY, &g.nid);
}

static DWORD WINAPI PollThread(LPVOID param)
{
    std::unique_ptr<std::shared_ptr<IBatterySource>> source(static_cast<std::shared_ptr<IBatterySource>*>(param));
    auto* result = new BatteryState((*source)->Read());
    if (!PostMessageW(g.hwnd, WM_APP_RESULT, 0, reinterpret_cast<LPARAM>(result))) delete result;
    return 0;
}

static void Poll()
{
    if (g.hideUnused && !g.audioOk) return;  // звук не в наушниках — спрашивать незачем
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

// Процент на кабеле: настоящее значение перед подключением + скорость зарядки × время; больше 95% не обещаем —
// момент «заряжено полностью» наушники не сообщают. При отключении кабеля они снова говорят правду — по ней уточняем скорость.
static void EstimateCharge(BatteryState& s)
{
    if (!s.online) return;
    time_t now = time(nullptr);
    if (s.charging || s.percent < 100) g.assumedCharging = false;
    else if (g.lastGoodPercent < 0 || g.assumedCharging)
    {
        // Программу перезапустили, пока наушники на кабеле: сравнивать не с чем, но сохранённая зарядка свежая —
        // считаем, что кабель всё ещё подключён, пока наушники не назовут настоящий процент (меньше 100).
        DWORD from = GetAppDword(L"ChargeFrom", 0xFFFFFFFF), start = GetAppDword(L"ChargeStart", 0);
        g.assumedCharging = from <= 100 && start && now - (time_t)start >= 0 && now - (time_t)start < 12 * 3600;
        if (g.assumedCharging) s.charging = true;
    }
    if (s.charging && !g.charging)  // кабель подключили (или программу запустили, когда он уже был подключён)
    {
        if (g.lastGoodPercent >= 0 && !g.lastGoodCharging)
        {
            g.chargeFrom = g.lastGoodPercent;
            g.chargeStart = now;
            SetAppDword(L"ChargeFrom", (DWORD)g.chargeFrom);  // чтобы перезапуск во время зарядки не сбивал оценку
            SetAppDword(L"ChargeStart", (DWORD)now);
        }
        else
        {
            DWORD from = GetAppDword(L"ChargeFrom", 0xFFFFFFFF), start = GetAppDword(L"ChargeStart", 0);
            bool fresh = from <= 100 && start && now - (time_t)start >= 0 && now - (time_t)start < 12 * 3600;
            g.chargeFrom = fresh ? (int)from : -1;
            g.chargeStart = fresh ? (time_t)start : now;
        }
    }
    if (!s.charging && g.charging && g.chargeFrom >= 0)  // кабель отключили
    {
        double hours = (now - g.chargeStart) / 3600.0;
        if (hours >= 0.25 && s.percent > g.chargeFrom && s.percent < 100)
        {
            double rate = (s.percent - g.chargeFrom) / hours;
            g.chargeRate = std::min(200.0, std::max(5.0, (g.chargeRate + rate) / 2));
            SetAppDword(L"ChargeRate", (DWORD)std::lround(g.chargeRate * 10));
        }
    }
    if (!s.charging && g.charging) SetAppDword(L"ChargeFrom", 0xFFFFFFFF);  // зарядка кончилась — сохранённое не нужно
    g.charging = s.charging;
    g.chargeEstimate = -1;
    if (!s.charging) return;
    if (g.chargeFrom < 0)
    {
        s.detail += L" · на кабеле процент неизвестен";  // кабель вставили, пока программа не видела наушники
        return;
    }
    g.chargeEstimate = std::min(95, g.chargeFrom + (int)std::lround(g.chargeRate * (now - g.chargeStart) / 3600.0));
    s.percent = g.chargeEstimate;
    s.detail += L" · на кабеле процент примерный";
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
    EstimateCharge(s);
    // Медиана последних опросов и монотонность: на разряде процент только убывает, на зарядке только растёт.
    // Подключение / отключение кабеля начинает всё заново.
    if (s.online)
    {
        bool sameCycle = g.lastGoodPercent >= 0 && s.charging == g.lastGoodCharging;
        if (!sameCycle) g.recent.clear();
        g.recent.push_back(s.percent);
        if (g.recent.size() > kMedianWindow) g.recent.erase(g.recent.begin());
        std::vector<int> sorted = g.recent;
        std::sort(sorted.begin(), sorted.end());
        s.percent = sorted[sorted.size() / 2];
        if (sameCycle) s.percent = s.charging ? std::max(s.percent, g.lastGoodPercent) : std::min(s.percent, g.lastGoodPercent);
    }
    g.lastPollTime = TimeNow(false);
    g.state = s;
    if (s.online)
    {
        g.lastGoodPercent = s.percent;
        g.lastGoodCharging = s.charging;
        g.lastGoodTime = g.lastPollTime;
        if (g.recent.size() >= kMedianWindow) g.runtime.Update(time(nullptr), s.percent, s.charging);  // медиана набралась
        static RuntimeEstimator::Data saved;  // при опросе раз в 10 с пишем в реестр, только когда что-то изменилось
        if (memcmp(&saved, &g.runtime.d, sizeof(saved)) != 0)
        {
            SaveRuntime(kRuntimeKey, g.runtime.d);
            saved = g.runtime.d;
        }
    }
    if (s.online) g.fastRetries = 0;
    UINT next = s.online ? g.pollMs : g.fastRetries > 0 ? (g.fastRetries--, 3000u) : g.offlinePollMs;
    if (!g.hideUnused || g.audioOk) SetTimer(g.hwnd, TIMER_POLL, next, nullptr);
    UpdateIcon();
    UpdateVisibility();

    int alert = g.notifier.Check(s);
    if (alert == 0)
        ShowBalloon(g.deviceName + L": 100%", L"Заряжено полностью — можно отключать кабель.", NIIF_INFO);
    else if (alert > 0)
        ShowBalloon(Fmt(L"%ls: %d%%", g.deviceName.c_str(), s.percent),
                    s.percent <= 10 ? L"Заряд почти на нуле — поставь на зарядку."
                                    : L"Заряд заканчивается — скоро нужно поставить на зарядку.",
                    NIIF_WARNING);
}

// Приёмник сам сообщает о связи с наушниками кадром «50 49 0E … E3 vv» (vv: 01 — включили, 00 — выключили).
// Поток держит канал открытым и спит на ReadFile; Windows раздаёт входные отчёты каждому дескриптору,
// поэтому ответы на опросы ему не мешают, а кадры E3 будят окно сразу — без ожидания следующего опроса.
static DWORD WINAPI LinkThread(LPVOID param)
{
    std::unique_ptr<std::vector<int>> pids(static_cast<std::vector<int>*>(param));
    std::vector<BYTE> buf(64);
    for (;;)
    {
        HANDLE h = INVALID_HANDLE_VALUE;
        for (const HidInfo& d : HidEnumerate())
            if (d.vid == 0x1532 && std::find(pids->begin(), pids->end(), d.pid) != pids->end() && d.usagePage == 0xFF00 &&
                d.inLen == 64)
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
        for (;;)
        {
            int n = HidIo(h, false, buf.data(), (DWORD)buf.size(), INFINITE);
            if (n < 0) break;  // приёмник вынули
            if (n < 2 || buf[0] != 0x02 || buf[1] > n - 2) continue;
            // В одном отчёте бывает несколько кадров подряд: [10 байт заголовка + len16 данных] × N.
            for (int i = 2; i + 12 <= 2 + buf[1];)
            {
                const BYTE* f = &buf[i];
                if (f[0] != 0x50 || f[1] != 0x49) break;
                int len = f[8] | f[9] << 8;
                if (f[2] == 0x0E && len >= 2 && f[10] == 0xE3 && f[11] <= 1) PostMessageW(g.hwnd, WM_APP_LINK, f[11], 0);
                i += 10 + len;
            }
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
        ShowBalloon(L"Значки рядом со стрелкой трея", kPinHowTo, NIIF_INFO);
        g.notificationsOn = on;
        break;
    }
    case ID_SETTINGS: OpenInNotepad(ConfigPath()); break;
    case ID_RELOAD:
        LoadConfig();
        g.audioOk = false;  // могли поменять audio_device / hide_when_unused — проверить заново
        CheckAudio();
        UpdateIcon();
        UpdateVisibility();
        if (!g.audioOk) Poll();
        break;
    case ID_DIAG:
    {
        HANDLE t = CreateThread(nullptr, 0, DiagThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        break;
    }
    case ID_EXIT: DestroyWindow(g.hwnd); break;
    }
}

static bool readingAvailable() { return !g.hideUnused || g.audioOk; }
#include "../../smooth-badge.h"
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == g.taskbarCreated && msg != 0)
    {
        g.added = false;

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
    case WM_APP_AUDIO:
        CheckAudio();
        return 0;
    case WM_APP_LINK:
        if (wp)
        {
            g.fastRetries = 5;  // включили — спросить сразу (и повторить, если ещё не готовы ответить)
            Poll();
        }
        else if (g.state.online)
        {
            g.state = BatteryState::Offline(L"Наушники выключены");  // выключили — спрятать сразу
            UpdateIcon();
            UpdateVisibility();
            if (!g.hideUnused || g.audioOk) SetTimer(g.hwnd, TIMER_POLL, g.offlinePollMs, nullptr);
        }
        return 0;
    case WM_APP + 410: ShowMenu(); return 0;
    case WM_TIMER:
        if (wp == smoothTimer) { PublishBattery(hwnd); return 0; }
        if (wp == TIMER_HINT)
        {
            // Первый запуск: значки спрятаны под стрелкой — один раз подсказать, как их вынести.
            KillTimer(hwnd, TIMER_HINT);
            if (TrayIconPinState() != 1)
            {
                bool on = g.notificationsOn;
                g.notificationsOn = true;
                ShowBalloon(L"Наушники спрятаны под стрелкой ^",
                            L"Чтобы они были всегда видны: правый клик по значку → «Показывать рядом со стрелкой трея…».",
                            NIIF_INFO);
                g.notificationsOn = on;
            }
            SetAppDword(L"HintShown", 1);
        }
        else if (wp == TIMER_DEVICE)
        {
            KillTimer(hwnd, TIMER_DEVICE);
            Poll();
        }
        else
        {
            Poll();
        }
        return 0;
    case WM_DEVICECHANGE:
        if (wp == DBT_DEVNODES_CHANGED) SetTimer(hwnd, TIMER_DEVICE, 3000, nullptr);  // приёмник вставили/вынули
        return TRUE;
    case WM_SETTINGCHANGE:
        UpdateIcon();  // смена темы панели задач
        return 0;
    case WM_COMMAND:
        OnCommand(LOWORD(wp));
        return 0;
    case WM_DESTROY:
        RemoveTrayIcons();
        if (g.audio && g.watcher) g.audio->UnregisterEndpointNotificationCallback(g.watcher);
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
        std::vector<int> levels = cfg.IntList(L"bar_levels", L"75,50,30", false);
        std::sort(levels.rbegin(), levels.rend());
        return SavePreview(argv[2], levels) ? 0 : 1;
    }
    LocalFree(argv);

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\SmoothRazerBarracudaTray");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        MessageBoxW(nullptr, L"Razer Barracuda Tray уже запущен — значки в трее.", L"Razer Barracuda Tray", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    LoadConfig();
    g.notificationsOn = GetAppDword(L"Notifications", 1) != 0;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.lpszClassName = L"SmoothRazerBarracudaTrayWindow";
    RegisterClassExW(&wc);
    // Обычное (не message-only) скрытое окно: только такие получают широковещательные WM_DEVICECHANGE и WM_SETTINGCHANGE.
    g.hwnd = CreateWindowExW(0, wc.lpszClassName, L"Razer Barracuda Tray", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, nullptr);
    g.taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&g.audio))))
    {
        g.watcher = new AudioWatcher(g.hwnd, WM_APP_AUDIO);
        g.audio->RegisterEndpointNotificationCallback(g.watcher);
    }

    CheckAudio();               // звук в наушниках — опрос начнётся отсюда
    HANDLE link = CreateThread(nullptr, 64 * 1024, LinkThread, new std::vector<int>(g.cfg->IntList(L"headset_pids", L"054E,0550", true)),
                               STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (link) CloseHandle(link);
    if (!g.audioOk) Poll();     // при hide_when_unused = 0 опрашиваем и так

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
