// The account list (names + Discord tokens) and its plain-text JSON form, plus the token.txt import TriCord users know
// (drop a file with a token in it, it is picked up and the file is deleted).
//
// SECURITY NOTE: a Discord token is a full login for the account. The app no longer keeps this list in plain text under
// sd:/wiiu/: auth/token_storage.h seals it with a key derived from the console's OTP (AES-256-GCM) and keeps it in
// sd:/diiscordu/. load() / save() here are the plain-text form: only used to migrate the old
// sd:/wiiu/apps/DiiscordU/accounts.json, for the user's explicit plain-text opt-in, and by the tests.
#pragma once
#include <string>
#include <vector>

namespace auth {

struct Account {
    std::string name;   // what the account is called in the list ("tester")
    std::string token;
};

struct Accounts {
    std::vector<Account> list;
    int last = -1;      // index used last, -1 = none
    const Account* current() const { return last >= 0 && last < (int)list.size() ? &list[(size_t)last] : nullptr; }
};

#ifndef DCU_DATA_DIR
#define DCU_DATA_DIR "/vol/external01/wiiu/apps/DiiscordU"
#endif

std::string accountsPath(const std::string& dir = DCU_DATA_DIR);
std::string tokenFilePath(const std::string& dir = DCU_DATA_DIR);

// JSON <-> accounts. parse is defensive (size / type / count bounds, never throws); both wipe their temporaries.
constexpr size_t kMaxAccounts = 32;
std::string serializeAccounts(const Accounts& a);                       // the caller wipes the returned text (it holds tokens)
bool parseAccounts(const std::string& json, Accounts& out);             // false = nothing usable (out is empty)

bool load(const std::string& path, Accounts& out);   // false = no usable file (out is empty)
bool save(const std::string& path, const Accounts& a);
// Adds (or updates, same token) and makes it the current account. Returns its index.
int addAccount(Accounts& a, const std::string& name, const std::string& token);
void removeAccount(Accounts& a, int index);

// "  \"abc.def\"\n" -> abc.def; empty when it is not plausibly a token (spaces inside, far too short or long).
std::string cleanToken(const std::string& raw);
// Reads token.txt, adds the account, deletes the file. false when there is none.
bool importTokenFile(const std::string& path, Accounts& a, const std::string& accountName);

} // namespace auth
