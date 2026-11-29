#include "claude/ChildEnv.h"

#include <cstdlib>
#include <mutex>

#include "util/Paths.h"
#include "util/Strings.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace claude {

namespace {
std::mutex gEnvMutex;
std::vector<EnvOverride> gEnv;

bool sameName(std::string_view a, std::string_view b, bool caseInsensitive) {
    return caseInsensitive ? util::toLower(a) == util::toLower(b) : a == b;
}
}  // namespace

void setChildEnvironment(std::vector<EnvOverride> overrides) {
    std::lock_guard lock(gEnvMutex);
    gEnv = std::move(overrides);
}

std::vector<EnvOverride> childEnvironment() {
    std::lock_guard lock(gEnvMutex);
    return gEnv;
}

std::vector<std::string> applyEnvOverrides(const std::vector<std::string>& env, const std::vector<EnvOverride>& overrides,
                                           bool caseInsensitive) {
    std::vector<std::string> out;
    out.reserve(env.size() + overrides.size());
    std::vector<bool> used(overrides.size(), false);
    for (const std::string& e : env) {
        // Windows garde des entrées « =C:=C:\… » (dossier courant par lecteur) : le nom commence après le 1er caractère.
        size_t eq = e.find('=', 1);
        std::string_view name = eq == std::string::npos ? std::string_view(e) : std::string_view(e).substr(0, eq);
        bool replaced = false;
        for (size_t i = 0; i < overrides.size(); ++i) {
            if (!sameName(name, overrides[i].name, caseInsensitive)) continue;
            if (!used[i] && overrides[i].value) out.push_back(overrides[i].name + "=" + *overrides[i].value);
            used[i] = true;
            replaced = true;
            break;
        }
        if (!replaced) out.push_back(e);
    }
    for (size_t i = 0; i < overrides.size(); ++i)
        if (!used[i] && overrides[i].value) out.push_back(overrides[i].name + "=" + *overrides[i].value);
    return out;
}

// --- Facturation --------------------------------------------------------------------------------------------------

const char* authModeId(AuthMode m) {
    switch (m) {
        case AuthMode::Subscription: return "subscription";
        case AuthMode::ApiKey: return "api_key";
        default: return "auto";
    }
}

AuthMode authModeFromId(const std::string& id) {
    if (id == "subscription") return AuthMode::Subscription;
    if (id == "api_key") return AuthMode::ApiKey;
    return AuthMode::Auto;
}

const char* authModeLabel(AuthMode m) {
    switch (m) {
        case AuthMode::Subscription: return "Abonnement";
        case AuthMode::ApiKey: return "Clé API";
        default: return "Automatique";
    }
}

std::vector<EnvOverride> authEnvironment(AuthMode m, const std::string& storedKey) {
    switch (m) {
        case AuthMode::Subscription:
            // ANTHROPIC_AUTH_TOKEN (passerelle / proxy) passe aussi avant l'abonnement. CLAUDE_CODE_OAUTH_TOKEN
            // (« claude setup-token ») est un jeton d'abonnement : on le garde.
            return {{"ANTHROPIC_API_KEY", std::nullopt}, {"ANTHROPIC_AUTH_TOKEN", std::nullopt}};
        case AuthMode::ApiKey:
            if (storedKey.empty()) return {};  // clé de l'environnement
            return {{"ANTHROPIC_API_KEY", storedKey}, {"ANTHROPIC_AUTH_TOKEN", std::nullopt}};
        default: return {};
    }
}

std::string inheritedApiKey() {
#ifdef _WIN32
    const wchar_t* v = _wgetenv(L"ANTHROPIC_API_KEY");
    return v ? util::trim(util::narrow(v)) : std::string();
#else
    const char* v = std::getenv("ANTHROPIC_API_KEY");
    return v ? util::trim(v) : std::string();
#endif
}

std::string maskApiKey(const std::string& key) {
    if (key.size() <= 12) return std::string(key.size(), '*');
    size_t head = util::startsWith(key, "sk-ant-api03-") ? 13 : util::startsWith(key, "sk-ant-") ? 7 : 4;
    return key.substr(0, head) + "…" + key.substr(key.size() - 4);
}

bool plausibleApiKey(const std::string& key) {
    if (key.size() < 20) return false;
    for (char c : key)
        if ((unsigned char)c <= ' ' || (unsigned char)c >= 0x7f) return false;
    return true;
}

bool saveApiKey(const std::string& path, const std::string& key, std::string* error) {
    fs::path p = util::pathFromUtf8(path);
    std::error_code ec;
    if (key.empty()) {
        fs::remove(p, ec);
        return true;
    }
#ifdef _WIN32
    DATA_BLOB in{(DWORD)key.size(), (BYTE*)key.data()}, out{};
    if (!CryptProtectData(&in, L"ClaudeDesk API key", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        if (error) *error = "chiffrement impossible (erreur Windows " + std::to_string(GetLastError()) + ")";
        return false;
    }
    std::string blob((const char*)out.pbData, out.cbData);
    LocalFree(out.pbData);
    if (!util::writeFileAtomic(p, blob)) {
        if (error) *error = "écriture impossible : " + path;
        return false;
    }
#else
    // Créé directement en 0600 : la clé n'est jamais lisible par les autres comptes, même un instant.
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, S_IRUSR | S_IWUSR);
    if (fd < 0) {
        if (error) *error = "écriture impossible : " + path;
        return false;
    }
    ::fchmod(fd, S_IRUSR | S_IWUSR);
    bool ok = ::write(fd, key.data(), key.size()) == (ssize_t)key.size();
    ::close(fd);
    if (!ok) {
        if (error) *error = "écriture impossible : " + path;
        return false;
    }
#endif
    return true;
}

std::string loadApiKey(const std::string& path) {
    std::string data;
    if (!util::readFile(util::pathFromUtf8(path), data) || data.empty()) return {};
#ifdef _WIN32
    DATA_BLOB in{(DWORD)data.size(), (BYTE*)data.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string key((const char*)out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return key;
#else
    return util::trim(data);
#endif
}

}  // namespace claude
