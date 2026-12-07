#include <stdlib.h>
/* Optional Phase-3 OCTR gameplay-mod hooks (AI catchup, elimination, public itemless,
 * room mode, ranked, spectate, replay). Stubbed cleanly for the macOS native arm64/x86_64
 * online stack so core RyuNET auth, Pit Stop, matchmaking, private rooms, friends,
 * NAT tunnel, and ping compile and run cleanly with zero runtime guest-code patching. */
#include "runtime.h"
#include "runtime_ai_catchup.h"
#include "runtime_http.h"
#include "runtime_party_room.h"
#include "runtime_spectate.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

int runtime_port_content_ok(void) { return 1; }

int runtime_ai_catchup_discovery(void) { return 0; }
size_t runtime_ai_catchup_send(const char *peer, uint8_t *out, uint64_t now) {
    (void)peer; (void)out; (void)now;
    return 0;
}
int runtime_ai_catchup_receive(const char *peer, const uint8_t *in, size_t len, uint64_t now) {
    (void)peer; (void)in; (void)len; (void)now;
    return 0;
}

size_t runtime_elimination_net_send(const char *peer, uint8_t *out, uint64_t now) {
    (void)peer; (void)out; (void)now;
    return 0;
}
int runtime_elimination_net_receive(const char *peer, const uint8_t *in, size_t len, uint64_t now) {
    (void)peer; (void)in; (void)len; (void)now;
    return 0;
}

void runtime_spectate_start(void) {}
void runtime_ranked_start(void) {}
int runtime_replay_playing(void) { return 0; }
int runtime_online_mode_race_running(void) { return 0; }

void runtime_room_mode_hosting(void) {}
void runtime_room_mode_joined(const char *session_id) { (void)session_id; }
void runtime_room_mode_left(void) {}
void runtime_room_mode_host_name(char out[24]) { if (out) out[0] = '\0'; }
int runtime_room_mode_race_frozen(void) { return 0; }

void runtime_public_itemless_reset(void) {}
void runtime_public_itemless_kicked(void) {}
void runtime_public_itemless_refused(int refused) { (void)refused; }
void runtime_public_itemless_abort_queue(void) {}
void runtime_public_itemless_guest_left(const char *session_id) { (void)session_id; }

int runtime_party_hosting(void) { return 0; }
int runtime_online_party_active(void) { return 0; }
int runtime_public_found_room(void) { return 0; }
const char *runtime_file_progress_dir(void) {
    const char *p = getenv("BB_PROGRESS_DIR");
    return (p && *p) ? p : runtime_file_user_dir();
}
