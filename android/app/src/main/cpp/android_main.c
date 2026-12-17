/* Entry points of libmain.so: SDL calls SDL_main on its own thread with the arguments from
 * GameActivity.java; the on-screen controls call in from the UI thread. */
#include "runtime.h"
#include "gpu/bbgpu.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <fcntl.h>
#include <jni.h>
#include <stdlib.h>
#include <unistd.h>

int ctr_engine_main(int argc, char **argv);

int SDL_main(int argc, char *argv[]) {
    /* An app has no console: the log file is what the launcher shows and shares. */
    const char *log = getenv("BB_LOG_FILE");
    if (log && *log) {
        const int fd = open(log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
        }
    }
    const int code = ctr_engine_main(argc, argv);
    fflush(NULL);
    _exit(code); /* GPU and guest threads still run: no static destructors */
}

JNIEXPORT void JNICALL Java_io_github_redtreerat_ctrnf_GameActivity_nativeTouch(
    JNIEnv *env, jclass cls, jint buttons, jint lx, jint ly, jint rx, jint ry) {
    (void)env; (void)cls;
    runtime_pad_set_touch((uint32_t)buttons, (uint8_t)lx, (uint8_t)ly, (uint8_t)rx, (uint8_t)ry);
}
/* Insert opens and closes the in-game settings menu (bbport_overlay.cpp). */
JNIEXPORT void JNICALL Java_io_github_redtreerat_ctrnf_GameActivity_nativeToggleMenu(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.key = SDLK_INSERT;
    event.key.scancode = SDL_SCANCODE_INSERT;
    event.key.down = true;
    SDL_PushEvent(&event);
    event.type = SDL_EVENT_KEY_UP;
    event.key.down = false;
    SDL_PushEvent(&event);
}
JNIEXPORT jboolean JNICALL Java_io_github_redtreerat_ctrnf_GameActivity_nativeMenuOpen(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return bbgpu_overlay_captures_input() ? JNI_TRUE : JNI_FALSE;
}
