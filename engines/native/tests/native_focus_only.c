#include "../station/native_agent.c"
extern int socketpair(int, int, int, int *);
extern int puts(const char *);

#define CHECK(value) do { if (!(value)) return __LINE__; } while (0)

static size_t recognized_command(unsigned char *state) {
    const char *id = "00000000-0000-4000-8000-000000000042";
    const char *words = "открой чат";
    unsigned char request[100];
    size_t n = put_bytes(request, 1, words, strlen(words));
    request[n++] = 16; request[n++] = 1; request[n++] = 32; request[n++] = 1;
    state[0] = 8; state[1] = 3;
    size_t length = 2 + put_bytes(state + 2, 7, id, 36);
    return length + put_bytes(state + length, 15, request, n);
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    int descriptors[2];
    CHECK(socketpair(1, 1, 0, descriptors) == 0);
    struct agent focus = {0};
    focus.fd = descriptors[0]; focus.focus_only = 1;
    focus.focus_current = focus.focus_pending = -1;
    focus.tts_gate_file = argv[1];
    CHECK(control(&focus, "CHAT"));
    CHECK(focus.chat && focus.music_pause_requests == 1);
    int lease = open(argv[1], 0);
    CHECK(lease >= 0); close(lease);
    unsigned char drain[512];
    CHECK(read(descriptors[1], drain, sizeof(drain)) > 0);
    unsigned char speaking[] = {8, 2};
    CHECK(handle_state(&focus, speaking, sizeof(speaking)));
    CHECK(focus.native_state == 2 && focus.native_speech_events == 1 && focus.speech_stops == 0);
    unsigned char command[256];
    size_t length = recognized_command(command);
    CHECK(handle_state(&focus, command, length));
    CHECK(focus.native_state == 3 && focus.commands == 0 && focus.queue_clear_requests == 0);
    struct pollfd pending = {descriptors[1], 1, 0};
    CHECK(poll(&pending, 1, 0) == 0);
    focus.focus_enabled = 1;
    focus.focus_guard_fd = -1;
    memcpy(focus.focus_path, "/tmp/focus.wav", sizeof("/tmp/focus.wav"));
    CHECK(focus_start(&focus, 0));
    CHECK(focus.focus_pending == 0 && focus.focus_owned[0]);
    CHECK(read(descriptors[1], drain, sizeof(drain)) > 0);
    int guard[2];CHECK(pipe2(guard, 0) == 0);focus.focus_guard_fd = guard[1];
    CHECK(control(&focus, "IDLE"));
    CHECK(!focus.chat && !focus.focus_ready && !focus.focus_owned[0]);
    lease = open(argv[1], 0);CHECK(lease < 0);
    CHECK(read(descriptors[1], drain, sizeof(drain)) > 0);
    close(guard[0]);close(guard[1]);
    struct agent ordinary = {0};
    ordinary.fd = descriptors[0]; ordinary.chat = 1;
    CHECK(handle_state(&ordinary, speaking, sizeof(speaking)));
    CHECK(ordinary.speech_stops == 1);
    CHECK(handle_state(&ordinary, command, length));
    CHECK(ordinary.commands == 1 && ordinary.queue_clear_requests == 1);
    unlink(argv[1]);close(descriptors[0]);close(descriptors[1]);
    puts("focus-only preserves music pause, lease and focus without stock speech interception: passed");
    return 0;
}
