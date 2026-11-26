// Har kuni 20:00 da ombor .xlsx faylini Google Drive papkasiga yozadi (saytdagi config/drive_zaxira.py).
// Faqat server rejimida ishlaydi. Server kompyuterida «Google Drive for Desktop» o'rnatilgan va
// akkauntga kirilgan bo'lishi kerak: fayl G:\Мой диск\Xozmag zaxira\ ga yoziladi, Drive o'zi yuklaydi.
// Sozlamalar — shu yerdagi konstantalar, ko'rinish (UI) yo'q.
//
// Fayl avval <ma'lumot>\drive_zaxira\navbat\ da yaratiladi, Drive papkasiga ko'chirilgach bir papka
// yuqoriga o'tadi. Drive topilmasa har 10 daqiqada qayta urinadi; server 20:00 dan keyin yoqilsa
// o'sha kunning zaxirasi darhol olinadi.
#include <shlobj.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <functional>

#include "aloqa.h"
#include "db.h"
#include "excel.h"
#include "ilova.h"

namespace {

constexpr int ZAXIRA_SOAT = 20, ZAXIRA_DAQIQA = 0;
const wchar_t* const DRIVE_PAPKA_YOLI = L"";  // bo'sh — Google Drive diski o'zi topiladi
const wchar_t* const DRIVE_ICHKI_PAPKA = L"Xozmag zaxira";
const wchar_t* const MENING_DISKIM[] = {L"Мой диск", L"My Drive", L"Mening diskim"};
const wchar_t* const FAYL_BOSHI = L"Xozmag exe ombor ";
constexpr size_t MAHALLIY_SAQLANADI = 30;
constexpr ULONGLONG QAYTA_URINISH = 10 * 60 * 1000;
constexpr UINT WM_DRIVE = WM_APP + 41;

HWND asosiy = nullptr;

wstring zaxira_papka() { return malumot_papka() + L"\\drive_zaxira"; }
wstring navbat_papka() { return zaxira_papka() + L"\\navbat"; }

bool papkami(const wstring& yol) {
    DWORD a = GetFileAttributesW(yol.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool fayl_oqi(const wstring& yol, string& r) {
    HANDLE h = CreateFileW(yol.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER n;
    bool ok = GetFileSizeEx(h, &n) && n.QuadPart < (1LL << 20);
    if (ok) {
        r.resize((size_t)n.QuadPart);
        DWORD o = 0;
        ok = r.empty() || (ReadFile(h, r.data(), (DWORD)r.size(), &o, nullptr) && o == r.size());
    }
    CloseHandle(h);
    return ok;
}

bool fayl_yoz(const wstring& yol, const string& s) {
    HANDLE h = CreateFileW(yol.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD o = 0;
    bool ok = WriteFile(h, s.data(), (DWORD)s.size(), &o, nullptr) && o == s.size();
    CloseHandle(h);
    return ok;
}

void jurnal(const wstring& matn) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t b[32];
    swprintf(b, 32, L"%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    HANDLE h = CreateFileW((zaxira_papka() + L"\\jurnal.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    string s = U(b + matn) + "\r\n";
    DWORD o;
    WriteFile(h, s.data(), (DWORD)s.size(), &o, nullptr);
    CloseHandle(h);
}

// Drive ildizi: avval disk harflari, keyin tomlar (\\?\Volume{...}\) — server administrator bo'lib
// ishlaydi va Drive ilovasining G: harfini ko'rmasligi mumkin, tom yo'li esa hammaga ko'rinadi.
wstring drive_ichida(const wstring& ildiz) {
    if (!papkami(ildiz + L".shortcut-targets-by-id")) return L"";
    for (auto* nom : MENING_DISKIM)
        if (papkami(ildiz + nom)) return ildiz + nom + L"\\" + DRIVE_ICHKI_PAPKA;
    return L"";
}

wstring drive_papka() {
    if (*DRIVE_PAPKA_YOLI) return DRIVE_PAPKA_YOLI;
    UINT eski = SetErrorMode(SEM_FAILCRITICALERRORS);  // bo'sh CD/kartaxon so'rov oynasini chiqarmasin
    wstring r;
    for (wchar_t h = L'A'; h <= L'Z' && r.empty(); ++h) r = drive_ichida(wstring(1, h) + L":\\");
    if (r.empty()) {
        wchar_t b[300];
        HANDLE f = FindFirstVolumeW(b, 300);
        if (f != INVALID_HANDLE_VALUE) {
            do r = drive_ichida(b);
            while (r.empty() && FindNextVolumeW(f, b, 300));
            FindVolumeClose(f);
        }
    }
    SetErrorMode(eski);
    return r;
}

std::vector<wstring> xlsx_fayllar(const wstring& papka) {
    std::vector<wstring> r;
    WIN32_FIND_DATAW d;
    HANDLE h = FindFirstFileW((papka + L"\\*.xlsx").c_str(), &d);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) r.push_back(d.cFileName);
    } while (FindNextFileW(h, &d));
    FindClose(h);
    std::sort(r.begin(), r.end());
    return r;
}

struct Vazifa {
    wstring yol, xato;
    bool ok = false;
};

// Asosiy oqimda: global baza faqat shu yerda ishlatiladi
bool fayl_yasa(const wstring& yol, wstring& xato) {
    bool ok = false;
    server_amal_qulfida([&] {
        try {
            std::vector<long long> id;
            Sorov s(baza, "SELECT id FROM ombor_mahsulot WHERE faol=1 ORDER BY birlik<>'kg', kod");
            while (s.qator()) id.push_back(s.butun(0));
            ok = excel_eksport(yol + L".tmp", id, xato);
        } catch (const std::exception& e) {
            xato = W(e.what());
        }
    });
    if (ok && !MoveFileExW((yol + L".tmp").c_str(), yol.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        xato = L"Faylni ko'chirib bo'lmadi";
        ok = false;
    }
    DeleteFileW((yol + L".tmp").c_str());
    return ok;
}

bool bir_qadam(wstring& xato) {
    SHCreateDirectoryExW(nullptr, navbat_papka().c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t b[16];
    swprintf(b, 16, L"%04d-%02d-%02d", t.wYear, t.wMonth, t.wDay);
    wstring bugun = b, oxirgi_fayl = zaxira_papka() + L"\\oxirgi_sana.txt";
    string oxirgi;
    fayl_oqi(oxirgi_fayl, oxirgi);
    int vaqt = ZAXIRA_SOAT * 60 + ZAXIRA_DAQIQA;
    if (const char* sinov = getenv("XOZMAG_ZAXIRA_VAQT"))  // sinov uchun: "19:05"
        vaqt = atoi(sinov) * 60 + (strchr(sinov, ':') ? atoi(strchr(sinov, ':') + 1) : 0);
    if (t.wHour * 60 + t.wMinute >= vaqt && W(oxirgi) != bugun) {
        Vazifa v;
        v.yol = navbat_papka() + L"\\" + FAYL_BOSHI + bugun + L".xlsx";
        DWORD_PTR natija = 0;
        if (!SendMessageTimeoutW(asosiy, WM_DRIVE, 0, (LPARAM)&v, SMTO_NORMAL, 180000, &natija) || !v.ok) {
            xato = L"Excel fayl yaratilmadi: " + (v.xato.empty() ? L"oyna javob bermadi" : v.xato);
            return false;
        }
        fayl_yoz(oxirgi_fayl, U(bugun));
        jurnal(L"Yaratildi: " + v.yol);
    }
    auto navbat = xlsx_fayllar(navbat_papka());
    if (navbat.empty()) return true;
    wstring manzil = drive_papka();
    if (manzil.empty()) {
        xato = L"Google Drive diski topilmadi (Drive ilovasi o'chiq yoki akkauntga kirilmagan)";
        return false;
    }
    CreateDirectoryW(manzil.c_str(), nullptr);
    for (auto& nom : navbat) {
        wstring f = navbat_papka() + L"\\" + nom;
        if (!CopyFileW(f.c_str(), (manzil + L"\\" + nom).c_str(), FALSE)) {
            xato = L"Drive papkasiga yozib bo'lmadi (" + std::to_wstring(GetLastError()) + L"): " + manzil;
            return false;
        }
        MoveFileExW(f.c_str(), (zaxira_papka() + L"\\" + nom).c_str(), MOVEFILE_REPLACE_EXISTING);
        jurnal(L"Drive'ga yozildi: " + manzil + L"\\" + nom);
    }
    auto eski = xlsx_fayllar(zaxira_papka());
    for (size_t i = 0; i + MAHALLIY_SAQLANADI < eski.size(); ++i) DeleteFileW((zaxira_papka() + L"\\" + eski[i]).c_str());
    return true;
}

DWORD WINAPI sikl(void*) {
    ULONGLONG keyingi = 0;
    for (;;) {
        if (GetTickCount64() >= keyingi) {
            wstring xato;
            if (!bir_qadam(xato)) {
                jurnal(L"Xato: " + xato + L" — 10 daqiqadan keyin qayta urinadi");
                keyingi = GetTickCount64() + QAYTA_URINISH;
            }
        }
        Sleep(60000);
    }
}

}  // namespace

void drive_zaxira_boshla(HWND oyna) {
    asosiy = oyna;
    HANDLE h = CreateThread(nullptr, 0, sikl, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
}

bool drive_xabari(UINT m, LPARAM l) {
    if (m != WM_DRIVE) return false;
    auto* v = (Vazifa*)l;
    v->ok = fayl_yasa(v->yol, v->xato);
    return true;
}
