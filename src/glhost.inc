/* Host half of the fixed-function OpenGL views, shared by ui.cpp (WGL) and gl_linux.inc (EGL). It needs a current
   context, now_ns and the gl* functions: opengl32's on Windows, looked up at run time on Linux. */
static A gl_command_run(unsigned op, A c) {
    switch (op) {
    case 0: { auto *s = (const struct gl_Begin *)c; glBegin(s->a0); return 0; }
    case 1: { auto *s = (const struct gl_BlendFunc *)c; glBlendFunc(s->a0,s->a1); return 0; }
    case 2: { auto *s = (const struct gl_Clear *)c; glClear(s->a0); return 0; }
    case 3: { auto *s = (const struct gl_ClearColor *)c; glClearColor(s->a0,s->a1,s->a2,s->a3); return 0; }
    case 4: { auto *s = (const struct gl_Color3f *)c; glColor3f(s->a0,s->a1,s->a2); return 0; }
    case 5: { auto *s = (const struct gl_ColorPointer *)c; glColorPointer(s->a0,s->a1,s->a2,s->a3); return 0; }
    case 6: { auto *s = (const struct gl_Disable *)c; glDisable(s->a0); return 0; }
    case 7: { auto *s = (const struct gl_DisableClientState *)c; glDisableClientState(s->a0); return 0; }
    case 8: { auto *s = (const struct gl_DrawArrays *)c; glDrawArrays(s->a0,s->a1,s->a2); return 0; }
    case 9: { auto *s = (const struct gl_DrawElements *)c; glDrawElements(s->a0,s->a1,s->a2,s->a3); return 0; }
    case 10: { auto *s = (const struct gl_Enable *)c; glEnable(s->a0); return 0; }
    case 11: { auto *s = (const struct gl_EnableClientState *)c; glEnableClientState(s->a0); return 0; }
    case 12: { glEnd(); return 0; }
    case 13: { glLoadIdentity(); return 0; }
    case 14: { auto *s = (const struct gl_MatrixMode *)c; glMatrixMode(s->a0); return 0; }
    case 15: { auto *s = (const struct gl_MultMatrixd *)c; glMultMatrixd((const GLdouble *)s->a0); return 0; }
    case 16: { glPopMatrix(); return 0; }
    case 17: { glPushMatrix(); return 0; }
    case 18: { auto *s = (const struct gl_Scalef *)c; glScalef(s->a0,s->a1,s->a2); return 0; }
    case 19: { auto *s = (const struct gl_Translatef *)c; glTranslatef(s->a0,s->a1,s->a2); return 0; }
    case 20: { auto *s = (const struct gl_Vertex2f *)c; glVertex2f(s->a0,s->a1); return 0; }
    case 21: { auto *s = (const struct gl_Vertex3f *)c; glVertex3f(s->a0,s->a1,s->a2); return 0; }
    case 22: { auto *s = (const struct gl_VertexPointer *)c; glVertexPointer(s->a0,s->a1,s->a2,s->a3); return 0; }
    case 23: { auto *s = (const struct gl_Viewport *)c; glViewport(s->a0,s->a1,s->a2,s->a3); return 0; }
    case 24: { auto *s = (const double *)c; gluPerspective(s[0],s[1],s[2],s[3]); return 0; }
    case 25: { auto *s = (const struct gl_BindTexture *)c; glBindTexture(s->a0,s->a1); return 0; }
    case 26: { auto *s = (const struct gl_TexCoord2f *)c; glTexCoord2f(s->a0,s->a1); return 0; }
    case 27: { auto *s = (const struct gl_TexEnvi *)c; glTexEnvi(s->a0,s->a1,s->a2); return 0; }
    case 28: { auto *s = (const struct gl_TexParameteri *)c; glTexParameteri(s->a0,s->a1,s->a2); return 0; }
    case 29: { auto *s = (const struct gl_PixelStorei *)c; glPixelStorei(s->a0,s->a1); return 0; }
    case 30: { auto *s = (const struct gl_Rotatef *)c; glRotatef(s->a0,s->a1,s->a2,s->a3); return 0; }
    case 31: { glFlush(); return 0; }
    case 32: { auto *s = (const struct gl_PushClientAttrib *)c; glPushClientAttrib(s->a0); return 0; }
    case 33: { glPopClientAttrib(); return 0; }
    case 34: { auto *s = (const struct gl_GenTextures *)c; glGenTextures(s->a0,(GLuint *)s->a1); return 0; }
    case 35: { auto *s = (const struct gl_DeleteTextures *)c; glDeleteTextures(s->a0,(const GLuint *)s->a1); return 0; }
    case 36: { auto *s = (const struct gl_GetIntegerv *)c; glGetIntegerv(s->a0,(GLint *)s->a1); return 0; }
    case 37: { auto *s = (const struct gl_ReadPixels *)c; glReadPixels(s->a0,s->a1,s->a2,s->a3,s->a4,s->a5,s->a6); return 0; }
    case 38: { auto *s = (const struct gl_TexImage2D *)c; glTexImage2D(s->a0,s->a1,s->a2,s->a3,s->a4,s->a5,s->a6,s->a7,s->a8); return 0; }
    case 39: { auto *s = (const struct gl_uBuild2DMipmaps *)c; gluBuild2DMipmaps(s->a0,s->a1,s->a2,s->a3,s->a4,s->a5,s->a6); return 0; }
    }
    return 0;
}
/* inset: what a window pass adds to the guest's viewports, whose origin is the view's */
static void gl_run_batch(const struct gl_command *commands, size_t n, int inset) {
    for (size_t i = 0; i < n; ++i) {
        const auto &cmd = commands[i];
        if (cmd.op == 23) {
            gl_Viewport v;
            memcpy(&v, cmd.data, sizeof v);
            glViewport(v.a0, v.a1 + inset, v.a2, v.a3);
        } else if (cmd.op == 15) {
            struct gl_MultMatrixd matrix{cmd.data};
            gl_command_run(cmd.op, (A)&matrix);
        } else gl_command_run(cmd.op, (A)cmd.data);
    }
}

/* One AppKit window pass: the drawable includes the strip below the guest's zero-origin view. */
struct GLWindowPass {
    GLContextRef context;
    GLWindowRef window;
    int width, height, inset;
    GLint viewport[4];
};

static void draw_gl_strip(const MwImage &strip, GLuint &texture) {
    glPushAttrib(GL_ALL_ATTRIB_BITS);
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glViewport(0, 0, strip.w, strip.h);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_LIGHTING);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_FOG);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
    glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
    glMatrixMode(GL_TEXTURE); glPushMatrix(); glLoadIdentity();
    if (!texture) glGenTextures(1, &texture);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    if (strip.pixels) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, strip.w, strip.h, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, strip.pixels);
    }
    glBegin(GL_QUADS);
    glTexCoord2f(0, 1); glVertex2f(-1, -1);
    glTexCoord2f(1, 1); glVertex2f( 1, -1);
    glTexCoord2f(1, 0); glVertex2f( 1,  1);
    glTexCoord2f(0, 0); glVertex2f(-1,  1);
    glEnd();
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW); glPopMatrix();
    glMatrixMode(GL_PROJECTION); glPopMatrix();
    glPopClientAttrib();
    glPopAttrib();
}

static void trace_gl_swap(const GLWindowPass &pass, uint64_t batch, uint64_t start, bool upload) {
    static thread_local unsigned frames, late, uploads;
    static thread_local uint64_t previous, longest;
    uint64_t t = now_ns();
    if (previous) {
        uint64_t dt = t - previous;
        if (dt > 25000000) ++late;
        if (dt > longest) longest = dt;
    }
    previous = t;
    ++frames;
    uploads += upload;
    GLenum error = glGetError();
    if (frames <= 10 || frames % 60 == 0 || error) {
        frame_trace("scion: GL swap %u at %llu ms, %d x %d error=%u inset=%d batch=%llu us present=%llu us late=%u max=%llu us uploads=%u\n",
            frames, (unsigned long long)(t / 1000000), pass.width, pass.height, error, pass.inset, (unsigned long long)(batch / 1000), (unsigned long long)((t-start)/1000), late, (unsigned long long)(longest/1000), uploads);
        late = 0; longest = 0; uploads = 0;
    }
}

/* Tests: two pixels before the swap, in the view and in the bottom strip. */
static unsigned gl_test_pixels(const GLWindowPass &pass, unsigned before) {
    unsigned char rgb[2][4] = {};
    glReadPixels(pass.width / 2, pass.inset + pass.height / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgb[0]);
    glReadPixels(pass.width / 2, pass.inset / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgb[1]);
    if (glGetError() != GL_NO_ERROR) return before;
    return (rgb[0][0] > 200 ? 1 : 0) | (rgb[1][1] > 200 ? 2 : 0) | (rgb[1][2] > 200 ? 4 : 0);
}
/* Diagnostic only. Sample the composed back buffer before swapping. */
static void gl_verify(const GLWindowPass &pass, const MwImage *strip) {
    static thread_local unsigned checks;
    if (++checks == 5 || checks % 300 == 0) {
        std::vector<uint32_t> pixels((size_t)pass.width * (pass.height + pass.inset));
        glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glReadPixels(0, 0, pass.width, pass.height+pass.inset, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
        glPopClientAttrib();
        unsigned view = 0, bar = 0;
        for (size_t i = 0; i < pixels.size(); i += 17)
            if (pixels[i] & 0xffffff) {
                if (i < (size_t)pass.width * (strip ? strip->h : 0)) ++bar;
                else ++view;
            }
        frame_trace("scion: GL check %u view=%u strip=%u\n", checks, view, bar);
    }
}
/* Bottom-up RGBA rows. */
static void gl_read_rgba(GLsizei w, GLsizei h, unsigned char *pixels, uint64_t batch) {
    uint64_t start = now_ns();
    glPushClientAttrib(GL_CLIENT_PIXEL_STORE_BIT);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
    glPixelStorei(GL_PACK_SKIP_ROWS, 0);
    glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glPopClientAttrib();
    if (getenv("SCION_TRACE_GL")) {
        static unsigned reads;
        ++reads;
        if (reads <= 10 || reads % 60 == 0) {
            GLenum error = glGetError();
            unsigned colored = 0;
            for (size_t i = 0; i < (size_t)w * h; i += 97)
                if (pixels[4*i] || pixels[4*i+1] || pixels[4*i+2]) ++colored;
            frame_trace("scion: GL frame %u at %llu ms, %d x %d error=%u colored_samples=%u batch=%llu us read=%llu us\n",
                    reads, (unsigned long long)(now_ns() / 1000000), w, h, error, colored,
                    (unsigned long long)(batch / 1000), (unsigned long long)((now_ns() - start) / 1000));
        }
    }
}
