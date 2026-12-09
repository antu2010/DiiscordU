#include "markdown.h"

#include <cctype>

namespace md {
namespace {

constexpr size_t kMaxBytes = 8000;
constexpr int kMaxDepth = 6;

bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
bool isWord(unsigned char c) { return std::isalnum(c) || c >= 0x80; }

void addText(std::vector<Span>& out, const std::string& t, uint8_t style) {
    if (t.empty()) return;
    if (!out.empty() && out.back().style == style) out.back().text += t;
    else out.push_back(Span{t, style});
}

// The position of the closing `tok` for an opener whose content starts at `from` (npos: none).
size_t findClose(const std::string& s, size_t from, const std::string& tok, size_t end) {
    const size_t n = tok.size();
    for (size_t i = from; i + n <= end; i++) {
        if (s[i] == '\\') { i++; continue; }
        if (s[i] == '`') {                                   // a code span hides what is inside it
            size_t e = s.find('`', i + 1);
            if (e == std::string::npos || e >= end) continue;
            i = e;
            continue;
        }
        if (s.compare(i, n, tok) != 0) continue;
        if (i == from) continue;                              // empty content is not formatting
        if (tok.size() == 1) {                                // "*" must not be half of "**"
            if ((i + 1 < end && s[i + 1] == tok[0]) ) { i++; continue; }
            if (i > from && s[i - 1] == tok[0]) continue;
        }
        if (tok != "||" && isSpace(s[i - 1])) continue;       // "** bold **" is not bold
        if (tok == "_" && i + 1 < end && isWord((unsigned char)s[i + 1])) continue;   // snake_case_names stay as they are
        return i;
    }
    return std::string::npos;
}

bool linkStart(const std::string& s, size_t i, size_t end) {
    if (i > 0 && isWord((unsigned char)s[i - 1])) return false;
    return (s.compare(i, 7, "http://") == 0 && i + 7 < end) || (s.compare(i, 8, "https://") == 0 && i + 8 < end);
}

void inlineParse(const std::string& s, size_t b, size_t e, uint8_t style, std::vector<Span>& out, int depth) {
    static const char* const toks[] = {"***", "||", "**", "__", "~~", "*", "_"};
    std::string lit;
    size_t i = b;
    while (i < e) {
        const char c = s[i];
        if (c == '\\' && i + 1 < e && !isWord((unsigned char)s[i + 1]) && !isSpace(s[i + 1])) { lit += s[i + 1]; i += 2; continue; }
        if (c == '`') {
            size_t run = 1;
            while (i + run < e && s[i + run] == '`') run++;
            const std::string fence(run, '`');
            const size_t close = s.find(fence, i + run);
            if (close != std::string::npos && close < e && close > i + run) {
                addText(out, lit, style);
                lit.clear();
                std::string code = s.substr(i + run, close - (i + run));
                if (code.size() > 1 && code.front() == ' ' && code.back() == ' ') code = code.substr(1, code.size() - 2);
                addText(out, code, (uint8_t)(style | Code));
                i = close + run;
                continue;
            }
        }
        if (c == '[') {                                        // [text](https://...)
            const size_t cb = s.find(']', i + 1);
            if (cb != std::string::npos && cb + 1 < e && s[cb + 1] == '(' && cb > i + 1) {
                const size_t cp = s.find(')', cb + 2);
                if (cp != std::string::npos && cp < e && (s.compare(cb + 2, 8, "https://") == 0 || s.compare(cb + 2, 7, "http://") == 0)) {
                    addText(out, lit, style);
                    lit.clear();
                    addText(out, s.substr(i + 1, cb - i - 1), (uint8_t)(style | Link));
                    i = cp + 1;
                    continue;
                }
            }
        }
        if (linkStart(s, i, e)) {                              // a bare link: shown whole, markers inside it do nothing
            size_t j = i;
            while (j < e && !isSpace(s[j]) && s[j] != '>' && s[j] != ')') j++;
            addText(out, lit, style);
            lit.clear();
            addText(out, s.substr(i, j - i), (uint8_t)(style | Link));
            i = j;
            continue;
        }
        bool matched = false;
        if (depth < kMaxDepth && (c == '*' || c == '_' || c == '~' || c == '|')) {
            for (const char* t : toks) {
                const std::string tok = t;
                if (s.compare(i, tok.size(), tok) != 0) continue;
                if (tok == "_" && i > b && isWord((unsigned char)s[i - 1])) continue;       // snake_case
                if (i + tok.size() >= e || (tok != "||" && isSpace(s[i + tok.size()]))) continue;   // "* x" is not an opener
                const size_t close = findClose(s, i + tok.size(), tok, e);
                if (close == std::string::npos) continue;
                uint8_t add = tok == "***" ? (Bold | Italic) : tok == "**" ? Bold : tok == "__" ? Underline : tok == "~~" ? Strike : tok == "||" ? Spoiler : Italic;
                addText(out, lit, style);
                lit.clear();
                inlineParse(s, i + tok.size(), close, (uint8_t)(style | add), out, depth + 1);
                i = close + tok.size();
                matched = true;
                break;
            }
        }
        if (matched) continue;
        lit += c;
        i++;
    }
    addText(out, lit, style);
}

} // namespace

bool hasMarkdown(const std::string& s) {
    if (s.empty()) return false;
    for (size_t i = 0; i < s.size(); i++) {
        const char c = s[i];
        const bool lineStart = i == 0 || s[i - 1] == '\n';
        if (c == '`' || c == '\\') return true;
        if ((c == '*' || c == '~' || c == '|') && i + 1 < s.size() && !isSpace(s[i + 1])) return true;
        if (c == '_' && i + 1 < s.size() && !isSpace(s[i + 1]) && (i == 0 || !isWord((unsigned char)s[i - 1]))) return true;
        if (c == '[' && s.find("](", i) != std::string::npos) return true;
        if (lineStart && (c == '#' || c == '>' || (c == '-' && i + 1 < s.size() && (s[i + 1] == ' ' || s[i + 1] == '#')))) return true;
    }
    return false;
}

std::vector<Block> parse(const std::string& in) {
    std::vector<Block> out;
    std::string s = in.size() > kMaxBytes ? in.substr(0, kMaxBytes) : in;
    size_t pos = 0;
    bool inCode = false, quoteRest = false;
    Block code;
    while (pos <= s.size()) {
        size_t nl = s.find('\n', pos);
        if (nl == std::string::npos) nl = s.size();
        std::string line = s.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        pos = nl + 1;
        const bool last = nl >= s.size();
        if (line.compare(0, 3, "```") == 0) {                       // a code fence opens or closes
            if (inCode) { out.push_back(code); code = Block(); inCode = false; }
            else {
                inCode = true;
                code = Block();
                code.kind = Kind::CodeBlock;
                const std::string rest = line.substr(3);              // text after the fence on a one-line block: ```code```
                const size_t closeAt = rest.find("```");
                if (closeAt != std::string::npos) {
                    code.spans.push_back(Span{rest.substr(0, closeAt), Code});
                    out.push_back(code);
                    code = Block();
                    inCode = false;
                }
            }
            if (last) break;
            continue;
        }
        if (inCode) {
            if (code.spans.empty()) code.spans.push_back(Span{line, Code});
            else code.spans[0].text += "\n" + line;
            if (last) { out.push_back(code); inCode = false; break; }
            continue;
        }
        Block b;
        size_t from = 0;
        if (quoteRest || line.compare(0, 2, "> ") == 0 || line == ">" || line.compare(0, 4, ">>> ") == 0) {
            b.kind = Kind::Quote;
            if (line.compare(0, 4, ">>> ") == 0) { quoteRest = true; from = 4; }
            else if (!quoteRest) from = line.size() >= 2 ? 2 : 1;
        } else if (line.compare(0, 2, "# ") == 0) { b.kind = Kind::Heading1; from = 2; }
        else if (line.compare(0, 3, "## ") == 0) { b.kind = Kind::Heading2; from = 3; }
        else if (line.compare(0, 4, "### ") == 0) { b.kind = Kind::Heading3; from = 4; }
        else if (line.compare(0, 3, "-# ") == 0) { b.kind = Kind::Subtext; from = 3; }
        else if (line.compare(0, 2, "- ") == 0 || line.compare(0, 2, "* ") == 0) { b.kind = Kind::Bullet; from = 2; }
        inlineParse(line, from, line.size(), 0, b.spans, 0);
        out.push_back(b);
        if (last) break;
    }
    if (inCode) out.push_back(code);      // a fence that never closes: the rest is code
    return out;
}

std::string plain(const std::vector<Block>& blocks) {
    std::string o;
    for (size_t i = 0; i < blocks.size(); i++) {
        if (i) o += '\n';
        for (const Span& s : blocks[i].spans) o += s.text;
    }
    return o;
}

} // namespace md
