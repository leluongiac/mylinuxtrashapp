#include "gl_loader.hpp"
#include <iostream>

namespace rubik::gl {

namespace {

template <typename Fn>
bool loadProc(Fn& out, const char* name) {
    const GLFWglproc proc = glfwGetProcAddress(name);
    if (proc == nullptr) {
        std::cerr << "Failed to load OpenGL function: " << name << "\n";
        return false;
    }
    out = reinterpret_cast<Fn>(reinterpret_cast<void*>(proc));
    return true;
}

} // namespace

bool loadFunctions() {
    bool ok = true;
    ok &= loadProc(createShader, "glCreateShader");
    ok &= loadProc(shaderSource, "glShaderSource");
    ok &= loadProc(compileShader, "glCompileShader");
    ok &= loadProc(getShaderiv, "glGetShaderiv");
    ok &= loadProc(getShaderInfoLog, "glGetShaderInfoLog");
    ok &= loadProc(createProgram, "glCreateProgram");
    ok &= loadProc(attachShader, "glAttachShader");
    ok &= loadProc(linkProgram, "glLinkProgram");
    ok &= loadProc(getProgramiv, "glGetProgramiv");
    ok &= loadProc(getProgramInfoLog, "glGetProgramInfoLog");
    ok &= loadProc(deleteShader, "glDeleteShader");
    ok &= loadProc(deleteProgram, "glDeleteProgram");
    ok &= loadProc(useProgram, "glUseProgram");
    ok &= loadProc(getUniformLocation, "glGetUniformLocation");
    ok &= loadProc(uniformMatrix4fv, "glUniformMatrix4fv");
    ok &= loadProc(uniform3fv, "glUniform3fv");
    ok &= loadProc(genVertexArrays, "glGenVertexArrays");
    ok &= loadProc(bindVertexArray, "glBindVertexArray");
    ok &= loadProc(deleteVertexArrays, "glDeleteVertexArrays");
    ok &= loadProc(genBuffers, "glGenBuffers");
    ok &= loadProc(bindBuffer, "glBindBuffer");
    ok &= loadProc(bufferData, "glBufferData");
    ok &= loadProc(deleteBuffers, "glDeleteBuffers");
    ok &= loadProc(vertexAttribPointer, "glVertexAttribPointer");
    ok &= loadProc(enableVertexAttribArray, "glEnableVertexAttribArray");
    return ok;
}

} // namespace rubik::gl
