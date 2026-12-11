/*
 * ARB programs to GLSL ES: see opr06_arb_glsl.h.
 */
#include "opr06_arb_glsl.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace opr06arb {

// ---------------------------------------------------------------------------------------------------------------
// tokens
// ---------------------------------------------------------------------------------------------------------------
namespace {

struct Token {
    enum class Type : uint8_t { End, Ident, Number, Punct, DotDot } type = Type::End;
    std::string text;
    double number = 0.0;
    char punct = 0;
    int position = 0;
};

bool IsIdentStart(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool IsIdentChar(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// the text from the header on, to END; false: a character it does not know (its position in errorPosition)
bool Tokenize(const char *text, size_t length, size_t start, std::vector<Token> &tokens, int &errorPosition) {
    size_t i = start;
    while (i < length) {
        const char c = text[i];
        if (c == '\0') {
            break;
        }
        if (std::isspace(static_cast<unsigned char>(c))) {
            i++;
            continue;
        }
        if (c == '#') {
            while (i < length && text[i] != '\n' && text[i] != '\0') {
                i++;
            }
            continue;
        }
        Token token;
        token.position = static_cast<int>(i);
        if (std::isdigit(static_cast<unsigned char>(c)) ||
            (c == '.' && i + 1 < length && std::isdigit(static_cast<unsigned char>(text[i + 1])))) {
            size_t j = i;
            while (j < length && std::isdigit(static_cast<unsigned char>(text[j]))) {
                j++;
            }
            // "0..3" is a range, not 0. and .3
            if (j < length && text[j] == '.' && !(j + 1 < length && text[j + 1] == '.')) {
                j++;
                while (j < length && std::isdigit(static_cast<unsigned char>(text[j]))) {
                    j++;
                }
            }
            if (j < length && (text[j] == 'e' || text[j] == 'E')) {
                size_t k = j + 1;
                if (k < length && (text[k] == '+' || text[k] == '-')) {
                    k++;
                }
                if (k < length && std::isdigit(static_cast<unsigned char>(text[k]))) {
                    j = k;
                    while (j < length && std::isdigit(static_cast<unsigned char>(text[j]))) {
                        j++;
                    }
                }
            }
            if (j < length && IsIdentStart(text[j])) {
                // a texture target: 1D, 2D, 3D
                while (j < length && IsIdentChar(text[j])) {
                    j++;
                }
                token.type = Token::Type::Ident;
                token.text.assign(text + i, j - i);
            } else {
                token.type = Token::Type::Number;
                token.text.assign(text + i, j - i);
                token.number = std::strtod(token.text.c_str(), nullptr);
            }
            i = j;
        } else if (IsIdentStart(c)) {
            size_t j = i;
            while (j < length && IsIdentChar(text[j])) {
                j++;
            }
            token.type = Token::Type::Ident;
            token.text.assign(text + i, j - i);
            i = j;
        } else if (c == '.' && i + 1 < length && text[i + 1] == '.') {
            token.type = Token::Type::DotDot;
            token.text = "..";
            i += 2;
        } else if (std::strchr(";,.[]{}=-+", c) != nullptr) {
            token.type = Token::Type::Punct;
            token.punct = c;
            token.text.assign(1, c);
            i++;
        } else {
            errorPosition = static_cast<int>(i);
            return false;
        }
        tokens.push_back(token);
    }
    Token end;
    end.position = static_cast<int>(i);
    tokens.push_back(end);
    return true;
}

// x, y, z, w or r, g, b, a only, at most 4: a swizzle or a write mask, never a binding's name
bool IsSwizzleText(const std::string &text) {
    if (text.empty() || text.size() > 4) {
        return false;
    }
    for (const char c : text) {
        if (std::strchr("xyzwrgba", c) == nullptr) {
            return false;
        }
    }
    return true;
}

int ComponentOf(char c) {
    switch (c) {
        case 'x': case 'r': return 0;
        case 'y': case 'g': return 1;
        case 'z': case 'b': return 2;
        default: return 3;
    }
}

struct OpInfo {
    const char *name;
    Op op;
    int sources;
    bool scalar;    // its sources are scalars (a single component selected)
};

const OpInfo OPS[] = {
    {"ABS", Op::ABS, 1, false}, {"ADD", Op::ADD, 2, false}, {"ARL", Op::ARL, 1, true},
    {"CMP", Op::CMP, 3, false}, {"COS", Op::COS, 1, true},  {"DP3", Op::DP3, 2, false},
    {"DP4", Op::DP4, 2, false}, {"DPH", Op::DPH, 2, false}, {"DST", Op::DST, 2, false},
    {"EX2", Op::EX2, 1, true},  {"EXP", Op::EXP, 1, true},  {"FLR", Op::FLR, 1, false},
    {"FRC", Op::FRC, 1, false}, {"KIL", Op::KIL, 1, false}, {"LG2", Op::LG2, 1, true},
    {"LIT", Op::LIT, 1, false}, {"LOG", Op::LOG, 1, true},  {"LRP", Op::LRP, 3, false},
    {"MAD", Op::MAD, 3, false}, {"MAX", Op::MAX, 2, false}, {"MIN", Op::MIN, 2, false},
    {"MOV", Op::MOV, 1, false}, {"MUL", Op::MUL, 2, false}, {"POW", Op::POW, 2, true},
    {"RCP", Op::RCP, 1, true},  {"RSQ", Op::RSQ, 1, true},  {"SCS", Op::SCS, 1, true},
    {"SGE", Op::SGE, 2, false}, {"SIN", Op::SIN, 1, true},  {"SLT", Op::SLT, 2, false},
    {"SUB", Op::SUB, 2, false}, {"SWZ", Op::SWZ, 1, false}, {"TEX", Op::TEX, 1, false},
    {"TXB", Op::TXB, 1, false}, {"TXP", Op::TXP, 1, false}, {"XPD", Op::XPD, 2, false},
};

const OpInfo *FindOp(const std::string &name) {
    for (const OpInfo &info : OPS) {
        if (name == info.name) {
            return &info;
        }
    }
    return nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// the parser
// ---------------------------------------------------------------------------------------------------------------
class Parser {
public:
    Parser(Program &program, const char *text, size_t length) : m_p(program), m_text(text), m_length(length) {}

    bool Run();

private:
    struct Symbol {
        enum class Kind : uint8_t { Temp, Address, Attrib, Output, Param } kind = Kind::Temp;
        int index = 0;     // Temp, Address, Attrib (the input), Output
        int first = 0;     // Param: its elements
        int count = 0;
        bool array = false;
    };

    // a binding's path: vertex.texcoord[2], state.matrix.mvp.row[0..3], ...
    struct Segment {
        std::string name;
        bool indexed = false;
        int first = 0;
        int last = 0;
        int position = 0;
    };

    const Token &Peek(int ahead = 0) const {
        const size_t at = m_at + static_cast<size_t>(ahead);
        return at < m_tokens.size() ? m_tokens[at] : m_tokens.back();
    }
    const Token &Next() {
        const Token &token = Peek();
        if (m_at + 1 < m_tokens.size()) {
            m_at++;
        }
        return token;
    }
    bool IsPunct(char c, int ahead = 0) const {
        return Peek(ahead).type == Token::Type::Punct && Peek(ahead).punct == c;
    }
    bool Expect(char c) {
        if (!IsPunct(c)) {
            return Syntax(std::string("'") + c + "' expected");
        }
        Next();
        return true;
    }
    bool ExpectInt(int &value) {
        const Token &token = Peek();
        if (token.type != Token::Type::Number || token.number != std::floor(token.number) || token.number < 0) {
            return Syntax("an integer expected");
        }
        value = static_cast<int>(token.number);
        Next();
        return true;
    }
    bool Syntax(const std::string &why) {
        if (m_p.m_error.empty()) {
            m_p.m_error = why;
            m_p.m_errorPosition = Peek().position;
        }
        return false;
    }
    bool Unsupported(const std::string &what) {
        if (m_p.m_error.empty()) {
            m_p.m_error = "unsupported: " + what;
            m_p.m_errorPosition = -1;
        }
        return false;
    }

    bool Statement(const Token &keyword);
    bool Option();
    bool DeclareTemps(Symbol::Kind kind);
    bool DeclareAttrib();
    bool DeclareParam();
    bool DeclareOutput();
    bool DeclareAlias();
    bool ParseInstruction(const Token &mnemonic);

    bool Path(std::vector<Segment> &path);
    bool Swizzle(uint8_t swizzle[4]);
    bool Mask(uint8_t &mask);

    bool SignedNumber(float &value);
    bool LiteralVector(ParamElement &element);
    bool ParamItems(std::vector<ParamElement> &elements, bool allowRanges);
    bool BindingElements(const std::vector<Segment> &path, std::vector<ParamElement> &elements);
    bool MatrixElements(const std::vector<Segment> &path, size_t at, std::vector<ParamElement> &elements);
    bool VertexInput(const std::vector<Segment> &path, int &attribute);
    bool FragmentInput(const std::vector<Segment> &path, int &input);
    bool ResultOutput(const std::vector<Segment> &path, int &output);

    bool Source(Operand &operand, bool scalar);
    bool Destination(Operand &operand, uint8_t &mask);
    int AddElement(const ParamElement &element);
    int ParamUniformFor(ParamSource source, int first, int count);
    void UseAttribute(int attribute) { m_p.m_attributes |= 1u << attribute; }
    void ReadInput(int input);

    Program &m_p;
    const char *m_text;
    size_t m_length;
    std::vector<Token> m_tokens;
    size_t m_at = 0;
    std::unordered_map<std::string, Symbol> m_symbols;
};

bool Parser::Run() {
    size_t start = 0;
    while (start < m_length && std::isspace(static_cast<unsigned char>(m_text[start]))) {
        start++;
    }
    if (m_length - start >= 10 && std::strncmp(m_text + start, "!!ARBvp1.0", 10) == 0) {
        m_p.m_stage = Stage::Vertex;
    } else if (m_length - start >= 10 && std::strncmp(m_text + start, "!!ARBfp1.0", 10) == 0) {
        m_p.m_stage = Stage::Fragment;
    } else {
        m_p.m_error = "!!ARBvp1.0 or !!ARBfp1.0 expected";
        m_p.m_errorPosition = static_cast<int>(start);
        return false;
    }
    int badCharacter = -1;
    if (!Tokenize(m_text, m_length, start + 10, m_tokens, badCharacter)) {
        m_p.m_error = "unexpected character";
        m_p.m_errorPosition = badCharacter;
        return false;
    }
    for (;;) {
        const Token &token = Next();
        if (token.type == Token::Type::End) {
            return Syntax("END expected");
        }
        if (token.type != Token::Type::Ident) {
            return Syntax("a statement expected");
        }
        if (token.text == "END") {
            break;
        }
        if (!Statement(token)) {
            return false;
        }
    }
    if (m_p.m_stage == Stage::Vertex && !m_p.m_positionInvariant &&
        (m_p.m_outputsWritten & (1u << VERTEX_OUTPUT_POSITION)) == 0) {
        return Unsupported("a vertex program that writes no position");
    }
    m_p.m_temps = 0;
    m_p.m_addresses = 0;
    for (const auto &entry : m_symbols) {
        if (entry.second.kind == Symbol::Kind::Temp) {
            m_p.m_temps = std::max(m_p.m_temps, entry.second.index + 1);
        } else if (entry.second.kind == Symbol::Kind::Address) {
            m_p.m_addresses = std::max(m_p.m_addresses, entry.second.index + 1);
        }
    }
    // the single env and local parameters the code reads: a uniform each
    for (const struct Instruction &instruction : m_p.m_code) {
        for (const Operand &operand : instruction.src) {
            if (operand.file != File::Param) {
                continue;
            }
            const ParamElement &element = m_p.m_elements[operand.index];
            if (element.kind == ParamElement::Kind::Env) {
                ParamUniformFor(ParamSource::Env, element.index, 1);
            } else if (element.kind == ParamElement::Kind::Local) {
                ParamUniformFor(ParamSource::Local, element.index, 1);
            } else if (element.kind == ParamElement::Kind::MatrixRow) {
                const bool inverse = element.form == MatrixForm::Inverse || element.form == MatrixForm::InverseTranspose;
                m_p.m_matrixUniforms |= 1ull << (element.matrix + (inverse ? 32 : 0));
            }
        }
    }
    if (m_p.m_positionInvariant) {
        UseAttribute(0);
        m_p.m_matrixUniforms |= 1ull << MATRIX_MVP;
    }
    return true;
}

bool Parser::Statement(const Token &keyword) {
    const std::string &k = keyword.text;
    if (k == "OPTION") {
        return Option();
    }
    if (k == "TEMP") {
        return DeclareTemps(Symbol::Kind::Temp);
    }
    if (k == "ADDRESS") {
        return DeclareTemps(Symbol::Kind::Address);
    }
    if (k == "ATTRIB") {
        return DeclareAttrib();
    }
    if (k == "PARAM") {
        return DeclareParam();
    }
    if (k == "OUTPUT") {
        return DeclareOutput();
    }
    if (k == "ALIAS") {
        return DeclareAlias();
    }
    return ParseInstruction(keyword);
}

bool Parser::Option() {
    const Token &name = Next();
    if (name.type != Token::Type::Ident) {
        return Syntax("an option name expected");
    }
    if (name.text == "ARB_position_invariant" && m_p.m_stage == Stage::Vertex) {
        m_p.m_positionInvariant = true;
    } else if (name.text == "ARB_precision_hint_fastest" && m_p.m_stage == Stage::Fragment) {
        m_p.m_fastestHint = true;
    } else if (name.text == "ARB_precision_hint_nicest" && m_p.m_stage == Stage::Fragment) {
        m_p.m_fastestHint = false;
    } else {
        return Unsupported("OPTION " + name.text);
    }
    return Expect(';');
}

bool Parser::DeclareTemps(Symbol::Kind kind) {
    for (;;) {
        const Token &name = Next();
        if (name.type != Token::Type::Ident) {
            return Syntax("a name expected");
        }
        if (m_symbols.count(name.text) != 0) {
            return Syntax("'" + name.text + "' declared twice");
        }
        Symbol symbol;
        symbol.kind = kind;
        int count = 0;
        for (const auto &entry : m_symbols) {
            if (entry.second.kind == kind) {
                count++;
            }
        }
        symbol.index = count;
        m_symbols[name.text] = symbol;
        if (IsPunct(',')) {
            Next();
            continue;
        }
        return Expect(';');
    }
}

bool Parser::DeclareAttrib() {
    const Token &name = Next();
    if (name.type != Token::Type::Ident || m_symbols.count(name.text) != 0) {
        return Syntax("a new name expected");
    }
    if (!Expect('=')) {
        return false;
    }
    std::vector<Segment> path;
    if (!Path(path)) {
        return false;
    }
    Symbol symbol;
    symbol.kind = Symbol::Kind::Attrib;
    if (m_p.m_stage == Stage::Vertex) {
        if (path[0].name != "vertex" || !VertexInput(path, symbol.index)) {
            return m_p.m_error.empty() ? Syntax("a vertex attribute expected") : false;
        }
    } else {
        if (path[0].name != "fragment" || !FragmentInput(path, symbol.index)) {
            return m_p.m_error.empty() ? Syntax("a fragment attribute expected") : false;
        }
    }
    m_symbols[name.text] = symbol;
    return Expect(';');
}

bool Parser::DeclareParam() {
    const Token &name = Next();
    if (name.type != Token::Type::Ident || m_symbols.count(name.text) != 0) {
        return Syntax("a new name expected");
    }
    bool array = false;
    int declaredSize = -1;
    if (IsPunct('[')) {
        Next();
        array = true;
        if (!IsPunct(']')) {
            if (!ExpectInt(declaredSize)) {
                return false;
            }
        }
        if (!Expect(']')) {
            return false;
        }
    }
    if (!Expect('=')) {
        return false;
    }
    std::vector<ParamElement> elements;
    if (array) {
        if (!Expect('{') || !ParamItems(elements, true) || !Expect('}')) {
            return false;
        }
        if (declaredSize >= 0 && declaredSize != static_cast<int>(elements.size())) {
            return Syntax("the array's size and its items differ");
        }
    } else {
        if (!ParamItems(elements, false)) {
            return false;
        }
        if (elements.size() != 1) {
            return Syntax("a single parameter expected");
        }
    }
    Symbol symbol;
    symbol.kind = Symbol::Kind::Param;
    symbol.array = array;
    symbol.first = static_cast<int>(m_p.m_elements.size());
    symbol.count = static_cast<int>(elements.size());
    for (const ParamElement &element : elements) {
        m_p.m_elements.push_back(element);
    }
    m_symbols[name.text] = symbol;
    return Expect(';');
}

bool Parser::DeclareOutput() {
    const Token &name = Next();
    if (name.type != Token::Type::Ident || m_symbols.count(name.text) != 0) {
        return Syntax("a new name expected");
    }
    if (!Expect('=')) {
        return false;
    }
    std::vector<Segment> path;
    if (!Path(path)) {
        return false;
    }
    Symbol symbol;
    symbol.kind = Symbol::Kind::Output;
    if (path[0].name != "result" || !ResultOutput(path, symbol.index)) {
        return m_p.m_error.empty() ? Syntax("a result binding expected") : false;
    }
    m_symbols[name.text] = symbol;
    return Expect(';');
}

bool Parser::DeclareAlias() {
    const Token &name = Next();
    if (name.type != Token::Type::Ident || m_symbols.count(name.text) != 0) {
        return Syntax("a new name expected");
    }
    if (!Expect('=')) {
        return false;
    }
    const Token &target = Next();
    const auto it = m_symbols.find(target.text);
    if (target.type != Token::Type::Ident || it == m_symbols.end()) {
        return Syntax("a declared name expected");
    }
    const Symbol copy = it->second;
    m_symbols[name.text] = copy;
    return Expect(';');
}

// ident ( [n] | [a..b] )? ( . ident ( [n] | [a..b] )? )*, stopping before a swizzle or a write mask
bool Parser::Path(std::vector<Segment> &path) {
    path.clear();
    for (;;) {
        const Token &name = Peek();
        if (name.type != Token::Type::Ident) {
            return Syntax("a name expected");
        }
        Segment segment;
        segment.name = name.text;
        segment.position = name.position;
        Next();
        if (IsPunct('[')) {
            Next();
            segment.indexed = true;
            if (!ExpectInt(segment.first)) {
                return false;
            }
            segment.last = segment.first;
            if (Peek().type == Token::Type::DotDot) {
                Next();
                if (!ExpectInt(segment.last) || segment.last < segment.first) {
                    return m_p.m_error.empty() ? Syntax("a range a..b with a <= b expected") : false;
                }
            }
            if (!Expect(']')) {
                return false;
            }
        }
        path.push_back(segment);
        if (IsPunct('.') && Peek(1).type == Token::Type::Ident && !IsSwizzleText(Peek(1).text)) {
            Next();
            continue;
        }
        return true;
    }
}

bool Parser::Swizzle(uint8_t swizzle[4]) {
    if (!IsPunct('.')) {
        return true;
    }
    Next();
    const Token &token = Next();
    if (token.type != Token::Type::Ident || !IsSwizzleText(token.text) ||
        (token.text.size() != 1 && token.text.size() != 4)) {
        return Syntax("a swizzle of 1 or 4 components expected");
    }
    for (int i = 0; i < 4; i++) {
        swizzle[i] = static_cast<uint8_t>(ComponentOf(token.text[std::min<size_t>(i, token.text.size() - 1)]));
    }
    return true;
}

bool Parser::Mask(uint8_t &mask) {
    mask = 0xF;
    if (!IsPunct('.')) {
        return true;
    }
    Next();
    const Token &token = Next();
    if (token.type != Token::Type::Ident || !IsSwizzleText(token.text)) {
        return Syntax("a write mask expected");
    }
    mask = 0;
    int last = -1;
    for (const char c : token.text) {
        const int component = ComponentOf(c);
        if (component <= last) {
            return Syntax("a write mask's components in order");
        }
        last = component;
        mask |= static_cast<uint8_t>(1u << component);
    }
    return true;
}

bool Parser::SignedNumber(float &value) {
    float sign = 1.0f;
    if (IsPunct('-') || IsPunct('+')) {
        sign = IsPunct('-') ? -1.0f : 1.0f;
        Next();
    }
    const Token &token = Peek();
    if (token.type != Token::Type::Number) {
        return Syntax("a number expected");
    }
    value = sign * static_cast<float>(token.number);
    Next();
    return true;
}

// { x }, { x, y }, ...: the missing components (0, 0, 1) as ARB fills them
bool Parser::LiteralVector(ParamElement &element) {
    if (!Expect('{')) {
        return false;
    }
    element.kind = ParamElement::Kind::Literal;
    element.value = {{0.0f, 0.0f, 0.0f, 1.0f}};
    for (int i = 0; i < 4; i++) {
        if (!SignedNumber(element.value[i])) {
            return false;
        }
        if (!IsPunct(',')) {
            break;
        }
        Next();
    }
    return Expect('}');
}

// a PARAM's items: literals ({...} or a scalar for all four), bindings (with ranges in an array's list)
bool Parser::ParamItems(std::vector<ParamElement> &elements, bool allowRanges) {
    for (;;) {
        if (IsPunct('{')) {
            ParamElement element;
            if (!LiteralVector(element)) {
                return false;
            }
            elements.push_back(element);
        } else if (IsPunct('-') || IsPunct('+') || Peek().type == Token::Type::Number) {
            ParamElement element;
            float value = 0.0f;
            if (!SignedNumber(value)) {
                return false;
            }
            element.kind = ParamElement::Kind::Literal;
            element.value = {{value, value, value, value}};
            elements.push_back(element);
        } else {
            std::vector<Segment> path;
            if (!Path(path)) {
                return false;
            }
            const size_t before = elements.size();
            if (!BindingElements(path, elements)) {
                return false;
            }
            if (!allowRanges && elements.size() - before != 1) {
                return Syntax("a single parameter expected");
            }
        }
        if (!allowRanges || !IsPunct(',')) {
            return true;
        }
        Next();
    }
}

// program.env[...], program.local[...], state.matrix...
bool Parser::BindingElements(const std::vector<Segment> &path, std::vector<ParamElement> &elements) {
    if (path[0].name == "program" && path.size() == 2 && path[1].indexed &&
        (path[1].name == "env" || path[1].name == "local")) {
        if (path[1].last >= MAX_PARAMETERS) {
            return Syntax("a parameter index past 255");
        }
        for (int i = path[1].first; i <= path[1].last; i++) {
            ParamElement element;
            element.kind = path[1].name == "env" ? ParamElement::Kind::Env : ParamElement::Kind::Local;
            element.index = i;
            elements.push_back(element);
        }
        return true;
    }
    if (path[0].name == "state") {
        if (path.size() >= 2 && path[1].name == "matrix" && !path[1].indexed) {
            return MatrixElements(path, 2, elements);
        }
        return Unsupported("state." + (path.size() > 1 ? path[1].name : std::string()));
    }
    return Syntax("a parameter binding expected");
}

// state.matrix.<which>[n] (.inverse | .transpose | .invtrans) (.row[a] | .row[a..b]): rows of gl4es' matrices
bool Parser::MatrixElements(const std::vector<Segment> &path, size_t at, std::vector<ParamElement> &elements) {
    if (at >= path.size()) {
        return Syntax("a matrix expected");
    }
    const Segment &which = path[at];
    int matrix = -1;
    if (which.name == "mvp" && !which.indexed) {
        matrix = MATRIX_MVP;
    } else if (which.name == "modelview" && (!which.indexed || (which.first == 0 && which.last == 0))) {
        matrix = MATRIX_MODELVIEW;
    } else if (which.name == "projection" && !which.indexed) {
        matrix = MATRIX_PROJECTION;
    } else if (which.name == "texture" && (!which.indexed || which.first == which.last)) {
        const int unit = which.indexed ? which.first : 0;
        if (unit >= MAX_TEXCOORDS) {
            return Syntax("a texture unit past 15");
        }
        matrix = MATRIX_TEXTURE0 + unit;
    } else {
        return Unsupported("state.matrix." + which.name + (which.indexed ? "[n]" : ""));
    }
    at++;
    MatrixForm form = MatrixForm::Plain;
    if (at < path.size() && !path[at].indexed) {
        if (path[at].name == "inverse") {
            form = MatrixForm::Inverse;
            at++;
        } else if (path[at].name == "transpose") {
            form = MatrixForm::Transpose;
            at++;
        } else if (path[at].name == "invtrans") {
            form = MatrixForm::InverseTranspose;
            at++;
        }
    }
    if ((form == MatrixForm::Inverse || form == MatrixForm::InverseTranspose) && matrix >= MATRIX_TEXTURE0) {
        return Unsupported("the inverse of a texture matrix");
    }
    int firstRow = 0;
    int lastRow = 3;
    if (at < path.size()) {
        if (path[at].name != "row" || !path[at].indexed || path[at].last > 3) {
            return Syntax("row[0..3] expected");
        }
        firstRow = path[at].first;
        lastRow = path[at].last;
        at++;
    }
    if (at != path.size()) {
        return Syntax("unexpected '" + path[at].name + "'");
    }
    for (int row = firstRow; row <= lastRow; row++) {
        ParamElement element;
        element.kind = ParamElement::Kind::MatrixRow;
        element.matrix = matrix;
        element.form = form;
        element.row = row;
        elements.push_back(element);
    }
    return true;
}

// vertex.*: the generic attribute of its ARB_vertex_program alias
bool Parser::VertexInput(const std::vector<Segment> &path, int &attribute) {
    if (path.size() < 2) {
        return Syntax("a vertex attribute expected");
    }
    const Segment &s = path[1];
    const auto plain = [&](int index) {
        attribute = index;
        return path.size() == 2 && !s.indexed;
    };
    bool ok = false;
    if (s.name == "position") {
        ok = plain(0);
    } else if (s.name == "weight") {
        if (s.indexed && s.first != 0) {
            return Unsupported("vertex.weight[n]");
        }
        attribute = 1;
        ok = path.size() == 2;
    } else if (s.name == "normal") {
        ok = plain(2);
    } else if (s.name == "color") {
        attribute = 3;
        ok = !s.indexed && (path.size() == 2 || (path.size() == 3 && !path[2].indexed &&
                                                (path[2].name == "primary" || path[2].name == "secondary")));
        if (ok && path.size() == 3 && path[2].name == "secondary") {
            attribute = 4;
        }
    } else if (s.name == "fogcoord") {
        ok = plain(5);
    } else if (s.name == "texcoord") {
        const int unit = s.indexed ? s.first : 0;
        attribute = 8 + unit;
        ok = path.size() == 2 && unit < 8 && (!s.indexed || s.first == s.last);
    } else if (s.name == "attrib") {
        attribute = s.first;
        ok = path.size() == 2 && s.indexed && s.first == s.last && s.first < 16;
    } else if (s.name == "matrixindex") {
        return Unsupported("vertex.matrixindex");
    }
    if (!ok) {
        return Syntax("an unknown vertex attribute");
    }
    UseAttribute(attribute);
    return true;
}

bool Parser::FragmentInput(const std::vector<Segment> &path, int &input) {
    if (path.size() < 2) {
        return Syntax("a fragment attribute expected");
    }
    const Segment &s = path[1];
    bool ok = false;
    if (s.name == "color") {
        input = FRAGMENT_INPUT_COLOR0;
        ok = !s.indexed && (path.size() == 2 || (path.size() == 3 && !path[2].indexed &&
                                                (path[2].name == "primary" || path[2].name == "secondary")));
        if (ok && path.size() == 3 && path[2].name == "secondary") {
            input = FRAGMENT_INPUT_COLOR1;
        }
    } else if (s.name == "texcoord") {
        const int unit = s.indexed ? s.first : 0;
        input = FRAGMENT_INPUT_TEXCOORD0 + unit;
        ok = path.size() == 2 && unit < MAX_TEXCOORDS && (!s.indexed || s.first == s.last);
    } else if (s.name == "fogcoord") {
        input = FRAGMENT_INPUT_FOG;
        ok = path.size() == 2 && !s.indexed;
    } else if (s.name == "position") {
        input = FRAGMENT_INPUT_POSITION;
        ok = path.size() == 2 && !s.indexed;
    }
    if (!ok) {
        return Syntax("an unknown fragment attribute");
    }
    ReadInput(input);
    return true;
}

void Parser::ReadInput(int input) {
    if (input == FRAGMENT_INPUT_COLOR0) {
        m_p.m_varyingsRead |= VARYING_COLOR0;
    } else if (input == FRAGMENT_INPUT_COLOR1) {
        m_p.m_varyingsRead |= VARYING_COLOR1;
    } else if (input == FRAGMENT_INPUT_FOG) {
        m_p.m_varyingsRead |= VARYING_FOG;
    } else if (input >= FRAGMENT_INPUT_TEXCOORD0) {
        m_p.m_varyingsRead |= VARYING_TEXCOORD0 << (input - FRAGMENT_INPUT_TEXCOORD0);
    }
}

bool Parser::ResultOutput(const std::vector<Segment> &path, int &output) {
    if (path.size() < 2) {
        return Syntax("a result binding expected");
    }
    const Segment &s = path[1];
    if (m_p.m_stage == Stage::Fragment) {
        if (s.name == "color" && path.size() == 2 && !s.indexed) {
            output = FRAGMENT_OUTPUT_COLOR;
            return true;
        }
        if (s.name == "depth" && path.size() == 2 && !s.indexed) {
            output = FRAGMENT_OUTPUT_DEPTH;
            return true;
        }
        if (s.name == "color" && s.indexed) {
            return Unsupported("result.color[n]");
        }
        return Syntax("an unknown fragment result");
    }
    if (s.name == "position" && path.size() == 2 && !s.indexed) {
        output = VERTEX_OUTPUT_POSITION;
        return true;
    }
    if (s.name == "fogcoord" && path.size() == 2 && !s.indexed) {
        output = VERTEX_OUTPUT_FOG;
        return true;
    }
    if (s.name == "pointsize" && path.size() == 2 && !s.indexed) {
        output = VERTEX_OUTPUT_POINTSIZE;
        return true;
    }
    if (s.name == "texcoord" && path.size() == 2 && (!s.indexed || s.first == s.last)) {
        const int unit = s.indexed ? s.first : 0;
        if (unit >= MAX_TEXCOORDS) {
            return Syntax("a texture unit past 15");
        }
        output = VERTEX_OUTPUT_TEXCOORD0 + unit;
        return true;
    }
    if (s.name == "color" && !s.indexed) {
        // result.color, .primary, .secondary, .front, .front.primary, .front.secondary
        size_t at = 2;
        if (at < path.size() && path[at].name == "back") {
            return Unsupported("result.color.back");
        }
        if (at < path.size() && path[at].name == "front") {
            at++;
        }
        output = VERTEX_OUTPUT_COLOR0;
        if (at < path.size()) {
            if (path[at].name == "secondary") {
                output = VERTEX_OUTPUT_COLOR1;
            } else if (path[at].name != "primary") {
                return Syntax("an unknown colour result");
            }
            at++;
        }
        if (at != path.size()) {
            return Syntax("an unknown colour result");
        }
        return true;
    }
    return Syntax("an unknown vertex result");
}

int Parser::AddElement(const ParamElement &element) {
    // the literals and bindings an instruction names: shared with an equal one already there
    for (size_t i = 0; i < m_p.m_elements.size(); i++) {
        const ParamElement &e = m_p.m_elements[i];
        if (e.kind == element.kind && e.index == element.index && e.matrix == element.matrix &&
            e.form == element.form && e.row == element.row && e.value == element.value) {
            return static_cast<int>(i);
        }
    }
    m_p.m_elements.push_back(element);
    return static_cast<int>(m_p.m_elements.size() - 1);
}

int Parser::ParamUniformFor(ParamSource source, int first, int count) {
    for (size_t i = 0; i < m_p.m_params.size(); i++) {
        const ParamUniform &u = m_p.m_params[i];
        if (u.source == source && u.first == first && u.count == count) {
            return static_cast<int>(i);
        }
    }
    ParamUniform u;
    u.source = source;
    u.first = static_cast<uint16_t>(first);
    u.count = static_cast<uint16_t>(count);
    char name[32];
    std::snprintf(name, sizeof(name), "%c%c%s%d%s", m_p.m_stage == Stage::Vertex ? 'v' : 'f',
                  source == ParamSource::Env ? 'e' : 'l', count > 1 ? "a" : "", first, "");
    u.name = name;
    if (count > 1) {
        char size[16];
        std::snprintf(size, sizeof(size), "_%d", count);
        u.name += size;
    }
    m_p.m_params.push_back(u);
    return static_cast<int>(m_p.m_params.size() - 1);
}

bool Parser::Source(Operand &operand, bool scalar) {
    operand = Operand();
    if (IsPunct('-') || IsPunct('+')) {
        operand.negate = IsPunct('-');
        Next();
    }
    if (IsPunct('{') || Peek().type == Token::Type::Number) {
        // an inline literal: {...}, or a scalar for all four
        ParamElement element;
        if (IsPunct('{')) {
            if (!LiteralVector(element)) {
                return false;
            }
        } else {
            float value = 0.0f;
            if (!SignedNumber(value)) {
                return false;
            }
            element.kind = ParamElement::Kind::Literal;
            element.value = {{value, value, value, value}};
        }
        operand.file = File::Param;
        operand.index = AddElement(element);
    } else {
        const Token &first = Peek();
        if (first.type != Token::Type::Ident) {
            return Syntax("a source expected");
        }
        const auto it = m_symbols.find(first.text);
        if (it != m_symbols.end()) {
            Next();
            const Symbol &symbol = it->second;
            switch (symbol.kind) {
                case Symbol::Kind::Temp:
                    operand.file = File::Temp;
                    operand.index = symbol.index;
                    break;
                case Symbol::Kind::Attrib:
                    operand.file = File::Input;
                    operand.index = symbol.index;
                    if (m_p.m_stage == Stage::Fragment) {
                        ReadInput(symbol.index);
                    }
                    break;
                case Symbol::Kind::Param:
                    if (symbol.array) {
                        if (!Expect('[')) {
                            return false;
                        }
                        const Token &at = Peek();
                        const auto address = at.type == Token::Type::Ident ? m_symbols.find(at.text) : m_symbols.end();
                        if (address != m_symbols.end() && address->second.kind == Symbol::Kind::Address) {
                            // array[A0.x + n]: the array as a uniform array of its env or local parameters
                            Next();
                            if (!Expect('.') || Next().text != "x") {
                                return Syntax("an address register's .x expected");
                            }
                            int offset = 0;
                            if (IsPunct('+') || IsPunct('-')) {
                                const bool minus = IsPunct('-');
                                Next();
                                if (!ExpectInt(offset)) {
                                    return false;
                                }
                                offset = minus ? -offset : offset;
                            }
                            if (!Expect(']')) {
                                return false;
                            }
                            const ParamElement &e0 = m_p.m_elements[symbol.first];
                            if (e0.kind != ParamElement::Kind::Env && e0.kind != ParamElement::Kind::Local) {
                                return Unsupported("relative addressing of literals or matrices");
                            }
                            for (int i = 1; i < symbol.count; i++) {
                                const ParamElement &e = m_p.m_elements[symbol.first + i];
                                if (e.kind != e0.kind || e.index != e0.index + i) {
                                    return Unsupported("relative addressing of a mixed parameter array");
                                }
                            }
                            operand.file = File::ParamRelative;
                            operand.index = ParamUniformFor(e0.kind == ParamElement::Kind::Env ? ParamSource::Env
                                                                                               : ParamSource::Local,
                                                            e0.index, symbol.count);
                            operand.address = address->second.index;
                            operand.offset = offset;
                        } else {
                            int index = 0;
                            if (!ExpectInt(index) || !Expect(']')) {
                                return false;
                            }
                            if (index >= symbol.count) {
                                return Syntax("an index past the array's end");
                            }
                            operand.file = File::Param;
                            operand.index = symbol.first + index;
                        }
                    } else {
                        operand.file = File::Param;
                        operand.index = symbol.first;
                    }
                    break;
                default:
                    return Syntax("'" + first.text + "' cannot be read");
            }
        } else {
            std::vector<Segment> path;
            if (!Path(path)) {
                return false;
            }
            if (path[0].name == "vertex" && m_p.m_stage == Stage::Vertex) {
                int attribute = 0;
                if (!VertexInput(path, attribute)) {
                    return false;
                }
                operand.file = File::Input;
                operand.index = attribute;
            } else if (path[0].name == "fragment" && m_p.m_stage == Stage::Fragment) {
                int input = 0;
                if (!FragmentInput(path, input)) {
                    return false;
                }
                operand.file = File::Input;
                operand.index = input;
            } else if (path[0].name == "program" || path[0].name == "state") {
                std::vector<ParamElement> elements;
                if (!BindingElements(path, elements)) {
                    return false;
                }
                if (elements.size() != 1) {
                    return Syntax("a single parameter expected");
                }
                operand.file = File::Param;
                operand.index = AddElement(elements[0]);
            } else {
                return Syntax("unknown name '" + path[0].name + "'");
            }
        }
    }
    if (!Swizzle(operand.swizzle)) {
        return false;
    }
    (void)scalar;
    return true;
}

bool Parser::Destination(Operand &operand, uint8_t &mask) {
    operand = Operand();
    const Token &first = Peek();
    if (first.type != Token::Type::Ident) {
        return Syntax("a destination expected");
    }
    const auto it = m_symbols.find(first.text);
    if (it != m_symbols.end()) {
        Next();
        const Symbol &symbol = it->second;
        if (symbol.kind == Symbol::Kind::Temp) {
            operand.file = File::Temp;
        } else if (symbol.kind == Symbol::Kind::Output) {
            operand.file = File::Output;
        } else if (symbol.kind == Symbol::Kind::Address) {
            operand.file = File::Address;
        } else {
            return Syntax("'" + first.text + "' cannot be written");
        }
        operand.index = symbol.index;
    } else {
        std::vector<Segment> path;
        if (!Path(path)) {
            return false;
        }
        if (path[0].name != "result") {
            return Syntax("unknown name '" + path[0].name + "'");
        }
        if (!ResultOutput(path, operand.index)) {
            return false;
        }
        operand.file = File::Output;
    }
    if (!Mask(mask)) {
        return false;
    }
    if (operand.file == File::Output) {
        m_p.m_outputsWritten |= 1u << operand.index;
        if (m_p.m_stage == Stage::Vertex) {
            if (operand.index == VERTEX_OUTPUT_POSITION && m_p.m_positionInvariant) {
                return Syntax("result.position written by a position invariant program");
            }
            if (operand.index == VERTEX_OUTPUT_COLOR0) {
                m_p.m_varyingsWritten |= VARYING_COLOR0;
            } else if (operand.index == VERTEX_OUTPUT_COLOR1) {
                m_p.m_varyingsWritten |= VARYING_COLOR1;
            } else if (operand.index == VERTEX_OUTPUT_FOG) {
                m_p.m_varyingsWritten |= VARYING_FOG;
            } else if (operand.index >= VERTEX_OUTPUT_TEXCOORD0) {
                m_p.m_varyingsWritten |= VARYING_TEXCOORD0 << (operand.index - VERTEX_OUTPUT_TEXCOORD0);
            }
        }
    }
    return true;
}

bool Parser::ParseInstruction(const Token &mnemonic) {
    std::string name = mnemonic.text;
    bool saturate = false;
    if (name.size() > 4 && name.compare(name.size() - 4, 4, "_SAT") == 0) {
        saturate = true;
        name.resize(name.size() - 4);
    }
    const OpInfo *info = FindOp(name);
    if (info == nullptr) {
        return Syntax("unknown instruction '" + mnemonic.text + "'");
    }
    const bool fragmentOnly = info->op == Op::KIL || info->op == Op::TEX || info->op == Op::TXB ||
                              info->op == Op::TXP || info->op == Op::CMP || info->op == Op::LRP ||
                              info->op == Op::SIN || info->op == Op::COS || info->op == Op::SCS;
    const bool vertexOnly = info->op == Op::ARL || info->op == Op::EXP || info->op == Op::LOG;
    if ((fragmentOnly && m_p.m_stage != Stage::Fragment) || (vertexOnly && m_p.m_stage != Stage::Vertex)) {
        return Syntax(name + " is not an instruction of this program type");
    }
    struct Instruction in;
    in.op = info->op;
    in.saturate = saturate;
    if (info->op == Op::KIL) {
        m_p.m_usesKill = true;
        in.dst.file = File::None;
        in.mask = 0;
        if (!Source(in.src[0], false)) {
            return false;
        }
        m_p.m_code.push_back(in);
        return Expect(';');
    }
    if (!Destination(in.dst, in.mask)) {
        return false;
    }
    if ((in.op == Op::ARL) != (in.dst.file == File::Address)) {
        return Syntax("only ARL writes an address register");
    }
    for (int i = 0; i < info->sources; i++) {
        if (!Expect(',') || !Source(in.src[i], info->scalar)) {
            return false;
        }
    }
    if (in.op == Op::SWZ) {
        // SWZ dst, src, c, c, c, c: each [-|+] 0, 1, x, y, z, w (r, g, b, a)
        for (int i = 0; i < 4; i++) {
            if (!Expect(',')) {
                return false;
            }
            if (IsPunct('-') || IsPunct('+')) {
                in.extNegate[i] = IsPunct('-');
                Next();
            }
            const Token &c = Next();
            if (c.type == Token::Type::Number && (c.number == 0.0 || c.number == 1.0)) {
                in.extSwizzle[i] = c.number == 0.0 ? SWZ_ZERO : SWZ_ONE;
            } else if (c.type == Token::Type::Ident && c.text.size() == 1 && IsSwizzleText(c.text)) {
                in.extSwizzle[i] = static_cast<uint8_t>(ComponentOf(c.text[0]));
            } else {
                return Syntax("0, 1, x, y, z or w expected");
            }
        }
    }
    if (in.op == Op::TEX || in.op == Op::TXB || in.op == Op::TXP) {
        if (!Expect(',')) {
            return false;
        }
        const Token &texture = Next();
        if (texture.type != Token::Type::Ident || texture.text != "texture") {
            return Syntax("texture[n] expected");
        }
        in.texUnit = 0;
        if (IsPunct('[')) {
            Next();
            if (!ExpectInt(in.texUnit) || !Expect(']')) {
                return false;
            }
        }
        if (in.texUnit >= MAX_TEXCOORDS) {
            return Syntax("a texture unit past 15");
        }
        if (!Expect(',')) {
            return false;
        }
        const Token &target = Next();
        if (target.type != Token::Type::Ident) {
            return Syntax("a texture target expected");
        }
        if (target.text == "2D") {
            in.target = TexTarget::Tex2D;
        } else if (target.text == "3D") {
            in.target = TexTarget::Tex3D;
        } else if (target.text == "CUBE") {
            in.target = TexTarget::Cube;
        } else if (target.text == "1D" || target.text == "RECT" || target.text.compare(0, 6, "SHADOW") == 0) {
            return Unsupported("the texture target " + target.text);
        } else {
            return Syntax("an unknown texture target");
        }
        // a unit samples one target
        bool known = false;
        for (const SamplerUniform &sampler : m_p.m_samplers) {
            if (sampler.unit == in.texUnit) {
                if (sampler.target != in.target) {
                    return Syntax("texture[n] sampled as two targets");
                }
                known = true;
            }
        }
        if (!known) {
            SamplerUniform sampler;
            sampler.unit = static_cast<uint8_t>(in.texUnit);
            sampler.target = in.target;
            char samplerName[16];
            std::snprintf(samplerName, sizeof(samplerName), "s%d", in.texUnit);
            sampler.name = samplerName;
            m_p.m_samplers.push_back(sampler);
        }
    }
    m_p.m_code.push_back(in);
    return Expect(';');
}

bool Program::Parse(const char *text, size_t length) {
    *this = Program();
    Parser parser(*this, text, length);
    m_ok = parser.Run();
    if (!m_ok && m_error.empty()) {
        m_error = "not translated";
    }
    return m_ok;
}

// ---------------------------------------------------------------------------------------------------------------
// the GLSL
// ---------------------------------------------------------------------------------------------------------------
namespace {

const char COMPONENTS[] = "xyzw";

std::string Float(float value) {
    char text[48];
    std::snprintf(text, sizeof(text), "%.9g", static_cast<double>(value));
    std::string out = text;
    if (out.find_first_of(".eEn") == std::string::npos) {
        out += ".0";
    }
    return out;
}

const char *MatrixUniformName(int matrix, bool inverse, char *buffer, size_t size) {
    switch (matrix) {
        case MATRIX_MVP:
            return inverse ? "_gl4es_IModelViewProjectionMatrix" : "_gl4es_ModelViewProjectionMatrix";
        case MATRIX_MODELVIEW:
            return inverse ? "_gl4es_IModelViewMatrix" : "_gl4es_ModelViewMatrix";
        case MATRIX_PROJECTION:
            return inverse ? "_gl4es_IProjectionMatrix" : "_gl4es_ProjectionMatrix";
        default:
            std::snprintf(buffer, size, "_gl4es_TextureMatrix_%d", matrix - MATRIX_TEXTURE0);
            return buffer;
    }
}

int Popcount4(uint8_t mask) {
    return (mask & 1) + ((mask >> 1) & 1) + ((mask >> 2) & 1) + ((mask >> 3) & 1);
}

std::string MaskText(uint8_t mask) {
    std::string out;
    for (int i = 0; i < 4; i++) {
        if (mask & (1u << i)) {
            out += COMPONENTS[i];
        }
    }
    return out;
}

}  // namespace

class Emitter {
public:
    Emitter(const Program &program, Dialect dialect, uint32_t extraVaryings, bool fastPrecision, uint32_t alphaFunc)
        : m_p(program), m_es3(dialect == Dialect::Essl300), m_extra(extraVaryings), m_fast(fastPrecision),
          m_alphaFunc(alphaFunc) {}

    std::string Run();

private:
    std::string Base(const Operand &o) const;
    // the operand's first n components (its swizzle applied), its sign
    std::string Vec(const Operand &o, int n) const;
    std::string Comp(const Operand &o, int i) const;
    std::string Scalar(const Operand &o) const { return Comp(o, 0); }
    std::string DstName(const Operand &o) const;
    void Assign(const Instruction &in, const std::string &vec4Expression);
    void AssignScalar(const Instruction &in, const std::string &scalarExpression);
    void Code(const Instruction &in);
    void Declarations();
    // the alpha test's comparison of a and the reference, "" for GL_NEVER, nullptr for none (or GL_ALWAYS)
    const char *AlphaCompare() const;

    const Program &m_p;
    bool m_es3;
    uint32_t m_extra;
    bool m_fast;
    uint32_t m_alphaFunc;
    std::string m_head;
    std::string m_body;
};

std::string Emitter::Base(const Operand &o) const {
    char text[96];
    switch (o.file) {
        case File::Temp:
            std::snprintf(text, sizeof(text), "t%d", o.index);
            return text;
        case File::Input:
            if (m_p.m_stage == Stage::Vertex) {
                return Program::AttributeName(o.index);
            }
            switch (o.index) {
                case FRAGMENT_INPUT_COLOR0: return "v_col0";
                case FRAGMENT_INPUT_COLOR1: return "v_col1";
                case FRAGMENT_INPUT_FOG: return "v_fog";
                case FRAGMENT_INPUT_POSITION: return "gl_FragCoord";
                default:
                    std::snprintf(text, sizeof(text), "v_tc%d", o.index - FRAGMENT_INPUT_TEXCOORD0);
                    return text;
            }
        case File::Param: {
            const ParamElement &e = m_p.m_elements[o.index];
            switch (e.kind) {
                case ParamElement::Kind::Literal:
                    if (e.value[0] == e.value[1] && e.value[0] == e.value[2] && e.value[0] == e.value[3]) {
                        return "vec4(" + Float(e.value[0]) + ")";
                    }
                    return "vec4(" + Float(e.value[0]) + ", " + Float(e.value[1]) + ", " + Float(e.value[2]) + ", " +
                           Float(e.value[3]) + ")";
                case ParamElement::Kind::Env:
                case ParamElement::Kind::Local:
                    std::snprintf(text, sizeof(text), "%c%c%d", m_p.m_stage == Stage::Vertex ? 'v' : 'f',
                                  e.kind == ParamElement::Kind::Env ? 'e' : 'l', e.index);
                    return text;
                case ParamElement::Kind::MatrixRow: {
                    char buffer[40];
                    const bool inverse = e.form == MatrixForm::Inverse || e.form == MatrixForm::InverseTranspose;
                    const std::string m = MatrixUniformName(e.matrix, inverse, buffer, sizeof(buffer));
                    // row r of M: its r-th component of each column; of M's transpose: M's column r
                    const std::string r = std::to_string(e.row);
                    if (e.form == MatrixForm::Transpose || e.form == MatrixForm::InverseTranspose) {
                        return m + "[" + r + "]";
                    }
                    return "vec4(" + m + "[0][" + r + "], " + m + "[1][" + r + "], " + m + "[2][" + r + "], " + m +
                           "[3][" + r + "])";
                }
            }
            return "vec4(0.0)";
        }
        case File::ParamRelative: {
            const ParamUniform &u = m_p.m_params[o.index];
            if (o.offset != 0) {
                std::snprintf(text, sizeof(text), "%s[A%d %c %d]", u.name.c_str(), o.address, o.offset < 0 ? '-' : '+',
                              o.offset < 0 ? -o.offset : o.offset);
            } else {
                std::snprintf(text, sizeof(text), "%s[A%d]", u.name.c_str(), o.address);
            }
            return text;
        }
        default:
            return "vec4(0.0)";
    }
}

std::string Emitter::Vec(const Operand &o, int n) const {
    std::string out = o.negate ? "-" : "";
    out += Base(o);
    const bool identity = o.swizzle[0] == 0 && o.swizzle[1] == 1 && o.swizzle[2] == 2 && o.swizzle[3] == 3;
    if (n < 4 || !identity) {
        out += '.';
        for (int i = 0; i < n; i++) {
            out += COMPONENTS[o.swizzle[i]];
        }
    }
    return out;
}

std::string Emitter::Comp(const Operand &o, int i) const {
    std::string out = o.negate ? "-" : "";
    out += Base(o);
    out += '.';
    out += COMPONENTS[o.swizzle[i]];
    return out;
}

std::string Emitter::DstName(const Operand &o) const {
    char text[16];
    if (o.file == File::Temp) {
        std::snprintf(text, sizeof(text), "t%d", o.index);
        return text;
    }
    if (o.file == File::Address) {
        std::snprintf(text, sizeof(text), "A%d", o.index);
        return text;
    }
    if (m_p.m_stage == Stage::Fragment) {
        return o.index == FRAGMENT_OUTPUT_DEPTH ? "o_depth" : "o_color";
    }
    switch (o.index) {
        case VERTEX_OUTPUT_POSITION: return "o_pos";
        case VERTEX_OUTPUT_COLOR0: return "o_col0";
        case VERTEX_OUTPUT_COLOR1: return "o_col1";
        case VERTEX_OUTPUT_FOG: return "o_fog";
        case VERTEX_OUTPUT_POINTSIZE: return "o_psize";
        default:
            std::snprintf(text, sizeof(text), "o_tc%d", o.index - VERTEX_OUTPUT_TEXCOORD0);
            return text;
    }
}

void Emitter::Assign(const Instruction &in, const std::string &vec4Expression) {
    const std::string value = in.saturate ? "clamp(" + vec4Expression + ", 0.0, 1.0)" : vec4Expression;
    const std::string dst = DstName(in.dst);
    if (in.mask == 0xF) {
        m_body += "    " + dst + " = " + value + ";\n";
    } else {
        const std::string mask = MaskText(in.mask);
        m_body += "    " + dst + "." + mask + " = (" + value + ")." + mask + ";\n";
    }
}

void Emitter::AssignScalar(const Instruction &in, const std::string &scalarExpression) {
    const std::string value = in.saturate ? "clamp(" + scalarExpression + ", 0.0, 1.0)" : scalarExpression;
    const std::string dst = DstName(in.dst);
    const int n = Popcount4(in.mask);
    if (n == 4) {
        m_body += "    " + dst + " = vec4(" + value + ");\n";
    } else if (n == 1) {
        m_body += "    " + dst + "." + MaskText(in.mask) + " = " + value + ";\n";
    } else {
        m_body += "    " + dst + "." + MaskText(in.mask) + " = vec" + std::to_string(n) + "(" + value + ");\n";
    }
}

void Emitter::Code(const Instruction &in) {
    const Operand &a = in.src[0];
    const Operand &b = in.src[1];
    const Operand &c = in.src[2];
    switch (in.op) {
        case Op::ABS: Assign(in, "abs(" + Vec(a, 4) + ")"); break;
        case Op::ADD: Assign(in, Vec(a, 4) + " + " + Vec(b, 4)); break;
        case Op::SUB: Assign(in, Vec(a, 4) + " - " + Vec(b, 4)); break;
        case Op::MUL: Assign(in, Vec(a, 4) + " * " + Vec(b, 4)); break;
        case Op::MAD: Assign(in, Vec(a, 4) + " * " + Vec(b, 4) + " + " + Vec(c, 4)); break;
        case Op::MAX: Assign(in, "max(" + Vec(a, 4) + ", " + Vec(b, 4) + ")"); break;
        case Op::MIN: Assign(in, "min(" + Vec(a, 4) + ", " + Vec(b, 4) + ")"); break;
        case Op::MOV: Assign(in, Vec(a, 4)); break;
        case Op::FLR: Assign(in, "floor(" + Vec(a, 4) + ")"); break;
        case Op::FRC: Assign(in, "fract(" + Vec(a, 4) + ")"); break;
        case Op::SGE: Assign(in, "vec4(greaterThanEqual(" + Vec(a, 4) + ", " + Vec(b, 4) + "))"); break;
        case Op::SLT: Assign(in, "vec4(lessThan(" + Vec(a, 4) + ", " + Vec(b, 4) + "))"); break;
        case Op::LRP: Assign(in, "mix(" + Vec(c, 4) + ", " + Vec(b, 4) + ", " + Vec(a, 4) + ")"); break;
        case Op::CMP:
            Assign(in, "mix(" + Vec(c, 4) + ", " + Vec(b, 4) + ", vec4(lessThan(" + Vec(a, 4) + ", vec4(0.0))))");
            break;
        case Op::DP3: AssignScalar(in, "dot(" + Vec(a, 3) + ", " + Vec(b, 3) + ")"); break;
        case Op::DP4: AssignScalar(in, "dot(" + Vec(a, 4) + ", " + Vec(b, 4) + ")"); break;
        case Op::DPH: AssignScalar(in, "(dot(" + Vec(a, 3) + ", " + Vec(b, 3) + ") + " + Comp(b, 3) + ")"); break;
        case Op::DST:
            Assign(in, "vec4(1.0, " + Comp(a, 1) + " * " + Comp(b, 1) + ", " + Comp(a, 2) + ", " + Comp(b, 3) + ")");
            break;
        case Op::XPD: Assign(in, "vec4(cross(" + Vec(a, 3) + ", " + Vec(b, 3) + "), 1.0)"); break;
        case Op::EX2: AssignScalar(in, "exp2(" + Scalar(a) + ")"); break;
        case Op::LG2: AssignScalar(in, "log2(" + Scalar(a) + ")"); break;
        case Op::RCP: AssignScalar(in, "(1.0 / " + Scalar(a) + ")"); break;
        case Op::RSQ: AssignScalar(in, "inversesqrt(abs(" + Scalar(a) + "))"); break;
        case Op::POW: AssignScalar(in, "pow(" + Scalar(a) + ", " + Scalar(b) + ")"); break;
        case Op::COS: AssignScalar(in, "cos(" + Scalar(a) + ")"); break;
        case Op::SIN: AssignScalar(in, "sin(" + Scalar(a) + ")"); break;
        case Op::SCS: Assign(in, "vec4(cos(" + Scalar(a) + "), sin(" + Scalar(a) + "), 0.0, 0.0)"); break;
        case Op::EXP: {
            const std::string x = Scalar(a);
            Assign(in, "vec4(exp2(floor(" + x + ")), fract(" + x + "), exp2(" + x + "), 1.0)");
            break;
        }
        case Op::LOG: {
            const std::string x = "abs(" + Scalar(a) + ")";
            Assign(in, "vec4(floor(log2(" + x + ")), " + x + " / exp2(floor(log2(" + x + "))), log2(" + x + "), 1.0)");
            break;
        }
        case Op::LIT: {
            const std::string x = Comp(a, 0);
            const std::string y = Comp(a, 1);
            const std::string w = Comp(a, 3);
            Assign(in, "vec4(1.0, max(" + x + ", 0.0), (" + x + " > 0.0) ? pow(max(" + y + ", 1.0e-30), clamp(" + w +
                           ", -128.0, 128.0)) : 0.0, 1.0)");
            break;
        }
        case Op::SWZ: {
            std::string parts[4];
            for (int i = 0; i < 4; i++) {
                const uint8_t s = in.extSwizzle[i];
                const bool negate = in.extNegate[i] != a.negate;
                if (s == SWZ_ZERO) {
                    parts[i] = "0.0";
                } else if (s == SWZ_ONE) {
                    parts[i] = negate ? "-1.0" : "1.0";
                } else {
                    parts[i] = (negate ? "-" : "") + Base(a) + "." + COMPONENTS[a.swizzle[s]];
                }
            }
            Assign(in, "vec4(" + parts[0] + ", " + parts[1] + ", " + parts[2] + ", " + parts[3] + ")");
            break;
        }
        case Op::ARL:
            m_body += "    " + DstName(in.dst) + " = int(floor(" + Scalar(a) + "));\n";
            break;
        case Op::KIL:
            m_body += "    if (any(lessThan(" + Vec(a, 4) + ", vec4(0.0)))) discard;\n";
            break;
        case Op::TEX:
        case Op::TXB:
        case Op::TXP: {
            char sampler[16];
            std::snprintf(sampler, sizeof(sampler), "s%d", in.texUnit);
            std::string call;
            if (in.target == TexTarget::Cube) {
                // TXP's q does not divide a cube map's coordinates
                call = std::string(m_es3 ? "texture(" : "textureCube(") + sampler + ", " + Vec(a, 3);
                if (in.op == Op::TXB) {
                    call += ", " + Comp(a, 3);
                }
            } else if (in.target == TexTarget::Tex2D) {
                if (in.op == Op::TXP) {
                    call = std::string(m_es3 ? "textureProj(" : "texture2DProj(") + sampler + ", " + Vec(a, 4);
                } else {
                    call = std::string(m_es3 ? "texture(" : "texture2D(") + sampler + ", " + Vec(a, 2);
                    if (in.op == Op::TXB) {
                        call += ", " + Comp(a, 3);
                    }
                }
            } else {
                if (in.op == Op::TXP) {
                    call = std::string(m_es3 ? "textureProj(" : "texture3DProj(") + sampler + ", " + Vec(a, 4);
                } else {
                    call = std::string(m_es3 ? "texture(" : "texture3D(") + sampler + ", " + Vec(a, 3);
                    if (in.op == Op::TXB) {
                        call += ", " + Comp(a, 3);
                    }
                }
            }
            Assign(in, call + ")");
            break;
        }
    }
}

void Emitter::Declarations() {
    const bool vertex = m_p.m_stage == Stage::Vertex;
    char line[160];
    std::string &h = m_head;
    h += m_es3 ? "#version 300 es\n" : "#version 100\n";
    // gl4es (both forks) hands a shader with this line to the driver as it is
    h += "// gl4es:direct\n";
    bool uses3D = false;
    for (const SamplerUniform &s : m_p.m_samplers) {
        uses3D = uses3D || s.target == TexTarget::Tex3D;
    }
    const bool depth = !vertex && (m_p.m_outputsWritten & (1u << FRAGMENT_OUTPUT_DEPTH)) != 0;
    if (!m_es3) {
        if (uses3D) {
            h += "#extension GL_OES_texture_3D : enable\n";
        }
        if (depth) {
            h += "#ifdef GL_EXT_frag_depth\n#extension GL_EXT_frag_depth : enable\n#endif\n";
        }
    }
    if (vertex) {
        h += "precision highp float;\nprecision highp int;\n";
        h += "#define OPR06_HIGHP highp\n";
    } else if (m_es3) {
        h += "#define OPR06_HIGHP highp\n";
        h += m_fast && m_p.m_fastestHint ? "precision mediump float;\n" : "precision highp float;\n";
        h += "precision highp int;\n";
    } else {
        h += "#ifdef GL_FRAGMENT_PRECISION_HIGH\n#define OPR06_HIGHP highp\n#else\n#define OPR06_HIGHP mediump\n#endif\n";
        h += m_fast && m_p.m_fastestHint ? "precision mediump float;\n" : "precision OPR06_HIGHP float;\n";
    }
    if (uses3D) {
        h += m_es3 || !vertex ? "precision highp sampler3D;\n" : "";
    }

    // gl4es' matrices
    for (int bit = 0; bit < 64; bit++) {
        if ((m_p.m_matrixUniforms & (1ull << bit)) == 0) {
            continue;
        }
        char buffer[40];
        std::snprintf(line, sizeof(line), "uniform OPR06_HIGHP mat4 %s;\n",
                      MatrixUniformName(bit & 31, bit >= 32, buffer, sizeof(buffer)));
        h += line;
    }
    // the env and local parameters
    for (const ParamUniform &u : m_p.m_params) {
        if (u.count > 1) {
            std::snprintf(line, sizeof(line), "uniform OPR06_HIGHP vec4 %s[%d];\n", u.name.c_str(), u.count);
        } else {
            std::snprintf(line, sizeof(line), "uniform OPR06_HIGHP vec4 %s;\n", u.name.c_str());
        }
        h += line;
    }
    for (const SamplerUniform &s : m_p.m_samplers) {
        const char *type = s.target == TexTarget::Cube ? "samplerCube" : s.target == TexTarget::Tex3D ? "sampler3D"
                                                                                                    : "sampler2D";
        std::snprintf(line, sizeof(line), "uniform %s %s;\n", type, s.name.c_str());
        h += line;
    }

    if (vertex) {
        for (int i = 0; i < MAX_ATTRIBUTES; i++) {
            if (m_p.m_attributes & (1u << i)) {
                if (m_es3) {
                    std::snprintf(line, sizeof(line), "layout(location = %d) in highp vec4 %s;\n", i,
                                  Program::AttributeName(i).c_str());
                } else {
                    std::snprintf(line, sizeof(line), "attribute highp vec4 %s;\n", Program::AttributeName(i).c_str());
                }
                h += line;
            }
        }
    }
    const uint32_t varyings = vertex ? (m_p.m_varyingsWritten | m_extra) : m_p.m_varyingsRead;
    const char *qualifier = m_es3 ? (vertex ? "out" : "in") : "varying";
    const auto varying = [&](const char *name) {
        std::snprintf(line, sizeof(line), "%s OPR06_HIGHP vec4 %s;\n", qualifier, name);
        h += line;
    };
    if (varyings & VARYING_COLOR0) {
        varying("v_col0");
    }
    if (varyings & VARYING_COLOR1) {
        varying("v_col1");
    }
    if (varyings & VARYING_FOG) {
        varying("v_fog");
    }
    for (int i = 0; i < MAX_TEXCOORDS; i++) {
        if (varyings & (VARYING_TEXCOORD0 << i)) {
            char name[16];
            std::snprintf(name, sizeof(name), "v_tc%d", i);
            varying(name);
        }
    }
    if (!vertex && AlphaCompare() != nullptr) {
        h += "uniform OPR06_HIGHP float " OPR06_ARB_ALPHA_REF_UNIFORM ";\n";
    }
    if (!vertex && m_es3) {
        h += "layout(location = 0) out highp vec4 opr06_FragColor;\n";
    }
}

const char *Emitter::AlphaCompare() const {
    switch (m_alphaFunc) {
        case 0x0200: return "";      // GL_NEVER
        case 0x0201: return "<";     // GL_LESS
        case 0x0202: return "==";    // GL_EQUAL
        case 0x0203: return "<=";    // GL_LEQUAL
        case 0x0204: return ">";     // GL_GREATER
        case 0x0205: return "!=";    // GL_NOTEQUAL
        case 0x0206: return ">=";    // GL_GEQUAL
        default: return nullptr;     // none, GL_ALWAYS
    }
}

std::string Emitter::Run() {
    const bool vertex = m_p.m_stage == Stage::Vertex;
    Declarations();

    // the program's registers
    for (int i = 0; i < m_p.m_temps; i++) {
        m_body += "    vec4 t" + std::to_string(i) + " = vec4(0.0);\n";
    }
    for (int i = 0; i < m_p.m_addresses; i++) {
        m_body += "    int A" + std::to_string(i) + " = 0;\n";
    }
    const char *init = " = vec4(0.0, 0.0, 0.0, 1.0);\n";
    if (vertex) {
        if (!m_p.m_positionInvariant) {
            m_body += std::string("    vec4 o_pos") + init;
        }
        if (m_p.m_outputsWritten & (1u << VERTEX_OUTPUT_COLOR0)) m_body += std::string("    vec4 o_col0") + init;
        if (m_p.m_outputsWritten & (1u << VERTEX_OUTPUT_COLOR1)) m_body += std::string("    vec4 o_col1") + init;
        if (m_p.m_outputsWritten & (1u << VERTEX_OUTPUT_FOG)) m_body += std::string("    vec4 o_fog") + init;
        if (m_p.m_outputsWritten & (1u << VERTEX_OUTPUT_POINTSIZE)) m_body += std::string("    vec4 o_psize") + init;
        for (int i = 0; i < MAX_TEXCOORDS; i++) {
            if (m_p.m_outputsWritten & (1u << (VERTEX_OUTPUT_TEXCOORD0 + i))) {
                m_body += "    vec4 o_tc" + std::to_string(i) + init;
            }
        }
    } else {
        m_body += std::string("    vec4 o_color") + init;
        if (m_p.m_outputsWritten & (1u << FRAGMENT_OUTPUT_DEPTH)) {
            m_body += "    vec4 o_depth = vec4(gl_FragCoord.z);\n";
        }
    }

    for (const Instruction &in : m_p.m_code) {
        Code(in);
    }

    // the results
    if (vertex) {
        if (m_p.m_positionInvariant) {
            // as gl4es' fixed function and its ftransform(): the same depth for a later GL_EQUAL pass
            m_body += "    gl_Position = _gl4es_ModelViewProjectionMatrix * " + Program::AttributeName(0) + ";\n";
        } else {
            m_body += "    gl_Position = o_pos;\n";
        }
        const uint32_t declared = m_p.m_varyingsWritten | m_extra;
        const auto result = [&](uint32_t bit, const std::string &varying, const std::string &value) {
            if ((declared & bit) == 0) {
                return;
            }
            m_body += "    " + varying + " = " +
                      ((m_p.m_varyingsWritten & bit) ? value : std::string("vec4(0.0, 0.0, 0.0, 1.0)")) + ";\n";
        };
        // the vertex colours clamped to [0, 1], as the fixed function's colour clamp does
        result(VARYING_COLOR0, "v_col0", "clamp(o_col0, 0.0, 1.0)");
        result(VARYING_COLOR1, "v_col1", "clamp(o_col1, 0.0, 1.0)");
        result(VARYING_FOG, "v_fog", "vec4(o_fog.x, 0.0, 0.0, 1.0)");
        for (int i = 0; i < MAX_TEXCOORDS; i++) {
            const std::string n = std::to_string(i);
            result(VARYING_TEXCOORD0 << i, "v_tc" + n, "o_tc" + n);
        }
        if (m_p.m_outputsWritten & (1u << VERTEX_OUTPUT_POINTSIZE)) {
            m_body += "    gl_PointSize = o_psize.x;\n";
        }
    } else {
        // the fixed function's alpha test on the colour as the framebuffer gets it, clamped
        if (const char *compare = AlphaCompare()) {
            if (compare[0] == '\0') {
                m_body += "    discard;\n";
            } else {
                m_body += std::string("    if (!(clamp(o_color.a, 0.0, 1.0) ") + compare + " " OPR06_ARB_ALPHA_REF_UNIFORM
                          ")) discard;\n";
            }
        }
        m_body += m_es3 ? "    opr06_FragColor = o_color;\n" : "    gl_FragColor = o_color;\n";
        if (m_p.m_outputsWritten & (1u << FRAGMENT_OUTPUT_DEPTH)) {
            m_body += m_es3 ? "    gl_FragDepth = o_depth.z;\n"
                            : "#ifdef GL_EXT_frag_depth\n    gl_FragDepthEXT = o_depth.z;\n#endif\n";
        }
    }
    return m_head + "void main() {\n" + m_body + "}\n";
}

std::string Program::Emit(Dialect dialect, uint32_t extraVaryings, bool fastPrecision, uint32_t alphaFunc) const {
    if (!m_ok) {
        return std::string();
    }
    const bool vertex = m_stage == Stage::Vertex;
    Emitter emitter(*this, dialect, vertex ? extraVaryings : 0, fastPrecision, vertex ? 0 : alphaFunc);
    return emitter.Run();
}

std::string Program::AttributeName(int index) {
    return "a" + std::to_string(index);
}

}  // namespace opr06arb
