// Test helpers for the JSON layer: build a document from text (a failed parse gives JSON null, never an exception).
// djson::Json converts implicitly to djson::View, so a parsed document can be handed straight to parseMessage(), applyDispatch() ...
#pragma once
#include <string>

#include <nlohmann/json.hpp>

#include "util/json_safe.h"

inline djson::Json tj(const std::string& s) {
    djson::Json j;
    djson::parse(s, j, 64u << 20, 256);
    return j;
}
