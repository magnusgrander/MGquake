#include "Shader.h"
#include <fstream>
#include <sstream>

std::string Shader::ReadTextFromFile(std::string path) {
    path = "shaders/" + path;

    std::ifstream file(path);
    if (!file.is_open()) {
        std::cerr << "ERROR: Could not open shader file: " << path << std::endl;
        return "";
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

// Compiles one stage. On failure 'out' stays 0 and the driver log is appended to 'log'.
static bool CompileStage(GLenum type, const std::string& src, const char* what, GLuint& out, std::string& log) {
    if (src.empty()) {
        log += std::string(what) + ": source is empty or missing\n";
        return false;
    }

    GLuint shader = glCreateShader(type);
    const char* code = src.c_str();
    glShaderSource(shader, 1, &code, NULL);
    glCompileShader(shader);

    GLint success = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
    if (!success) {
        GLchar infoLog[2048];
        glGetShaderInfoLog(shader, sizeof(infoLog), NULL, infoLog);
        log += std::string(what) + " failed to compile:\n" + infoLog;
        glDeleteShader(shader);
        return false;
    }

    out = shader;
    return true;
}

bool Shader::Load(std::string vertexPath, std::string fragmentPath) {
    std::string vertexCode = ReadTextFromFile(vertexPath);
    std::string fragmentCode = ReadTextFromFile(fragmentPath);

    std::string missing;
    if (vertexCode.empty())   missing += "could not read (missing or empty) " + vertexPath + "\n";
    if (fragmentCode.empty()) missing += "could not read (missing or empty) " + fragmentPath + "\n";
    if (!missing.empty()) {
        errorLog = missing;
        std::cerr << "ERROR: " << missing;
        return false;
    }

    return LoadSources(vertexCode, fragmentCode);
}

bool Shader::Load(std::string vertexPath, std::string fragmentPath, std::string geomPath) {
    std::string vertexCode = ReadTextFromFile(vertexPath);
    std::string fragmentCode = ReadTextFromFile(fragmentPath);
    std::string geomCode = ReadTextFromFile(geomPath);

    std::string missing;
    if (vertexCode.empty())   missing += "could not read (missing or empty) " + vertexPath + "\n";
    if (fragmentCode.empty()) missing += "could not read (missing or empty) " + fragmentPath + "\n";
    if (geomCode.empty())     missing += "could not read (missing or empty) " + geomPath + "\n";
    if (!missing.empty()) {
        errorLog = missing;
        std::cerr << "ERROR: " << missing;
        return false;
    }

    return LoadSources(vertexCode, fragmentCode, geomCode);
}

bool Shader::LoadSources(const std::string& vertexSrc, const std::string& fragmentSrc, const std::string& geomSrc) {
    errorLog.clear();

    GLuint vertex = 0, fragment = 0, geometry = 0;
    bool ok = CompileStage(GL_VERTEX_SHADER, vertexSrc, "vertex shader", vertex, errorLog);
    ok = CompileStage(GL_FRAGMENT_SHADER, fragmentSrc, "fragment shader", fragment, errorLog) && ok;
    if (!geomSrc.empty())
        ok = CompileStage(GL_GEOMETRY_SHADER, geomSrc, "geometry shader", geometry, errorLog) && ok;

    GLuint program = 0;
    if (ok) {
        program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        if (geometry) glAttachShader(program, geometry);
        glLinkProgram(program);

        GLint success = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &success);
        if (!success) {
            GLchar infoLog[2048];
            glGetProgramInfoLog(program, sizeof(infoLog), NULL, infoLog);
            errorLog += std::string("program failed to link:\n") + infoLog;
            ok = false;
        }
    }

    // the stage objects are not needed any more, whether or not the link worked
    if (vertex)   glDeleteShader(vertex);
    if (fragment) glDeleteShader(fragment);
    if (geometry) glDeleteShader(geometry);

    if (!ok) {
        if (program) glDeleteProgram(program);
        return false;               // a previously built program stays in use
    }

    Free();                         // release the old program only once the new one is good
    _ID = static_cast<int>(program);
    m_locCache.clear();             // new program: cached uniform locations are invalid
    return true;
}

void Shader::Free() {
    if (_ID) glDeleteProgram(static_cast<GLuint>(_ID));
    _ID = 0;
    m_locCache.clear();
}

void Shader::Use() {
    glUseProgram(_ID);
}
