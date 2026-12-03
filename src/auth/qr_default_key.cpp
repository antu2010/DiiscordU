#include "rsa_oaep.h"

#include "qr_default_key.inc"

namespace auth {

bool loadDefaultQrKey(RsaKey& key, std::string& error) { return key.loadPrivateDer(kQrDefaultKey, kQrDefaultKeySize, error); }

} // namespace auth
