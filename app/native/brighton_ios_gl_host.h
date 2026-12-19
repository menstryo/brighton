#pragma once
/* what differs between an OpenGL ES 3.1 host (Android, ANGLE on Vulkan) and an OpenGL ES 3.0 one (ANGLE on Metal,
   the only ANGLE backend iOS has). Include after the GLES headers */
#include <GLES3/gl31.h>

/* 1 once a host context of OpenGL ES 3.1 was made, 0 when the host gave 3.0 */
extern int brighton_gl_host_es31;

/* glGetTexLevelParameteriv is ES 3.1; an ES 3.0 host answers through GL_ANGLE_get_tex_level_parameter */
void brighton_gl_tex_level_parameteriv(GLenum target, GLint level, GLenum name, GLint *value);
#define glGetTexLevelParameteriv brighton_gl_tex_level_parameteriv
