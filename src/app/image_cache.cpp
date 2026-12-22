#include "../util/version.h"
#include "image_cache.h"

#include <algorithm>
#include <cstdio>

#include "../net/http.h"
#include "../net/net_time.h"
#include "../util/image_decode.h"
#include "../util/log.h"

namespace app {

ImageCache::ImageCache() {}
ImageCache::ImageCache(const Config& cfg) : cfg_(cfg) {}
ImageCache::~ImageCache() { stop(); }

void ImageCache::start() {
    if (started_) return;
    stop_ = false;
    started_ = true;
    startAt_ = nettime::nowMs() + cfg_.startDelayMs;
    thread_.start(&ImageCache::workerMain, this, 384 * 1024);
}

void ImageCache::stop() {
    if (!started_) return;
    {
        std::lock_guard<std::mutex> l(mu_);
        stop_ = true;
    }
    thread_.join();
    started_ = false;
    // Hand every texture back (the owner of the GPU calls this between frames, at shutdown).
    std::lock_guard<std::mutex> l(mu_);
    for (auto& kv : entries_)
        if (kv.second.state == State::Ready && kv.second.handle && release) release(kv.second.handle);
    entries_.clear();
    queue_.clear();
    bytes_ = pendingBytes_ = 0;
}

uint64_t ImageCache::get(const std::string& url, int* w, int* h) {
    if (url.empty()) return 0;
    std::lock_guard<std::mutex> l(mu_);
    Entry& e = entries_[url];
    e.lastUsed = tick_;
    switch (e.state) {
    case State::Ready:
        if (w) *w = e.w;
        if (h) *h = e.h;
        return e.handle;
    case State::Failed:
        if (nettime::nowMs() - e.failedAt >= cfg_.retryAfterMs) {
            e.state = State::Queued;
            queue_.push_front(url);
        }
        return 0;
    case State::Queued: {
        // The newest request goes first: move it to the front.
        auto it = std::find(queue_.begin(), queue_.end(), url);
        if (it == queue_.end()) queue_.push_front(url);
        else if (it != queue_.begin()) { queue_.erase(it); queue_.push_front(url); }
        // Do not let the queue grow without bound while scrolling fast: forget the oldest requests.
        while (queue_.size() > 48) {
            entries_.erase(queue_.back());
            queue_.pop_back();
        }
        return 0;
    }
    default:
        return 0;
    }
}

bool ImageCache::failed(const std::string& url) {
    std::lock_guard<std::mutex> l(mu_);
    auto it = entries_.find(url);
    return it != entries_.end() && it->second.state == State::Failed;
}

size_t ImageCache::textureCount() {
    std::lock_guard<std::mutex> l(mu_);
    size_t n = 0;
    for (const auto& kv : entries_) n += kv.second.state == State::Ready;
    return n;
}

size_t ImageCache::textureBytes() {
    std::lock_guard<std::mutex> l(mu_);
    return bytes_;
}

void ImageCache::pump(int maxUploads) {
    std::lock_guard<std::mutex> l(mu_);
    tick_++;
    int done = 0;
    for (auto& kv : entries_) {
        Entry& e = kv.second;
        if (e.state != State::Decoded) continue;
        if (done >= maxUploads) break;
        const uint64_t h = upload ? upload(e.rgba.data(), e.w, e.h) : 0;
        pendingBytes_ -= std::min(pendingBytes_, e.rgba.size());
        if (h) {
            e.state = State::Ready;
            e.handle = h;
            bytes_ += e.rgba.size();
        } else {
            e.state = State::Failed;
            e.failedAt = nettime::nowMs();
            dcu::logf("image: texture upload failed for %dx%d", e.w, e.h);
        }
        std::vector<uint8_t>().swap(e.rgba);
        done++;
    }
    evict();
}

// Called with the lock held, on the GX2 thread, between frames.
void ImageCache::evict() {
    size_t ready = 0;
    for (const auto& kv : entries_) ready += kv.second.state == State::Ready;
    if (ready <= cfg_.maxTextures && bytes_ <= cfg_.maxBytes) return;
    // Oldest use first; never one that was asked for this frame or last (it is on screen).
    std::vector<std::map<std::string, Entry>::iterator> order;
    for (auto it = entries_.begin(); it != entries_.end(); ++it)
        if (it->second.state == State::Ready && it->second.lastUsed + 2 < tick_) order.push_back(it);
    std::sort(order.begin(), order.end(), [](const std::map<std::string, Entry>::iterator& a, const std::map<std::string, Entry>::iterator& b) {
        return a->second.lastUsed < b->second.lastUsed;
    });
    for (auto it : order) {
        if (ready <= cfg_.maxTextures && bytes_ <= cfg_.maxBytes) break;
        if (it->second.handle && release) release(it->second.handle);
        bytes_ -= std::min(bytes_, (size_t)it->second.w * (size_t)it->second.h * 4);
        entries_.erase(it);
        ready--;
    }
}

void ImageCache::workerMain(void* self) { static_cast<ImageCache*>(self)->workerLoop(); }

void ImageCache::workerLoop() {
    net::HttpSession session; // one connection, many pictures
    for (;;) {
        std::string url;
        {
            std::lock_guard<std::mutex> l(mu_);
            if (stop_) break;
            if (nettime::nowMs() < startAt_) { url.clear(); }
            else
            // Do not run ahead of the GPU: a few decoded pictures waiting is plenty.
            if (!queue_.empty() && pendingBytes_ < 6u * 1024u * 1024u) {
                url = queue_.front();
                queue_.pop_front();
                auto it = entries_.find(url);
                if (it == entries_.end() || it->second.state != State::Queued) continue;
                it->second.state = State::Loading;
                downloads_++;
            }
        }
        if (url.empty()) {
            nettime::sleepMs(15);
            continue;
        }

        std::vector<uint8_t> rgba;
        int w = 0, h = 0;
        std::string err;
        bool ok = false;
        if (url.compare(0, 5, "file:") == 0) {   // a picture on the SD card (the theme's background): no network
            dcu::logf("image: reading %s", url.c_str());
            std::string body;
            if (FILE* f = fopen(url.c_str() + 5, "rb")) {
                char buf[8192];
                size_t n;
                while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && body.size() < 12u * 1024u * 1024u) body.append(buf, n);
                fclose(f);
            }
            if (body.empty()) err = "file not found";
            else ok = util::decodeImage((const uint8_t*)body.data(), body.size(), cfg_.maxDim, rgba, w, h, err);
        } else {
            dcu::logf("image: fetching %s", url.substr(0, url.find('?')).c_str());
            net::HttpRequest req;
            req.url = url;
            req.timeoutSeconds = 20;
            req.maxBytes = cfg_.maxDownload;
            req.headers = {{"User-Agent", dcu::userAgent()}, {"Accept", "image/png,image/jpeg,image/gif,*/*;q=0.5"}};
            req.cancelled = [this] { std::lock_guard<std::mutex> l(mu_); return stop_; };
            const net::HttpResponse r = session.request(req);
            ok = r.ok && r.status == 200;
            if (!ok) err = r.ok ? "HTTP " + std::to_string(r.status) : r.error;
            else ok = util::decodeImage((const uint8_t*)r.body.data(), r.body.size(), cfg_.maxDim, rgba, w, h, err);
        }

        std::lock_guard<std::mutex> l(mu_);
        auto it = entries_.find(url);
        if (it == entries_.end()) continue; // forgotten while loading
        Entry& e = it->second;
        if (ok) {
            e.state = State::Decoded;
            e.w = w;
            e.h = h;
            pendingBytes_ += rgba.size();
            e.rgba = std::move(rgba);
        } else {
            e.state = State::Failed;
            e.failedAt = nettime::nowMs();
            const std::string shown = url.substr(0, url.find('?'));
            dcu::logf("image: %s failed: %s", shown.c_str(), err.c_str());
        }
    }
}

} // namespace app
