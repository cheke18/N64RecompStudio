// OpenGL 3.3 (nucleo) con la interfaz de OpenGL ES 3.0 que usa el motor. Las funciones posteriores a 1.1 se cargan
// con wglGetProcAddress al crear el contexto (win_platform.cpp). Los shaders "#version 300 es" se traducen a 330 core
#pragma once
#include <windows.h>
#include <GL/gl.h>
#include <stddef.h>

typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
typedef ptrdiff_t GLintptr;

#define N64_GLC(name, value) static const unsigned name = value;
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif
#ifndef GL_MIRRORED_REPEAT
#define GL_MIRRORED_REPEAT 0x8370
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#define GL_TEXTURE1 0x84C1
#define GL_TEXTURE2 0x84C2
#define GL_TEXTURE3 0x84C3
#endif
#define GL_ARRAY_BUFFER 0x8892
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#define GL_STREAM_DRAW 0x88E0
#define GL_STATIC_DRAW 0x88E4
#define GL_DYNAMIC_DRAW 0x88E8
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_INFO_LOG_LENGTH 0x8B84
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#define GL_FRAMEBUFFER 0x8D40
#define GL_RGBA8 0x8058
#define GL_RENDERBUFFER 0x8D41
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_DEPTH_COMPONENT24 0x81A6
#define GL_DEPTH24_STENCIL8 0x88F0
#define GL_DEPTH_STENCIL_ATTACHMENT 0x821A
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_PROGRAM_BINARY_LENGTH 0x8741
#define GL_PROGRAM_BINARY_RETRIEVABLE_HINT 0x8257

#ifdef __cplusplus
extern "C" {
#endif
// Cargadas por n64_load_gl_functions()
typedef void (APIENTRY* PFNN64GLACTIVETEXTURE)(GLenum);
extern void (APIENTRY* glActiveTexture)(GLenum);
extern void (APIENTRY* glAttachShader)(GLuint, GLuint);
extern void (APIENTRY* glBindBuffer)(GLenum, GLuint);
extern void (APIENTRY* glBindVertexArray)(GLuint);
extern void (APIENTRY* glBufferData)(GLenum, GLsizeiptr, const void*, GLenum);
extern void (APIENTRY* glBufferSubData)(GLenum, GLintptr, GLsizeiptr, const void*);
extern void (APIENTRY* glCompileShader)(GLuint);
extern GLuint (APIENTRY* glCreateProgram)(void);
extern GLuint (APIENTRY* glCreateShader)(GLenum);
extern void (APIENTRY* glDeleteBuffers)(GLsizei, const GLuint*);
extern void (APIENTRY* glDeleteProgram)(GLuint);
extern void (APIENTRY* glDeleteShader)(GLuint);
extern void (APIENTRY* glDeleteVertexArrays)(GLsizei, const GLuint*);
extern void (APIENTRY* glDisableVertexAttribArray)(GLuint);
extern void (APIENTRY* glEnableVertexAttribArray)(GLuint);
extern void (APIENTRY* glGenBuffers)(GLsizei, GLuint*);
extern void (APIENTRY* glGenVertexArrays)(GLsizei, GLuint*);
extern void (APIENTRY* glGetProgramiv)(GLuint, GLenum, GLint*);
extern void (APIENTRY* glGetProgramInfoLog)(GLuint, GLsizei, GLsizei*, GLchar*);
extern void (APIENTRY* glGetShaderInfoLog)(GLuint, GLsizei, GLsizei*, GLchar*);
extern void (APIENTRY* glGetShaderiv)(GLuint, GLenum, GLint*);
extern GLint (APIENTRY* glGetUniformLocation)(GLuint, const GLchar*);
extern void (APIENTRY* glLinkProgram)(GLuint);
extern void (APIENTRY* n64_glShaderSource)(GLuint, GLsizei, const GLchar* const*, const GLint*);
extern void (APIENTRY* glUniform1f)(GLint, GLfloat);
extern void (APIENTRY* glUniform1i)(GLint, GLint);
extern void (APIENTRY* glUniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat);
extern void (APIENTRY* glUniform4fv)(GLint, GLsizei, const GLfloat*);
extern void (APIENTRY* glUniform4i)(GLint, GLint, GLint, GLint, GLint);
extern void (APIENTRY* glUniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat*);
extern void (APIENTRY* glUseProgram)(GLuint);
extern void (APIENTRY* glVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
extern void (APIENTRY* glGenFramebuffers)(GLsizei, GLuint*);
extern void (APIENTRY* glDeleteFramebuffers)(GLsizei, const GLuint*);
extern void (APIENTRY* glBindFramebuffer)(GLenum, GLuint);
extern void (APIENTRY* glFramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint);
extern void (APIENTRY* glFramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
extern GLenum (APIENTRY* glCheckFramebufferStatus)(GLenum);
extern void (APIENTRY* glGenRenderbuffers)(GLsizei, GLuint*);
extern void (APIENTRY* glDeleteRenderbuffers)(GLsizei, const GLuint*);
extern void (APIENTRY* glBindRenderbuffer)(GLenum, GLuint);
extern void (APIENTRY* glRenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei);
extern void (APIENTRY* glRenderbufferStorageMultisample)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
extern void (APIENTRY* glBlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
extern void (APIENTRY* glProgramParameteri)(GLuint, GLenum, GLint);
extern void (APIENTRY* glGetProgramBinary)(GLuint, GLsizei, GLsizei*, GLenum*, void*);
extern void (APIENTRY* glProgramBinary)(GLuint, GLenum, const void*, GLsizei);
void n64_glShaderSourceCompat(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths);
void n64_glClearDepthf(GLfloat depth);
#ifdef __cplusplus
}
#endif

#define glShaderSource n64_glShaderSourceCompat
#define glClearDepthf n64_glClearDepthf
