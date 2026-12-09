#pragma once

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <GL/gl.h>
#include <GL/glext.h>

namespace rubik::gl {

inline PFNGLCREATESHADERPROC createShader = nullptr;
inline PFNGLSHADERSOURCEPROC shaderSource = nullptr;
inline PFNGLCOMPILESHADERPROC compileShader = nullptr;
inline PFNGLGETSHADERIVPROC getShaderiv = nullptr;
inline PFNGLGETSHADERINFOLOGPROC getShaderInfoLog = nullptr;
inline PFNGLCREATEPROGRAMPROC createProgram = nullptr;
inline PFNGLATTACHSHADERPROC attachShader = nullptr;
inline PFNGLLINKPROGRAMPROC linkProgram = nullptr;
inline PFNGLGETPROGRAMIVPROC getProgramiv = nullptr;
inline PFNGLGETPROGRAMINFOLOGPROC getProgramInfoLog = nullptr;
inline PFNGLDELETESHADERPROC deleteShader = nullptr;
inline PFNGLDELETEPROGRAMPROC deleteProgram = nullptr;
inline PFNGLUSEPROGRAMPROC useProgram = nullptr;
inline PFNGLGETUNIFORMLOCATIONPROC getUniformLocation = nullptr;
inline PFNGLUNIFORMMATRIX4FVPROC uniformMatrix4fv = nullptr;
inline PFNGLUNIFORM3FVPROC uniform3fv = nullptr;
inline PFNGLGENVERTEXARRAYSPROC genVertexArrays = nullptr;
inline PFNGLBINDVERTEXARRAYPROC bindVertexArray = nullptr;
inline PFNGLDELETEVERTEXARRAYSPROC deleteVertexArrays = nullptr;
inline PFNGLGENBUFFERSPROC genBuffers = nullptr;
inline PFNGLBINDBUFFERPROC bindBuffer = nullptr;
inline PFNGLBUFFERDATAPROC bufferData = nullptr;
inline PFNGLDELETEBUFFERSPROC deleteBuffers = nullptr;
inline PFNGLVERTEXATTRIBPOINTERPROC vertexAttribPointer = nullptr;
inline PFNGLENABLEVERTEXATTRIBARRAYPROC enableVertexAttribArray = nullptr;

bool loadFunctions();

} // namespace rubik::gl
