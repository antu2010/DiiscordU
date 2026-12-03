well. I can suggest a few basic things. first of all you're probably going to want to use the libcurl package with mbedtls for network requests - like Daniel said - to handle networking with modern crypto. don't skip cert verification.

also, make sure you strictly obey rate limits. I've made discord bots before and constantly hitting the rate limit can get you flagged. I've also been banned from discord before for a similar reason, and it was a pain to get unbanned and I went without the account for almost a week.

last thing I can think of is probably malicious messages. containing malformed payloads - designed for RCE - which could slip through if your message parsing is designed sloppily. use libraries when they're available; AI likes to just write everything from the ground up and ignore mature and heavily tested modules frequently used by many developers. e.g. it'll just use stdlib C methods that if unchecked could cause some serious security issues. 
for json parsing I'd recommend nlohmann, that's the one I use myself anyway. once again, I'm a switch dev, so not sure how well that lib works on the Wii u.

about storing the token on the SD card, you don't usually think "who would share this file" and then leave it at that. people could share their SD files for any personal reason without even knowing their token is on it (for example a homebrew setup kit someone made for an online friend, or sharing configs or whatever they may want to do)

if you do store it on the SD card, I'd at least put it somewhere unlikely to be shared, so not in the wiiu folder. you could also encrypt the token using console-specific data. for maximum security you'd just make it per-session login, but that does hurt user experience. and I wouldn't let the AI touch your mlc (internal storage) at all if I were you.

that's about everything I could think of right now. hope it helps!