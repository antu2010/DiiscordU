// Discord-style markdown, parsed into blocks of styled spans. Pure text in, plain data out (no drawing), so it is tested on the host.
// Supported: **bold**, *italic* / _italic_, __underline__, ~~strikethrough~~, ***bold italic***, `code`, ```code blocks```, ||spoiler||,
// [text](url), bare links, # / ## / ### headings, -# small text, > quotes, - and * lists. A backslash shows the next character as it is.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace md {

enum Style : uint8_t { Bold = 1, Italic = 2, Underline = 4, Strike = 8, Code = 16, Spoiler = 32, Link = 64 };

struct Span {
    std::string text;
    uint8_t style = 0;
    bool operator==(const Span& o) const { return text == o.text && style == o.style; }
};

enum class Kind : uint8_t { Paragraph, Heading1, Heading2, Heading3, Subtext, Quote, Bullet, CodeBlock };

struct Block {
    Kind kind = Kind::Paragraph;
    std::vector<Span> spans;    // CodeBlock: one span per line is NOT used; the text holds the lines, separated by '\n'
};

// True when `s` has anything the parser would change (the plain text path is used otherwise, and stays as it was).
bool hasMarkdown(const std::string& s);

// The blocks of `s`. Never throws; unmatched markers stay as text. Input is capped (very long messages are cut at 8000 bytes).
std::vector<Block> parse(const std::string& s);

// The text without markers ("**hi**" -> "hi"), as one string with '\n' between blocks: for tests and for width estimates.
std::string plain(const std::vector<Block>& blocks);

} // namespace md
