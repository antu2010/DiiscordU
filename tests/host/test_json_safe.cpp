// Host test for util/json_safe: the defensive parsing layer in front of nlohmann/json.
#include <string>

#include "check.h"
#include "tjson.h"

using djson::View;

int main() {
    djson::Json j;
    // ---- parse: never throws, rejects what it should ----
    CHECK(djson::parse(R"({"a":1})", j));
    CHECK(!djson::parse("", j) && j.is_null());
    CHECK(!djson::parse("{", j));
    CHECK(!djson::parse(R"({"a":)", j));
    CHECK(!djson::parse("nope", j));
    CHECK(!djson::parse(std::string("{\"a\":\"\xff\xfe\"}"), j));              // invalid UTF-8 inside a string
    CHECK(!djson::parse(R"({"a":1} trailing)", j));
    CHECK(!djson::parse(R"({"a":NaN})", j));
    CHECK(!djson::parse(std::string(2000, '['), j));                            // far too deep
    CHECK(!djson::parse(std::string(djson::kMaxDepth + 1, '[') + std::string(djson::kMaxDepth + 1, ']'), j));
    CHECK(djson::parse(std::string(djson::kMaxDepth, '[') + std::string(djson::kMaxDepth, ']'), j));
    {   // brackets inside strings do not count as nesting; escaped quotes do not end a string
        const std::string s = R"({"t":")" + std::string(500, '[') + R"(\" [[[[","u":2})";
        CHECK(djson::parse(s, j) && View(j).integer("u") == 2);
    }
    CHECK(!djson::parse(std::string(1000, ' ') + "{}", j, 100));                // over the byte limit
    CHECK(djson::parse("{}", j, 2));
    CHECK(!djson::parse(nullptr, 5, j));
    {   // a hostile huge array of small things is bounded by the byte limit, not by memory
        std::string big = "[";
        for (int i = 0; i < 100000; i++) big += "1,";
        big += "1]";
        CHECK(!djson::parse(big, j, 100000));
        CHECK(djson::parse(big, j));
        CHECK_EQ(View(j).items(50).size(), (size_t)50);                         // and walks are capped
    }

    // ---- View: wrong types and missing members give defaults, never a crash ----
    CHECK(djson::parse(R"({"s":"héllo","n":42,"f":2.7,"b":true,"nb":false,"z":null,"o":{"k":"v"},"a":[1,"x",{"id":"77"}],
                           "big":99999999999999999999,"neg":-5,"idbad":"12/../x","idok":"123456789012345678"})", j));
    const View v(j);
    CHECK(v.isObject() && !v.isArray() && !v.isString());
    CHECK_STR(v.str("s"), "héllo");
    CHECK_STR(v.str("n"), "");                      // a number is not a string
    CHECK_STR(v.str("missing"), "");
    CHECK_STR(v.str("z"), "");
    CHECK_EQ(v.integer("n"), 42);
    CHECK_EQ(v.integer("f"), 2);                    // a float is truncated, like cJSON's valueint
    CHECK_EQ(v.integer("s", 7), 7);                 // a string is not a number
    CHECK_EQ(v.integer("big"), 2147483647);         // clamped, not wrapped
    CHECK_EQ(v.integer("neg"), -5);
    CHECK(v.flag("b") && !v.flag("nb") && !v.flag("n") && !v.flag("missing"));
    CHECK(v["nb"].isFalse() && !v["b"].isFalse() && !v["missing"].isFalse());
    CHECK(v["z"].isNull() && v["z"].valid() && !v["missing"].valid());
    CHECK_STR(v["o"].str("k"), "v");
    CHECK_STR(v["o"]["deeper"]["still"].str("k"), "");   // chains through missing members are safe
    CHECK_EQ(v["a"].size(), (size_t)3);
    CHECK_STR(v["a"].at(1).asString(), "x");
    CHECK(!v["a"].at(3).valid() && !v["s"].at(0).valid());
    CHECK_STR(v["a"].at(2).id("id"), "77");
    CHECK_STR(v.id("idbad"), "");                   // ids go into URLs: "/" and ".." are not allowed
    CHECK_STR(v.id("idok"), "123456789012345678");
    CHECK_STR(v.id("s"), "");                        // non-ASCII
    CHECK_EQ(v.items().size(), (size_t)0);          // an object has no items
    CHECK_EQ(View().size(), (size_t)0);
    CHECK(!View().valid() && !View()["x"].valid() && View().str("x").empty() && View().integer("x", 3) == 3);
    CHECK(djson::isSafeId("a-B_9") && !djson::isSafeId("") && !djson::isSafeId("a b") && !djson::isSafeId(std::string(65, '1')));

    // ---- strings are bounded, on a UTF-8 boundary ----
    {
        djson::Json l;
        CHECK(djson::parse(R"({"t":")" + std::string(50000, 'a') + R"("})", l));
        CHECK_EQ(View(l).str("t", 100).size(), (size_t)100);
        CHECK_EQ(View(l).str("t").size(), djson::kMaxText);
        CHECK_STR(djson::truncateUtf8("aé", 2), "a");            // would cut é in half
        CHECK_STR(djson::truncateUtf8("aé", 3), "aé");
        CHECK_STR(djson::truncateUtf8("😀😀", 5), "😀");
        CHECK_STR(djson::truncateUtf8("abc", 0), "");
        CHECK_STR(djson::truncateUtf8("abc", 10), "abc");
    }

    // ---- dump never throws, even for invalid UTF-8 ----
    {
        djson::Json o = djson::Json::object();
        o["bad"] = std::string("a\xff" "b");
        o["ok"] = 1;
        const std::string s = djson::dump(o);
        CHECK(s.find("\"ok\":1") != std::string::npos);
        djson::Json back;
        CHECK(djson::parse(s, back));                           // what we write, we can read
    }

    // ---- wipe overwrites the strings before dropping them ----
    {
        djson::Json s;
        CHECK(djson::parse(R"({"token":"supersecret","list":["a","bb"]})", s));
        const std::string* p = &s["token"].get_ref<const std::string&>();
        const char* data = p->data();
        djson::wipe(s);
        CHECK(s.is_null());
        (void)data;   // (the buffer is freed: only the observable effect, an emptied document, is asserted)
    }
    return check::finish("test_json_safe");
}
