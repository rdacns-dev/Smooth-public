#pragma once

// Smooth reads this hidden window's caption while refreshing the native device island.
static constexpr UINT_PTR smoothTimer = 411;

static void PublishBattery(HWND owner)
{
    std::wstring value = L"Battery:";
    if (readingAvailable() && g.state.online) {
        if (g.state.charging) value += L"+";
        else if (g.state.percent >= 0 && g.state.percent <= 100) value += std::to_wstring(g.state.percent) + L"%";
    }
    static std::wstring previous;
    if (previous != value) {
        SetWindowTextW(owner, value.c_str());
        previous = value;
    }
}

static bool StartBadge(HINSTANCE, HWND owner)
{
    PublishBattery(owner);
    return SetTimer(owner, smoothTimer, 700, nullptr) != 0;
}
