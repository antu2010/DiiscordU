// Picture uploads: the multipart body, the screenshot folder, the camera photo (a fake camera) and the JPEG it becomes.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <unistd.h>
#include <sys/stat.h>
#include <utime.h>
#include <vector>

#include "check.h"
#include "app/photo_capture.h"
#include "discord/upload.h"
#include "tjson.h"
#include "util/image_decode.h"
#include "util/photo.h"
#include "util/shots.h"

using namespace discord;

static void writeFile(const std::string& p, const std::string& data, long long mtime = 0) {
    FILE* f = fopen(p.c_str(), "wb");
    fwrite(data.data(), 1, data.size(), f);
    fclose(f);
    if (mtime) { struct utimbuf t; t.actime = t.modtime = (time_t)mtime; utime(p.c_str(), &t); }
}

struct FakeCamera : video::ICamera {
    bool failStart = false, silent = false;
    std::thread th;
    bool run = false;
    ~FakeCamera() override { stop(); }
    bool start(FrameFn fn, std::string* err) override {
        if (failStart) { if (err) *err = "the camera is in use"; return false; }
        run = true;
        if (silent) return true;
        th = std::thread([this, fn] {
            std::vector<uint8_t> y(640 * 480), uv(640 * 240);
            for (int i = 0; i < 40 && run; i++) {
                for (int r = 0; r < 480; r++) for (int c = 0; c < 640; c++) y[(size_t)r * 640 + c] = (uint8_t)(16 + (c * 219) / 640);   // a gradient
                for (size_t k = 0; k < uv.size(); k++) uv[k] = 128;
                video::Nv12 f;
                f.y = y.data(); f.uv = uv.data(); f.yPitch = 640; f.uvPitch = 640; f.width = 640; f.height = 480;
                fn(f);
                usleep(5000);
            }
        });
        return true;
    }
    void stop() override { run = false; if (th.joinable()) th.join(); }
};

int main() {
    // ---- names and types
    CHECK(sanitizeUploadName("/vol/external01/wiiu/screenshots/2026-12-03 10.11.12.jpg") == "2026-12-03_10.11.12.jpg");
    CHECK(sanitizeUploadName("..\\..\\evil\"name.png") == "evil_name.png");
    CHECK(sanitizeUploadName("") == "picture.jpg");
    CHECK(sanitizeUploadName("...") == "picture.jpg");
    CHECK(sanitizeUploadName(std::string(300, 'a') + ".jpg").size() <= 80);
    CHECK(sanitizeUploadName("a\r\nb.jpg").find('\n') == std::string::npos);
    CHECK(uploadMime("a.JPG") == "image/jpeg" && uploadMime("a.jpeg") == "image/jpeg" && uploadMime("a.png") == "image/png");
    CHECK(uploadMime("a.bmp").empty() && uploadMime("a.exe").empty() && uploadMime("noext").empty());

    // ---- the JSON part
    {
        djson::Json j = tj(uploadPayloadJson("hi \"there\"", "123", "999", "a.jpg").c_str());
        djson::View v(j);
        CHECK(v.str("content") == "hi \"there\"");
        CHECK(v["message_reference"].str("message_id") == "123");
        CHECK(v["attachments"].size() == 1 && v["attachments"].at(0).str("filename") == "a.jpg");
        CHECK(v.str("nonce") == "999");
        djson::Json k = tj(uploadPayloadJson("", "", "", "b.png").c_str());
        CHECK(!djson::View(k)["message_reference"].isObject());
    }
    // ---- the body
    {
        std::string bytes = std::string("\xFF\xD8\xFF", 3) + "binary\r\n--stuff\r\n" + std::string(5, '\0') + "\xFF\xD9";
        const std::string b = uploadBoundary(bytes, 42);
        CHECK(bytes.find(b) == std::string::npos);
        const std::string body = buildUploadBody(b, "{\"content\":\"\"}", "a.jpg", "image/jpeg", bytes);
        CHECK(body.compare(0, b.size() + 2, "--" + b) == 0);
        CHECK(body.size() >= 2 + b.size() + 4 && body.compare(body.size() - (b.size() + 8), b.size() + 8, "\r\n--" + b + "--\r\n") == 0);
        CHECK(body.find("name=\"payload_json\"") != std::string::npos && body.find("name=\"files[0]\"; filename=\"a.jpg\"") != std::string::npos);
        CHECK(body.find(bytes) != std::string::npos);                       // the picture goes through byte for byte
        std::string trap = "xx----DiiscordU" ;                               // a boundary that does occur in the data is not used
        char buf[64];
        snprintf(buf, sizeof(buf), "----DiiscordU%016llx", 7ull);
        const std::string b2 = uploadBoundary(std::string(buf), 7);
        CHECK(b2 != buf);
    }
    // ---- the screenshot folder
    {
        char tmpl[] = "/tmp/dcu_shots_XXXXXX";
        const char* root = mkdtemp(tmpl);
        CHECK(root != nullptr);
        if (root) {
            const std::string r = root;
            writeFile(r + "/old.jpg", "x", 1000);
            writeFile(r + "/new.PNG", "xx", 3000);
            writeFile(r + "/mid.jpeg", "xxx", 2000);
            writeFile(r + "/notes.txt", "t", 4000);
            writeFile(r + "/clip.bmp", "b", 4000);
            writeFile(r + "/.hidden.jpg", "h", 4000);
            writeFile(r + "/empty.jpg", "", 4000);
            mkdir((r + "/Game").c_str(), 0755);
            writeFile(r + "/Game/inner.jpg", "y", 2500);
            mkdir((r + "/Game/deep").c_str(), 0755);
            writeFile(r + "/Game/deep/toodeep.jpg", "z", 9000);
            // folders nest up to four levels below the screenshot folder; a fifth is not searched
            std::string deepest = r + "/Game/deep";
            writeFile(deepest + "/toodeep.jpg", "z", 9000);
            std::string d = deepest;
            for (int lvl = 3; lvl <= 4; lvl++) { d += "/l" + std::to_string(lvl); mkdir(d.c_str(), 0755); }
            writeFile(d + "/level4.jpg", "w", 100);                           // 4 levels down: found
            mkdir((d + "/l5").c_str(), 0755);
            writeFile(d + "/l5/level5.jpg", "v", 8000);                       // 5 levels down: not found
            std::vector<util::ShotInfo> l = util::listScreenshots(r, 20);
            CHECK_EQ(l.size(), (size_t)6);
            if (l.size() == 6) {
                CHECK(l[0].name == "toodeep.jpg" && l[1].name == "new.PNG" && l[2].name == "inner.jpg" && l[3].name == "mid.jpeg" && l[4].name == "old.jpg" && l[5].name == "level4.jpg");   // newest first
                CHECK(l[2].path == r + "/Game/inner.jpg" && l[1].size == 2);
            }
            CHECK_EQ(util::listScreenshots(r, 2).size(), (size_t)2);
            CHECK(util::listScreenshots(r + "/nope", 5).empty());
            std::string big((size_t)util::kMaxUploadBytes + 1, 'q');
            writeFile(r + "/huge.jpg", big, 9999);
            CHECK_EQ(util::listScreenshots(r, 20).size(), (size_t)6);   // over 8 MB: left out
        }
    }
    // ---- JPEG encoding round trip
    {
        std::vector<uint8_t> rgba(64 * 48 * 4);
        for (int y = 0; y < 48; y++) for (int x = 0; x < 64; x++) { uint8_t* p = &rgba[(size_t)(y * 64 + x) * 4]; p[0] = (uint8_t)(x * 4); p[1] = (uint8_t)(y * 5); p[2] = 90; p[3] = 255; }
        std::vector<uint8_t> jpg;
        CHECK(util::encodeJpeg(rgba.data(), 64, 48, 90, jpg));
        CHECK(jpg.size() > 100 && jpg[0] == 0xFF && jpg[1] == 0xD8);
        std::vector<uint8_t> out; int w = 0, h = 0; std::string err;
        CHECK(util::decodeImage(jpg.data(), jpg.size(), 1024, out, w, h, err) && w == 64 && h == 48);
        CHECK(!util::encodeJpeg(rgba.data(), 0, 48, 90, jpg) && jpg.empty());
        CHECK(!util::encodeJpeg(nullptr, 64, 48, 90, jpg));
    }
    // ---- the camera photo
    {
        app::PhotoConfig pc;
        pc.makeCamera = [] { return std::unique_ptr<video::ICamera>(new FakeCamera()); };
        pc.settleFrames = 5;
        std::vector<uint8_t> jpg; int w = 0, h = 0; std::string err;
        CHECK(app::capturePhoto(pc, jpg, w, h, err));
        CHECK(w == 640 && h == 480 && jpg.size() > 1000);
        std::vector<uint8_t> out; int dw = 0, dh = 0; std::string e2;
        CHECK(util::decodeImage(jpg.data(), jpg.size(), 1024, out, dw, dh, e2) && dw == 640 && dh == 480);
        if (!out.empty()) CHECK(out[(size_t)(10 * 640 + 600) * 4] > out[(size_t)(10 * 640 + 20) * 4] + 100);   // the gradient survived: right side brighter

        pc.makeCamera = [] { FakeCamera* c = new FakeCamera(); c->failStart = true; return std::unique_ptr<video::ICamera>(c); };
        CHECK(!app::capturePhoto(pc, jpg, w, h, err) && err == "the camera is in use" && jpg.empty());
        pc.makeCamera = [] { FakeCamera* c = new FakeCamera(); c->silent = true; return std::unique_ptr<video::ICamera>(c); };
        pc.timeoutMs = 150;
        CHECK(!app::capturePhoto(pc, jpg, w, h, err) && !err.empty());
        pc.makeCamera = [] { return std::unique_ptr<video::ICamera>(); };
        CHECK(!app::capturePhoto(pc, jpg, w, h, err));
    }
    return check::finish("test_upload");
}
