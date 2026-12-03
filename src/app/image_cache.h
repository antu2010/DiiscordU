// Pictures for the screens: avatars, server icons, attachments, embed images.
//
//   UI thread    get(url) returns a texture handle, or 0 while the picture is not there yet (and queues the download)
//   worker       downloads over one kept-alive connection, decodes (util/image_decode), hands the pixels over
//   UI thread    pump() uploads decoded pictures as GPU textures (must be the thread that owns GX2) and evicts old ones
//
// The newest request is served first: what is on screen now matters more than what scrolled past. Memory is capped
// (count and bytes); pictures not asked for lately are the first to go. A failed picture is not retried for a minute.
#pragma once
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "../util/thread.h"

namespace app {

class ImageCache {
public:
    struct Config {
        size_t maxTextures = 160;
        size_t maxBytes = 24u * 1024u * 1024u;   // of RGBA pixels held as textures
        int maxDim = 1024;                       // larger pictures are shrunk while decoding
        size_t maxDownload = 4u * 1024u * 1024u;
        int retryAfterMs = 60000;
        int startDelayMs = 0;                    // do not start downloading until this long after start() (a diagnostic knob)
    };

    ImageCache();
    explicit ImageCache(const Config& cfg);
    ~ImageCache();

    // Hooks to the GPU (platform/gpu_image on the console, a recorder in tests). Called from pump() only.
    std::function<uint64_t(const uint8_t* rgba, int w, int h)> upload;
    std::function<void(uint64_t handle)> release;

    void start();
    void stop();

    uint64_t get(const std::string& url, int* w = nullptr, int* h = nullptr);     // UI thread; 0 = not ready. A "file:<path>" url is read from the SD card (the theme's background)
    bool failed(const std::string& url);      // downloading or decoding it failed (shown as "unavailable")
    void pump(int maxUploads = 3);            // UI/GX2 thread, once per frame

    size_t textureCount();
    size_t textureBytes();
    int downloadsStarted() const { return downloads_; }

private:
    enum class State { Queued, Loading, Decoded, Ready, Failed };
    struct Entry {
        State state = State::Queued;
        uint64_t handle = 0;
        int w = 0, h = 0;
        unsigned long long lastUsed = 0;
        long long failedAt = 0;
        std::vector<uint8_t> rgba;     // between Decoded and the upload
    };

    static void workerMain(void* self);
    void workerLoop();
    void evict();

    Config cfg_;
    std::mutex mu_;
    std::map<std::string, Entry> entries_;
    std::deque<std::string> queue_;        // front = newest request
    unsigned long long tick_ = 0;          // one per pump(): "frames"
    size_t bytes_ = 0;
    size_t pendingBytes_ = 0;              // decoded, not uploaded yet
    int downloads_ = 0;
    long long startAt_ = 0;
    bool stop_ = false;
    bool started_ = false;
    util::Thread thread_;
};

} // namespace app
