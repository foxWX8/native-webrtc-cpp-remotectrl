#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <shlobj.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace remote::core {

struct Point
{
    int x = 0;
    int y = 0;
    bool operator==(const Point &) const = default;
};

struct Size
{
    int width = 0;
    int height = 0;
    bool isEmpty() const noexcept { return width <= 0 || height <= 0; }
    bool operator==(const Size &) const = default;
};

struct Rect
{
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    int left() const noexcept { return x; }
    int top() const noexcept { return y; }
    bool isEmpty() const noexcept { return width <= 0 || height <= 0; }
    bool operator==(const Rect &) const = default;
};

inline std::wstring utf8ToWide(std::string_view utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()),
        out.data(), needed);
    return out;
}

inline std::string wideToUtf8(std::wstring_view wide)
{
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
        out.data(), needed, nullptr, nullptr);
    return out;
}

inline std::string trim(std::string_view text)
{
    size_t start = 0;
    while (start < text.size()
           && (text[start] == ' ' || text[start] == '\t'
               || text[start] == '\r' || text[start] == '\n')) {
        ++start;
    }
    size_t end = text.size();
    while (end > start
           && (text[end - 1] == ' ' || text[end - 1] == '\t'
               || text[end - 1] == '\r' || text[end - 1] == '\n')) {
        --end;
    }
    return std::string(text.substr(start, end - start));
}

inline std::string toLowerAscii(std::string_view text)
{
    std::string out(text);
    for (char &ch : out) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return out;
}

inline std::string toUpperAscii(std::string_view text)
{
    std::string out(text);
    for (char &ch : out) {
        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
        }
    }
    return out;
}

inline std::string getEnvUtf8(const char *name, std::string_view fallback = {})
{
    const std::wstring wName = utf8ToWide(name);
    const DWORD length = GetEnvironmentVariableW(wName.c_str(), nullptr, 0);
    if (length == 0) {
        return std::string(fallback);
    }
    std::wstring buffer(length, L'\0');
    const DWORD written =
        GetEnvironmentVariableW(wName.c_str(), buffer.data(), length);
    if (written == 0) {
        return std::string(fallback);
    }
    buffer.resize(written);
    return wideToUtf8(buffer);
}

inline int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

inline std::string formatLocalTime(const char *fmt)
{
    const std::time_t now = std::time(nullptr);
    std::tm localTm{};
    localtime_s(&localTm, &now);
    char buf[64]{};
    std::strftime(buf, sizeof(buf), fmt, &localTm);
    return std::string(buf);
}

inline std::string generateUuid()
{
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) {
        return std::to_string(nowMs());
    }
    char buf[40]{};
    std::snprintf(
        buf, sizeof(buf),
        "%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x",
        static_cast<unsigned long>(guid.Data1),
        guid.Data2, guid.Data3,
        guid.Data4[0], guid.Data4[1], guid.Data4[2], guid.Data4[3],
        guid.Data4[4], guid.Data4[5], guid.Data4[6], guid.Data4[7]);
    return std::string(buf);
}

inline std::string machineIdSeed()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Cryptography",
            0, KEY_READ | KEY_WOW64_64KEY, &key)
        == ERROR_SUCCESS) {
        wchar_t buf[128]{};
        DWORD size = sizeof(buf);
        DWORD type = 0;
        const LSTATUS status = RegQueryValueExW(
            key, L"MachineGuid", nullptr, &type,
            reinterpret_cast<LPBYTE>(buf), &size);
        RegCloseKey(key);
        if (status == ERROR_SUCCESS && type == REG_SZ) {
            std::string id = wideToUtf8(buf);
            id.erase(std::remove(id.begin(), id.end(), '-'), id.end());
            if (id.size() >= 9) {
                return toUpperAscii(id);
            }
        }
    }
    std::string fallback = generateUuid();
    fallback.erase(std::remove(fallback.begin(), fallback.end(), '-'), fallback.end());
    return toUpperAscii(fallback);
}

inline std::string hmacSha256Hex(
    std::string_view key, std::string_view payload)
{
    if (key.empty()) {
        return {};
    }
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::string result;

    if (BCryptOpenAlgorithmProvider(
            &alg, BCRYPT_SHA256_ALGORITHM, nullptr,
            BCRYPT_ALG_HANDLE_HMAC_FLAG)
        == 0) {
        if (BCryptCreateHash(
                alg, &hash, nullptr, 0,
                reinterpret_cast<PUCHAR>(const_cast<char *>(key.data())),
                static_cast<ULONG>(key.size()), 0)
            == 0) {
            if (BCryptHashData(
                    hash,
                    reinterpret_cast<PUCHAR>(const_cast<char *>(payload.data())),
                    static_cast<ULONG>(payload.size()), 0)
                == 0) {
                unsigned char digest[32]{};
                if (BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    result.reserve(64);
                    for (unsigned char byte : digest) {
                        result.push_back(kHex[(byte >> 4) & 0x0F]);
                        result.push_back(kHex[byte & 0x0F]);
                    }
                }
            }
            BCryptDestroyHash(hash);
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return result;
}

inline std::string base64Encode(const uint8_t *data, size_t size)
{
    static constexpr char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((size + 2) / 3) * 4);
    for (size_t i = 0; i < size; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1 < size) ? data[i + 1] : 0;
        const uint32_t b2 = (i + 2 < size) ? data[i + 2] : 0;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTable[(triple >> 18) & 0x3F]);
        out.push_back(kTable[(triple >> 12) & 0x3F]);
        out.push_back((i + 1 < size) ? kTable[(triple >> 6) & 0x3F] : '=');
        out.push_back((i + 2 < size) ? kTable[triple & 0x3F] : '=');
    }
    return out;
}

inline std::optional<std::vector<uint8_t>> base64Decode(std::string_view input)
{
    if (input.size() % 4 != 0) {
        return std::nullopt;
    }
    auto decodeChar = [](char ch) -> int {
        if (ch >= 'A' && ch <= 'Z') return ch - 'A';
        if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
        if (ch >= '0' && ch <= '9') return ch - '0' + 52;
        if (ch == '+') return 62;
        if (ch == '/') return 63;
        return -1;
    };

    std::vector<uint8_t> out;
    out.reserve((input.size() / 4) * 3);
    for (size_t i = 0; i < input.size(); i += 4) {
        const int v0 = decodeChar(input[i]);
        const int v1 = decodeChar(input[i + 1]);
        const bool pad2 = input[i + 2] == '=';
        const bool pad3 = input[i + 3] == '=';
        const int v2 = pad2 ? 0 : decodeChar(input[i + 2]);
        const int v3 = pad3 ? 0 : decodeChar(input[i + 3]);
        if (v0 < 0 || v1 < 0 || v2 < 0 || v3 < 0 || (pad2 && !pad3)) {
            return std::nullopt;
        }
        const uint32_t triple =
            (static_cast<uint32_t>(v0) << 18)
            | (static_cast<uint32_t>(v1) << 12)
            | (static_cast<uint32_t>(v2) << 6)
            | static_cast<uint32_t>(v3);
        out.push_back(static_cast<uint8_t>((triple >> 16) & 0xFF));
        if (!pad2) {
            out.push_back(static_cast<uint8_t>((triple >> 8) & 0xFF));
        }
        if (!pad3) {
            out.push_back(static_cast<uint8_t>(triple & 0xFF));
        }
    }
    return out;
}

inline std::filesystem::path knownFolderPath(REFKNOWNFOLDERID folderId)
{
    PWSTR rawPath = nullptr;
    std::filesystem::path result;
    if (SUCCEEDED(SHGetKnownFolderPath(folderId, 0, nullptr, &rawPath))
        && rawPath) {
        result = std::filesystem::path(rawPath);
        CoTaskMemFree(rawPath);
    }
    return result;
}

inline bool systemPrefersDarkMode()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0, KEY_READ, &key)
        == ERROR_SUCCESS) {
        DWORD lightTheme = 1;
        DWORD size = sizeof(lightTheme);
        DWORD type = 0;
        const LSTATUS status = RegQueryValueExW(
            key, L"AppsUseLightTheme", nullptr, &type,
            reinterpret_cast<LPBYTE>(&lightTheme), &size);
        RegCloseKey(key);
        if (status == ERROR_SUCCESS && type == REG_DWORD) {
            return lightTheme == 0;
        }
    }
    return false;
}

class ConfigStore final
{
public:
    ConfigStore()
    {
        auto appData = knownFolderPath(FOLDERID_RoamingAppData);
        if (appData.empty()) {
            appData = std::filesystem::current_path();
        }
        configPath_ = appData / L"RemoteCtrl" / L"config_v2.json";
        load();
    }

    nlohmann::json getJson(
        const std::string &key, nlohmann::json fallback = nullptr) const
    {
        if (data_.contains(key)) {
            return data_[key];
        }
        return fallback;
    }

    void setJson(const std::string &key, nlohmann::json value)
    {
        data_[key] = std::move(value);
        save();
    }

    std::string getString(
        const std::string &key, const std::string &fallback = {}) const
    {
        if (data_.contains(key) && data_[key].is_string()) {
            return data_[key].get<std::string>();
        }
        return fallback;
    }

    int getInt(const std::string &key, int fallback = 0) const
    {
        if (data_.contains(key) && data_[key].is_number_integer()) {
            return data_[key].get<int>();
        }
        return fallback;
    }

    bool getBool(const std::string &key, bool fallback = false) const
    {
        if (data_.contains(key) && data_[key].is_boolean()) {
            return data_[key].get<bool>();
        }
        return fallback;
    }

    void setString(const std::string &key, const std::string &value)
    {
        data_[key] = value;
        save();
    }

    void setInt(const std::string &key, int value)
    {
        data_[key] = value;
        save();
    }

    void setBool(const std::string &key, bool value)
    {
        data_[key] = value;
        save();
    }

private:
    void load()
    {
        std::ifstream file(configPath_, std::ios::binary);
        if (!file.is_open()) {
            data_ = nlohmann::json::object();
            return;
        }
        try {
            file >> data_;
            if (!data_.is_object()) {
                data_ = nlohmann::json::object();
            }
        } catch (...) {
            data_ = nlohmann::json::object();
        }
    }

    void save() const
    {
        std::error_code ec;
        std::filesystem::create_directories(configPath_.parent_path(), ec);
        const auto tmpPath = configPath_.wstring() + L".tmp";
        {
            std::ofstream file(tmpPath, std::ios::binary | std::ios::trunc);
            if (!file.is_open()) {
                return;
            }
            try {
                file << data_.dump(
                    2, ' ', false, nlohmann::json::error_handler_t::replace);
            } catch (...) {
                return;
            }
        }
        MoveFileExW(
            tmpPath.c_str(), configPath_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }

    std::filesystem::path configPath_;
    nlohmann::json data_ = nlohmann::json::object();
};

} // namespace remote::core
