// Puts the sending options (silent, no reply ping) into a message's JSON.
#pragma once
#include <nlohmann/json.hpp>

#include "../util/json_safe.h"
#include "plugins.h"

namespace plugins {

inline void applySendOptions(djson::Json& o, const SendOptions& opt) {
    if (opt.silent) o["flags"] = 4096;   // SUPPRESS_NOTIFICATIONS
    if (opt.noReplyPing) {
        djson::Json am = djson::Json::object();
        djson::Json parse = djson::Json::array();
        parse.push_back("users");
        parse.push_back("roles");
        parse.push_back("everyone");
        am["parse"] = std::move(parse);
        am["replied_user"] = false;
        o["allowed_mentions"] = std::move(am);
    }
}

} // namespace plugins
