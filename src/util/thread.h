// One OS thread, two implementations: coreinit's OSCreateThread with a stack of our own on the Wii U (a std::thread
// started from the app froze Cemu, and Mbed TLS wants a roomy stack), std::thread on a PC for the host tests.
#pragma once
#include <atomic>
#include <cstdint>

#ifdef __WIIU__
#include <coreinit/thread.h>
#include <malloc.h> // memalign (newlib)
#else
#include <thread>
#endif

namespace util {

class Thread {
public:
    typedef void (*Fn)(void* arg);

    Thread() = default;
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;
    ~Thread() { join(); }

    bool running() const { return running_; }

    // `stackBytes`: Mbed TLS's handshake plus zlib and nlohmann::json recursion fit comfortably in 256 KB.
    // `priority`: Cafe OS priorities, lower = more urgent (the UI thread runs at 16; 20 is the default here). The call's media
    // thread (UDP in, audio out) is more urgent than the UI so a slow frame cannot starve it; the video decoder is less urgent so a
    // long decode cannot delay audio or the screen. Ignored on a PC.
    bool start(Fn fn, void* arg, uint32_t stackBytes = 256 * 1024, int priority = 20) {
        if (running_) return false;
        fn_ = fn;
        arg_ = arg;
#ifdef __WIIU__
        if (!thread_) thread_ = (OSThread*)memalign(16, sizeof(OSThread));
        stackBytes_ = stackBytes;
        if (!stack_) stack_ = (uint8_t*)memalign(16, stackBytes);
        if (!thread_ || !stack_) return false;
        running_ = true;
        if (!OSCreateThread(thread_, &Thread::entry, 0, (char*)this, stack_ + stackBytes, stackBytes, priority, OS_THREAD_ATTRIB_AFFINITY_ANY)) {
            running_ = false;
            return false;
        }
        OSResumeThread(thread_);
        started_ = true;
#else
        (void)stackBytes;
        (void)priority;
        running_ = true;
        thread_ = std::thread([this] { fn_(arg_); running_ = false; });
        started_ = true;
#endif
        return true;
    }

    void join() {
        if (!started_) return;
#ifdef __WIIU__
        int result = 0;
        OSJoinThread(thread_, &result);
#else
        if (thread_.joinable()) thread_.join();
#endif
        started_ = false;
        running_ = false;
    }

private:
#ifdef __WIIU__
    static int entry(int, const char** argv) {
        Thread* t = (Thread*)argv;
        t->fn_(t->arg_);
        t->running_ = false;
        return 0;
    }
    OSThread* thread_ = nullptr;
    uint8_t* stack_ = nullptr;
    uint32_t stackBytes_ = 0;
#else
    std::thread thread_;
#endif
    Fn fn_ = nullptr;
    void* arg_ = nullptr;
    std::atomic<bool> running_{false};
    bool started_ = false;
};

} // namespace util
