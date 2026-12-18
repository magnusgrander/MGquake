#pragma once
#include "glad.h"

#include <string>
#include <iostream>
#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <unordered_map>

class Shader {

public:
    int _ID = 0;                 // 0 = no program (never built, or the last build failed)
    std::string errorLog;        // compile / link / read messages from the last Load or LoadSources

    std::string ReadTextFromFile(std::string path);
    bool Load(std::string vertexPath, std::string fragmentPath);
    bool Load(std::string vertexPath, std::string fragmentPath, std::string geomPath);
    bool LoadSources(const std::string& vertexSrc, const std::string& fragmentSrc, const std::string& geomSrc = std::string());
    void Free();                 // deletes the GL program and resets _ID to 0
    void Use();

    GLint getAttribLocation(const char* name) { return glGetAttribLocation(_ID, name); }
    GLuint id() const { return static_cast<GLuint>(_ID); }

    // --- Cached uniform location lookup ---
    GLint loc(const std::string& name) {
        auto it = m_locCache.find(name);
        if (it != m_locCache.end()) return it->second;
        GLint l = glGetUniformLocation(_ID, name.c_str());
        m_locCache[name] = l;
        return l;
    }

    void set_bool(const std::string& name, bool value) {
        glUniform1i(loc(name), (int)value);
    }
    void set_int(const std::string& name, int value) {
        glUniform1i(loc(name), value);
    }
    void set_float(const std::string& name, float value) {
        glUniform1f(loc(name), value);
    }
    void set_mat4(const std::string& name, glm::mat4 value) {
        glUniformMatrix4fv(loc(name), 1, GL_FALSE, glm::value_ptr(value));
    }
    void set_vec2(const std::string& name, const glm::vec2& value) {
        glUniform2fv(loc(name), 1, glm::value_ptr(value));
    }
    void set_vec3(const std::string& name, const glm::vec3& value) {
        glUniform3fv(loc(name), 1, glm::value_ptr(value));
    }
    void set_vec4(const std::string& name, const glm::vec4& value) {
        glUniform4fv(loc(name), 1, glm::value_ptr(value));
    }

private:
    std::unordered_map<std::string, GLint> m_locCache;
};
