#define clock_gettime lease_test_clock
#include "../station/native_agent.c"
#undef clock_gettime
extern int puts(const char *);

static struct timespec stamp;
int lease_test_clock(int kind, struct timespec *out) {
    (void)kind; *out = stamp; return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) return 1;
    const long nanoseconds[] = {0, 999999, 1000000, 999999999};
    const unsigned int milliseconds[] = {0, 0, 1, 999};
    for (unsigned int index = 0; index < 4; ++index) {
        stamp.sec = 123; stamp.nsec = nanoseconds[index];
        if (!tts_lease_refresh(argv[1])) return 2;
        int fd = open(argv[1], 0);
        if (fd < 0) return 3;
        char actual[48] = {0}, expected[48];
        long count = read(fd, actual, sizeof(actual) - 1); close(fd);
        int length = snprintf(expected, sizeof(expected), "TTS1 %u\n", 123000 + milliseconds[index]);
        if (count != length || memcmp(actual, expected, (size_t)length)) return 4;
    }
    unlink(argv[1]);puts("TTS lease nanosecond-to-millisecond boundaries: passed");
    return 0;
}
