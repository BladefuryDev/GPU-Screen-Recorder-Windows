#include "updater.h"
#include "util.h"
#include "version.h"

#include <winhttp.h>
#include <vector>
#include <cstdio>
#include <algorithm>
#include <memory>

#pragma comment(lib, "winhttp.lib")

namespace gsr {

static const wchar_t *kUserAgent = L"GSR-Windows-Updater/" GSR_VERSION_WSTR;

// Changelog limits: enough to see what changed, small enough for a dialog.
static constexpr int kMaxChanges = 12;      // commit lines kept
static constexpr int kMaxFiles = 40;        // files listed
static constexpr int kPatchLines = 60;      // diff lines kept per file
static constexpr size_t kPatchBytes = 6000; // ... and at most this many bytes

bool update_check_configured() {
    return GSR_UPDATE_REPO[0] != '\0';
}

int compare_versions(const std::string &a, const std::string &b) {
    size_t i = 0, j = 0;
    while(i < a.size() || j < b.size()) {
        long x = 0, y = 0;
        while(i < a.size() && a[i] != '.') { if(isdigit((unsigned char)a[i])) x = x * 10 + (a[i] - '0'); ++i; }
        while(j < b.size() && b[j] != '.') { if(isdigit((unsigned char)b[j])) y = y * 10 + (b[j] - '0'); ++j; }
        if(x != y)
            return x < y ? -1 : 1;
        ++i; ++j;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// HTTPS with WinHTTP (follows GitHub's redirects to its download host)
// ---------------------------------------------------------------------------

static bool http_get(const std::wstring &url, std::string *body, HANDLE out_file, std::string *error) {
    URL_COMPONENTS uc = { sizeof(uc) };
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    if(!WinHttpCrackUrl(url.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        *error = "bad URL";
        return false;
    }

    HINTERNET session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connect = session ? WinHttpConnect(session, host, uc.nPort, 0) : nullptr;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    bool ok = false;
    if(request) {
        WinHttpSetTimeouts(request, 10000, 10000, 15000, 60000);
        const wchar_t *headers = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
        if(WinHttpSendRequest(request, headers, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr)) {
            DWORD status = 0, size = sizeof(status);
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
            if(status == 200) {
                ok = true;
                std::vector<char> buffer(64 * 1024);
                for(;;) {
                    DWORD got = 0;
                    if(!WinHttpReadData(request, buffer.data(), (DWORD)buffer.size(), &got)) { ok = false; *error = "download interrupted"; break; }
                    if(got == 0)
                        break;
                    if(body)
                        body->append(buffer.data(), got);
                    if(out_file) {
                        DWORD written = 0;
                        if(!WriteFile(out_file, buffer.data(), got, &written, nullptr) || written != got) { ok = false; *error = "couldn't write the download"; break; }
                    }
                }
            } else {
                *error = status == 404 ? "no release published yet" : "GitHub answered HTTP " + std::to_string(status);
            }
        } else {
            *error = "no connection (error " + std::to_string(GetLastError()) + ")";
        }
    } else {
        *error = "couldn't start the request";
    }
    if(request) WinHttpCloseHandle(request);
    if(connect) WinHttpCloseHandle(connect);
    if(session) WinHttpCloseHandle(session);
    return ok;
}

// ---------------------------------------------------------------------------
// Small JSON reader: enough for GitHub's release and compare replies.
// ---------------------------------------------------------------------------

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0;
    std::string text;
    std::vector<Json> items;                         // Array
    std::vector<std::pair<std::string, Json>> keys;  // Object

    // Member |key| (a null value when missing or not an object).
    const Json &operator[](const char *key) const {
        static const Json null;
        if(type == Object)
            for(const auto &kv : keys)
                if(kv.first == key)
                    return kv.second;
        return null;
    }
    const std::string &str() const { return text; }
    long long integer() const { return type == Number ? (long long)number : 0; }
};

class JsonParser {
public:
    JsonParser(const std::string &s) : p_(s.data()), end_(s.data() + s.size()) {}
    bool parse(Json &out) { return value(out, 0) && (skip(), p_ == end_); }

private:
    void skip() { while(p_ < end_ && (*p_ == ' ' || *p_ == '\t' || *p_ == '\r' || *p_ == '\n')) ++p_; }
    bool literal(const char *word) {
        const size_t n = strlen(word);
        if((size_t)(end_ - p_) < n || memcmp(p_, word, n) != 0)
            return false;
        p_ += n;
        return true;
    }
    static void put_utf8(std::string &out, unsigned cp) {
        if(cp < 0x80) out += (char)cp;
        else if(cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if(cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        else { out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
    }
    bool hex4(unsigned &cp) {
        if(end_ - p_ < 4)
            return false;
        cp = 0;
        for(int i = 0; i < 4; ++i) {
            const char c = *p_++;
            cp <<= 4;
            if(c >= '0' && c <= '9') cp |= c - '0';
            else if(c >= 'a' && c <= 'f') cp |= c - 'a' + 10;
            else if(c >= 'A' && c <= 'F') cp |= c - 'A' + 10;
            else return false;
        }
        return true;
    }
    bool string(std::string &out) {
        ++p_; // opening quote
        while(p_ < end_ && *p_ != '"') {
            if(*p_ != '\\') { out += *p_++; continue; }
            if(++p_ >= end_)
                return false;
            const char e = *p_++;
            switch(e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    unsigned cp = 0;
                    if(!hex4(cp))
                        return false;
                    if(cp >= 0xD800 && cp < 0xDC00 && end_ - p_ >= 6 && p_[0] == '\\' && p_[1] == 'u') {
                        p_ += 2;
                        unsigned lo = 0;
                        if(!hex4(lo))
                            return false;
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    }
                    put_utf8(out, cp);
                    break;
                }
                default: out += e; // \" \\ \/
            }
        }
        if(p_ >= end_)
            return false;
        ++p_; // closing quote
        return true;
    }
    bool value(Json &out, int depth) {
        if(depth > 64)
            return false;
        skip();
        if(p_ >= end_)
            return false;
        switch(*p_) {
            case '{':
                out.type = Json::Object;
                ++p_; skip();
                if(p_ < end_ && *p_ == '}') { ++p_; return true; }
                for(;;) {
                    skip();
                    if(p_ >= end_ || *p_ != '"')
                        return false;
                    std::string key;
                    if(!string(key))
                        return false;
                    skip();
                    if(p_ >= end_ || *p_++ != ':')
                        return false;
                    out.keys.emplace_back(std::move(key), Json());
                    if(!value(out.keys.back().second, depth + 1))
                        return false;
                    skip();
                    if(p_ < end_ && *p_ == ',') { ++p_; continue; }
                    if(p_ < end_ && *p_ == '}') { ++p_; return true; }
                    return false;
                }
            case '[':
                out.type = Json::Array;
                ++p_; skip();
                if(p_ < end_ && *p_ == ']') { ++p_; return true; }
                for(;;) {
                    out.items.emplace_back();
                    if(!value(out.items.back(), depth + 1))
                        return false;
                    skip();
                    if(p_ < end_ && *p_ == ',') { ++p_; continue; }
                    if(p_ < end_ && *p_ == ']') { ++p_; return true; }
                    return false;
                }
            case '"':
                out.type = Json::String;
                return string(out.text);
            case 't': out.type = Json::Bool; out.boolean = true; return literal("true");
            case 'f': out.type = Json::Bool; return literal("false");
            case 'n': return literal("null");
            default: {
                char *num_end = nullptr;
                const std::string chunk(p_, std::min<size_t>(end_ - p_, 64));
                out.number = strtod(chunk.c_str(), &num_end);
                if(num_end == chunk.c_str())
                    return false;
                out.type = Json::Number;
                p_ += num_end - chunk.c_str();
                return true;
            }
        }
    }

    const char *p_;
    const char *end_;
};

static bool parse_json(const std::string &text, Json &out) {
    return JsonParser(text).parse(out);
}

// ---------------------------------------------------------------------------
// Release check and changelog
// ---------------------------------------------------------------------------

// Release notes as plain text for the dialog: markdown marks dropped, the first
// 8 lines / 600 characters.
static std::string plain_notes(const std::string &markdown) {
    std::string out;
    int lines = 0;
    size_t start = 0;
    while(start < markdown.size() && lines < 8) {
        size_t end = markdown.find('\n', start);
        if(end == std::string::npos)
            end = markdown.size();
        std::string line = markdown.substr(start, end - start);
        start = end + 1;
        if(!line.empty() && line.back() == '\r')
            line.pop_back();
        while(!line.empty() && line[0] == '#')
            line.erase(0, 1);
        line.erase(std::remove(line.begin(), line.end(), '`'), line.end());
        if(line.find_first_not_of(' ') == std::string::npos)
            continue;
        out += (out.empty() ? "" : "\n") + line.substr(line.find_first_not_of(' '));
        ++lines;
    }
    if(start < markdown.size() || out.size() > 600)
        out = out.substr(0, std::min<size_t>(out.size(), 600)) + "\n...";
    return out;
}

// What changed between this version's tag and |info.version|'s: commit lines and
// files with the start of each diff. Leaves |info| as it is when GitHub can't
// compare them (this version has no tag, say).
static void fetch_changelog(UpdateInfo &info, const std::string &from_version, const std::string &repo) {
    std::string body, error;
    const std::wstring url = L"https://api.github.com/repos/" + to_wide(repo) +
                             L"/compare/v" + to_wide(from_version) + L"...v" + to_wide(info.version);
    if(!http_get(url, &body, nullptr, &error)) {
        GSR_INFO("update: no changelog from %s to %s (%s)", from_version.c_str(), info.version.c_str(), error.c_str());
        return;
    }
    Json root;
    if(!parse_json(body, root) || root.type != Json::Object) {
        GSR_INFO("update: couldn't read the changelog");
        return;
    }
    if(root["html_url"].str().rfind("https://github.com/", 0) == 0)
        info.compare_url = root["html_url"].str();

    // Commit subjects (first line), newest first (GitHub lists oldest first);
    // merges and repeats left out.
    const auto &commits = root["commits"].items;
    for(auto it = commits.rbegin(); it != commits.rend(); ++it) {
        const Json &c = *it;
        if(c["parents"].items.size() > 1)
            continue;
        std::string subject = c["commit"]["message"].str();
        subject = subject.substr(0, subject.find('\n'));
        while(!subject.empty() && (subject.back() == '\r' || subject.back() == ' '))
            subject.pop_back();
        if(subject.empty() || std::find(info.changes.begin(), info.changes.end(), subject) != info.changes.end())
            continue;
        if((int)info.changes.size() < kMaxChanges)
            info.changes.push_back(subject);
        else
            ++info.more_changes;
    }

    // Files, each with the start of its diff.
    for(const Json &f : root["files"].items) {
        if((int)info.files.size() >= kMaxFiles) {
            ++info.more_files;
            continue;
        }
        ChangedFile file;
        file.name = f["filename"].str();
        file.status = f["status"].str();
        file.additions = (int)f["additions"].integer();
        file.deletions = (int)f["deletions"].integer();
        const std::string &patch = f["patch"].str();
        size_t cut = 0;
        for(int line = 0; line < kPatchLines && cut != std::string::npos; ++line)
            cut = patch.find('\n', cut ? cut + 1 : 0);
        if(cut == std::string::npos)
            cut = patch.size();
        if(cut > kPatchBytes) {
            cut = patch.rfind('\n', kPatchBytes);
            if(cut == std::string::npos)
                cut = kPatchBytes;
        }
        file.patch = patch.substr(0, cut);
        file.patch_cut = cut < patch.size();
        info.files.push_back(std::move(file));
    }
    GSR_INFO("update: changelog %s -> %s: %zu commit(s), %zu file(s)", from_version.c_str(), info.version.c_str(),
             info.changes.size() + info.more_changes, info.files.size() + info.more_files);
}

UpdateInfo check_for_update() {
    return check_for_update_from(GSR_UPDATE_REPO, GSR_VERSION_STR);
}

UpdateInfo check_for_update_from(const std::string &repo, const std::string &current) {
    UpdateInfo info;
    if(repo.empty()) {
        info.error = "no update source configured in this build";
        return info;
    }
    std::string body;
    const std::wstring url = L"https://api.github.com/repos/" + to_wide(repo) + L"/releases/latest";
    if(!http_get(url, &body, nullptr, &info.error))
        return info;
    Json release;
    if(!parse_json(body, release) || release.type != Json::Object) {
        info.error = "couldn't read the latest release";
        return info;
    }

    std::string tag = release["tag_name"].str();
    if(!tag.empty() && (tag[0] == 'v' || tag[0] == 'V'))
        tag.erase(0, 1);
    info.version = tag;
    info.page_url = release["html_url"].str();
    info.notes = plain_notes(release["body"].str());

    // The installer asset: the first .exe among the release's assets.
    for(const Json &asset : release["assets"].items) {
        const std::string &asset_url = asset["browser_download_url"].str();
        if(asset_url.size() > 4 && _stricmp(asset_url.c_str() + asset_url.size() - 4, ".exe") == 0) {
            info.installer_url = asset_url;
            info.installer_size = (uint64_t)asset["size"].integer();
            break;
        }
    }

    // Only tags shaped like v1.2.3 count; anything else is not one of our releases.
    const bool well_formed = !info.version.empty() && isdigit((unsigned char)info.version[0]) &&
                             info.version.find_first_not_of("0123456789.") == std::string::npos;
    if(!well_formed) {
        info.error = info.version.empty() ? "couldn't read the latest release" : "latest release tag '" + info.version + "' isn't a version";
        return info;
    }
    info.available = compare_versions(info.version, current) > 0 && !info.installer_url.empty();
    GSR_INFO("update check: latest release %s, this is %s%s", info.version.c_str(), current.c_str(), info.available ? " (update available)" : "");
    if(info.available)
        fetch_changelog(info, current, repo);
    return info;
}

std::wstring download_installer(const UpdateInfo &info, std::string *error) {
    wchar_t temp[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    const std::wstring path = std::wstring(temp) + L"GPU-Screen-Recorder-Setup-" + to_wide(info.version) + L".exe";
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if(file == INVALID_HANDLE_VALUE) {
        *error = "couldn't create the download file";
        return L"";
    }
    const bool ok = http_get(to_wide(info.installer_url), nullptr, file, error);
    LARGE_INTEGER size = {};
    GetFileSizeEx(file, &size);
    CloseHandle(file);
    if(ok && info.installer_size && (uint64_t)size.QuadPart != info.installer_size) {
        *error = "the download is incomplete";
        DeleteFileW(path.c_str());
        return L"";
    }
    if(!ok) {
        DeleteFileW(path.c_str());
        return L"";
    }
    GSR_INFO("update: downloaded %s (%lld bytes)", to_utf8(path).c_str(), (long long)size.QuadPart);
    return path;
}

} // namespace gsr
