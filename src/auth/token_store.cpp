#include "token_store.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>

#include <nlohmann/json.hpp>

#include "../util/json_safe.h"
#include "../util/secure_zero.h"

namespace auth {

std::string accountsPath(const std::string& dir) { return dir + "/accounts.json"; }
std::string tokenFilePath(const std::string& dir) { return dir + "/token.txt"; }

static bool readAll(const std::string& path, std::string& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[1024];
    size_t n;
    out.clear();
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && out.size() < (1u << 20)) out.append(buf, n);
    dcu::secureZero(buf, sizeof(buf));
    fclose(f);
    return true;
}

std::string serializeAccounts(const Accounts& a) {
    using djson::Json;
    Json root = Json::object();
    Json list = Json::array();
    for (const Account& acc : a.list) {
        Json o = Json::object();
        o["name"] = acc.name;
        o["token"] = acc.token;
        list.push_back(std::move(o));
    }
    root["accounts"] = std::move(list);
    root["last"] = a.last;
    std::string text = root.dump(2, ' ', false, Json::error_handler_t::replace);
    djson::wipe(root);
    return text;
}

bool parseAccounts(const std::string& json, Accounts& out) {
    out = Accounts();
    djson::Json doc;
    if (!djson::parse(json, doc, djson::kMaxSmallPayload) || !doc.is_object()) return false;
    const djson::View root(doc);
    for (const djson::View& it : root["accounts"].items(kMaxAccounts)) {
        const std::string token = it.str("token", djson::kMaxToken);
        if (token.empty()) continue;
        const std::string name = it["name"].isString() ? it.str("name", djson::kMaxName) : "Account";
        out.list.push_back({name, token});
    }
    out.last = root["last"].isNumber() ? root.integer("last", 0) : (out.list.empty() ? -1 : 0);
    if (out.last < 0 || out.last >= (int)out.list.size()) out.last = out.list.empty() ? -1 : 0;
    djson::wipe(doc);
    return !out.list.empty();
}

bool load(const std::string& path, Accounts& out) {
    out = Accounts();
    std::string text;
    if (!readAll(path, text)) return false;
    const bool ok = parseAccounts(text, out);
    dcu::secureZero(text);
    return ok;
}

bool save(const std::string& path, const Accounts& a) {
    std::string text = serializeAccounts(a);
    // Write to a side file and rename, so a power cut cannot leave half a file (and lose every account).
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    bool ok = false;
    if (f) {
        ok = fwrite(text.data(), 1, text.size(), f) == text.size();
        ok = (fclose(f) == 0) && ok;
    }
    dcu::secureZero(text);
    if (!ok) { remove(tmp.c_str()); return false; }
    remove(path.c_str()); // (rename over an existing file is not portable on every FAT layer)
    return rename(tmp.c_str(), path.c_str()) == 0;
}

int addAccount(Accounts& a, const std::string& name, const std::string& token) {
    for (size_t i = 0; i < a.list.size(); i++) {
        if (a.list[i].token == token) {
            if (!name.empty()) a.list[i].name = name;
            a.last = (int)i;
            return a.last;
        }
    }
    a.list.push_back({name.empty() ? "Account" : name, token});
    a.last = (int)a.list.size() - 1;
    return a.last;
}

void removeAccount(Accounts& a, int index) {
    if (index < 0 || index >= (int)a.list.size()) return;
    a.list.erase(a.list.begin() + index);
    if (a.list.empty()) a.last = -1;
    else if (a.last >= (int)a.list.size()) a.last = (int)a.list.size() - 1;
    else if (a.last > index) a.last--;
}

std::string cleanToken(const std::string& raw) {
    // Windows editors can put a UTF-8 byte order mark in front of token.txt; it is not part of the token.
    size_t a = raw.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0, b = raw.size();
    auto junk = [](char c) { return isspace((unsigned char)c) || c == '"' || c == '\''; };
    while (a < b && junk(raw[a])) a++;
    while (b > a && junk(raw[b - 1])) b--;
    std::string t = raw.substr(a, b - a);
    if (t.compare(0, 4, "Bot ") == 0) return t; // a bot token keeps its prefix
    if (t.size() < 20 || t.size() > 200) return "";
    for (char c : t)
        if (isspace((unsigned char)c)) return "";
    return t;
}

bool importTokenFile(const std::string& path, Accounts& a, const std::string& accountName) {
    std::string raw;
    if (!readAll(path, raw)) return false;
    const std::string token = cleanToken(raw);
    if (token.empty()) return false;
    addAccount(a, accountName, token);
    remove(path.c_str()); // the plain-text copy does not stay on the card
    return true;
}

} // namespace auth
