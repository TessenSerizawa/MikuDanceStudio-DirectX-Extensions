// ===========================================================================
// MikuDanceStudio effect front end - .fx parser (see fx_document.hpp)
// ===========================================================================
// A small top-level HLSL scanner: it understands declarations, functions,
// structs, cbuffers and effect-only constructs well enough to record them
// and cut the effect-only parts out of the source.  Function bodies are
// skipped as balanced braces; HLSL expressions are never evaluated except for
// simple numeric initialisers.
// ===========================================================================
#include "mikudancestudio/effect/fx_document.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <regex>

namespace mikudancestudio::effect {
namespace {

enum class TokenKind { Identifier, Number, String, Punct, Directive, End };

struct Token {
    TokenKind kind = TokenKind::End;
    std::string text;
    std::size_t begin = 0; // byte offset in the source
    std::size_t end = 0;
    int line = 1;    // line in the original file (after #line)
    int fileId = -1; // index into the #line file names, -1: the source itself
};

bool IsIdentStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}
bool IsIdentChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

std::vector<Token> Tokenize(const std::string& s, std::vector<std::string>* files) {
    std::vector<Token> tokens;
    std::size_t i = 0;
    int line = 1;
    int fileId = -1;
    bool lineStart = true;
    const std::size_t n = s.size();
    while (i < n) {
        const char c = s[i];
        if (c == '\n') {
            ++line;
            ++i;
            lineStart = true;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '/') {
            while (i < n && s[i] != '\n')
                ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && s[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(s[i] == '*' && s[i + 1] == '/')) {
                if (s[i] == '\n')
                    ++line;
                ++i;
            }
            i = (std::min)(n, i + 2);
            continue;
        }
        Token t;
        t.begin = i;
        t.line = line;
        t.fileId = fileId;
        if (c == '#' && lineStart) {
            const std::size_t directiveBegin = i;
            while (i < n && s[i] != '\n') {
                if (s[i] == '\\' && i + 1 < n && s[i + 1] == '\n') {
                    ++line;
                    i += 2;
                    continue;
                }
                ++i;
            }
            // Directives left after preprocessing (#line from FXC's
            // preprocessor, #pragma) can sit anywhere, even inside a pass
            // block; none of them matters to the effect structure, so they
            // are not tokens at all.  (They stay in the HLSL text.)  #line
            // keeps error positions in terms of the original files.
            static const std::regex lineRe(R"re(^#\s*line\s+(\d+)(\s+"([^"]*)")?)re");
            std::smatch m;
            const std::string directive = s.substr(directiveBegin, i - directiveBegin);
            if (std::regex_search(directive, m, lineRe)) {
                line = std::atoi(m[1].str().c_str()) - 1; // the newline that follows adds 1
                if (m[3].matched && files != nullptr) {
                    const std::string name = m[3].str();
                    auto found = std::find(files->begin(), files->end(), name);
                    fileId = static_cast<int>(found - files->begin());
                    if (found == files->end())
                        files->push_back(name);
                }
            }
            continue;
        } else if (IsIdentStart(c)) {
            while (i < n && IsIdentChar(s[i]))
                ++i;
            t.kind = TokenKind::Identifier;
        } else if (std::isdigit(static_cast<unsigned char>(c)) ||
                   (c == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(s[i + 1])))) {
            if (c == '0' && i + 1 < n && (s[i + 1] == 'x' || s[i + 1] == 'X')) {
                i += 2;
                while (i < n && std::isxdigit(static_cast<unsigned char>(s[i])))
                    ++i;
            } else {
                while (i < n && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.'))
                    ++i;
                if (i < n && (s[i] == 'e' || s[i] == 'E')) {
                    ++i;
                    if (i < n && (s[i] == '+' || s[i] == '-'))
                        ++i;
                    while (i < n && std::isdigit(static_cast<unsigned char>(s[i])))
                        ++i;
                }
            }
            while (i < n && std::isalpha(static_cast<unsigned char>(s[i]))) // f, h, u, l suffixes
                ++i;
            t.kind = TokenKind::Number;
        } else if (c == '"') {
            ++i;
            while (i < n && s[i] != '"') {
                if (s[i] == '\\' && i + 1 < n)
                    ++i;
                if (s[i] == '\n')
                    ++line;
                ++i;
            }
            i = (std::min)(n, i + 1);
            t.kind = TokenKind::String;
        } else {
            ++i;
            if (c == ':' && i < n && s[i] == ':')
                ++i; // "::"
            t.kind = TokenKind::Punct;
        }
        lineStart = false;
        t.end = i;
        t.text = s.substr(t.begin, t.end - t.begin);
        tokens.push_back(std::move(t));
    }
    Token end;
    end.kind = TokenKind::End;
    end.begin = end.end = n;
    end.line = line;
    tokens.push_back(end);
    return tokens;
}

std::string Lower(std::string text) {
    for (auto& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string Upper(std::string text) {
    for (auto& c : text)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

std::string Trim(const std::string& text) {
    std::size_t b = 0, e = text.size();
    while (b < e && std::isspace(static_cast<unsigned char>(text[b])))
        ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(text[e - 1])))
        --e;
    return text.substr(b, e - b);
}

std::string Unquote(const std::string& text) {
    // Concatenates adjacent string literals: "a" "b" -> ab
    std::string out;
    bool inside = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '"') {
            inside = !inside;
            continue;
        }
        if (!inside)
            continue;
        if (c == '\\' && i + 1 < text.size()) {
            const char e = text[++i];
            out += e == 'n' ? '\n' : e == 't' ? '\t' : e;
            continue;
        }
        out += c;
    }
    return out;
}

FxParameterClass ClassifyType(const std::string& type) {
    const std::string t = Lower(type.substr(0, type.find('<')));
    if (t.rfind("texture", 0) == 0)
        return FxParameterClass::Texture;
    if (t.rfind("sampler", 0) == 0)
        return FxParameterClass::Sampler; // sampler, sampler2D, SamplerState, ...
    if (t.find("buffer") != std::string::npos || t.rfind("rw", 0) == 0 ||
        t.rfind("append", 0) == 0 || t.rfind("consume", 0) == 0)
        return FxParameterClass::Other;
    return FxParameterClass::Value;
}

// Numeric literals of a simple initialiser: 0.5, float4(1,0,0,1), {1,2,3}, true.
std::vector<float> ExtractDefault(const std::string& initializer) {
    std::vector<float> values;
    static const std::regex allowed(
        R"(^[\s\{\}\(\),\-\+\.0-9eEfFhHxXa-dA-D]*$)"); // checked after removing type names
    std::string text = initializer;
    static const std::regex typeNames(
        R"(\b(float|half|double|int|uint|bool|min16float|min10float|min16int|min16uint)([1-4](x[1-4])?)?\b)");
    text = std::regex_replace(text, typeNames, " ");
    text = std::regex_replace(text, std::regex(R"(\btrue\b)", std::regex::icase), " 1 ");
    text = std::regex_replace(text, std::regex(R"(\bfalse\b)", std::regex::icase), " 0 ");
    if (!std::regex_match(text, allowed))
        return {};
    static const std::regex number(R"([-+]?(0[xX][0-9a-fA-F]+|(\d+\.?\d*|\.\d+)([eE][-+]?\d+)?))");
    for (auto it = std::sregex_iterator(text.begin(), text.end(), number);
         it != std::sregex_iterator(); ++it) {
        const std::string literal = it->str();
        if (literal.find('x') != std::string::npos || literal.find('X') != std::string::npos)
            values.push_back(static_cast<float>(std::strtol(literal.c_str(), nullptr, 16)));
        else
            values.push_back(std::strtof(literal.c_str(), nullptr));
    }
    return values;
}

class Parser {
public:
    Parser(const std::string& source, FxDocument* doc)
        : src_(source), files_(), tokens_(Tokenize(source, &files_)), doc_(doc) {}

    bool Run(std::string* error) {
        while (Peek().kind != TokenKind::End) {
            if (!TopLevel()) {
                if (error != nullptr)
                    *error = (errorFile_ >= 0 && errorFile_ < static_cast<int>(files_.size())
                                  ? files_[static_cast<std::size_t>(errorFile_)] + "(" +
                                        std::to_string(errorLine_) + ")"
                                  : "line " + std::to_string(errorLine_)) +
                             ": " + error_;
                return false;
            }
        }
        BuildCleanSource();
        return true;
    }

private:
    const Token& Peek(std::size_t ahead = 0) const {
        return tokens_[(std::min)(pos_ + ahead, tokens_.size() - 1)];
    }
    const Token& Next() {
        const Token& t = tokens_[pos_];
        if (pos_ + 1 < tokens_.size())
            ++pos_;
        return t;
    }
    bool IsPunct(const Token& t, char c) const {
        return t.kind == TokenKind::Punct && t.text.size() == 1 && t.text[0] == c;
    }
    bool Fail(const std::string& message) {
        error_ = message;
        errorLine_ = Peek().line;
        errorFile_ = Peek().fileId;
        return false;
    }
    bool Expect(char c) {
        if (!IsPunct(Peek(), c))
            return Fail(std::string("expected '") + c + "' but found '" + Peek().text + "'");
        Next();
        return true;
    }
    void Cut(std::size_t begin, std::size_t end) { cuts_.emplace_back(begin, end); }

    // Skips a balanced group starting at the current open token.
    bool SkipBalanced(char open, char close) {
        if (!IsPunct(Peek(), open))
            return Fail(std::string("expected '") + open + "'");
        int depth = 0;
        while (Peek().kind != TokenKind::End) {
            const Token& t = Next();
            if (IsPunct(t, open))
                ++depth;
            else if (IsPunct(t, close) && --depth == 0)
                return true;
        }
        return Fail(std::string("unbalanced '") + open + "'");
    }

    // Raw text from the current token up to (not including) a top-level
    // terminator in `stops`.
    std::string TextUntil(const std::string& stops, bool stopAtAngle = false) {
        const std::size_t begin = Peek().begin;
        std::size_t end = begin;
        int depth = 0;
        while (Peek().kind != TokenKind::End) {
            const Token& t = Peek();
            if (t.kind == TokenKind::Punct && t.text.size() == 1) {
                const char c = t.text[0];
                if (depth == 0 && stops.find(c) != std::string::npos)
                    break;
                if (depth == 0 && stopAtAngle && c == '>')
                    break;
                if (c == '(' || c == '{' || c == '[')
                    ++depth;
                else if (c == ')' || c == '}' || c == ']')
                    --depth;
                if (depth < 0)
                    break;
            }
            end = t.end;
            Next();
        }
        return src_.substr(begin, end - begin);
    }

    bool ParseAnnotations(std::vector<FxAnnotation>* out, bool cut) {
        if (!IsPunct(Peek(), '<'))
            return true;
        const std::size_t begin = Peek().begin;
        Next();
        while (!IsPunct(Peek(), '>')) {
            if (Peek().kind == TokenKind::End)
                return Fail("unterminated annotation block");
            FxAnnotation a;
            a.type = Next().text;
            if (Peek().kind != TokenKind::Identifier)
                return Fail("annotation name expected");
            a.name = Next().text;
            if (!Expect('='))
                return false;
            const std::string raw = Trim(TextUntil(";", true));
            a.value = Lower(a.type) == "string" ? Unquote(raw) : raw;
            out->push_back(a);
            if (IsPunct(Peek(), ';'))
                Next();
        }
        const std::size_t end = Peek().end;
        Next(); // '>'
        if (cut)
            Cut(begin, end);
        return true;
    }

    bool ParseStateBlock(std::vector<FxStateAssignment>* states, FxPass* pass) {
        if (!Expect('{'))
            return false;
        while (!IsPunct(Peek(), '}')) {
            if (Peek().kind == TokenKind::End)
                return Fail("unterminated state block");
            if (IsPunct(Peek(), ';')) {
                Next();
                continue;
            }
            if (Peek().kind != TokenKind::Identifier)
                return Fail("state name expected, found '" + Peek().text + "'");
            const std::string name = Next().text;
            // technique10/11 style: SetVertexShader(CompileShader(vs_5_0, VS()));
            if (IsPunct(Peek(), '(')) {
                const std::size_t begin = Peek().begin;
                if (!SkipBalanced('(', ')'))
                    return false;
                const std::string call = src_.substr(begin, tokens_[pos_ - 1].end - begin);
                if (pass != nullptr && !ParseSetShader(name, call, pass))
                    return false;
                if (IsPunct(Peek(), ';'))
                    Next();
                continue;
            }
            FxStateAssignment st;
            st.name = name;
            if (IsPunct(Peek(), '[')) {
                Next();
                st.index = Trim(TextUntil("]"));
                if (!Expect(']'))
                    return false;
            }
            if (!Expect('='))
                return false;
            st.value = Trim(TextUntil(";"));
            if (!Expect(';'))
                return false;
            const std::string lower = Lower(name);
            if (pass != nullptr) {
                if (FxShaderCall* slot = ShaderSlot(pass, lower, false)) {
                    FxShaderCall call;
                    if (!ParseCompileExpression(st.value, &call))
                        return false;
                    *slot = call;
                    continue;
                }
                if (lower == "computeshader") {
                    if (Lower(st.value) != "null" && st.value != "0")
                        doc_->warnings.push_back("ComputeShader is not supported and was ignored");
                    continue;
                }
            }
            states->push_back(st);
        }
        Next(); // '}'
        return true;
    }

    static std::vector<std::string> SplitArguments(const std::string& text) {
        std::vector<std::string> args;
        int depth = 0;
        std::string current;
        for (char c : text) {
            if (c == '(' || c == '{' || c == '[')
                ++depth;
            else if (c == ')' || c == '}' || c == ']')
                --depth;
            if (c == ',' && depth == 0) {
                args.push_back(Trim(current));
                current.clear();
                continue;
            }
            current += c;
        }
        if (!Trim(current).empty())
            args.push_back(Trim(current));
        return args;
    }

    // "compile vs_3_0 VS(true, 1)" / "NULL" / "CompileShader(vs_5_0, VS())"
    bool ParseCompileExpression(const std::string& value, FxShaderCall* call) {
        // ConstructGSWithSO(<compile expression>, "decl"[, "decl1", ..., rasterizedStream])
        static const std::regex withSoRe(
            R"re(^\s*ConstructGSWithSO\s*\(([\s\S]*?),\s*"([^"]*)"([\s\S]*)\)\s*$)re");
        std::smatch so;
        if (std::regex_match(value, so, withSoRe)) {
            if (!ParseCompileExpression(so[1].str(), call))
                return false;
            if (!call->present())
                return Fail("ConstructGSWithSO needs a compiled shader");
            call->streamOutput = Trim(so[2].str());
            static const std::regex more(R"re(^\s*,\s*(?:"([^"]*)"|NULL|(\d+)))re");
            std::string rest = so[3].str();
            for (std::smatch m; std::regex_search(rest, m, more); rest = m.suffix().str()) {
                if (m[2].matched)
                    call->rasterizedStream = std::stoi(m[2].str());
                else
                    call->extraStreamOutputs.push_back(Trim(m[1].str()));
            }
            if (!Trim(rest).empty() || call->extraStreamOutputs.size() > 3 || call->rasterizedStream > 3)
                return Fail("ConstructGSWithSO(shader, \"decl0\"[, \"decl1\", \"decl2\", \"decl3\"]"
                            "[, rasterizedStream])");
            return true;
        }
        static const std::regex compileRe(
            R"(^\s*compile\s+([A-Za-z0-9_]+)\s+([A-Za-z_][A-Za-z0-9_]*)\s*\(([\s\S]*)\)\s*$)");
        static const std::regex compileShaderRe(
            R"(^\s*CompileShader\s*\(\s*([A-Za-z0-9_]+)\s*,\s*([A-Za-z_][A-Za-z0-9_]*)\s*\(([\s\S]*)\)\s*\)\s*$)");
        std::smatch m;
        if (std::regex_match(value, m, compileRe) || std::regex_match(value, m, compileShaderRe)) {
            call->profile = Lower(m[1].str());
            call->function = m[2].str();
            call->arguments = SplitArguments(m[3].str());
            return true;
        }
        const std::string v = Lower(Trim(value));
        if (v == "null" || v == "0" || v.empty())
            return true;
        return Fail("unsupported shader assignment '" + Trim(value) +
                    "' (use: compile <profile> Function(args))");
    }

    // "VertexShader" ... "DomainShader" (or SetVertexShader ... with `set`).
    static FxShaderCall* ShaderSlot(FxPass* pass, const std::string& lower, bool set) {
        const std::string n = set ? (lower.rfind("set", 0) == 0 ? lower.substr(3) : std::string())
                                  : lower;
        if (n == "vertexshader")
            return &pass->vertexShader;
        if (n == "pixelshader")
            return &pass->pixelShader;
        if (n == "geometryshader")
            return &pass->geometryShader;
        if (n == "hullshader")
            return &pass->hullShader;
        if (n == "domainshader")
            return &pass->domainShader;
        if (n == "computeshader")
            return &pass->computeShader;
        return nullptr;
    }

    bool ParseSetShader(const std::string& name, const std::string& call, FxPass* pass) {
        const std::string lower = Lower(name);
        std::string inner = Trim(call);
        if (inner.size() >= 2)
            inner = inner.substr(1, inner.size() - 2); // strip outer parens
        if (FxShaderCall* slot = ShaderSlot(pass, lower, true)) {
            FxShaderCall shader;
            if (!ParseCompileExpression(inner, &shader))
                return false;
            *slot = shader;
            return true;
        }
        if (lower == "setcomputeshader") {
            if (Lower(Trim(inner)) != "null" && Trim(inner) != "0")
                doc_->warnings.push_back(name + " is not supported and was ignored");
            return true;
        }
        // SetBlendState(...) etc.: keep as raw state for the runtime to report.
        pass->states.push_back({name, "", Trim(inner)});
        return true;
    }

    bool ParseTechnique() {
        const std::size_t begin = Peek().begin;
        Next(); // technique keyword
        FxTechnique tech;
        if (Peek().kind == TokenKind::Identifier)
            tech.name = Next().text;
        if (!ParseAnnotations(&tech.annotations, false) || !Expect('{'))
            return false;
        while (!IsPunct(Peek(), '}')) {
            if (Peek().kind == TokenKind::End)
                return Fail("unterminated technique");
            if (Lower(Peek().text) != "pass")
                return Fail("'pass' expected in technique '" + tech.name + "'");
            Next();
            FxPass pass;
            if (Peek().kind == TokenKind::Identifier)
                pass.name = Next().text;
            if (!ParseAnnotations(&pass.annotations, false) ||
                !ParseStateBlock(&pass.states, &pass))
                return false;
            tech.passes.push_back(std::move(pass));
        }
        const std::size_t end = Peek().end;
        Next(); // '}'
        if (IsPunct(Peek(), ';'))
            Next();
        Cut(begin, end);
        doc_->techniques.push_back(std::move(tech));
        return true;
    }

    static bool IsModifier(const std::string& word) {
        static const char* const kModifiers[] = {
            "static", "const", "uniform", "extern", "shared", "volatile", "precise",
            "groupshared", "inline", "row_major", "column_major", "snorm", "unorm",
            "nointerpolation", "linear", "centroid", "noperspective", "sample", "export"};
        for (const char* m : kModifiers) {
            if (word == m)
                return true;
        }
        return false;
    }

    // Parses "type" including template arguments and :: qualification.
    bool ParseType(std::string* type) {
        if (Peek().kind != TokenKind::Identifier)
            return Fail("type expected, found '" + Peek().text + "'");
        const std::size_t begin = Peek().begin;
        Next();
        while (Peek().text == "::" && Peek(1).kind == TokenKind::Identifier) {
            Next();
            Next();
        }
        if (IsPunct(Peek(), '<')) {
            // Template arguments directly after the type name.
            int depth = 0;
            while (Peek().kind != TokenKind::End) {
                const Token& t = Next();
                if (IsPunct(t, '<'))
                    ++depth;
                else if (IsPunct(t, '>') && --depth == 0)
                    break;
            }
        }
        *type = src_.substr(begin, tokens_[pos_ - 1].end - begin);
        return true;
    }

    bool ParseFunctionRest(const std::string& returnType, const std::string& name) {
        FxFunction fn;
        fn.returnType = returnType;
        fn.name = name;
        const std::size_t open = Peek().end; // after '('
        if (!SkipBalanced('(', ')'))
            return false;
        const std::size_t close = tokens_[pos_ - 1].begin;
        for (const std::string& param : SplitArguments(src_.substr(open, close - open))) {
            if (param.empty() || Lower(param) == "void")
                continue;
            FxFunctionParameter p;
            std::string decl = param;
            const auto eq = decl.find('=');
            if (eq != std::string::npos) {
                p.defaultValue = Trim(decl.substr(eq + 1));
                decl = Trim(decl.substr(0, eq));
            }
            p.text = decl;
            std::string head = decl.substr(0, decl.find(':'));
            head = head.substr(0, head.find('['));
            static const std::regex word(R"([A-Za-z_][A-Za-z0-9_]*)");
            std::vector<std::string> words;
            for (auto it = std::sregex_iterator(head.begin(), head.end(), word);
                 it != std::sregex_iterator(); ++it)
                words.push_back(it->str());
            if (words.empty())
                continue;
            p.name = words.back();
            p.isUniform = std::find(words.begin(), words.end(), "uniform") != words.end();
            fn.parameters.push_back(p);
        }
        if (IsPunct(Peek(), ':')) {
            Next();
            fn.returnSemantic = Next().text;
        }
        fn.attributes = attributes_;
        if (IsPunct(Peek(), '{')) {
            const std::size_t bodyBegin = Peek().begin;
            if (!SkipBalanced('{', '}'))
                return false;
            fn.body = src_.substr(bodyBegin, tokens_[pos_ - 1].end - bodyBegin);
        } else if (!Expect(';')) {
            return false;
        }
        doc_->functions.push_back(std::move(fn));
        return true;
    }

    // Declaration(s) or function starting at the current token.
    bool ParseDeclaration(const std::string& cbuffer) {
        bool isStatic = false;
        bool isShared = false;
        // [attributes]
        attributes_.clear();
        while (IsPunct(Peek(), '[')) {
            const std::size_t b = Peek().begin;
            if (!SkipBalanced('[', ']'))
                return false;
            attributes_ += src_.substr(b, tokens_[pos_ - 1].end - b) + "\n";
        }
        while (Peek().kind == TokenKind::Identifier && IsModifier(Peek().text) &&
               Peek(1).kind == TokenKind::Identifier) {
            const Token& t = Next();
            if (t.text == "static" || t.text == "const" || t.text == "groupshared")
                isStatic = true;
            if (t.text == "shared") {
                isShared = true;
                Cut(t.begin, t.end); // effect-pool keyword, unknown to DXC
            }
        }
        std::string type;
        if (!ParseType(&type))
            return false;
        if (IsPunct(Peek(), ';')) { // e.g. "struct X;" style forward use
            Next();
            return true;
        }
        if (Peek().kind != TokenKind::Identifier)
            return Fail("name expected after type '" + type + "'");
        std::string name = Next().text;
        if (IsPunct(Peek(), '('))
            return ParseFunctionRest(type, name);

        for (;;) {
            FxParameter p;
            p.type = type;
            p.name = name;
            p.cbuffer = cbuffer;
            p.isStatic = isStatic;
            p.isShared = isShared;
            p.klass = ClassifyType(type);
            while (IsPunct(Peek(), '[')) {
                const std::size_t b = Peek().begin;
                if (!SkipBalanced('[', ']'))
                    return false;
                p.arraySuffix += src_.substr(b, tokens_[pos_ - 1].end - b);
            }
            while (IsPunct(Peek(), ':')) {
                const std::size_t colon = Next().begin;
                const std::string word = Next().text;
                const std::string lower = Lower(word);
                if (lower == "register" || lower == "packoffset") {
                    const std::size_t b = Peek().end;
                    if (!SkipBalanced('(', ')'))
                        return false;
                    if (!cbuffer.empty() && p.klass == FxParameterClass::Value)
                        Cut(colon, tokens_[pos_ - 1].end); // offsets in a flattened cbuffer
                    else if (lower == "register")
                        p.registerHint =
                            Lower(Trim(src_.substr(b, tokens_[pos_ - 1].begin - b)));
                } else {
                    p.semantic = Upper(word);
                }
            }
            if (!ParseAnnotations(&p.annotations, true))
                return false;
            if (p.klass == FxParameterClass::Sampler && IsPunct(Peek(), '{')) {
                // D3D10 style: SamplerState S { Filter = ...; };
                const std::size_t cutBegin = Peek().begin;
                if (!ParseStateBlock(&p.samplerStates, nullptr))
                    return false;
                Cut(cutBegin, tokens_[pos_ - 1].end);
            } else if (IsPunct(Peek(), '=')) {
                const std::size_t cutBegin = Peek().begin;
                Next();
                if (Lower(Peek().text) == "sampler_state" ||
                    (p.klass == FxParameterClass::Sampler && IsPunct(Peek(), '{'))) {
                    if (Lower(Peek().text) == "sampler_state")
                        Next();
                    if (!ParseStateBlock(&p.samplerStates, nullptr))
                        return false;
                    Cut(cutBegin, tokens_[pos_ - 1].end);
                } else if (p.klass == FxParameterClass::Texture) {
                    // `texture T = ...` initialisers are effect-only.
                    p.initializer = Trim(TextUntil(",;"));
                    Cut(cutBegin, tokens_[pos_ - 1].end);
                } else {
                    p.initializer = Trim(TextUntil(",;"));
                    p.defaultValue = ExtractDefault(p.initializer);
                }
            }
            doc_->parameters.push_back(std::move(p));
            if (IsPunct(Peek(), ',')) {
                Next();
                if (Peek().kind != TokenKind::Identifier)
                    return Fail("declarator expected after ','");
                name = Next().text;
                continue;
            }
            return Expect(';');
        }
    }

    // The effect keeps one constant buffer, so the braces of every cbuffer are
    // removed and its members become ordinary globals (the same names in HLSL;
    // the host writes them at the offsets reflection reports).
    bool ParseConstantBuffer() {
        const std::size_t cbufferBegin = Next().begin; // cbuffer / tbuffer
        doc_->hasConstantBuffer = true;
        std::string name;
        if (Peek().kind == TokenKind::Identifier)
            name = Next().text;
        while (IsPunct(Peek(), ':')) {
            Next();
            Next(); // register
            if (IsPunct(Peek(), '(') && !SkipBalanced('(', ')'))
                return false;
        }
        if (!IsPunct(Peek(), '{'))
            return Expect('{');
        Cut(cbufferBegin, Next().end);
        if (name.empty())
            name = "cbuffer";
        while (!IsPunct(Peek(), '}')) {
            if (Peek().kind == TokenKind::End)
                return Fail("unterminated cbuffer '" + name + "'");
            if (Peek().kind == TokenKind::Directive) {
                Next();
                continue;
            }
            if (!ParseDeclaration(name))
                return false;
        }
        const Token& close = Next();
        const std::size_t closeBegin = close.begin;
        std::size_t closeEnd = close.end;
        if (IsPunct(Peek(), ';'))
            closeEnd = Next().end;
        Cut(closeBegin, closeEnd);
        return true;
    }

    bool TopLevel() {
        const Token& t = Peek();
        if (t.kind == TokenKind::Directive || IsPunct(t, ';')) {
            Next();
            return true;
        }
        const std::string lower = Lower(t.text);
        if (lower == "technique" || lower == "technique9" || lower == "technique10" ||
            lower == "technique11")
            return ParseTechnique();
        if (t.text == "struct" || t.text == "class" || t.text == "interface") {
            Next();
            if (Peek().kind == TokenKind::Identifier)
                Next();
            if (IsPunct(Peek(), '{') && !SkipBalanced('{', '}'))
                return false;
            // "struct S { } s;" declares a variable too - not used by effects.
            while (!IsPunct(Peek(), ';') && Peek().kind != TokenKind::End)
                Next();
            Next();
            return true;
        }
        if (t.text == "typedef") {
            while (!IsPunct(Peek(), ';') && Peek().kind != TokenKind::End)
                Next();
            Next();
            return true;
        }
        if (t.text == "namespace") {
            Next();
            Next();
            return SkipBalanced('{', '}');
        }
        if (t.text == "cbuffer" || t.text == "tbuffer")
            return ParseConstantBuffer();
        if (t.kind == TokenKind::Identifier || IsPunct(t, '['))
            return ParseDeclaration(std::string());
        return Fail("unexpected '" + t.text + "' at file scope");
    }

    void BuildCleanSource() {
        std::sort(cuts_.begin(), cuts_.end());
        std::string out;
        out.reserve(src_.size());
        std::size_t cursor = 0;
        for (const auto& cut : cuts_) {
            if (cut.first < cursor)
                continue; // nested cut (already removed)
            out.append(src_, cursor, cut.first - cursor);
            // Keep newlines so compiler line numbers still match.
            for (std::size_t i = cut.first; i < cut.second; ++i)
                out += src_[i] == '\n' ? '\n' : ' ';
            cursor = cut.second;
        }
        out.append(src_, cursor, std::string::npos);
        doc_->cleanSource = std::move(out);
    }

    const std::string& src_;
    std::vector<std::string> files_; // file names from #line directives (before tokens_)
    std::vector<Token> tokens_;
    std::size_t pos_ = 0;
    FxDocument* doc_;
    std::vector<std::pair<std::size_t, std::size_t>> cuts_;
    std::string attributes_; // of the declaration being parsed
    std::string error_;
    int errorLine_ = 0;
    int errorFile_ = -1;
};

} // namespace

const FxParameter* FxDocument::FindParameter(const std::string& name) const {
    for (const auto& p : parameters) {
        if (p.name == name)
            return &p;
    }
    return nullptr;
}

const FxFunction* FxDocument::FindFunction(const std::string& name) const {
    for (const auto& f : functions) {
        if (f.name == name)
            return &f;
    }
    return nullptr;
}

bool FxDocument::UsesShaderModel6() const {
    for (const auto& t : techniques) {
        for (const auto& p : t.passes) {
            for (const FxShaderCall* call : {&p.vertexShader, &p.pixelShader, &p.geometryShader,
                                             &p.hullShader, &p.domainShader, &p.computeShader}) {
                const auto u = call->profile.find('_');
                if (u != std::string::npos && call->profile.compare(u, 3, "_6_") == 0)
                    return true;
            }
        }
    }
    return false;
}

bool ParseFx(const std::string& preprocessed, FxDocument* document, std::string* error) {
    *document = FxDocument{};
    Parser parser(preprocessed, document);
    return parser.Run(error);
}

bool SourceMentionsShaderModel6(const std::string& rawSource) {
    static const std::regex re(R"((\bcompile\s+|\bCompileShader\s*\(\s*)[a-zA-Z]s_6_\d)",
                               std::regex::icase);
    return std::regex_search(rawSource, re);
}

bool SourceMentionsShaderModel4Or5(const std::string& rawSource) {
    static const std::regex re(R"((\bcompile\s+|\bCompileShader\s*\(\s*)[a-zA-Z]s_[45]_\d)",
                               std::regex::icase);
    return std::regex_search(rawSource, re);
}

const char kAlphaTestVariable[] = "__mds_alphaTest";
const char kAlphaTestSource[] =
    "float4 __mds_alphaTest;\n"
    "void __mds_alpha_test(float a) {\n"
    "    if (__mds_alphaTest.x != 0) {\n"
    "        int f = (int)__mds_alphaTest.y; float r = __mds_alphaTest.z;\n"
    "        bool ok = f == 8 || (f == 2 && a < r) || (f == 3 && a == r) || (f == 4 && a <= r) ||\n"
    "                  (f == 5 && a > r) || (f == 6 && a != r) || (f == 7 && a >= r);\n"
    "        if (!ok) discard;\n"
    "    }\n"
    "}\n";

namespace {

// Expression suffix that yields the alpha of colour output 0 of a pixel
// shader's return value: ".a", ".member.a", or "" when it has none.
std::string ColourAlphaOf(const FxDocument& document, const FxFunction& fn) {
    static const std::regex semantic(R"(\s*(SV_Target|COLOR)0?\s*)", std::regex::icase);
    static const std::regex vector4(R"(\s*(float|half|fixed|min16float|min10float)4\s*)", std::regex::icase);
    if (std::regex_match(fn.returnType, vector4))
        return std::regex_match(fn.returnSemantic, semantic) ? ".a" : "";
    std::string type = fn.returnType;
    type.erase(std::remove_if(type.begin(), type.end(),
                              [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }),
               type.end());
    if (type.empty() || !std::all_of(type.begin(), type.end(), [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
        }))
        return "";
    std::smatch body, member;
    const std::regex declaration("\\bstruct\\s+" + type + "\\s*\\{([^}]*)\\}");
    if (!std::regex_search(document.cleanSource, body, declaration))
        return "";
    static const std::regex field(
        R"(\b(?:float|half|fixed|min16float|min10float)4\s+(\w+)\s*:\s*(?:SV_Target|COLOR)0?\s*;)",
        std::regex::icase);
    const std::string fields = body[1].str();
    return std::regex_search(fields, member, field) ? "." + member[1].str() + ".a" : "";
}

} // namespace

bool BuildEntryWrapper(const FxDocument& document, const FxShaderCall& call,
                       const std::string& wrapperName, std::string* wrapperSource,
                       std::string* entryPoint, std::string* error, bool alphaTest) {
    wrapperSource->clear();
    const FxFunction* fn = nullptr;
    for (const auto& f : document.functions) {
        if (f.name != call.function)
            continue;
        const auto uniforms = static_cast<std::size_t>(
            std::count_if(f.parameters.begin(), f.parameters.end(),
                          [](const FxFunctionParameter& p) { return p.isUniform; }));
        if (fn == nullptr || uniforms == call.arguments.size())
            fn = &f;
    }
    if (fn == nullptr) {
        if (error != nullptr)
            *error = "shader function '" + call.function + "' was not found";
        return false;
    }
    const bool hasUniform = std::any_of(fn->parameters.begin(), fn->parameters.end(),
                                        [](const FxFunctionParameter& p) { return p.isUniform; });
    const std::string alpha = alphaTest ? ColourAlphaOf(document, *fn) : std::string();
    // Geometry / hull / domain / compute entry points carry attributes and
    // stream / patch parameters a forwarding wrapper cannot reproduce: they are
    // copied, with the uniform parameters turned into locals.
    const char stage = call.profile.empty() ? ' ' : call.profile[0];
    const bool copy = stage == 'g' || stage == 'h' || stage == 'd' || stage == 'c';
    if (!hasUniform && call.arguments.empty() && alpha.empty()) {
        *entryPoint = fn->name;
        return true;
    }
    std::string params, forward, locals;
    std::size_t nextArg = 0;
    for (const auto& p : fn->parameters) {
        if (!forward.empty())
            forward += ", ";
        if (p.isUniform) {
            const std::size_t before = forward.size();
            if (nextArg < call.arguments.size()) {
                forward += "(" + call.arguments[nextArg++] + ")";
            } else if (!p.defaultValue.empty()) {
                forward += "(" + p.defaultValue + ")";
            } else {
                if (error != nullptr)
                    *error = "missing argument for uniform parameter '" + p.name + "' of '" +
                             fn->name + "'";
                return false;
            }
            static const std::regex qualifiers(R"(\b(uniform|const|in)\b)");
            locals += "const " + std::regex_replace(p.text.substr(0, p.text.find(':')), qualifiers, "") +
                      " = " + forward.substr(before) + "; ";
            continue;
        }
        if (!params.empty())
            params += ", ";
        params += p.text;
        forward += p.name;
    }
    if (nextArg < call.arguments.size()) {
        if (error != nullptr)
            *error = "too many arguments for '" + fn->name + "'";
        return false;
    }
    std::string& out = *wrapperSource;
    if (copy) {
        if (fn->body.empty()) {
            if (error != nullptr)
                *error = "shader function '" + call.function + "' has no body";
            return false;
        }
        out = "\n" + fn->attributes + fn->returnType + " " + wrapperName + "(" + params + ")";
        if (!fn->returnSemantic.empty())
            out += " : " + fn->returnSemantic;
        out += "\n{ " + locals + fn->body.substr(1) + "\n";
        *entryPoint = wrapperName;
        return true;
    }
    out = "\n" + fn->attributes + fn->returnType + " " + wrapperName + "(" + params + ")";
    if (!fn->returnSemantic.empty())
        out += " : " + fn->returnSemantic;
    out += " { ";
    if (!alpha.empty()) {
        out += fn->returnType + " __mds_out = " + fn->name + "(" + forward + "); __mds_alpha_test(__mds_out" +
               alpha + "); return __mds_out; }\n";
        *entryPoint = wrapperName;
        return true;
    }
    if (Lower(fn->returnType) != "void")
        out += "return ";
    out += fn->name + "(" + forward + "); }\n";
    *entryPoint = wrapperName;
    return true;
}

std::string ModernizeTypeNames(const std::string& source) {
    static const std::pair<std::regex, const char*> kRules[] = {
        {std::regex(R"(\btexture(2D)?\b)"), "Texture2D"},
        {std::regex(R"(\btexture1D\b)"), "Texture1D"},
        {std::regex(R"(\btexture3D\b)"), "Texture3D"},
        {std::regex(R"(\btextureCUBE\b)"), "TextureCube"},
    };
    std::string out = source;
    for (const auto& rule : kRules)
        out = std::regex_replace(out, rule.first, rule.second);
    return out;
}

} // namespace mikudancestudio::effect
