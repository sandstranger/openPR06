/*
 * ARB vertex and fragment programs (!!ARBvp1.0, !!ARBfp1.0) to GLSL ES, for the OpenGL renderer module of the
 * com.mobilerpgpack.phone build: the ARB2 backend's programs get their own GLSL ES 1.00 (gl4es, OpenGL ES 2.0) or
 * GLSL ES 3.00 (NG-GL4ES, OpenGL ES 3.x), which gl4es passes to the driver as it is (opr06_arb_shim.h), instead of
 * going through gl4es' own ARB conversion and its GLSL conversions after it.
 *
 * What the GLSL reads, the way gl4es lays it out (gl4es draws through these programs like through any other):
 *   - vertex.* on the generic attribute of its ARB_vertex_program alias (position 0, normal 2, colour 3, secondary
 *     colour 4, fog coordinate 5, texcoord n 8 + n), the index gl4es puts glVertexPointer & co. in;
 *   - state.matrix.* from gl4es' own matrix uniforms (_gl4es_ModelViewProjectionMatrix & co.), which it fills by name;
 *   - program.env / program.local as one uniform each (an array only where the program indexes it with ARL), named
 *     here and uploaded by the shim, only the ones the program reads;
 *   - texture[n] from a sampler uniform set to unit n.
 *
 * A program this does not translate (a syntax error, or what it leaves to gl4es: RECT, 1D and shadow targets, fog
 * options, vertex blending, back colours, and state.* other than the matrices) reports why, and the shim hands the
 * program to gl4es as before.
 *
 * Plain C++ (no idlib), so tools can run it on the host.
 */
#ifndef OPR06_ARB_GLSL_H
#define OPR06_ARB_GLSL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace opr06arb {

// Bump when the GLSL it writes changes: the shader caches key on it
const uint32_t CONVERTER_VERSION = 1;

enum class Stage : uint8_t { Vertex, Fragment };
enum class Dialect : uint8_t { Essl100, Essl300 };

const int MAX_TEXCOORDS = 16;
const int MAX_ATTRIBUTES = 32;
const int MAX_PARAMETERS = 256;    // program.env and program.local, each

// the alpha test's reference value in a fragment GLSL made with one (Program::Emit)
#define OPR06_ARB_ALPHA_REF_UNIFORM "opr06_alphaRef"

// the varyings between a vertex program's result.* and a fragment program's fragment.*
enum : uint32_t {
    VARYING_COLOR0 = 1u << 0,
    VARYING_COLOR1 = 1u << 1,
    VARYING_FOG = 1u << 2,
    VARYING_TEXCOORD0 = 1u << 3,    // ... texcoord n: 1 << (3 + n)
};

enum class ParamSource : uint8_t { Env, Local };

// a program.env / program.local uniform of the GLSL: count 1, or an array the program indexes
struct ParamUniform {
    ParamSource source;
    uint16_t first;
    uint16_t count;
    std::string name;
};

enum class TexTarget : uint8_t { Tex2D, Tex3D, Cube };

struct SamplerUniform {
    uint8_t unit;
    TexTarget target;
    std::string name;
};

// --- the program as parsed ----------------------------------------------------------------------------------------
enum class File : uint8_t {
    None,
    Temp,             // index: the TEMP
    Input,            // vertex: the attribute index; fragment: FRAGMENT_INPUT_*
    Output,           // vertex: VERTEX_OUTPUT_*; fragment: FRAGMENT_OUTPUT_*
    Param,            // index: the element (literal, env, local, matrix row)
    ParamRelative,    // the element index + A[address].x + offset, of an array of env or local parameters
    Address,          // index: the ADDRESS register
};

enum : int {
    FRAGMENT_INPUT_COLOR0 = 0,
    FRAGMENT_INPUT_COLOR1,
    FRAGMENT_INPUT_FOG,
    FRAGMENT_INPUT_POSITION,
    FRAGMENT_INPUT_TEXCOORD0,    // + n
};

enum : int {
    VERTEX_OUTPUT_POSITION = 0,
    VERTEX_OUTPUT_COLOR0,
    VERTEX_OUTPUT_COLOR1,
    VERTEX_OUTPUT_FOG,
    VERTEX_OUTPUT_POINTSIZE,
    VERTEX_OUTPUT_TEXCOORD0,    // + n
};

enum : int {
    FRAGMENT_OUTPUT_COLOR = 0,
    FRAGMENT_OUTPUT_DEPTH,
};

enum class Op : uint8_t {
    ABS, ADD, ARL, CMP, COS, DP3, DP4, DPH, DST, EX2, EXP, FLR, FRC, KIL, LG2, LIT, LOG, LRP, MAD, MAX, MIN, MOV,
    MUL, POW, RCP, RSQ, SCS, SGE, SIN, SLT, SUB, SWZ, TEX, TXB, TXP, XPD,
};

struct Operand {
    File file = File::None;
    int index = 0;
    int offset = 0;     // ParamRelative
    int address = 0;    // ParamRelative: the ADDRESS register
    uint8_t swizzle[4] = {0, 1, 2, 3};
    bool negate = false;
};

// SWZ's components: 0..3 a component of the source, ZERO, ONE; each with its own sign
enum : uint8_t { SWZ_ZERO = 4, SWZ_ONE = 5 };

struct Instruction {
    Op op = Op::MOV;
    bool saturate = false;
    Operand dst;
    uint8_t mask = 0xF;
    Operand src[3];
    int texUnit = 0;
    TexTarget target = TexTarget::Tex2D;
    uint8_t extSwizzle[4] = {0, 1, 2, 3};
    bool extNegate[4] = {false, false, false, false};
};

// the matrices of state.matrix: which (MATRIX_*), and the uniform of gl4es that holds it or its inverse
enum : int {
    MATRIX_MVP = 0,
    MATRIX_MODELVIEW,
    MATRIX_PROJECTION,
    MATRIX_TEXTURE0,    // + n
    MATRIX_COUNT = MATRIX_TEXTURE0 + MAX_TEXCOORDS,
};

enum class MatrixForm : uint8_t { Plain, Inverse, Transpose, InverseTranspose };

struct ParamElement {
    enum class Kind : uint8_t { Literal, Env, Local, MatrixRow } kind = Kind::Literal;
    std::array<float, 4> value = {{0.0f, 0.0f, 0.0f, 0.0f}};
    int index = 0;      // Env / Local
    int matrix = 0;     // MatrixRow: MATRIX_*
    MatrixForm form = MatrixForm::Plain;
    int row = 0;
};

class Program {
public:
    // false: not translated, Error() says why (ErrorPosition() in the text for a syntax error, -1 otherwise)
    bool Parse(const char *text, size_t length);

    bool Ok() const { return m_ok; }
    const std::string &Error() const { return m_error; }
    int ErrorPosition() const { return m_errorPosition; }
    Stage GetStage() const { return m_stage; }

    uint32_t VaryingsWritten() const { return m_varyingsWritten; }    // vertex program
    uint32_t VaryingsRead() const { return m_varyingsRead; }          // fragment program
    uint32_t Attributes() const { return m_attributes; }              // vertex program: a bit per attribute index
    bool PrecisionHintFastest() const { return m_fastestHint; }
    const std::vector<ParamUniform> &Params() const { return m_params; }
    const std::vector<SamplerUniform> &Samplers() const { return m_samplers; }

    // The GLSL ES. A vertex program also declares extraVaryings (what its fragment program reads that it does not
    // write: undefined in ARB, (0, 0, 0, 1) here). fastPrecision: mediump for a fragment program that asks for
    // ARB_precision_hint_fastest (its varyings and texture coordinates stay highp). alphaFunc: a fragment program's
    // alpha test (GL_NEVER .. GL_ALWAYS, 0 for none) against the float uniform OPR06_ARB_ALPHA_REF_UNIFORM, which ES has no
    // fixed function stage for.
    std::string Emit(Dialect dialect, uint32_t extraVaryings, bool fastPrecision, uint32_t alphaFunc = 0) const;

    // the attribute's name in the vertex GLSL (gl4es binds ESSL 1.00 attributes by it, glBindAttribLocation)
    static std::string AttributeName(int index);

private:
    friend class Parser;
    friend class Emitter;

    bool m_ok = false;
    std::string m_error;
    int m_errorPosition = -1;
    Stage m_stage = Stage::Vertex;
    bool m_positionInvariant = false;
    bool m_fastestHint = false;
    uint32_t m_varyingsWritten = 0;
    uint32_t m_varyingsRead = 0;
    uint32_t m_attributes = 0;
    uint32_t m_outputsWritten = 0;
    uint64_t m_matrixUniforms = 0;    // a bit per MATRIX_* plain (bit n) and inverse (bit 32 + n) uniform it reads
    bool m_usesKill = false;
    int m_temps = 0;
    int m_addresses = 0;
    std::vector<ParamUniform> m_params;
    std::vector<SamplerUniform> m_samplers;
    std::vector<ParamElement> m_elements;
    std::vector<Instruction> m_code;
};

}

#endif
