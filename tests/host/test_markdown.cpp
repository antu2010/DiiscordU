// Host test for the markdown parser (src/ui/markdown.*).
#include "check.h"
#include "ui/markdown.h"

using namespace md;

static std::vector<Span> one(const std::string& s) {
    std::vector<Block> b = parse(s);
    return b.empty() ? std::vector<Span>() : b[0].spans;
}
static bool spans(const std::string& in, std::vector<Span> want) { return one(in) == want; }

int main() {
    // plain text is not markdown, and is left alone
    CHECK(!hasMarkdown("hello world"));
    CHECK(!hasMarkdown("snake_case and 5 * 3? no: 2 - 1"));
    CHECK(!hasMarkdown(""));
    CHECK(hasMarkdown("**x**") && hasMarkdown("a `b`") && hasMarkdown("# t") && hasMarkdown("> q") && hasMarkdown("- i") && hasMarkdown("[a](https://b.c)"));
    // inline styles
    CHECK(spans("a **b** c", {{"a ", 0}, {"b", Bold}, {" c", 0}}));
    CHECK(spans("*i* and _j_", {{"i", Italic}, {" and ", 0}, {"j", Italic}}));
    CHECK(spans("__u__", {{"u", Underline}}));
    CHECK(spans("~~s~~", {{"s", Strike}}));
    CHECK(spans("***bi***", {{"bi", (uint8_t)(Bold | Italic)}}));
    CHECK(spans("**bold *and italic* too**", {{"bold ", Bold}, {"and italic", (uint8_t)(Bold | Italic)}, {" too", Bold}}));
    CHECK(spans("||secret||", {{"secret", Spoiler}}));
    CHECK(spans("use `x*y*z` here", {{"use ", 0}, {"x*y*z", Code}, {" here", 0}}));    // nothing is parsed inside code
    // things that are NOT formatting stay as typed
    CHECK(spans("2 * 3 * 4", {{"2 * 3 * 4", 0}}));
    CHECK(spans("snake_case_name", {{"snake_case_name", 0}}));
    CHECK(spans("**not closed", {{"**not closed", 0}}));
    CHECK(spans("** spaced **", {{"** spaced **", 0}}));
    CHECK(spans("a ** b", {{"a ** b", 0}}));
    CHECK(spans("lonely ` tick", {{"lonely ` tick", 0}}));
    CHECK(spans("\\*literal\\*", {{"*literal*", 0}}));
    // links
    CHECK(spans("see [here](https://x.com/a_b_c) ok", {{"see ", 0}, {"here", Link}, {" ok", 0}}));
    CHECK(spans("go https://x.com/a_b_c_d now", {{"go ", 0}, {"https://x.com/a_b_c_d", Link}, {" now", 0}}));   // underscores in a link do nothing
    CHECK(spans("[not a link](ftp://x)", {{"[not a link](ftp://x)", 0}}));
    // blocks
    {
        std::vector<Block> b = parse("# Title\n## Sub\n### Third\n-# small\n> quoted **b**\n- one\n* two\nplain");
        CHECK_EQ(b.size(), (size_t)8);
        if (b.size() == 8) {
            CHECK(b[0].kind == Kind::Heading1 && b[1].kind == Kind::Heading2 && b[2].kind == Kind::Heading3 && b[3].kind == Kind::Subtext);
            CHECK(b[4].kind == Kind::Quote && b[4].spans.size() == 2 && b[4].spans[1].style == Bold);
            CHECK(b[5].kind == Kind::Bullet && b[6].kind == Kind::Bullet && b[7].kind == Kind::Paragraph);
            CHECK_STR(b[0].spans[0].text, "Title");
            CHECK_STR(b[5].spans[0].text, "one");
        }
        CHECK(parse("#nospace")[0].kind == Kind::Paragraph);
        CHECK(parse("-no")[0].kind == Kind::Paragraph);
    }
    // code blocks
    {
        std::vector<Block> b = parse("before\n```cpp\nint x = 1;  **raw**\n  indented\n```\nafter");
        CHECK_EQ(b.size(), (size_t)3);
        if (b.size() == 3) {
            CHECK(b[1].kind == Kind::CodeBlock && b[1].spans.size() == 1);
            CHECK_STR(b[1].spans[0].text, "int x = 1;  **raw**\n  indented");   // kept exactly, with the language line dropped?
        }
        std::vector<Block> o = parse("```one line```");
        CHECK(o.size() == 1 && o[0].kind == Kind::CodeBlock && o[0].spans[0].text == "one line");
        std::vector<Block> u = parse("```\nnever closed\nstill code");
        CHECK(u.size() == 1 && u[0].kind == Kind::CodeBlock);
    }
    // ">>>" quotes the rest
    {
        std::vector<Block> b = parse(">>> a\nb\nc");
        CHECK_EQ(b.size(), (size_t)3);
        for (const Block& x : b) CHECK(x.kind == Kind::Quote);
    }
    // robustness: huge, hostile and odd input never crashes and stays bounded
    {
        std::string big(20000, '*');
        CHECK(plain(parse(big)).size() <= 8000);
        std::string nest;
        for (int i = 0; i < 200; i++) nest += "**_~~";
        nest += "x";
        for (int i = 0; i < 200; i++) nest += "~~_**";
        (void)parse(nest);
        (void)parse(std::string("\xff\xfe**a**\xc3"));
        (void)parse("[](https://x)(()[[");
        (void)parse("`");
        (void)parse("```");
        (void)parse("\n\n\n");
        CHECK(plain(parse("**a**\n# b")) == "a\nb");
        CHECK(plain(parse("")) == "");
    }
    return check::finish("test_markdown");
}
