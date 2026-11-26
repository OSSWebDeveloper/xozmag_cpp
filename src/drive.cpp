// Har kuni 20:00 da ombor .xlsx faylini Google Drive'ga yuklaydi (saytdagi config/drive_zaxira.py).
// Faqat server rejimida ishlaydi. Sozlash — shu yerdagi konstantalar va bir martalik
// `python asboblar\google_ulash.py client_secret.json %LOCALAPPDATA%\Xozmag\google_drive.json`.
// google_drive.json da Drive'ga kirish kaliti turadi — omborga (git) qo'shilmaydi.
//
// Fayl avval <ma'lumot>\drive_zaxira\navbat\ ga yoziladi, yuklangach bir papka yuqoriga ko'chadi.
// Internet bo'lmasa har 10 daqiqada qayta urinadi; server 20:00 dan keyin yoqilsa o'sha kunning
// zaxirasi darhol olinadi.
#include <shlobj.h>
#include <winhttp.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <functional>

#include "aloqa.h"
#include "db.h"
#include "excel.h"
#include "ilova.h"

namespace {

constexpr int ZAXIRA_SOAT = 20, ZAXIRA_DAQIQA = 0;
const wchar_t* const DRIVE_PAPKA = L"Xozmag zaxira";
const wchar_t* const FAYL_BOSHI = L"Xozmag exe ombor ";
constexpr size_t MAHALLIY_SAQLANADI = 30;
constexpr ULONGLONG QAYTA_URINISH = 10 * 60 * 1000;
constexpr UINT WM_DRIVE = WM_APP + 41;

HWND asosiy = nullptr;

struct Sozlama {
    string client_id, client_secret, refresh_token;
    wstring papka;
};

wstring zaxira_papka() { return malumot_papka() + L"\\drive_zaxira"; }
wstring navbat_papka() { return zaxira_papka() + L"\\navbat"; }

bool fayl_oqi(const wstring& yol, string& r) {
    HANDLE h = CreateFileW(yol.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER n;
    bool ok = GetFileSizeEx(h, &n) && n.QuadPart < (1LL << 30);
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

// Google javoblaridan matn qiymati: "kalit": "qiymat"
string json_matn(const string& s, const string& kalit) {
    size_t i = s.find("\"" + kalit + "\"");
    if (i == string::npos) return "";
    i = s.find_first_not_of(" \t\r\n", s.find(':', i) + 1);
    if (i == string::npos || s[i] != '"') return "";
    string r;
    for (++i; i < s.size() && s[i] != '"'; ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char c = s[++i];
            r += c == 'n' ? '\n' : c == 't' ? '\t' : c;
        } else {
            r += s[i];
        }
    }
    return r;
}

string json_qochir(const string& s) {
    string r;
    for (char c : s) {
        if (c == '"' || c == '\\') r += '\\';
        r += c;
    }
    return r;
}

string url_kod(const string& s) {
    static const char* H = "0123456789ABCDEF";
    string r;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') r += (char)c;
        else { r += '%'; r += H[c >> 4]; r += H[c & 15]; }
    }
    return r;
}

bool https(const wchar_t* usul, const wchar_t* xost, const string& yol, const wstring& sarlavha, const string& tana,
           string& javob, wstring& xato) {
    bool ok = false;
    HINTERNET s = WinHttpOpen(L"Xozmag", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, xost, INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
    HINTERNET r = c ? WinHttpOpenRequest(c, usul, W(yol).c_str(), nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                    : nullptr;
    DWORD holat = 0, n = sizeof holat;
    if (r) WinHttpSetTimeouts(r, 30000, 30000, 120000, 120000);
    if (r && WinHttpSendRequest(r, sarlavha.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : sarlavha.c_str(), (DWORD)-1,
                                (LPVOID)tana.data(), (DWORD)tana.size(), (DWORD)tana.size(), 0) &&
        WinHttpReceiveResponse(r, nullptr) &&
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &holat, &n, WINHTTP_NO_HEADER_INDEX)) {
        javob.clear();
        DWORD bor = 0;
        while (WinHttpQueryDataAvailable(r, &bor) && bor) {
            string b(bor, '\0');
            DWORD o = 0;
            if (!WinHttpReadData(r, b.data(), bor, &o)) break;
            javob.append(b.data(), o);
        }
        ok = holat >= 200 && holat < 300;
        if (!ok) xato = L"Google " + std::to_wstring(holat) + L": " + W(javob.substr(0, 300));
    } else {
        xato = L"Internetga ulanib bo'lmadi (" + std::to_wstring(GetLastError()) + L")";
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}

bool sozlama_ol(Sozlama& z) {
    string s;
    if (!fayl_oqi(malumot_papka() + L"\\google_drive.json", s)) return false;
    z.client_id = json_matn(s, "client_id");
    z.client_secret = json_matn(s, "client_secret");
    z.refresh_token = json_matn(s, "refresh_token");
    z.papka = W(json_matn(s, "papka"));
    if (z.papka.empty()) z.papka = DRIVE_PAPKA;
    return !z.client_id.empty() && !z.client_secret.empty() && !z.refresh_token.empty();
}

bool yukla(const wstring& fayl, const wstring& nom, const Sozlama& z, wstring& xato) {
    string j;
    if (!https(L"POST", L"oauth2.googleapis.com", "/token", L"Content-Type: application/x-www-form-urlencoded",
               "client_id=" + url_kod(z.client_id) + "&client_secret=" + url_kod(z.client_secret) +
                   "&refresh_token=" + url_kod(z.refresh_token) + "&grant_type=refresh_token",
               j, xato))
        return false;
    wstring auth = L"Authorization: Bearer " + W(json_matn(j, "access_token"));

    string papka = U(z.papka), q;
    for (char c : papka) q += c == '\'' ? string("\\'") : string(1, c);
    q = "name = '" + q + "' and mimeType = 'application/vnd.google-apps.folder' and trashed = false";
    if (!https(L"GET", L"www.googleapis.com", "/drive/v3/files?q=" + url_kod(q) + "&fields=files(id)", auth, "", j,
               xato))
        return false;
    string papka_id = json_matn(j, "id");
    if (papka_id.empty()) {
        if (!https(L"POST", L"www.googleapis.com", "/drive/v3/files", auth + L"\r\nContent-Type: application/json",
                   "{\"name\":\"" + json_qochir(papka) + "\",\"mimeType\":\"application/vnd.google-apps.folder\"}", j,
                   xato))
            return false;
        papka_id = json_matn(j, "id");
    }

    string mazmun;
    if (!fayl_oqi(fayl, mazmun)) {
        xato = L"Faylni o'qib bo'lmadi: " + fayl;
        return false;
    }
    const string ch = "xozmag_zaxira_chegara_7f3a9c";
    string tana = "--" + ch + "\r\nContent-Type: application/json; charset=UTF-8\r\n\r\n{\"name\":\"" +
                  json_qochir(U(nom)) + "\",\"parents\":[\"" + papka_id + "\"]}\r\n--" + ch +
                  "\r\nContent-Type: application/vnd.openxmlformats-officedocument.spreadsheetml.sheet\r\n\r\n" +
                  mazmun + "\r\n--" + ch + "--\r\n";
    return https(L"POST", L"www.googleapis.com", "/upload/drive/v3/files?uploadType=multipart&fields=id",
                 auth + L"\r\nContent-Type: multipart/related; boundary=" + W(ch), tana, j, xato);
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
    Sozlama z;
    if (!sozlama_ol(z)) return true;  // ulanmagan — zaxira o'chiq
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
    for (auto& nom : xlsx_fayllar(navbat_papka())) {
        if (!yukla(navbat_papka() + L"\\" + nom, nom, z, xato)) return false;
        MoveFileExW((navbat_papka() + L"\\" + nom).c_str(), (zaxira_papka() + L"\\" + nom).c_str(),
                    MOVEFILE_REPLACE_EXISTING);
        jurnal(L"Drive'ga yuklandi: " + nom);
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
