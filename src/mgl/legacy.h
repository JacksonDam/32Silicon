#ifndef S32_MGL_LEGACY_H
#define S32_MGL_LEGACY_H

/* Fixed-function state as legacy shaders see it.

   Generated fixed-function shaders and rewritten legacy GLSL both read this state through uniforms named mgl_*
   (the table in legacy.m), which prepare() fills before each draw from mgl_legacy_value().

   Vertex inputs use fixed locations, so client arrays and immediate mode feed the same attributes a rewritten
   legacy shader reads: gl_Vertex 0, gl_Normal 2, gl_Color 3, gl_SecondaryColor 4, gl_FogCoord 5,
   gl_MultiTexCoord0..7 8..15. Their shader names are mgl_Vertex, mgl_Normal, mgl_Color, mgl_SecondaryColor,
   mgl_FogCoord, mgl_MultiTexCoord0..7.

   Vertex-to-fragment values use these names: mgl_FrontColor, mgl_BackColor, mgl_FrontSecondaryColor,
   mgl_BackSecondaryColor, mgl_TexCoord[8], mgl_FogFragCoord. A fragment shader reads mgl_FrontColor and
   mgl_FrontSecondaryColor for gl_Color and gl_SecondaryColor, so the stages match by name. */

struct mgl_ctx;

enum {
    MGL_ATTRIB_VERTEX = 0,
    MGL_ATTRIB_NORMAL = 2,
    MGL_ATTRIB_COLOR = 3,
    MGL_ATTRIB_SECONDARY_COLOR = 4,
    MGL_ATTRIB_FOG_COORD = 5,
    MGL_ATTRIB_TEXCOORD0 = 8,
    MGL_LEGACY_UNITS = 8,
    MGL_LEGACY_LIGHTS = 8,
    MGL_LEGACY_CLIP_PLANES = 8,
};

enum mgl_builtin {
    MGL_B_MODELVIEW,
    MGL_B_PROJECTION,
    MGL_B_MVP,
    MGL_B_TEXTURE,
    MGL_B_NORMAL,
    MGL_B_MODELVIEW_INVERSE,
    MGL_B_PROJECTION_INVERSE,
    MGL_B_MVP_INVERSE,
    MGL_B_TEXTURE_INVERSE,
    MGL_B_MODELVIEW_TRANSPOSE,
    MGL_B_PROJECTION_TRANSPOSE,
    MGL_B_MVP_TRANSPOSE,
    MGL_B_TEXTURE_TRANSPOSE,
    MGL_B_MODELVIEW_INVERSE_TRANSPOSE,
    MGL_B_PROJECTION_INVERSE_TRANSPOSE,
    MGL_B_MVP_INVERSE_TRANSPOSE,
    MGL_B_TEXTURE_INVERSE_TRANSPOSE,
    MGL_B_FOG_COLOR,
    MGL_B_FOG_PARAMS,
    MGL_B_LIGHT_MODEL_AMBIENT,
    MGL_B_LIGHT_AMBIENT,
    MGL_B_LIGHT_DIFFUSE,
    MGL_B_LIGHT_SPECULAR,
    MGL_B_LIGHT_POSITION,
    MGL_B_LIGHT_HALF_VECTOR,
    MGL_B_LIGHT_SPOT_DIRECTION,
    MGL_B_LIGHT_SPOT,
    MGL_B_LIGHT_ATTENUATION,
    MGL_B_MATERIAL_AMBIENT,
    MGL_B_MATERIAL_DIFFUSE,
    MGL_B_MATERIAL_SPECULAR,
    MGL_B_MATERIAL_EMISSION,
    MGL_B_MATERIAL_SHININESS,
    MGL_B_TEXENV_COLOR,
    MGL_B_CLIP_PLANE,
    MGL_B_CLIP_ENABLED,
    MGL_B_POINT,
    MGL_B_POINT_ATTENUATION,
    MGL_B_EYE_PLANE_S,
    MGL_B_EYE_PLANE_T,
    MGL_B_EYE_PLANE_R,
    MGL_B_EYE_PLANE_Q,
    MGL_B_OBJECT_PLANE_S,
    MGL_B_OBJECT_PLANE_T,
    MGL_B_OBJECT_PLANE_R,
    MGL_B_OBJECT_PLANE_Q,
    MGL_B_ALPHA_REF,
    MGL_B_DEPTH_RANGE,
    MGL_B_COLOR_CLAMP,
    MGL_B_BLEND,
    MGL_B_BLEND_INVERSE_TRANSPOSE,
    MGL_B_PROGRAM_MATRIX,
    MGL_B_PROGRAM_MATRIX_INVERSE_TRANSPOSE,
    MGL_B_COUNT
};

/* Writes the value of one built-in (index selects the texture unit, light, clip plane or material face) and
   returns how many floats it wrote: 16 for a column-major matrix, 9 for the normal matrix, 4 otherwise.
   FOG_PARAMS is density, start, end, 1/(end - start); LIGHT_SPOT is exponent, cutoff, cos(cutoff), 0;
   LIGHT_ATTENUATION is constant, linear, quadratic, 0; POINT is size, min, max, fade threshold;
   ALPHA_REF is reference, comparison as a GL enum, enabled, 0; DEPTH_RANGE is near, far, far - near, 0.
   legacy.m has a weak default (identity matrices, GL's initial values); the fixed-function code defines the
   real one. */
int mgl_legacy_value(struct mgl_ctx *ctx, enum mgl_builtin which, int index, float out[16]);

/* The built-in a uniform name stands for, or -1. */
int mgl_legacy_builtin(const char *name, int *array);

#endif
