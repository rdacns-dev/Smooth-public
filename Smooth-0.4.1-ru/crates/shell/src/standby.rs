use crate::{state::State, ui::{Ctx, Ui}, views};
use smooth_compose::Gfx;
use smooth_core::{date::minutes, rect};
use smooth_platform::util::{local_now, Monitor};
use std::cell::RefCell;
use std::time::Instant;
use windows::core::{w, HSTRING, PCWSTR};
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Gdi::*;
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::UI::Input::KeyboardAndMouse::{ReleaseCapture, SetCapture};
use windows::Win32::UI::WindowsAndMessaging::*;

struct Display {
    monitor: String,
    minute: i64,
    previous: i64,
    changed: Option<Instant>,
    cards: Cards,
    font: HSTRING,
    toned: Option<Cards>,
    brightness: u8,
    night: bool,
    dragging: bool,
}

impl Display {
    fn ink(&self, intensity: u32) -> u32 {
        let light = intensity * u32::from(self.brightness) / 100;
        if self.night { light | ((light / 3) << 8) | ((light / 6) << 16) } else { light * 0x010101 }
    }

    fn update_tone(&mut self) {
        self.toned = if self.brightness == 100 && !self.night {
            None
        } else {
            let convert = |pixels: &[u8]| {
                let mut out = pixels.to_vec();
                for px in out.chunks_exact_mut(4) {
                    if self.night {
                        let light = (u16::from(px[2]) * 54 + u16::from(px[1]) * 183 + u16::from(px[0]) * 19) / 256;
                        px[..3].copy_from_slice(&[light as u8 / 6, light as u8 / 3, light as u8]);
                    }
                    for c in &mut px[..3] { *c = (u16::from(*c) * u16::from(self.brightness) / 100) as u8; }
                }
                out
            };
            Some(Cards {
                width: self.cards.width, height: self.cards.height,
                weather: convert(&self.cards.weather), calendar: convert(&self.cards.calendar),
            })
        };
    }

    fn set_brightness(&mut self, x: i32, track: RECT) -> bool {
        let value = (15 + (x - track.left).clamp(0, track.right - track.left) * 85 / (track.right - track.left)) as u8;
        if value == self.brightness { return false; }
        self.brightness = value;
        self.update_tone();
        true
    }
}

thread_local! {
    static DISPLAY: RefCell<Option<Display>> = const { RefCell::new(None) };
}

pub fn show(monitor: Monitor, cards: Cards, font_name: &str) {
    let font = HSTRING::from(if font_name.trim().is_empty() { "Segoe UI Variable Text" } else { font_name.trim() });
    smooth_platform::util::thread("standby", move || unsafe {
        let class = w!("SmoothStandby");
        let title = HSTRING::from(format!("SmoothStandby-{}", monitor.id));
        if FindWindowW(class, &title).is_ok() {
            return;
        }
        let Ok(module) = GetModuleHandleW(None) else { return };
        let instance = HINSTANCE(module.0);
        RegisterClassW(&WNDCLASSW {
            style: CS_DBLCLKS,
            lpfnWndProc: Some(window),
            hInstance: instance,
            lpszClassName: class,
            hCursor: LoadCursorW(None, IDC_ARROW).unwrap_or_default(),
            ..Default::default()
        });
        let minute = local_now().div_euclid(60);
        DISPLAY.with(|d| *d.borrow_mut() = Some(Display { monitor: monitor.name.clone(), minute, previous: minute, changed: None, cards, font, toned: None, brightness: 100, night: false, dragging: false }));
        let Ok(hwnd) = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            class, &title, WS_POPUP, monitor.x, monitor.y, monitor.w, monitor.h,
            None, None, Some(instance), None,
        ) else { return };
        SetTimer(Some(hwnd), 1, 200, None);
        let _ = ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        cover_bar(hwnd);
        let mut msg = MSG::default();
        while GetMessageW(&mut msg, None, 0, 0).0 > 0 {
            DispatchMessageW(&msg);
        }
    });
}

unsafe extern "system" fn window(hwnd: HWND, message: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    unsafe {
        match message {
            WM_MOUSEACTIVATE => return LRESULT(MA_NOACTIVATE as isize),
            WM_LBUTTONDOWN | WM_LBUTTONDBLCLK | WM_MOUSEMOVE | WM_LBUTTONUP => {
                let mut area = RECT::default();
                if GetClientRect(hwnd, &mut area).is_err() { return LRESULT(0); }
                let x = lp.0 as i16 as i32;
                let y = (lp.0 >> 16) as i16 as i32;
                let (home, moon, slider, track) = controls(area.right, area.bottom);
                let mut close = false;
                let mut capture = None;
                DISPLAY.with(|d| {
                    let mut d = d.borrow_mut();
                    let Some(d) = d.as_mut() else { return };
                    let dirty = match message {
                        WM_LBUTTONDOWN | WM_LBUTTONDBLCLK if hit(slider, x, y) => {
                            d.dragging = true;
                            capture = Some(true);
                            d.set_brightness(x, track)
                        }
                        WM_MOUSEMOVE if d.dragging => d.set_brightness(x, track),
                        WM_LBUTTONUP if d.dragging => {
                            d.dragging = false;
                            capture = Some(false);
                            d.set_brightness(x, track)
                        }
                        WM_LBUTTONUP if hit(home, x, y) => { close = true; false }
                        WM_LBUTTONUP if hit(moon, x, y) => {
                            d.night = !d.night;
                            d.update_tone();
                            true
                        }
                        WM_LBUTTONDBLCLK if !hit(home, x, y) && !hit(moon, x, y) => { close = true; false }
                        _ => false,
                    };
                    if dirty { let _ = InvalidateRect(Some(hwnd), None, false); }
                });
                match capture {
                    Some(true) => { SetCapture(hwnd); }
                    Some(false) => { let _ = ReleaseCapture(); }
                    None => {}
                }
                if close { let _ = DestroyWindow(hwnd); }
            }
            WM_CAPTURECHANGED => DISPLAY.with(|d| {
                if let Some(d) = d.borrow_mut().as_mut() { d.dragging = false; }
            }),
            WM_DISPLAYCHANGE => {
                let monitor = DISPLAY.with(|d| {
                    let d = d.borrow();
                    let name = &d.as_ref()?.monitor;
                    smooth_platform::util::monitors().into_iter().find(|m| &m.name == name)
                });
                if let Some(m) = monitor {
                    let _ = SetWindowPos(hwnd, Some(HWND_TOPMOST), m.x, m.y, m.w, m.h,
                        SWP_NOACTIVATE | SWP_NOOWNERZORDER);
                    let _ = InvalidateRect(Some(hwnd), None, false);
                } else {
                    let _ = DestroyWindow(hwnd);
                }
            }
            WM_CLOSE => {
                let _ = DestroyWindow(hwnd);
            }
            WM_DESTROY => PostQuitMessage(0),
            WM_ERASEBKGND => return LRESULT(1),
            WM_TIMER => DISPLAY.with(|d| {
                cover_bar(hwnd);
                let mut d = d.borrow_mut();
                let Some(d) = d.as_mut() else { return };
                let now = local_now().div_euclid(60);
                if now != d.minute {
                    d.previous = d.minute;
                    d.minute = now;
                    d.changed = Some(Instant::now());
                    SetTimer(Some(hwnd), 1, 25, None);
                } else if let Some(at) = d.changed {
                    if at.elapsed().as_millis() >= 360 {
                        d.changed = None;
                        SetTimer(Some(hwnd), 1, 200, None);
                    }
                } else {
                    return;
                }
                let _ = InvalidateRect(Some(hwnd), None, false);
            }),
            WM_PAINT => {
                let mut ps = PAINTSTRUCT::default();
                let dc = BeginPaint(hwnd, &mut ps);
                let mut area = RECT::default();
                if GetClientRect(hwnd, &mut area).is_ok() && area.right > 0 && area.bottom > 0 {
                    let buffer = CreateCompatibleDC(Some(dc));
                    let bitmap = CreateCompatibleBitmap(dc, area.right, area.bottom);
                    let spare = SelectObject(buffer, bitmap.into());
                    DISPLAY.with(|d| {
                        if let Some(d) = d.borrow().as_ref() {
                            paint(buffer, area, d);
                        }
                    });
                    let _ = BitBlt(dc, 0, 0, area.right, area.bottom, Some(buffer), 0, 0, SRCCOPY);
                    SelectObject(buffer, spare);
                    let _ = DeleteObject(bitmap.into());
                    let _ = DeleteDC(buffer);
                }
                let _ = EndPaint(hwnd, &ps);
            }
            _ => return DefWindowProcW(hwnd, message, wp, lp),
        }
        LRESULT(0)
    }
}

// Smooth reasserts its own topmost layer when the bar is refreshed.
fn cover_bar(hwnd: HWND) {
    unsafe {
        let _ = SetWindowPos(hwnd, Some(HWND_TOPMOST), 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
}

fn bounds(x: i32, y: i32, w: i32, h: i32) -> RECT {
    RECT { left: x, top: y, right: x + w, bottom: y + h }
}

fn label(dc: HDC, area: RECT, value: &str, size: i32, weight: i32, color: u32, family: PCWSTR) {
    let mut area = area;
    let mut text: Vec<u16> = value.encode_utf16().collect();
    unsafe {
        let font = CreateFontW(-size.max(1), 0, 0, 0, weight, 0, 0, 0,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, 0, family);
        let previous = SelectObject(dc, font.into());
        SetTextColor(dc, COLORREF(color));
        SetBkMode(dc, TRANSPARENT);
        DrawTextW(dc, &mut text, &mut area, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, previous);
        let _ = DeleteObject(font.into());
    }
}

fn controls(w: i32, h: i32) -> (RECT, RECT, RECT, RECT) {
    let size = (h / 32).clamp(34, 48);
    let gap = size / 4;
    let slider_width = size * 4;
    let x = (w - slider_width - 2 * (size + gap)) / 2;
    let y = h - size - (h / 28).clamp(18, 54);
    let slider = bounds(x, y, slider_width, size);
    let moon = bounds(slider.right + gap, y, size, size);
    let home = bounds(moon.right + gap, y, size, size);
    let track = bounds(x + size / 4, y + size / 2 - 1, slider_width - size / 2, 2);
    (home, moon, slider, track)
}

fn hit(r: RECT, x: i32, y: i32) -> bool {
    x >= r.left && x < r.right && y >= r.top && y < r.bottom
}

fn rounded(dc: HDC, r: RECT, radius: i32, color: u32) {
    unsafe {
        let brush = CreateSolidBrush(COLORREF(color));
        let old_brush = SelectObject(dc, brush.into());
        let old_pen = SelectObject(dc, GetStockObject(NULL_PEN));
        let _ = RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
        SelectObject(dc, old_pen);
        SelectObject(dc, old_brush);
        let _ = DeleteObject(brush.into());
    }
}

fn paint(dc: HDC, area: RECT, d: &Display) {
    let (w, h) = (area.right, area.bottom);
    unsafe { FillRect(dc, &area, HBRUSH(GetStockObject(BLACK_BRUSH).0)); }
    let (home, moon, _, track) = controls(w, h);
    let button_size = home.right - home.left;
    let ink = d.ink(229);
    label(dc, home, "⌂", button_size / 2, 600, ink, w!("Segoe UI"));
    label(dc, moon, if d.night { "●" } else { "☾" }, button_size / 2, 600, ink, w!("Segoe UI"));
    rounded(dc, track, 2, d.ink(105));
    let knob = track.left + (track.right - track.left) * i32::from(d.brightness - 15) / 85;
    let radius = (button_size / 11).max(3);
    rounded(dc, bounds(knob - radius, (track.top + track.bottom) / 2 - radius, radius * 2, radius * 2), radius * 2, ink);
    let cards = d.toned.as_ref().unwrap_or(&d.cards);
    let middle = w / 2;
    let half_gap = (w as f32 * 0.0076).round() as i32;
    let top = h * 43 / 100;
    let (card_w, card_h) = card_size(w, h);
    cards.blit(dc, bounds(middle - half_gap - card_w, top, card_w, card_h), &cards.weather);
    cards.blit(dc, bounds(middle + half_gap, top, card_w, card_h), &cards.calendar);
    let digits = |minute| {
        let minute = minutes(minute * 60);
        [format!("{:02}", minute / 60), format!("{:02}", minute % 60)]
    };
    let now = digits(d.minute);
    let previous = digits(d.previous);
    let progress = d.changed.map_or(1.0, |at| (at.elapsed().as_secs_f32() / 0.36).min(1.0));
    let gap = half_gap / 2;
    let height = h * 27 / 100;
    let width = (w * 26 / 100 - gap) / 2;
    let y = h * 11 / 100;
    for i in 0..2 {
        let x = (w - width * 2 - gap) / 2 + i as i32 * (width + gap);
        let r = bounds(x, y, width, height);
        let flipping = now[i] != previous[i] && progress < 1.0;
        let size = if flipping { (height as f32 * 0.82 * (2.0 * progress - 1.0).abs()) as i32 } else { height * 82 / 100 };
        let value = if flipping && progress < 0.5 { &previous[i] } else { &now[i] };
        smooth_digits(dc, r, value, size, ink, PCWSTR(d.font.as_ptr()));
    }
    let colon_width = height / 7;
    let colon = bounds((w - colon_width) / 2, y, colon_width, height);
    smooth_digits(dc, colon, ":", height * 65 / 100, ink, PCWSTR(d.font.as_ptr()));
}


// Paint at twice the destination resolution before downsampling the digits.
fn smooth_digits(dc: HDC, area: RECT, value: &str, size: i32, color: u32, family: PCWSTR) {
    let (w, h) = (area.right - area.left, area.bottom - area.top);
    unsafe {
        let buffer = CreateCompatibleDC(Some(dc));
        let bitmap = CreateCompatibleBitmap(dc, w * 2, h * 2);
        if buffer.is_invalid() || bitmap.is_invalid() {
            if !bitmap.is_invalid() { let _ = DeleteObject(bitmap.into()); }
            if !buffer.is_invalid() { let _ = DeleteDC(buffer); }
            label(dc, area, value, size, 800, color, family);
            return;
        }
        let old = SelectObject(buffer, bitmap.into());
        let target = bounds(0, 0, w * 2, h * 2);
        FillRect(buffer, &target, HBRUSH(GetStockObject(BLACK_BRUSH).0));
        label(buffer, target, value, size * 2, 800, color, family);
        SetStretchBltMode(dc, HALFTONE);
        let _ = StretchBlt(dc, area.left, area.top, w, h, Some(buffer), 0, 0, w * 2, h * 2, SRCCOPY);
        SelectObject(buffer, old);
        let _ = DeleteObject(bitmap.into());
        let _ = DeleteDC(buffer);
    }
}

pub struct Cards {
    width: i32,
    height: i32,
    weather: Vec<u8>,
    calendar: Vec<u8>,
}

fn card_size(w: i32, h: i32) -> (i32, i32) {
    (w * 30 / 100, h * 44 / 100)
}

pub fn cards(gfx: &Gfx, st: &State, monitor: &Monitor) -> windows::core::Result<Cards> {
    let (width, height) = card_size(monitor.w, monitor.h);
    let ctx = Ctx { apps: 0, monitor: monitor.id, w: monitor.w as f32, h: monitor.h as f32 };
    let weather_height = views::widgets::size(st, ctx, &crate::state::What::Weather).1;
    let calendar_height = views::home::calendar_height(st) + 32.0;
    let scale = (width as f32 / 456.0).min(height as f32 / weather_height.max(calendar_height));
    let render = |is_weather| gfx.offscreen(width as u32, height as u32, scale, |p| {
        let area = p.area();
        p.fill(area, 0.0, smooth_core::color::rgb(0x000000));

        if is_weather {
            let frame = area.center(area.w, weather_height);
            p.inner(frame, |p| {
                let mut ui = Ui::new(p, st, ctx);
                ui.c.card = smooth_core::color::rgb(0x000000);
                if st.weather.is_some() {
                    views::widgets::draw(&mut ui, &crate::state::What::Weather);
                } else {
                    ui.center(smooth_core::i18n::tr("Weather"), ui.p.area(), 20.0, 600, ui.c.dim);
                }
            });
        } else {
            let frame = area.center(area.w, calendar_height).inset(16.0, 16.0);
            let mut ui = Ui::new(p, st, ctx);
            ui.c.card = smooth_core::color::rgb(0x000000);
            views::home::calendar(&mut ui, rect(frame.x, frame.y, frame.w, frame.h));
        }
    });
    Ok(Cards { width, height, weather: render(true)?, calendar: render(false)? })
}

impl Cards {
    fn blit(&self, dc: HDC, area: RECT, pixels: &[u8]) {
        let info = BITMAPINFO {
            bmiHeader: BITMAPINFOHEADER {
                biSize: size_of::<BITMAPINFOHEADER>() as u32,
                biWidth: self.width,
                biHeight: -self.height,
                biPlanes: 1,
                biBitCount: 32,
                ..Default::default()
            },
            ..Default::default()
        };
        unsafe {
            StretchDIBits(dc, area.left, area.top, area.right - area.left, area.bottom - area.top,
                0, 0, self.width, self.height,
                Some(pixels.as_ptr().cast()), &info, DIB_RGB_COLORS, SRCCOPY);
        }
    }
}
