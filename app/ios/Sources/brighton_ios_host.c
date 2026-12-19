#include "brighton_ios_host.h"
#include "brighton_session.h"
#include "brighton_ios_gl.h"
#include "brighton_egl.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define FRAME_PERIOD_NS 16666667ull
#define MAX_SIDE 4096
#define QUEUE 256

struct event { int kind; double x, y; int pressed; };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_t thread;
static int state = BRIGHTON_HOST_IDLE, stopping;
static char failure[512];
static char kernel[4200], tree[4200], disk[4200];
static uint32_t memory;
static struct event queue[QUEUE];
static unsigned queued;
static uint8_t *shown;           /* the newest frame, RGBA top row first */
static size_t shown_capacity;
static uint32_t shown_width, shown_height, panel_width, panel_height;
static uint64_t shown_serial;
static double speed_mips;
static int speed_jit;

static uint64_t now_ns(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void fail(const char *message) {
    pthread_mutex_lock(&lock);
    if (!failure[0]) snprintf(failure, sizeof(failure), "%s", message);
    state = BRIGHTON_HOST_FAILED;
    pthread_mutex_unlock(&lock);
}

struct screen {
    EGLDisplay display;
    EGLContext context;
    EGLSurface surface;
    GLuint texture, framebuffer;
    uint8_t *pixels;
    size_t capacity;
};

static int screen_open(struct screen *screen) {
    screen->display = brighton_egl_acquire();
    if (screen->display == EGL_NO_DISPLAY) return -1;
    EGLConfig config;
    EGLint count;
    const EGLint attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE,
        EGL_OPENGL_ES2_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE};
    const EGLint client[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    const EGLint size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    if (!eglChooseConfig(screen->display, attributes, &config, 1, &count) || count != 1) return -1;
    screen->context = eglCreateContext(screen->display, config, EGL_NO_CONTEXT, client);
    screen->surface = eglCreatePbufferSurface(screen->display, config, size);
    if (screen->context == EGL_NO_CONTEXT || screen->surface == EGL_NO_SURFACE ||
        !eglMakeCurrent(screen->display, screen->surface, screen->surface, screen->context)) return -1;
    glGenTextures(1, &screen->texture);
    glGenFramebuffers(1, &screen->framebuffer);
    return screen->texture && screen->framebuffer ? 0 : -1;
}

static void screen_close(struct screen *screen) {
    if (screen->display == EGL_NO_DISPLAY) return;
    if (screen->context != EGL_NO_CONTEXT && eglGetCurrentContext() == screen->context) {
        glDeleteFramebuffers(1, &screen->framebuffer);
        glDeleteTextures(1, &screen->texture);
        eglMakeCurrent(screen->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    }
    if (screen->context != EGL_NO_CONTEXT) eglDestroyContext(screen->display, screen->context);
    if (screen->surface != EGL_NO_SURFACE) eglDestroySurface(screen->display, screen->surface);
    brighton_egl_release(screen->display);
    free(screen->pixels);
}

static int reserve(struct screen *screen, uint32_t width, uint32_t height) {
    if (!width || !height || width > MAX_SIDE || height > MAX_SIDE) return -1;
    size_t bytes = (size_t)width * height * 4;
    if (bytes <= screen->capacity) return 0;
    uint8_t *pixels = realloc(screen->pixels, bytes);
    if (!pixels) return -1;
    screen->pixels = pixels;
    screen->capacity = bytes;
    return 0;
}

static void publish(const uint8_t *pixels, uint32_t width, uint32_t height) {
    size_t bytes = (size_t)width * height * 4;
    pthread_mutex_lock(&lock);
    if (bytes > shown_capacity) {
        uint8_t *grown = realloc(shown, bytes);
        if (!grown) { pthread_mutex_unlock(&lock); return; }
        shown = grown;
        shown_capacity = bytes;
    }
    memcpy(shown, pixels, bytes);
    shown_width = width;
    shown_height = height;
    shown_serial++;
    pthread_mutex_unlock(&lock);
}

/* 1 nothing new, 0 a frame was published, -1 the display failed */
static int capture(struct screen *screen, uint64_t token, int *previous_mode) {
    int32_t lit, boot;
    if (brighton_session_panel_lit(token, &lit) || brighton_session_boot_screen(token, &boot)) return -1;
    int mode = !lit ? 0 : boot ? 1 : 2;
    int changed = mode != *previous_mode;
    if (changed) { brighton_ios_gl_panel_lit(lit); *previous_mode = mode; }
    if (!lit) {
        if (!changed) return 1;
        if (reserve(screen, panel_width, panel_height)) return -1;
        size_t length = (size_t)panel_width * panel_height * 4;
        memset(screen->pixels, 0, length);
        for (size_t i = 3; i < length; i += 4) screen->pixels[i] = 255;
        publish(screen->pixels, panel_width, panel_height);
        return 0;
    }
    if (boot) {
        if (reserve(screen, panel_width, panel_height) || brighton_session_frame(token, screen->pixels, screen->capacity)) return -1;
        for (size_t i = 0; i < (size_t)panel_width * panel_height * 4; i += 4) {
            uint8_t blue = screen->pixels[i];
            screen->pixels[i] = screen->pixels[i + 2];
            screen->pixels[i + 2] = blue;
        }
        publish(screen->pixels, panel_width, panel_height);
        return 0;
    }
    struct brighton_gl_frame frame;
    int result = brighton_ios_gl_acquire(screen->texture, &frame);
    if (result == BRIGHTON_GL_BUSY || result == BRIGHTON_GL_STALE) return 1;
    if (result) return -1;
    result = -1;
    if (!reserve(screen, frame.width, frame.height)) {
        glBindFramebuffer(GL_FRAMEBUFFER, screen->framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, screen->texture, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
            glReadPixels(0, 0, (GLsizei)frame.width, (GLsizei)frame.height, GL_RGBA, GL_UNSIGNED_BYTE, screen->pixels);
            if (glGetError() == GL_NO_ERROR) result = 0;
        }
    }
    if (brighton_ios_gl_release(frame.lease) || result) return -1;
    if (!frame.top_origin) {
        size_t row = (size_t)frame.width * 4;
        uint8_t swap[MAX_SIDE * 4];
        for (uint32_t y = 0; y < frame.height / 2; y++) {
            uint8_t *top = screen->pixels + (size_t)y * row, *bottom = screen->pixels + (size_t)(frame.height - y - 1) * row;
            memcpy(swap, top, row);
            memcpy(top, bottom, row);
            memcpy(bottom, swap, row);
        }
    }
    publish(screen->pixels, frame.width, frame.height);
    return 0;
}

static void *run(void *unused) {
    (void)unused;
    struct screen screen = {.display = EGL_NO_DISPLAY, .context = EGL_NO_CONTEXT, .surface = EGL_NO_SURFACE};
    uint64_t token = 0;
    char error[1024] = {0};
    if (screen_open(&screen)) {
        snprintf(error, sizeof(error), "OpenGL ES (ANGLE) did not start, egl 0x%x", eglGetError());
        fail(error);
        goto done;
    }
    if (brighton_set_gl_backend(brighton_ios_gl_create, brighton_ios_gl_destroy, brighton_ios_gl_error,
        brighton_ios_gl_arity, brighton_ios_gl_string, brighton_ios_gl_execute, brighton_ios_gl_image_bind,
        brighton_ios_gl_image_upload, brighton_ios_gl_image_present, brighton_ios_gl_drawable, brighton_ios_gl_image_read)) {
        fail("could not register the GL driver");
        goto done;
    }
    token = brighton_session_create_with_memory(kernel, strlen(kernel), tree, strlen(tree), disk, strlen(disk), 1, memory,
        error, sizeof(error));
    if (!token) { fail(*error ? error : "the session was not created"); goto done; }
    int32_t width, height;
    if (brighton_session_display_size(token, &width, &height) || width <= 0 || height <= 0) { fail("no usable panel"); goto done; }
    pthread_mutex_lock(&lock);
    panel_width = (uint32_t)width;
    panel_height = (uint32_t)height;
    pthread_mutex_unlock(&lock);
    if (brighton_session_start(token)) { fail("could not start iOS"); goto done; }
    int previous_mode = -1;
    uint64_t deadline = now_ns(), measured_at = deadline, measured_retired = 0;
    for (;;) {
        struct event events[QUEUE];
        unsigned count;
        int stop;
        pthread_mutex_lock(&lock);
        count = queued;
        memcpy(events, queue, sizeof(struct event) * count);
        queued = 0;
        stop = stopping;
        pthread_mutex_unlock(&lock);
        for (unsigned i = 0; i < count; i++)
            brighton_session_input(token, events[i].kind, 0, events[i].x, events[i].y, events[i].pressed);
        if (stop) { brighton_session_stop(token); break; }
        int32_t guest, jit;
        uint64_t retired, time;
        if (brighton_session_snapshot(token, &guest, &retired, &time, &jit)) { fail("the session stopped answering"); break; }
        if (guest == BRIGHTON_IOS_SHUT_DOWN || guest == BRIGHTON_IOS_STOPPED) break;
        if (guest == BRIGHTON_IOS_PANICKED || guest == BRIGHTON_IOS_HALTED) {
            if (brighton_session_error(token, error, sizeof(error))) error[0] = 0;
            fail(*error ? error : guest == BRIGHTON_IOS_PANICKED ? "iOS panicked" : "iOS halted");
            break;
        }
        uint64_t now = now_ns();
        if (now - measured_at >= 1000000000ull) {
            pthread_mutex_lock(&lock);
            speed_mips = (double)(retired - measured_retired) / ((double)(now - measured_at) / 1e9) / 1e6;
            speed_jit = jit;
            pthread_mutex_unlock(&lock);
            measured_at = now;
            measured_retired = retired;
        }
        if (capture(&screen, token, &previous_mode) < 0) { fail("the display failed"); break; }
        deadline += FRAME_PERIOD_NS;
        now = now_ns();
        if (deadline > now) usleep((useconds_t)((deadline - now) / 1000));
        else deadline = now;
    }
done:
    if (token && brighton_session_destroy(token)) fail("could not flush the guest disk");
    screen_close(&screen);
    pthread_mutex_lock(&lock);
    if (state != BRIGHTON_HOST_FAILED) state = BRIGHTON_HOST_ENDED;
    pthread_mutex_unlock(&lock);
    return NULL;
}

int brighton_host_start(const char *directory, uint32_t memory_mib, char *error, size_t capacity) {
    pthread_mutex_lock(&lock);
    if (state == BRIGHTON_HOST_RUNNING) { pthread_mutex_unlock(&lock); snprintf(error, capacity, "already running"); return -1; }
    snprintf(kernel, sizeof(kernel), "%s/kernel.macho", directory);
    snprintf(tree, sizeof(tree), "%s/tree.bin", directory);
    snprintf(disk, sizeof(disk), "%s/disk.hfs", directory);
    memory = memory_mib;
    failure[0] = 0;
    stopping = 0;
    queued = 0;
    shown_serial++;
    state = BRIGHTON_HOST_RUNNING;
    pthread_mutex_unlock(&lock);
    const char *files[] = {kernel, tree, disk};
    for (int i = 0; i < 3; i++) if (access(files[i], R_OK)) {
        snprintf(error, capacity, "missing %s", files[i]);
        pthread_mutex_lock(&lock);
        state = BRIGHTON_HOST_IDLE;
        pthread_mutex_unlock(&lock);
        return -1;
    }
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, 16u << 20);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    int result = pthread_create(&thread, &attributes, run, NULL);
    pthread_attr_destroy(&attributes);
    if (result) {
        snprintf(error, capacity, "could not start the emulation thread");
        pthread_mutex_lock(&lock);
        state = BRIGHTON_HOST_IDLE;
        pthread_mutex_unlock(&lock);
        return -1;
    }
    return 0;
}

void brighton_host_stop(void) {
    pthread_mutex_lock(&lock);
    stopping = 1;
    pthread_mutex_unlock(&lock);
}

int brighton_host_state(char *error, size_t capacity) {
    pthread_mutex_lock(&lock);
    int result = state;
    if (error && capacity) snprintf(error, capacity, "%s", failure);
    pthread_mutex_unlock(&lock);
    return result;
}

int brighton_host_frame(uint8_t *pixels, size_t capacity, uint32_t *width, uint32_t *height, uint64_t *serial) {
    pthread_mutex_lock(&lock);
    int result = 0;
    if (shown_width && shown_serial != *serial) {
        *width = shown_width;
        *height = shown_height;
        size_t bytes = (size_t)shown_width * shown_height * 4;
        if (bytes > capacity) result = -1;
        else { memcpy(pixels, shown, bytes); *serial = shown_serial; result = 1; }
    }
    pthread_mutex_unlock(&lock);
    return result;
}

void brighton_host_input(int kind, double x, double y, int pressed) {
    pthread_mutex_lock(&lock);
    if (queued < QUEUE) queue[queued++] = (struct event){kind, x, y, pressed};
    pthread_mutex_unlock(&lock);
}

void brighton_host_panel(uint32_t *width, uint32_t *height) {
    pthread_mutex_lock(&lock);
    *width = panel_width;
    *height = panel_height;
    pthread_mutex_unlock(&lock);
}

void brighton_host_speed(double *mips, int *jit) {
    pthread_mutex_lock(&lock);
    *mips = speed_mips;
    *jit = speed_jit;
    pthread_mutex_unlock(&lock);
}
