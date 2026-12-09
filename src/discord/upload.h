// A message with one picture attached: multipart/form-data as Discord's "create message" endpoint takes it.
//   part "payload_json": {"content", "nonce", "message_reference", "attachments":[{"id":0,"filename"}]}
//   part "files[0]":     the picture
// Pure string building (host-tested); discord::Api::sendMessageWithFile does the request.
#pragma once
#include <string>

#include "../plugins/plugins.h"

namespace discord {

// A file name Discord and every file system accept: the last path component, only [A-Za-z0-9._-] kept (the rest becomes '_'), at
// most 80 characters, never empty or starting with a dot.
std::string sanitizeUploadName(const std::string& name);
// "image/jpeg" / "image/png" by extension; "" for anything else (those are refused).
std::string uploadMime(const std::string& name);
// The JSON of the payload_json part. `caption` may be empty; `replyToId` may be empty.
std::string uploadPayloadJson(const std::string& caption, const std::string& replyToId, const std::string& nonce, const std::string& filename,
                              const plugins::SendOptions& opt = plugins::SendOptions());
// A boundary that does not occur in `bytes` (checked), made from `seed`.
std::string uploadBoundary(const std::string& bytes, unsigned long long seed);
// The request body for that boundary.
std::string buildUploadBody(const std::string& boundary, const std::string& payloadJson, const std::string& filename, const std::string& mime, const std::string& bytes);

} // namespace discord
