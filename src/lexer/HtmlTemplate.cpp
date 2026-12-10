#include "lexer/Lexer.h"

#include "common/Error.h"

#include <cctype>
#include <set>
#include <string>
#include <vector>

namespace pgt
{
    namespace
    {
        enum class PartKind
        {
            Text,
            Expr,
            Stmt,
            Comment
        };

        struct Part
        {
            PartKind kind = PartKind::Text;
            std::string text;
            int line = 0, col = 0;
            int innerLine = 0, innerCol = 0;
            bool trimBefore = false, trimAfter = false;
        };

        enum class FrameKind
        {
            Root,
            If,
            For
        };

        struct Frame
        {
            FrameKind kind = FrameKind::Root;
            int line = 0, col = 0;
            bool hasElse = false;
            std::set<std::string> names;
        };

        bool isBlank(char c)
        {
            return c == ' ' || c == '\t' || c == '\r';
        }

        bool isSpace(char c)
        {
            return isBlank(c) || c == '\n';
        }

        bool identChar(char c)
        {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
        }

        bool allBlank(const std::string &s, size_t from)
        {
            for (size_t i = from; i < s.size(); ++i)
                if (!isBlank(s[i]))
                    return false;
            return true;
        }

        std::string trim(const std::string &s)
        {
            size_t b = 0, e = s.size();
            while (b < e && isSpace(s[b]))
                ++b;
            while (e > b && isSpace(s[e - 1]))
                --e;
            return s.substr(b, e - b);
        }

        bool isTag(const std::vector<Part> &parts, size_t i)
        {
            return parts[i].kind == PartKind::Stmt || parts[i].kind == PartKind::Comment;
        }

        int blockIndent(const std::string &body)
        {
            int best = -1;
            size_t pos = body.find('\n');
            while (pos != std::string::npos)
            {
                size_t start = pos + 1;
                size_t end = body.find('\n', start);
                size_t stop = end == std::string::npos ? body.size() : end;
                int n = 0;
                while (start + n < stop && (body[start + n] == ' ' || body[start + n] == '\t'))
                    ++n;
                if (start + n < stop && body[start + n] != '\r' && (best < 0 || n < best))
                    best = n;
                pos = end;
            }
            return best < 0 ? 0 : best;
        }

        std::string dedent(const std::string &s, int indent)
        {
            std::string out;
            size_t i = 0;
            while (i < s.size())
            {
                char c = s[i++];
                out += c;
                if (c == '\n')
                    for (int k = 0; k < indent && i < s.size() && (s[i] == ' ' || s[i] == '\t'); ++k)
                        ++i;
            }
            return out;
        }

        class Emitter
        {
        public:
            Emitter(std::vector<Token> &out, std::string acc) : out_(out), acc_(std::move(acc))
            {
                frames_.push_back(Frame{});
            }

            void text(const Part &p)
            {
                if (p.text.empty())
                    return;
                push(Tok::Ident, acc_, p.line, p.col);
                push(Tok::PlusAssign, "+=", p.line, p.col);
                push(Tok::String, p.text, p.line, p.col);
                push(Tok::Semi, ";", p.line, p.col);
            }

            void expr(const Part &p)
            {
                std::vector<Token> t = words(lex(p));
                if (t.empty())
                    throw CompileError("empty '{{ }}' in html block", p.line, p.col);
                std::vector<std::vector<Token>> segs = split(t, Tok::Pipe, 0);
                if (segs[0].empty())
                    throw CompileError("missing value before '|' in html block", p.line, p.col);
                std::vector<Token> v = segs[0];
                bool raw = false;
                for (size_t i = 1; i < segs.size(); ++i)
                    v = filter(v, segs[i], raw, p);
                if (!raw)
                    v = call("Escape", {str(v)}, p.line, p.col);
                else
                    v = str(v);
                push(Tok::Ident, acc_, p.line, p.col);
                push(Tok::PlusAssign, "+=", p.line, p.col);
                append(v);
                push(Tok::Semi, ";", p.line, p.col);
            }

            void stmt(const Part &p)
            {
                std::vector<Token> t = lex(p);
                if (t.empty())
                    throw CompileError("empty '{% %}' in html block", p.line, p.col);
                const Token &head = t[0];
                std::vector<Token> rest(t.begin() + 1, t.end());
                std::string word = head.text;
                if (head.kind == Tok::KwIf)
                {
                    need(rest, "'if' needs a condition", p);
                    push(Tok::KwIf, "if", p.line, p.col);
                    append(words(rest));
                    push(Tok::LBrace, "{", p.line, p.col);
                    open(FrameKind::If, p);
                }
                else if (head.kind == Tok::Ident && word == "elif")
                {
                    Frame &f = top(FrameKind::If, "elif", p);
                    if (f.hasElse)
                        throw CompileError("'elif' after 'else' in html block", p.line, p.col);
                    need(rest, "'elif' needs a condition", p);
                    f.names.clear();
                    push(Tok::RBrace, "}", p.line, p.col);
                    push(Tok::KwElse, "else", p.line, p.col);
                    push(Tok::KwIf, "if", p.line, p.col);
                    append(words(rest));
                    push(Tok::LBrace, "{", p.line, p.col);
                }
                else if (head.kind == Tok::KwElse)
                {
                    if (frames_.back().kind == FrameKind::For)
                        throw CompileError("'else' inside 'for' is not supported in html block", p.line, p.col);
                    Frame &f = top(FrameKind::If, "else", p);
                    if (f.hasElse)
                        throw CompileError("second 'else' in html block", p.line, p.col);
                    noArgs(rest, "else");
                    f.hasElse = true;
                    f.names.clear();
                    push(Tok::RBrace, "}", p.line, p.col);
                    push(Tok::KwElse, "else", p.line, p.col);
                    push(Tok::LBrace, "{", p.line, p.col);
                }
                else if (head.kind == Tok::Ident && (word == "endif" || word == "endfor"))
                {
                    top(word == "endif" ? FrameKind::If : FrameKind::For, word.c_str(), p);
                    noArgs(rest, word);
                    frames_.pop_back();
                    push(Tok::RBrace, "}", p.line, p.col);
                }
                else if (head.kind == Tok::KwFor)
                    forLoop(rest, p);
                else if (head.kind == Tok::Ident && word == "set")
                    set(rest, p);
                else if (head.kind == Tok::Ident && word == "endraw")
                    throw CompileError("'endraw' without 'raw' in html block", p.line, p.col);
                else
                    throw CompileError("unknown tag '" + word +
                                           "' in html block; expected if, elif, else, endif, for, endfor, set or raw",
                                       p.line, p.col);
            }

            void finish(int line, int col)
            {
                if (frames_.size() > 1)
                {
                    const Frame &f = frames_.back();
                    throw CompileError(std::string("'{% ") + (f.kind == FrameKind::If ? "if" : "for") +
                                           " %}' is not closed in html block",
                                       f.line, f.col);
                }
                Token t{Tok::RBrace, "}", line, col};
                t.endLine = line;
                out_.push_back(t);
            }

            void start(int line, int col)
            {
                push(Tok::KwHtml, "html", line, col);
                push(Tok::LBrace, "{", line, col);
                push(Tok::KwVar, "var*", line, col);
                push(Tok::Ident, acc_, line, col);
                push(Tok::Assign, "=", line, col);
                push(Tok::String, "", line, col);
                push(Tok::Semi, ";", line, col);
            }

        private:
            std::vector<Token> &out_;
            std::string acc_;
            std::vector<Frame> frames_;

            void open(FrameKind kind, const Part &p)
            {
                Frame f;
                f.kind = kind;
                f.line = p.line;
                f.col = p.col;
                frames_.push_back(f);
            }

            void push(Tok kind, const std::string &text, int line, int col)
            {
                out_.push_back(Token{kind, text, line, col});
            }

            void append(const std::vector<Token> &t)
            {
                out_.insert(out_.end(), t.begin(), t.end());
            }

            static std::vector<Token> lex(const Part &p)
            {
                Lexer sub(p.text, p.innerLine, p.innerCol);
                std::vector<Token> t = sub.tokenize();
                t.pop_back();
                return t;
            }

            static std::vector<Token> words(std::vector<Token> t)
            {
                for (size_t i = 0; i < t.size(); ++i)
                {
                    if (t[i].kind != Tok::Ident || (i > 0 && t[i - 1].kind == Tok::Dot))
                        continue;
                    if (t[i].text == "and")
                        t[i].kind = Tok::AndAnd;
                    else if (t[i].text == "or")
                        t[i].kind = Tok::OrOr;
                    else if (t[i].text == "not")
                        t[i].kind = Tok::Bang;
                }
                return t;
            }

            static std::vector<std::vector<Token>> split(const std::vector<Token> &t, Tok sep, int base)
            {
                std::vector<std::vector<Token>> segs(1);
                int depth = 0;
                for (const Token &k : t)
                {
                    if (k.kind == Tok::LParen || k.kind == Tok::LBracket || k.kind == Tok::LBrace)
                        ++depth;
                    else if (k.kind == Tok::RParen || k.kind == Tok::RBracket || k.kind == Tok::RBrace)
                        --depth;
                    if (k.kind == sep && depth == base)
                    {
                        segs.emplace_back();
                        continue;
                    }
                    segs.back().push_back(k);
                }
                return segs;
            }

            static size_t closing(const std::vector<Token> &t, size_t open)
            {
                int depth = 0;
                for (size_t i = open; i < t.size(); ++i)
                {
                    if (t[i].kind == Tok::LParen)
                        ++depth;
                    else if (t[i].kind == Tok::RParen && --depth == 0)
                        return i;
                }
                return t.size();
            }

            static void need(const std::vector<Token> &t, const char *msg, const Part &p)
            {
                if (t.empty())
                    throw CompileError(msg, p.line, p.col);
            }

            static void noArgs(const std::vector<Token> &t, const std::string &word)
            {
                if (!t.empty())
                    throw CompileError("unexpected " + std::string(tokName(t[0].kind)) + " after '" + word +
                                           "' in html block",
                                       t[0].line, t[0].col);
            }

            Frame &top(FrameKind kind, const char *word, const Part &p)
            {
                Frame &f = frames_.back();
                if (f.kind == kind)
                    return f;
                std::string msg = std::string("'") + word + "' without '" + (kind == FrameKind::If ? "if" : "for") + "'";
                if (f.kind != FrameKind::Root)
                    msg += std::string(" (expected '") + (f.kind == FrameKind::If ? "endif" : "endfor") + "')";
                throw CompileError(msg + " in html block", p.line, p.col);
            }

            std::vector<Token> str(const std::vector<Token> &v) const
            {
                int line = v.empty() ? 0 : v[0].line, col = v.empty() ? 0 : v[0].col;
                std::vector<Token> r{{Tok::LParen, "(", line, col},
                                     {Tok::String, "", line, col},
                                     {Tok::Plus, "+", line, col},
                                     {Tok::LParen, "(", line, col}};
                r.insert(r.end(), v.begin(), v.end());
                r.push_back({Tok::RParen, ")", line, col});
                r.push_back({Tok::RParen, ")", line, col});
                return r;
            }

            static std::vector<Token> call(const std::string &fn, const std::vector<std::vector<Token>> &args, int line,
                                           int col)
            {
                std::vector<Token> r{{Tok::Ident, "html", line, col},
                                     {Tok::Dot, ".", line, col},
                                     {Tok::Ident, fn, line, col},
                                     {Tok::LParen, "(", line, col}};
                for (size_t i = 0; i < args.size(); ++i)
                {
                    if (i)
                        r.push_back({Tok::Comma, ",", line, col});
                    r.insert(r.end(), args[i].begin(), args[i].end());
                }
                r.push_back({Tok::RParen, ")", line, col});
                return r;
            }

            std::vector<Token> filter(const std::vector<Token> &v, const std::vector<Token> &seg, bool &raw,
                                      const Part &p)
            {
                if (seg.empty() || seg[0].kind != Tok::Ident)
                    throw CompileError("expected a filter name after '|' in html block",
                                       seg.empty() ? p.line : seg[0].line, seg.empty() ? p.col : seg[0].col);
                const Token &name = seg[0];
                std::vector<std::vector<Token>> args;
                if (seg.size() > 1)
                {
                    if (seg[1].kind != Tok::LParen || seg.back().kind != Tok::RParen)
                        throw CompileError("unexpected " + std::string(tokName(seg[1].kind)) + " after filter '" +
                                               name.text + "'",
                                           seg[1].line, seg[1].col);
                    std::vector<Token> inner(seg.begin() + 2, seg.end() - 1);
                    if (!inner.empty())
                        args = split(inner, Tok::Comma, 0);
                    for (const auto &a : args)
                        if (a.empty())
                            throw CompileError("empty argument of filter '" + name.text + "'", name.line, name.col);
                }
                auto arity = [&](size_t lo, size_t hi)
                {
                    if (args.size() < lo || args.size() > hi)
                        throw CompileError("filter '" + name.text + "' takes " +
                                               (lo == hi ? std::to_string(lo) : std::to_string(lo) + " or " + std::to_string(hi)) +
                                               " argument" + (hi == 1 ? "" : "s") + ", got " + std::to_string(args.size()),
                                           name.line, name.col);
                };
                int line = name.line, col = name.col;
                const std::string &n = name.text;
                if (n == "safe")
                {
                    arity(0, 0);
                    raw = true;
                    return v;
                }
                if (n == "escape" || n == "e")
                {
                    arity(0, 0);
                    raw = true;
                    return call("Escape", {str(v)}, line, col);
                }
                static const std::pair<const char *, const char *> unary[] = {
                    {"upper", "Upper"}, {"lower", "Lower"}, {"trim", "Trim"}, {"capitalize", "Capitalize"}, {"title", "Title"}};
                for (const auto &[jinja, fn] : unary)
                    if (n == jinja)
                    {
                        arity(0, 0);
                        return call(fn, {str(v)}, line, col);
                    }
                if (n == "replace")
                {
                    arity(2, 2);
                    return call("Replace", {str(v), args[0], args[1]}, line, col);
                }
                if (n == "join")
                {
                    arity(0, 1);
                    std::vector<Token> sep{{Tok::String, "", line, col}};
                    if (!args.empty())
                        sep = args[0];
                    return call("Join", {v, sep}, line, col);
                }
                if (n == "truncate")
                {
                    arity(1, 1);
                    return call("Truncate", {str(v), args[0]}, line, col);
                }
                if (n == "length" || n == "count")
                {
                    arity(0, 0);
                    std::vector<Token> r{{Tok::Ident, "len", line, col}, {Tok::LParen, "(", line, col}};
                    r.insert(r.end(), v.begin(), v.end());
                    r.push_back({Tok::RParen, ")", line, col});
                    return r;
                }
                if (n == "string")
                {
                    arity(0, 0);
                    return str(v);
                }
                throw CompileError("unknown filter '" + n +
                                       "' in html block; known filters: safe, escape, e, upper, lower, trim, capitalize, "
                                       "title, replace, join, truncate, length, count, string",
                                   line, col);
            }

            void forLoop(const std::vector<Token> &rest, const Part &p)
            {
                size_t in = 0;
                while (in < rest.size() && rest[in].kind != Tok::KwIn)
                    ++in;
                if (in == rest.size() || in == 0)
                    throw CompileError("expected 'for name in items' in html block", p.line, p.col);
                std::vector<Token> head(rest.begin(), rest.begin() + in + 1);
                std::vector<Token> iter = words(std::vector<Token>(rest.begin() + in + 1, rest.end()));
                need(iter, "'for' needs something to iterate over", p);
                if (iter.size() >= 3 && iter[0].kind == Tok::Ident && iter[0].text == "range" &&
                    iter[1].kind == Tok::LParen && closing(iter, 1) == iter.size() - 1)
                {
                    std::vector<Token> inner(iter.begin() + 2, iter.end() - 1);
                    std::vector<std::vector<Token>> args = inner.empty() ? std::vector<std::vector<Token>>{} : split(inner, Tok::Comma, 0);
                    if (args.empty() || args.size() > 2)
                        throw CompileError("range() takes 1 or 2 arguments in html block", iter[0].line, iter[0].col);
                    std::vector<Token> r;
                    if (args.size() == 1)
                        r.push_back({Tok::Int, "0", iter[0].line, iter[0].col});
                    else
                        r = args[0];
                    r.push_back({Tok::DotDot, "..", iter[0].line, iter[0].col});
                    r.insert(r.end(), args.back().begin(), args.back().end());
                    iter = r;
                }
                push(Tok::KwFor, "for", p.line, p.col);
                append(head);
                append(iter);
                push(Tok::LBrace, "{", p.line, p.col);
                open(FrameKind::For, p);
            }

            void set(const std::vector<Token> &rest, const Part &p)
            {
                if (rest.size() < 3 || rest[0].kind != Tok::Ident || rest[1].kind != Tok::Assign)
                    throw CompileError("expected 'set name = value' in html block", p.line, p.col);
                const Token &name = rest[0];
                Frame &f = frames_.back();
                if (!f.names.count(name.text))
                {
                    push(Tok::KwVar, "var*", p.line, p.col);
                    f.names.insert(name.text);
                }
                out_.push_back(name);
                out_.push_back(rest[1]);
                append(words(std::vector<Token>(rest.begin() + 2, rest.end())));
                push(Tok::Semi, ";", p.line, p.col);
            }
        };
    }

    bool Lexer::atHtmlBlock(const std::vector<Token> &out) const
    {
        if (src_.compare(pos_, 4, "html") != 0 || (pos_ + 4 < src_.size() && identChar(src_[pos_ + 4])))
            return false;
        if (!out.empty())
        {
            Tok k = out.back().kind;
            if (k == Tok::Dot || k == Tok::KwStruct || k == Tok::KwInterface || k == Tok::KwFn)
                return false;
        }
        size_t p = pos_ + 4;
        while (p < src_.size() && (src_[p] == ' ' || src_[p] == '\t'))
            ++p;
        return p < src_.size() && src_[p] == '{';
    }

    void Lexer::lexHtml(std::vector<Token> &out, int line, int col)
    {
        while (peek() != '{')
            advance();
        advance();
        size_t bodyStart = pos_;

        std::vector<Part> parts;
        Part text;
        text.line = line_;
        text.col = col_;
        auto pushText = [&]()
        {
            if (!text.text.empty())
                parts.push_back(text);
        };
        auto startText = [&]()
        {
            text = Part{};
            text.line = line_;
            text.col = col_;
        };

        auto scanTag = [&](char opener) -> Part
        {
            Part part;
            char close = opener == '{' ? '}' : opener;
            part.kind = opener == '{' ? PartKind::Expr : opener == '%' ? PartKind::Stmt : PartKind::Comment;
            part.line = line_;
            part.col = col_;
            advance();
            advance();
            if (peek() == '-')
            {
                part.trimBefore = true;
                advance();
            }
            part.innerLine = line_;
            part.innerCol = col_;
            size_t start = pos_;
            int braces = 0;
            while (true)
            {
                if (atEnd())
                    throw CompileError(std::string("unterminated '{") + opener + "' in html block", part.line,
                                       part.col);
                char c = peek();
                if (part.kind != PartKind::Comment && braces > 0)
                {
                    if (c == '{')
                        ++braces;
                    else if (c == '}')
                        --braces;
                    advance();
                    continue;
                }
                if (part.kind != PartKind::Comment && c == '{')
                {
                    ++braces;
                    advance();
                    continue;
                }
                if (part.kind != PartKind::Comment && (c == '"' || c == '\'' || c == '`'))
                {
                    advance();
                    while (!atEnd() && peek() != c && (c == '`' || peek() != '\n'))
                    {
                        if (peek() == '\\' && c != '`')
                            advance();
                        if (!atEnd())
                            advance();
                    }
                    if (!atEnd() && peek() == c)
                        advance();
                    continue;
                }
                if (c == '-' && peek(1) == close && peek(2) == '}')
                {
                    part.text = src_.substr(start, pos_ - start);
                    part.trimAfter = true;
                    advance();
                    advance();
                    advance();
                    return part;
                }
                if (c == close && peek(1) == '}')
                {
                    part.text = src_.substr(start, pos_ - start);
                    advance();
                    advance();
                    return part;
                }
                advance();
            }
        };

        auto endRawAt = [&]() -> size_t
        {
            size_t p = pos_ + 2;
            if (p < src_.size() && src_[p] == '-')
                ++p;
            while (p < src_.size() && isSpace(src_[p]))
                ++p;
            if (src_.compare(p, 6, "endraw") != 0)
                return 0;
            p += 6;
            while (p < src_.size() && isSpace(src_[p]))
                ++p;
            if (p < src_.size() && src_[p] == '-')
                ++p;
            if (src_.compare(p, 2, "%}") != 0)
                return 0;
            return p + 2;
        };

        int depth = 0;
        int endLine = 0, endCol = 0;
        size_t bodyEnd = 0;
        while (true)
        {
            if (atEnd())
                throw CompileError("unterminated html block", line, col);
            char c = peek();
            if (c == '{' && (peek(1) == '{' || peek(1) == '%' || peek(1) == '#'))
            {
                pushText();
                Part tag = scanTag(peek(1));
                parts.push_back(tag);
                if (tag.kind == PartKind::Stmt && trim(tag.text) == "raw")
                {
                    parts.back().kind = PartKind::Comment;
                    startText();
                    while (true)
                    {
                        if (atEnd())
                            throw CompileError("'{% raw %}' is not closed in html block", tag.line, tag.col);
                        if (peek() == '{' && peek(1) == '%')
                        {
                            size_t end = endRawAt();
                            if (end)
                            {
                                pushText();
                                Part close;
                                close.kind = PartKind::Comment;
                                close.line = line_;
                                close.col = col_;
                                while (pos_ < end)
                                    advance();
                                parts.push_back(close);
                                break;
                            }
                        }
                        text.text += advance();
                    }
                }
                startText();
                continue;
            }
            if (c == '{')
                ++depth;
            else if (c == '}')
            {
                if (depth == 0)
                {
                    bodyEnd = pos_;
                    endLine = line_;
                    endCol = col_;
                    advance();
                    break;
                }
                --depth;
            }
            text.text += advance();
        }
        pushText();

        int indent = blockIndent(src_.substr(bodyStart, bodyEnd - bodyStart));
        for (Part &p : parts)
            if (p.kind == PartKind::Text)
                p.text = dedent(p.text, indent);

        for (size_t i = 0; i < parts.size(); ++i)
        {
            if (!isTag(parts, i) || i == 0 || parts[i - 1].kind != PartKind::Text)
                continue;
            std::string &prev = parts[i - 1].text;
            size_t nl = prev.rfind('\n');
            if (nl != std::string::npos)
            {
                if (allBlank(prev, nl + 1))
                    prev.erase(nl + 1);
            }
            else if (allBlank(prev, 0) && (i == 1 || isTag(parts, i - 2)))
                prev.clear();
        }
        for (size_t i = 0; i < parts.size(); ++i)
        {
            if (parts[i].kind == PartKind::Text)
                continue;
            if (parts[i].trimBefore && i > 0 && parts[i - 1].kind == PartKind::Text)
            {
                std::string &prev = parts[i - 1].text;
                while (!prev.empty() && isSpace(prev.back()))
                    prev.pop_back();
            }
            if (i + 1 < parts.size() && parts[i + 1].kind == PartKind::Text)
            {
                std::string &next = parts[i + 1].text;
                if (parts[i].trimAfter)
                {
                    size_t k = 0;
                    while (k < next.size() && isSpace(next[k]))
                        ++k;
                    next.erase(0, k);
                }
                else if (isTag(parts, i))
                {
                    if (next.compare(0, 1, "\n") == 0)
                        next.erase(0, 1);
                    else if (next.compare(0, 2, "\r\n") == 0)
                        next.erase(0, 2);
                }
            }
        }
        if (!parts.empty() && parts.front().kind == PartKind::Text)
        {
            std::string &first = parts.front().text;
            size_t k = 0;
            while (k < first.size() && isBlank(first[k]))
                ++k;
            if (k < first.size() && first[k] == '\n')
                ++k;
            first.erase(0, k);
        }
        if (!parts.empty() && parts.back().kind == PartKind::Text)
        {
            std::string &last = parts.back().text;
            while (!last.empty() && isBlank(last.back()))
                last.pop_back();
            if (!last.empty() && last.back() == '\n')
                last.pop_back();
        }

        std::string acc = "$html" + std::to_string(line) + "_" + std::to_string(col);
        Emitter em(out, acc);
        em.start(line, col);
        for (const Part &p : parts)
        {
            if (p.kind == PartKind::Text)
                em.text(p);
            else if (p.kind == PartKind::Expr)
                em.expr(p);
            else if (p.kind == PartKind::Stmt)
                em.stmt(p);
        }
        em.finish(endLine, endCol);
    }

}
