#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifndef MINI1_INDICATOR_TEST
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#define MINI1_TEST_ROOT ""
#endif

#define GPIO MINI1_TEST_ROOT "/sys/class/gpio/gpio414/"
#define DEVICE MINI1_TEST_ROOT "/dev/i2c-0"
#define CONTROLLER MINI1_TEST_ROOT "/sys/bus/i2c/devices/0-003c/"
#define LOCK MINI1_TEST_ROOT "/tmp/alisa-mini1-indicator.lock"
#define MUTE_PATTERN MINI1_TEST_ROOT "/system/vendor/quasar/ledpatterns/mute.led"

static volatile sig_atomic_t stopping, yielded;
static const char mute_pattern[] =
    "background\nloop\nFF0000 FF0000 FF0000 FF0000 FF0000 FF0000 10000\n";

static void stop_requested(int signal_number) {
    if (signal_number == SIGUSR1) yielded = 1;
    stopping = 1;
}

static int read_exact(const char *path, const char *expected, size_t length) {
    char text[256];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t count = read(fd, text, sizeof(text));
    close(fd);
    return count == (ssize_t)length && !memcmp(text, expected, length);
}

static int microphone_state(void) {
    char value[8];
    int fd = open(GPIO "value", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t count = read(fd, value, sizeof(value));
    close(fd);
    if (count < 1 || count == (ssize_t)sizeof(value)) return -1;
    if (value[0] != '0' && value[0] != '1') return -1;
    for (ssize_t index = 1; index < count; ++index)
        if (!isspace((unsigned char)value[index])) return -1;
    return value[0] - '0';
}

static int open_controller(void) {
    struct stat metadata;
    if (!read_exact(CONTROLLER "of_node/compatible", "ti,sn3236", sizeof("ti,sn3236")) ||
        !read_exact(GPIO "direction", "in\n", 3) ||
        !read_exact(GPIO "active_low", "0\n", 2) ||
        !read_exact(MUTE_PATTERN, mute_pattern, sizeof(mute_pattern) - 1) ||
        microphone_state() < 0) return -1;
    if (lstat(CONTROLLER "driver", &metadata) == 0 || errno != ENOENT) return -1;
    int fd = open(DEVICE, O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    unsigned long functions = 0;
    if (fstat(fd, &metadata) || !S_ISCHR(metadata.st_mode) ||
        ioctl(fd, I2C_FUNCS, &functions) < 0 || !(functions & I2C_FUNC_I2C)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int acquire_lock(void) {
    int fd = open(LOCK, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return -1;
    struct stat metadata;
    if (fstat(fd, &metadata) || !S_ISREG(metadata.st_mode) ||
        metadata.st_uid != geteuid() || metadata.st_nlink != 1 ||
        (metadata.st_mode & 077) || flock(fd, LOCK_EX | LOCK_NB)) {
        close(fd);
        return -1;
    }
    return fd;
}

static int write_registers(int fd, unsigned char *bytes, size_t length) {
    if (yielded) return 1;
    struct i2c_msg message = {.addr = 0x3c, .flags = 0, .len = length, .buf = bytes};
    struct i2c_rdwr_ioctl_data transfer = {.msgs = &message, .nmsgs = 1};
    return ioctl(fd, I2C_RDWR, &transfer) == 1;
}

static int write_pwm(int fd, const unsigned char colors[18]) {
    unsigned char pwm[19] = {0x01};
    memcpy(pwm + 1, colors, 18);
    return write_registers(fd, pwm, sizeof(pwm));
}

static int latch(int fd) {
    unsigned char update[] = {0x25, 0xaa};
    return write_registers(fd, update, sizeof(update));
}

static int restore_muted(int fd) {
    if (microphone_state() != 0) return 1;
    unsigned char red[18] = {0};
    for (size_t index = 2; index < sizeof(red); index += 3) red[index] = 255;
    if (!write_pwm(fd, red)) return 0;
    return microphone_state() != 0 || latch(fd);
}

static int paint(int fd, const unsigned char colors[18], int *owned) {
    *owned = 0;
    if (microphone_state() != 1) return 1;
    if (!write_pwm(fd, colors)) return 0;
    int state = microphone_state();
    if (state != 1) return state != 0 || restore_muted(fd);
    if (!latch(fd)) return 0;
    state = microphone_state();
    if (state == 1) {
        *owned = 1;
    } else if (state == 0) {
        /* A mute transition during the transfer must not leave our last frame
         * over the stock all-red mute pattern verified at startup. */
        return restore_muted(fd);
    }
    return 1;
}

static int release(int fd, int *owned) {
    if (!*owned || yielded) return 1;
    unsigned char dark[18] = {0};
    int result = paint(fd, dark, owned);
    *owned = 0;
    return result;
}

static int decode(const char *line, unsigned char colors[18]) {
    int values[18];
    int full_ring = line[0] == 'P';
    if (!strcmp(line, "B")) {
        for (int index = 0; index < 9; ++index) values[index] = index % 3 == 2 ? 160 : 0;
    } else {
        if ((!full_ring && line[0] != 'F') || line[1] != ' ') return 0;
        const char *cursor = line + 2;
        for (int index = 0; index < (full_ring ? 18 : 9); ++index) {
            while (isspace((unsigned char)*cursor)) ++cursor;
            if (!isdigit((unsigned char)*cursor)) return 0;
            char *end;
            errno = 0;
            long value = strtol(cursor, &end, 10);
            if (errno || value > 255 || (*end && !isspace((unsigned char)*end))) return 0;
            values[index] = (int)value;
            cursor = end;
        }
        while (isspace((unsigned char)*cursor)) ++cursor;
        if (*cursor) return 0;
    }
    if (full_ring) {
        /* The firmware pattern and the controller count in opposite directions from LED 0. */
        for (int zone = 0; zone < 6; ++zone) {
            int source = (6 - zone) % 6;
            for (int channel = 0; channel < 3; ++channel)
                colors[zone * 3 + channel] = (unsigned char)values[source * 3 + 2 - channel];
        }
        return 1;
    }
    int red_preset = values[0] > 0 && values[1] == 0 && values[2] == 0;
    for (int zone = 1; zone < 3; ++zone)
        if (values[zone * 3] != values[0] || values[zone * 3 + 1] || values[zone * 3 + 2])
            red_preset = 0;
    if (red_preset)
        for (int zone = 0; zone < 3; ++zone) values[zone * 3 + 1] = values[0] / 3;
    const int zones[] = {0, 2, 2, 1, 1, 0};
    for (int zone = 0; zone < 6; ++zone)
        for (int channel = 0; channel < 3; ++channel)
            colors[zone * 3 + channel] = (unsigned char)values[zones[zone] * 3 + 2 - channel];
    return 1;
}

static int64_t milliseconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return -1;
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static int process_input(int fd) {
    char line[256];
    size_t length = 0;
    int owned = 0, overflow = 0, good = 1;
    int64_t deadline = milliseconds() + 2000;
    while (!stopping) {
        int64_t now = milliseconds();
        if (now < 0 || now >= deadline) break;
        struct pollfd input = {.fd = STDIN_FILENO, .events = POLLIN};
        int ready = poll(&input, 1, (int)(deadline - now));
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) break;
        char byte;
        ssize_t count = read(STDIN_FILENO, &byte, 1);
        if (count < 0 && errno == EINTR) continue;
        if (count != 1) break;
        if (byte != '\n') {
            if (length < sizeof(line) - 1 && byte) line[length++] = byte;
            else overflow = 1;
            continue;
        }
        line[length] = 0;
        length = 0;
        if (overflow) { overflow = 0; continue; }
        if (!strcmp(line, "0")) {
            if (!release(fd, &owned)) { good = 0; break; }
            deadline = milliseconds() + 2000;
            continue;
        }
        unsigned char colors[18];
        if (!decode(line, colors)) continue;
        deadline = milliseconds() + 2000;
        int bright = 0;
        for (size_t index = 0; index < sizeof(colors); ++index) bright |= colors[index];
        good = bright ? paint(fd, colors, &owned) : release(fd, &owned);
        if (!good) break;
    }
    if (good) good = release(fd, &owned);
    return good ? 0 : 1;
}

int main(int argc, char **argv) {
    int check = argc == 2 && !strcmp(argv[1], "--check");
    if (argc != 1 && !check) return 2;
    int lock = -1;
    if (!check && (lock = acquire_lock()) < 0) return 1;
    int fd = open_controller();
    if (fd < 0) { if (lock >= 0) close(lock); return 1; }
    if (check) { close(fd); return 0; }
    struct sigaction action = {.sa_handler = stop_requested};
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGHUP, &action, NULL);
    sigaction(SIGUSR1, &action, NULL);
    int result = process_input(fd);
    close(fd);
    close(lock);
    return result;
}
