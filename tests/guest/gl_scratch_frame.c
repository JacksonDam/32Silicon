#include "gl_offscreen.h"

/* A frame made in the back buffer alone: the scene, small copies of it and a table of colours are drawn there one after the
   other, each is copied into a texture, and a last pass over the whole frame covers what they left. */

enum { WIDE = 128, HIGH = 96, TABLE = 16 };

static const char flat_vertex[] = "#version 120\nvarying vec2 at;\nvoid main() { at = gl_MultiTexCoord0.xy; gl_Position = gl_Vertex; }\n";

static GLuint program(const char *fragment)
{
    const char *text[2] = {flat_vertex, fragment};
    GLuint p = glCreateProgram();
    GLint ok = 0;
    for (int k = 0; k < 2; ++k) {
        GLuint s = glCreateShader(k ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, 1, &text[k], NULL);
        glCompileShader(s);
        glAttachShader(p, s);
    }
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) printf("a program did not link\n");
    return p;
}

static void quad(int x, int y, int w, int h)
{
    glViewport(x, y, w, h);
    glBegin(GL_TRIANGLE_STRIP);
    for (int k = 0; k < 4; ++k) {
        glTexCoord2f(k & 1, k >> 1);
        glVertex2f(k & 1 ? 1 : -1, k >> 1 ? 1 : -1);
    }
    glEnd();
}

static GLuint texture(GLenum target, int w, int h, GLenum filter)
{
    GLuint name;
    glGenTextures(1, &name);
    glBindTexture(target, name);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, (GLint)filter);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, (GLint)filter);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(target, GL_TEXTURE_WRAP_R, GL_CLAMP_TO_EDGE);
    if (target == GL_TEXTURE_3D) glTexImage3D(target, 0, GL_RGB8, w, h, w, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
    else glTexImage2D(target, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    return name;
}

static void show(const char *what)
{
    static unsigned char p[HIGH][WIDE][4];
    static const char level[] = " .:-=+*#@";
    glReadPixels(0, 0, WIDE, HIGH, GL_RGBA, GL_UNSIGNED_BYTE, p);
    printf("%s\n", what);
    for (int y = HIGH - 5; y > 0; y -= 8) {
        for (int c = 0; c < 3; ++c) {
            for (int x = 2; x < WIDE; x += 5) putchar(level[(p[y][x][c] + 16) / 32]);
            putchar(c < 2 ? '|' : '\n');
        }
    }
}

int main(void)
{
    if (!offscreen_open(WIDE, HIGH, 0, 0)) return 1;
    GLuint scene = program("#version 120\nvarying vec2 at;\nvoid main() { vec2 c = floor(at * 4.0) / 4.0; gl_FragColor = vec4(c.x, c.y, 0.5, 1.0); }\n");
    GLuint copy = program("#version 120\nvarying vec2 at;\nuniform sampler2D map;\nvoid main() { gl_FragColor = texture2D(map, at); }\n");
    GLuint red = program("#version 120\nvarying vec2 at;\nuniform sampler2D map;\n"
                         "void main() { gl_FragColor = vec4(dot(texture2D(map, at).xyz, vec3(1.0)), 0.0, 0.0, 1.0); }\n");
    GLuint slice = program("#version 120\nvarying vec2 at;\nuniform float depth;\nvoid main() { gl_FragColor = vec4(1.0 - at.x, at.y, depth, 1.0); }\n");
    GLuint last = program("#version 120\nvarying vec2 at;\nuniform sampler2D map;\nuniform sampler2D small;\nuniform sampler3D table;\n"
                          "float rsqrt(float _Value)\n{\n\treturn inversesqrt(_Value);\n}\n"
                          "vec3 rsqrt(vec3 _Value)\n{\n\treturn inversesqrt(_Value);\n}\n"
                          "void main()\n{\n\tvec3 color = texture2D(map, at).xyz * rsqrt(1.0) + texture2D(small, at).xyz * 0.001;\n"
                          "\tgl_FragColor = vec4(texture3D(table, color * (15.0 / 16.0) + 0.5 / 16.0).xyz * rsqrt(vec3(1.0)), 1.0);\n}\n");
    GLuint full = texture(GL_TEXTURE_2D, WIDE, HIGH, GL_NEAREST), half = texture(GL_TEXTURE_2D, WIDE / 2, HIGH / 2, GL_NEAREST);
    GLuint table = texture(GL_TEXTURE_3D, TABLE, TABLE, GL_LINEAR);

    glUseProgram(scene);
    quad(0, 0, WIDE, HIGH);
    glBindTexture(GL_TEXTURE_2D, full);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, WIDE, HIGH);

    glUseProgram(copy);
    quad(0, HIGH / 2, WIDE / 2, HIGH / 2);
    glBindTexture(GL_TEXTURE_2D, half);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, HIGH / 2, WIDE / 2, HIGH / 2);
    quad(0, HIGH * 3 / 4, WIDE / 4, HIGH / 4);
    glUseProgram(red);
    quad(0, HIGH * 7 / 8, WIDE / 8, HIGH / 8);

    glUseProgram(slice);
    glBindTexture(GL_TEXTURE_3D, table);
    for (int k = 0; k < TABLE; ++k) {
        int x = k * TABLE % WIDE;
        glUniform1f(glGetUniformLocation(slice, "depth"), k / (TABLE - 1.0f));
        quad(x, HIGH - TABLE, TABLE, TABLE);
        glCopyTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, k, x, HIGH - TABLE, TABLE, TABLE);
    }
    show("before the last pass: red, green, blue");

    glUseProgram(last);
    glUniform1i(glGetUniformLocation(last, "map"), 0);
    glUniform1i(glGetUniformLocation(last, "small"), 1);
    glUniform1i(glGetUniformLocation(last, "table"), 2);
    glBindTexture(GL_TEXTURE_2D, full);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, half);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_3D, table);
    quad(0, 0, WIDE, HIGH);
    show("after it");
    printf("error 0x%04x\n", (unsigned)glGetError());
    offscreen_close();
    return 0;
}
