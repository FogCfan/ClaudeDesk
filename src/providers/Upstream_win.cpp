// Client amont Windows : WinHTTP (HTTPS natif, proxy du système, aucune dépendance).
#include "providers/Upstream.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>


#include "util/Strings.h"

namespace prov {

namespace {

struct HInternet {
    HINTERNET h = nullptr;
    HInternet() = default;
    explicit HInternet(HINTERNET x) : h(x) {}
    ~HInternet() {
        if (h) WinHttpCloseHandle(h);
    }
    HInternet(const HInternet&) = delete;
    HInternet& operator=(const HInternet&) = delete;
    explicit operator bool() const { return h != nullptr; }
};

std::string winError(const char* what) {
    DWORD e = GetLastError();
    std::string msg;
    switch (e) {
        case ERROR_WINHTTP_TIMEOUT: msg = "délai dépassé"; break;
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: msg = "nom d'hôte introuvable"; break;
        case ERROR_WINHTTP_CANNOT_CONNECT: msg = "connexion impossible"; break;
        case ERROR_WINHTTP_CONNECTION_ERROR: msg = "connexion interrompue"; break;
        case ERROR_WINHTTP_SECURE_FAILURE: msg = "échec TLS (certificat)"; break;
        case ERROR_WINHTTP_INVALID_URL: msg = "URL invalide"; break;
        case ERROR_WINHTTP_UNRECOGNIZED_SCHEME: msg = "schéma d'URL non pris en charge"; break;
        case ERROR_WINHTTP_OPERATION_CANCELLED: msg = "annulé"; break;
        default: msg = "erreur " + std::to_string(e);
    }
    return std::string(what) + " : " + msg;
}

}  // namespace

UpstreamResult upstreamFetch(const UpstreamRequest& req, const std::function<bool(const char*, size_t)>& onData) {
    UpstreamResult res;
    std::wstring wurl = util::widen(req.url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof uc;
    wchar_t host[256] = {}, path[4096] = {}, extra[2048] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 4095;
    uc.lpszExtraInfo = extra;
    uc.dwExtraInfoLength = 2047;
    if (!WinHttpCrackUrl(wurl.c_str(), 0, 0, &uc)) {
        res.error = "URL invalide : " + req.url;
        return res;
    }
    bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    HInternet session(WinHttpOpen(L"ClaudeDesk", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                  WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {  // Windows anciens : pas de proxy automatique
        session.h = WinHttpOpen(L"ClaudeDesk", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                                WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        res.error = winError("WinHttpOpen");
        return res;
    }
    WinHttpSetTimeouts(session.h, req.connectTimeoutMs, req.connectTimeoutMs, 60000, req.idleTimeoutMs);
    HInternet conn(WinHttpConnect(session.h, host, uc.nPort, 0));
    if (!conn) {
        res.error = winError("connexion");
        return res;
    }
    std::wstring object = std::wstring(path) + extra;
    HInternet request(WinHttpOpenRequest(conn.h, util::widen(req.method).c_str(), object.c_str(), nullptr,
                                         WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         https ? WINHTTP_FLAG_SECURE : 0));
    if (!request) {
        res.error = winError("requête");
        return res;
    }
    // Pas de décompression demandée : on n'envoie pas Accept-Encoding, l'amont répond en clair.
    std::wstring hdrs;
    for (auto& [k, v] : req.headers) hdrs += util::widen(k) + L": " + util::widen(v) + L"\r\n";
    if (!WinHttpSendRequest(request.h, hdrs.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdrs.c_str(),
                            hdrs.empty() ? 0 : (DWORD)-1L, (LPVOID)(req.body.empty() ? nullptr : req.body.data()),
                            (DWORD)req.body.size(), (DWORD)req.body.size(), 0)) {
        res.error = winError("envoi");
        return res;
    }
    if (!WinHttpReceiveResponse(request.h, nullptr)) {
        res.error = winError("réponse");
        return res;
    }
    DWORD status = 0, sz = sizeof status;
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                        &status, &sz, WINHTTP_NO_HEADER_INDEX);
    res.status = (int)status;
    // En-têtes bruts « Nom: valeur\r\n… »
    DWORD hsz = 0;
    WinHttpQueryHeaders(request.h, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER,
                        &hsz, WINHTTP_NO_HEADER_INDEX);
    if (hsz > 0) {
        std::wstring raw(hsz / sizeof(wchar_t), L'\0');
        if (WinHttpQueryHeaders(request.h, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &hsz,
                                WINHTTP_NO_HEADER_INDEX)) {
            for (std::string line : util::splitLines(util::narrow(raw.c_str()))) {
                size_t c = line.find(':');
                if (c == std::string::npos) continue;
                res.headers[util::toLower(util::trim(line.substr(0, c)))] = util::trim(line.substr(c + 1));
            }
        }
    }
    bool stream = onData && res.status >= 200 && res.status < 300;
    std::string buf;
    for (;;) {
        if (req.cancel && req.cancel->load()) {
            res.aborted = true;
            res.error = "annulé";
            break;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request.h, &avail)) {
            res.error = winError("lecture");
            break;
        }
        if (avail == 0) break;
        buf.resize(avail);
        DWORD got = 0;
        if (!WinHttpReadData(request.h, buf.data(), avail, &got)) {
            res.error = winError("lecture");
            break;
        }
        if (got == 0) break;
        if (stream) {
            if (!onData(buf.data(), got)) {
                res.aborted = true;
                break;
            }
        } else {
            res.body.append(buf.data(), got);
            if (res.body.size() > 64u * 1024 * 1024) {
                res.error = "réponse trop grande";
                break;
            }
        }
    }
    return res;
}

}  // namespace prov
