#include "lua/lex.h"
#include <type_traits>
#include <string>
#include <string_view>
#include <iostream>
using namespace peg;
using namespace ys::lua;

// ---------------------------------------------------------------------------
// Escape-sequence decoding for short string literals (Lua 5.4 semantics).
// Long-bracket strings ([[ ... ]]) are NOT decoded; they pass through raw.
//
// Returns the decoded bytes. Throws nothing; malformed inputs (truncated
// escapes, overlarge \ddd) are passed through literally to match Lua's
// "lexer error" posture — the grammar already rejects syntactically invalid
// escapes, so by the time we get here the structure is well-formed.
// ---------------------------------------------------------------------------
namespace {
// Encode a single Unicode codepoint as UTF-8 (original UTF-8 range, up to
// 0x7FFFFFFF). Used for \u{XXXX}. Lua 5.4 supports the full original range
// in the lexer escape.
std::string encode_utf8(unsigned long long cp)
{
    std::string out;
    if (cp <= 0x7F) {
        out += static_cast<char>(cp);
    } else if (cp <= 0x7FF) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp <= 0x1FFFFF) {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp <= 0x3FFFFFF) {
        out += static_cast<char>(0xF8 | (cp >> 24));
        out += static_cast<char>(0x80 | ((cp >> 18) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xFC | (cp >> 30));
        out += static_cast<char>(0x80 | ((cp >> 24) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 18) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return out;
}

// Decode escape sequences in a short string's body. On an out-of-range
// escape (\ddd > 255, \u{...} > 0x10FFFF), sets `error` to a non-empty
// diagnostic and returns what it decoded so far (the caller checks `error`).
// Decode escape sequences in a string-literal body (the raw slice between the
// opening and closing quotes). On a malformed escape, sets `error` to the
// message and `err_pos` to the offset within `raw` where the failing escape
// begins (the backslash position). Returns the partial decoded output.
std::string decode_escapes(std::string_view raw, std::string& error,
                           std::size_t* err_pos = nullptr)
{
    error.clear();
    if (err_pos) *err_pos = 0;
    std::string out;
    out.reserve(raw.size());
    // Record the backslash position on error (i points past the backslash at
    // the escape char, so the backslash is at i > 0 ? i - 1 : 0).
    auto fail = [&](std::size_t i, const char* msg) -> std::string {
        error = msg;
        if (err_pos) *err_pos = i > 0 ? i - 1 : 0;
        return out;
    };
    for (std::size_t i = 0; i < raw.size(); ++i) {
        char c = raw[i];
        if (c != '\\') {
            out += c;
            continue;
        }
        // We are at a backslash; the grammar guarantees a following escape
        // code, so peeking raw[i+1] is safe.
        char e = raw[++i];
        switch (e) {
        case 'a':  out += '\a'; break;
        case 'b':  out += '\b'; break;
        case 'f':  out += '\f'; break;
        case 'n':  out += '\n'; break;
        case 'r':  out += '\r'; break;
        case 't':  out += '\t'; break;
        case 'v':  out += '\v'; break;
        case '\\': out += '\\'; break;
        case '"':  out += '"';  break;
        case '\'': out += '\''; break;
        case '\n': out += '\n'; break; // backslash-newline line continuation
        case 'x': {
            // Exactly two hex digits follow (enforced by the grammar). Bounds-
            // check defensively: a malformed escape reaching here would read
            // past the slice end (string_view OOB). The grammar should reject
            // such inputs, but literals.lua's lexerror suite feeds them via
            // load() — be safe rather than crash.
            auto hexval = [](char ch) -> int {
                if (ch >= '0' && ch <= '9') return ch - '0';
                if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                return -1;  // not a hex digit
            };
            if (i + 2 >= raw.size()) {
                return fail(i, "hexadecimal digit expected");
            }
            int hi = hexval(raw[i + 1]);
            int lo = hexval(raw[i + 2]);
            if (hi < 0 || lo < 0) {
                return fail(i, "hexadecimal digit expected");
            }
            i += 2;
            int b = (hi << 4) | lo;
            out += static_cast<char>(b);
            break;
        }
        case 'z':
            // Skip following whitespace (incl. newlines) until a non-space.
            while (i + 1 < raw.size()) {
                char s = raw[i + 1];
                if (s == ' ' || s == '\t' || s == '\n' || s == '\r' ||
                    s == '\f' || s == '\v') {
                    ++i;
                } else {
                    break;
                }
            }
            break;
        case 'u': {
            // \u{XXXX} — hex digits until the closing brace. Bounds-check
            // defensively (a missing '}' would loop/OOB; the grammar should
            // enforce the shape, but literals.lua feeds malformed inputs).
            auto hexval = [](char ch) -> int {
                if (ch >= '0' && ch <= '9') return ch - '0';
                if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
                if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
                return -1;
            };
            if (i + 1 >= raw.size() || raw[i + 1] != '{') {
                return fail(i, "missing '{' in \\u{xxxx}");
            }
            ++i; // consume '{'
            unsigned long long cp = 0;
            bool any = false;
            while (i + 1 < raw.size() && raw[i + 1] != '}') {
                int d = hexval(raw[i + 1]);
                if (d < 0) {
                    return fail(i, "hexadecimal digit expected");
                }
                cp = (cp << 4) | static_cast<unsigned long long>(d);
                ++i;
                any = true;
            }
            if (i + 1 >= raw.size()) {
                return fail(i, "missing '}' in \\u{xxxx}");
            }
            if (!any) {
                return fail(i, "no digits in \\u{xxxx}");
            }
            ++i; // consume '}'
            // Lua allows the full 31-bit range; reject > 0x7FFFFFFF.
            if (cp > 0x7FFFFFFF) {
                return fail(i, "UTF-8 value too large");
            }
            out += encode_utf8(static_cast<unsigned>(cp));
            break;
        }
        default:
            // Decimal escape \ddd (1-3 digits). The grammar allows up to 3
            // digits; consume however many digits follow.
            if (e >= '0' && e <= '9') {
                int v = 0;
                int count = 0;
                v = e - '0';
                ++count;
                while (count < 3 && i + 1 < raw.size() &&
                       raw[i + 1] >= '0' && raw[i + 1] <= '9') {
                    v = v * 10 + (raw[++i] - '0');
                    ++count;
                }
                if (v > 255) {
                    return fail(i, "decimal escape too large");
                }
                out += static_cast<char>(v);
            } else {
                // Should not happen (grammar rejects unknown escapes), but
                // pass through literally rather than drop data.
                out += '\\';
                out += e;
            }
            break;
        }
    }
    return out;
}
} // namespace

// ---------------------------------------------------------------------------
// Tokenizer implementation
// ---------------------------------------------------------------------------

Tokenizer::Tokenizer(std::string input)
    : m_grammar(lexconv::make_grammar())
    , m_input(std::move(input))
    , m_context(m_input)
{
    // Long-bracket comment body: the matcher in lex_conv.h handles the
    // entire [=*[ ... ]=*] construct including body consumption; nothing
    // to do here — no token is produced.

    // Long-bracket string body: the matcher consumed [=*[ ... ]=*]; on_match
    // computes the body range and sets the TK_STRING token.
    m_grammar["long_bracket_start"].on_match(
        [this](Context& c, const Context::ParseTreeNodePtr& node) {
            auto sp_start = node->start_offset;
            auto sp_end   = node->end_offset;
            // Recompute level from the opening bracket characters.
            std::size_t level = 0;
            std::size_t i = sp_start + 1; // skip first '['
            while (i < sp_end && c.at(i) == '=') { ++level; ++i; }
            // i now points at the second '['; body starts after it, plus
            // an optional newline that the matcher already skipped.
            std::size_t body_start = i + 1;
            if (body_start < sp_end) {
                if (c.at(body_start) == '\r') { ++body_start;
                    if (body_start < sp_end && c.at(body_start) == '\n') ++body_start; }
                else if (c.at(body_start) == '\n') ++body_start;
            }
            // Closing bracket: ']' + level×'=' + ']' before sp_end.
            std::size_t body_end = sp_end - level - 2;
            m_token_buf.id = static_cast<Token::TokenIDType>(TokenID::TK_STRING);
            m_token_buf.info = c.input().slice(body_start, body_end - body_start);
            m_token_buf.start = sp_start;
            m_token_buf.end = sp_end;
        });

    m_grammar["ops"].on_match(
        [this](Context& c, const Context::ParseTreeNodePtr& node) {
            // Owned copy — keep alive for the lookup; do not bind to string_view
            // (slice returns by value, so a string_view over it would dangle).
            auto result = c.input().slice(node->start_offset, node->end_offset - node->start_offset);
            assert(result.size() > 0 && result.size() <= 3);
            if (result.size() > 1) {
                auto iter = str2tkid.find(result);
                if (iter != str2tkid.end()) {
                    m_token_buf.id = static_cast<Token::TokenIDType>(iter->second);
                } else {
                    assert(false);
                }
            } else {
                m_token_buf.id = int(result[0]);
            }
            m_token_buf.start = node->start_offset;
            m_token_buf.end = node->end_offset;
        });

    m_grammar["name"].on_match(
        [this](Context& c, const Context::ParseTreeNodePtr& node) {
            auto result = c.input().slice(node->start_offset, node->end_offset - node->start_offset);
            auto iter = str2tkid.find(result);
            if (iter == str2tkid.end()) {
                m_token_buf.id = static_cast<Token::TokenIDType>(TokenID::TK_NAME);
                m_token_buf.info = result;
            } else {
                m_token_buf.id = static_cast<Token::TokenIDType>(iter->second);
            }
            m_token_buf.start = node->start_offset;
            m_token_buf.end = node->end_offset;
        });

    m_grammar["string_literal"].on_match(
        [this](Context& c, const Context::ParseTreeNodePtr& node) {
            // long_bracket_start on_match already produced the token; only
            // handle the single/double-quoted forms.
            if (m_token_buf.id == -1) {
                m_token_buf.id = static_cast<Token::TokenIDType>(TokenID::TK_STRING);
                auto raw = c.input().slice(node->start_offset + 1,
                                    (node->end_offset - node->start_offset) - 2);
                std::size_t esc_pos = 0;
                m_token_buf.info = decode_escapes(raw, m_escape_error, &esc_pos);
                m_token_buf.start = node->start_offset;
                m_token_buf.end = node->end_offset;
                // If decode_escapes hit a malformed escape, record the position
                // so take_error can build the "near '<text>'" suffix. The near
                // text spans from the opening quote through the end of the raw
                // content (EXCLUDING the closing quote), matching reference
                // Lua — e.g. for "abc\x" the near text is "abc\x (5 chars,
                // no closing quote). node->end_offset - 1 skips the closing
                // quote.
                if (!m_escape_error.empty()) {
                    m_escape_off = node->start_offset;
                    m_escape_len = (node->end_offset - 1) - node->start_offset;
                }
                (void)esc_pos;
            }
        });

    m_grammar["numeral"].on_match(
        [this](Context& c, const Context::ParseTreeNodePtr& node) {
            auto result = c.input().slice(node->start_offset, node->end_offset - node->start_offset);

            // Classify by lexical shape rather than "try int base-10 then fall
            // back to float": the latter mis-routes every hex literal and every
            // literal whose mantissa overflows int (Lua re-reads those as float).
            const auto* first = result.data();
            const auto* last = result.data() + result.size();
            const bool is_hex = result.size() >= 2 &&
                result[0] == '0' && (result[1] == 'x' || result[1] == 'X');
            const bool has_dot = result.find('.') != std::string::npos;
            // For hex literals the binary exponent is p/P; for decimal it is
            // e/E. Only the relevant letter marks a float in each regime.
            const bool has_exp = is_hex
                ? result.find_first_of("pP") != std::string::npos
                : result.find_first_of("eE") != std::string::npos;

            if (is_hex) {
                // std::from_chars does NOT consume the 0x prefix for integer
                // parsing (base 16 expects bare hex digits), and while the
                // chars_format::hex overload does accept it, stripping it
                // uniformly keeps both paths consistent.
                const auto* hfirst = first + 2;
                if (has_dot || has_exp) {
                    // Hex float: mantissa in hex, p-exponent (power of 2).
                    double dval{};
                    std::from_chars(hfirst, last, dval, std::chars_format::hex);
                    m_token_buf.id = static_cast<Token::TokenIDType>(TokenID::TK_FLT);
                    m_token_buf.info = dval;
                } else {
                    // Hex integer (no dot, no exponent): Lua 5.4 says these
                    // ALWAYS denote an integer value; on overflow they wrap
                    // around (two's complement), they do NOT become floats.
                    // std::from_chars does NOT wrap on overflow, so parse
                    // manually, accumulating mod 2^64 to match Lua semantics.
                    unsigned long long uval = 0;
                    for (const char* p = hfirst; p < last; ++p) {
                        char c = *p;
                        unsigned digit;
                        if (c >= '0' && c <= '9') digit = c - '0';
                        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
                        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
                        else break;
                        uval = uval * 16 + digit;
                    }
                    m_token_buf.id = static_cast<Token::TokenIDType>(TokenID::TK_INT);
                    m_token_buf.info = static_cast<long long>(uval);
                }
            } else if (has_dot || has_exp) {
                // Decimal float.
                double dval{};
                std::from_chars(first, last, dval);
                m_token_buf.id = static_cast<Token::TokenIDType>(TokenID::TK_FLT);
                m_token_buf.info = dval;
            } else {
                // Decimal integer. Lua re-reads an out-of-range integer
                // literal as a float, so check ec and fall back.
                long long ivalue{};
                auto ret = std::from_chars(first, last, ivalue);
                if (ret.ec == std::errc::result_out_of_range) {
                    double dval{};
                    std::from_chars(first, last, dval);
                    m_token_buf.id = static_cast<Token::TokenIDType>(TokenID::TK_FLT);
                    m_token_buf.info = dval;
                } else {
                    m_token_buf.id = static_cast<Token::TokenIDType>(TokenID::TK_INT);
                    m_token_buf.info = ivalue;
                }
            }
            m_token_buf.start = node->start_offset;
            m_token_buf.end = node->end_offset;
        });
}

std::vector<Token> Tokenizer::tokenize()
{
    std::vector<Token> out;

    // Lua 5.4 §3.1: if the first line of a chunk begins with '#', that whole
    // line is ignored (the Unix shebang / "#!" convention, but the rule is
    // broader — any '#' as the file's very first character). The grammar is
    // stateless and cannot express "first line only", so handle it here before
    // the main scan. No diagnostic, no token — the line is simply consumed.
    if (m_context.input_size() > 0 && m_context.at(0) == '#') {
        std::size_t i = 0;
        // Stop at any newline byte (\n Unix, \r old-Mac, or the \r of \r\n).
        while (i < m_context.input_size() &&
               m_context.at(i) != '\n' && m_context.at(i) != '\r') ++i;
        if (i < m_context.input_size()) {
            // Consume the line terminator: CRLF is two bytes, \n or \r one.
            if (m_context.at(i) == '\r' && i + 1 < m_context.input_size() &&
                m_context.at(i + 1) == '\n') {
                i += 2;
            } else {
                ++i;
            }
        }
        m_context.reset(i);
    }

    while (!m_context.ended()) {
        auto tok_start = m_context.mark();
        m_token_buf = Token{}; // clear scratch: id == -1, start/end == 0
        m_token_buf.start = tok_start;

        auto result = m_grammar.parse_ast("token", m_context);
        if (!result) {
            // Lexing failure. peglib has already recorded the furthest failure
            // position + expected set on the context; take_error() retrieves it.
            // Emit a sentinel so the caller can detect the error.
            Token err;
            err.id = -1;
            err.start = tok_start;
            err.end = m_context.mark();
            out.push_back(std::move(err));
            break;
        }
        if (m_token_buf.id != -1) {
            // A real token was produced (via on_match). Long-bracket comments
            // and whitespace match "token" but produce no token, so we only
            // emit when an on_match actually wrote one.
            out.push_back(std::move(m_token_buf));
        }
        // An out-of-range escape (\ddd > 255, \u{} > 0x10FFFF) was detected
        // during the string_literal action. Emit a lex-error sentinel and stop.
        if (!m_escape_error.empty()) {
            Token err;
            err.id = -1;
            err.start = m_escape_off;
            err.end = m_escape_off + 1;
            out.push_back(std::move(err));
            break;
        }
        // else: whitespace or comment consumed; keep scanning.
    }
    // Trailing EOS sentinel marks end-of-stream for the parser.
    Token eos;
    eos.id = static_cast<Token::TokenIDType>(TokenID::TK_EOS);
    eos.start = m_context.mark();
    eos.end = m_context.mark();
    out.push_back(std::move(eos));
    return out;
}

std::optional<std::string> Tokenizer::take_error()
{
    // An out-of-range escape error takes priority (it was the cause of the
    // sentinel; peglib's take_error would return a spurious "expected ...").
    if (!m_escape_error.empty()) {
        // Format as "<chunkname>:<line>: <msg> near '<text>'" to match
        // reference Lua's lexerror format (literals.lua asserts the message
        // contains "near '<text>'").
        std::size_t line = 1;
        for (std::size_t i = 0; i < m_escape_off && i < m_input.size(); ++i)
            if (m_input[i] == '\n') ++line;
        // Extract the near text: from the opening quote (m_escape_off) through
        // the failing escape (m_escape_off + 1 + m_escape_len), matching
        // reference Lua — NOT through the closing quote. m_escape_len is the
        // backslash offset within raw + the escape chars; +1 skips the opening
        // quote that raw excludes.
        std::size_t end = m_escape_len > 0
            ? m_escape_off + 1 + m_escape_len
            : m_escape_off + 16;
        if (end > m_input.size()) end = m_input.size();
        std::string near_text;
        for (std::size_t i = m_escape_off; i < end; ++i) {
            if (m_input[i] == '\n') break;
            near_text += m_input[i];
        }
        return m_chunkname + ":" + std::to_string(line) + ": " +
               m_escape_error + " near '" + near_text + "'";
    }
    auto diag = m_context.take_error();
    if (!diag) return std::nullopt;
    peg::SourceMap map{std::string_view{m_input}};
    // peglib omits the near-token suffix; synthesize it from the failure position.
    std::string base = diag->format(map, m_chunkname);
    // Scan backward to the nearest opening quote or long-bracket closer, then
    // extract forward to the next newline or EOF.
    std::size_t pos = diag->position();
    if (pos > m_input.size()) pos = m_input.size();
    std::size_t start = pos;
    std::size_t scan_limit = pos > 60 ? pos - 60 : 0;
    while (start > scan_limit) {
        char ch = m_input[start - 1];
        if (ch == '\n') break;
        --start;
        if (ch == '\'' || ch == '"' || ch == ']') break;
    }
    std::string near_text;
    for (std::size_t i = start; i < m_input.size() && i < start + 20; ++i) {
        if (m_input[i] == '\n') break;
        near_text += m_input[i];
    }
    // Reference Lua reports "<eof>" when a string simply runs out of input
    // (e.g. 'alo). But if the string contains a MALFORMED escape at the end
    // (e.g. "\x with no hex digits, "\g), reference reports the escape text
    // (the lexer errors on the escape before reaching EOF). Detect a trailing
    // malformed escape: a backslash followed by a char that is NOT a valid
    // escape starter (not a known escape letter/digit/quote).
    auto is_valid_escape_start = [](char e) -> bool {
        // Valid escape chars per Lua §3.1: a b f n r t v \ " ' \n x z u 0-9
        return e == 'a' || e == 'b' || e == 'f' || e == 'n' || e == 'r' ||
               e == 't' || e == 'v' || e == '\\' || e == '"' || e == '\'' ||
               e == '\n' || e == 'x' || e == 'z' || e == 'u' ||
               (e >= '0' && e <= '9');
    };
    bool has_malformed_escape = false;
    for (std::size_t i = 0; i + 1 < near_text.size(); ++i) {
        if (near_text[i] == '\\' && !is_valid_escape_start(near_text[i + 1])) {
            has_malformed_escape = true;
            break;
        }
        // \x at end-of-text (no hex digits following) is malformed.
        if (near_text[i] == '\\' && near_text[i + 1] == 'x' &&
            (i + 2 >= near_text.size() ||
             !(near_text[i + 2] == '"' || near_text[i + 2] == '\''))) {
            // Check if hex digits follow: if the text ends right after \x or
            // \xN (insufficient hex), it's malformed.
            std::size_t hex_start = i + 2;
            int hex_count = 0;
            while (hex_start < near_text.size()) {
                char h = near_text[hex_start];
                if ((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') ||
                    (h >= 'A' && h <= 'F')) {
                    ++hex_count; ++hex_start;
                } else break;
            }
            if (hex_count < 2) {
                has_malformed_escape = true;
                break;
            }
        }
    }
    if (near_text.empty() || (!has_malformed_escape && pos >= m_input.size())) {
        // Unfinished string at EOF with no malformed escape → "<eof>".
        // But only if the string truly runs to EOF (pos == input size).
        if (!has_malformed_escape) near_text = "<eof>";
    }
    return base + " near '" + near_text + "'";
}

#define STR_ELEMENT(p) #p

// Keep in EXACT enum order (lex.h). Every TokenID >= TK_AND must have an entry
// so operator<< never indexes out of bounds.
const static std::vector<const char *> tk_type_str = {
    STR_ELEMENT(TokenID::TK_AND),
    STR_ELEMENT(TokenID::TK_BREAK),
    STR_ELEMENT(TokenID::TK_DO),
    STR_ELEMENT(TokenID::TK_ELSE),
    STR_ELEMENT(TokenID::TK_ELSEIF),
    STR_ELEMENT(TokenID::TK_END),
    STR_ELEMENT(TokenID::TK_FALSE),
    STR_ELEMENT(TokenID::TK_FOR),
    STR_ELEMENT(TokenID::TK_FUNCTION),
    STR_ELEMENT(TokenID::TK_GOTO),
    STR_ELEMENT(TokenID::TK_IF),
    STR_ELEMENT(TokenID::TK_IN),
    STR_ELEMENT(TokenID::TK_LOCAL),
    STR_ELEMENT(TokenID::TK_NIL),
    STR_ELEMENT(TokenID::TK_NOT),
    STR_ELEMENT(TokenID::TK_OR),
    STR_ELEMENT(TokenID::TK_REPEAT),
    STR_ELEMENT(TokenID::TK_RETURN),
    STR_ELEMENT(TokenID::TK_THEN),
    STR_ELEMENT(TokenID::TK_TRUE),
    STR_ELEMENT(TokenID::TK_UNTIL),
    STR_ELEMENT(TokenID::TK_WHILE),
    STR_ELEMENT(TokenID::TK_IDIV),
    STR_ELEMENT(TokenID::TK_CONCAT),
    STR_ELEMENT(TokenID::TK_DOTS),
    STR_ELEMENT(TokenID::TK_EQ),
    STR_ELEMENT(TokenID::TK_GE),
    STR_ELEMENT(TokenID::TK_LE),
    STR_ELEMENT(TokenID::TK_NE),
    STR_ELEMENT(TokenID::TK_SHL),
    STR_ELEMENT(TokenID::TK_SHR),
    STR_ELEMENT(TokenID::TK_DBCOLON),
    STR_ELEMENT(TokenID::TK_EOS),
    STR_ELEMENT(TokenID::TK_FLT),
    STR_ELEMENT(TokenID::TK_INT),
    STR_ELEMENT(TokenID::TK_NAME),
    STR_ELEMENT(TokenID::TK_STRING)
};

#undef STR_ELEMENT

const std::map<std::string_view, TokenID> ys::lua::str2tkid = {
    {"and", TokenID::TK_AND},
    {"break", TokenID::TK_BREAK},
    {"do", TokenID::TK_DO},
    {"else", TokenID::TK_ELSE},
    {"elseif", TokenID::TK_ELSEIF},
    {"end", TokenID::TK_END},
    {"false", TokenID::TK_FALSE},
    {"for", TokenID::TK_FOR},
    {"function", TokenID::TK_FUNCTION},
    {"goto", TokenID::TK_GOTO},
    {"if", TokenID::TK_IF},
    {"in", TokenID::TK_IN},
    {"local", TokenID::TK_LOCAL},
    {"nil", TokenID::TK_NIL},
    {"not", TokenID::TK_NOT},
    {"or", TokenID::TK_OR},
    {"repeat", TokenID::TK_REPEAT},
    {"return", TokenID::TK_RETURN},
    {"then", TokenID::TK_THEN},
    {"true", TokenID::TK_TRUE},
    {"until", TokenID::TK_UNTIL},
    {"while", TokenID::TK_WHILE},
    {"//", TokenID::TK_IDIV},
    {"..", TokenID::TK_CONCAT},
    {"...", TokenID::TK_DOTS},
    {"==", TokenID::TK_EQ},
    {">=", TokenID::TK_GE},
    {"<=", TokenID::TK_LE},
    {"~=", TokenID::TK_NE},
    {"<<", TokenID::TK_SHL},
    {">>", TokenID::TK_SHR},
    {"::", TokenID::TK_DBCOLON},
};

std::ostream& ys::lua::operator<<(std::ostream& s, const Token& t) {
    auto id = static_cast<typename std::underlying_type<TokenID>::type>(t.id);
    // TK_AND == UCHAR_MAX + 1 is the enum's base offset; tk_type_str[0] is
    // TK_AND, so the index is id - (UCHAR_MAX + 1), NOT id - UCHAR_MAX.
    auto index = id - (UCHAR_MAX + 1);
    s << "Token Type" << id << ':' << tk_type_str[index] << std::endl;
    return s;
}

bool ys::lua::Token::operator==(const Token& rhs) const {
    if(id != rhs.id){
        return false;
    }
    else if(id < static_cast<Token::TokenIDType>(TokenID::TK_FLT)) {
        // Operators / keywords / single-char terminals carry no payload.
        return true;
    }
    else {
        return info == rhs.info;
    }
}
