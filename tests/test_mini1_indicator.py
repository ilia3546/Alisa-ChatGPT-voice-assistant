import os
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile
import time
import unittest


SOURCE = Path(__file__).resolve().parents[1]/'engines/native/station/mini1_indicator.c'
FRAME = 'F 1 2 3 4 5 6 7 8 9\n'
DARK = 'F 0 0 0 0 0 0 0 0 0\n'


@unittest.skipUnless(shutil.which('cc'), 'requires a host C compiler')
class Mini1Indicator(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory()
        cls.folder = Path(cls.temporary.name)
        cls.root = cls.folder/'fixture'
        cls.binary = cls.folder/'indicator'
        wrapper = cls.folder/'wrapper.c'
        wrapper.write_text('''
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#define MINI1_INDICATOR_TEST 1
#define MINI1_TEST_ROOT ROOT_PATH
#define I2C_FUNCS 0x0705
#define I2C_RDWR 0x0707
#define I2C_FUNC_I2C 1
struct i2c_msg { uint16_t addr, flags, len; unsigned char *buf; };
struct i2c_rdwr_ioctl_data { struct i2c_msg *msgs; unsigned int nmsgs; };
static int fake_ioctl(int, unsigned long, ...);
#define ioctl fake_ioctl
#include SOURCE_PATH
static int fake_ioctl(int fd, unsigned long operation, ...) {
    (void)fd;
    va_list arguments;
    va_start(arguments, operation);
    void *data = va_arg(arguments, void *);
    va_end(arguments);
    if (operation == I2C_FUNCS) {
        *(unsigned long *)data = I2C_FUNC_I2C;
        return 0;
    }
    struct i2c_rdwr_ioctl_data *transfer = data;
    if (operation != I2C_RDWR || transfer->nmsgs != 1 ||
        transfer->msgs[0].addr != 0x3c || transfer->msgs[0].flags) abort();
    struct i2c_msg *message = &transfer->msgs[0];
    if (!((message->len == 19 && message->buf[0] == 1) ||
          (message->len == 2 && message->buf[0] == 0x25 && message->buf[1] == 0xaa))) abort();
    static int writes;
    ++writes;
    if (getenv("FAIL_WRITE")) return -1;
    static unsigned char pending[18];
    if (message->len == 19) {
        memcpy(pending, message->buf + 1, sizeof(pending));
    } else {
        FILE *trace = fopen(MINI1_TEST_ROOT "/trace", "a");
        for (int index = 0; index < 18; ++index) fprintf(trace, "%02x", pending[index]);
        fputc('\n', trace);
        fclose(trace);
    }
    const char *race = getenv("MUTE_ON_WRITE");
    if (race && atoi(race) == writes) {
        FILE *gpio = fopen(GPIO "value", "w");
        fputs("0\\n", gpio);
        fclose(gpio);
    }
    return 1;
}
'''.replace("fputc('\n', trace);", "fputc('\\n', trace);"))
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-DROOT_PATH="'+str(cls.root)+'"',
                        '-DSOURCE_PATH="'+str(SOURCE)+'"', str(wrapper),
                        '-o', str(cls.binary)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def setUp(self):
        shutil.rmtree(self.root, ignore_errors=True)
        files = {
            'sys/class/gpio/gpio414/value': '1\n',
            'sys/class/gpio/gpio414/direction': 'in\n',
            'sys/class/gpio/gpio414/active_low': '0\n',
            'sys/bus/i2c/devices/0-003c/of_node/compatible': 'ti,sn3236\0',
            'system/vendor/quasar/ledpatterns/mute.led':
                'background\nloop\nFF0000 FF0000 FF0000 FF0000 FF0000 FF0000 10000\n',
        }
        for name, value in files.items():
            destination = self.root/name
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_text(value)
        (self.root/'dev').mkdir()
        (self.root/'dev/i2c-0').symlink_to('/dev/null')
        (self.root/'tmp').mkdir()
        self.processes = []

    def tearDown(self):
        for process in self.processes:
            if process.poll() is None:
                process.terminate()
                process.communicate(timeout=3)

    def start(self, **environment):
        process = subprocess.Popen([str(self.binary)], stdin=subprocess.PIPE,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   text=True, env={**os.environ, **environment})
        self.processes.append(process)
        return process

    def run_frames(self, frames, **environment):
        process = self.start(**environment)
        output = process.communicate(frames, timeout=3)
        self.assertEqual(output, ('', ''))
        self.assertEqual(process.returncode, 0)
        return self.frames()

    def frames(self):
        trace = self.root/'trace'
        return trace.read_text().splitlines() if trace.exists() else []

    def wait_frames(self, count):
        deadline = time.monotonic() + 2
        while len(self.frames()) < count and time.monotonic() < deadline:
            time.sleep(.01)
        self.assertEqual(len(self.frames()), count)

    def gpio(self, value):
        (self.root/'sys/class/gpio/gpio414/value').write_text(value)

    def test_check_is_read_only_and_accepts_muted_microphone(self):
        self.gpio('0\n')
        self.assertEqual(subprocess.run([str(self.binary), '--check']).returncode, 0)
        self.assertFalse((self.root/'tmp/alisa-mini1-indicator.lock').exists())
        self.assertEqual(self.frames(), [])
        (self.root/'sys/class/gpio/gpio414/active_low').write_text('1\n')
        self.assertNotEqual(subprocess.run([str(self.binary), '--check']).returncode, 0)

    def test_frame_mapping_and_one_black_release(self):
        frames = self.run_frames(FRAME + DARK + DARK + '0\n')
        self.assertEqual(frames, ['030201090807090807060504060504030201', '00'*18])

    def test_invalid_frames_do_not_acquire_ring(self):
        self.assertEqual(self.run_frames('F -1 0 0 0 0 0 0 0 0\n' +
                                        'F 256 0 0 0 0 0 0 0 0\n' +
                                        'F 1 2 3\n' + FRAME.rstrip() + ' 1\n' +
                                        'F 1x 2 3 4 5 6 7 8 9\n' + 'x'*300+'\n'), [])

    def test_six_zone_pattern_matches_firmware_ring_order(self):
        pattern = 'P ' + ' '.join(str(channel) for channel in range(1, 19))
        frames = self.run_frames('P 1 2 3\n' + pattern + ' 19\n' + pattern + '\n0\n')
        self.assertEqual(frames, ['0302011211100f0e0d0c0b0a090807060504', '00'*18])

    def test_muted_and_unknown_input_never_paint(self):
        for value in ('0\n', 'unknown\n'):
            with self.subTest(value=value):
                self.gpio(value)
                process = self.start()
                process.communicate(FRAME + DARK + '0\n', timeout=3)
                self.assertEqual(self.frames(), [])

    def test_mute_drops_ownership_before_unmute_and_eof(self):
        process = self.start()
        process.stdin.write(FRAME)
        process.stdin.flush()
        self.wait_frames(1)
        self.gpio('0\n')
        process.stdin.write(FRAME)
        process.stdin.flush()
        time.sleep(.05)
        self.gpio('1\n')
        process.communicate(timeout=3)
        self.assertEqual(len(self.frames()), 1)

    def test_mute_during_paint_restores_confirmed_stock_red(self):
        self.assertEqual(self.run_frames(FRAME, MUTE_ON_WRITE='2'),
                         ['030201090807090807060504060504030201', '0000ff'*6])

    def test_mute_after_pwm_skips_gpt_latch_and_restores_stock_red(self):
        self.assertEqual(self.run_frames(FRAME, MUTE_ON_WRITE='1'), ['0000ff'*6])

    def test_mute_during_clear_restores_confirmed_stock_red(self):
        self.assertEqual(self.run_frames(FRAME + DARK, MUTE_ON_WRITE='4'),
                         ['030201090807090807060504060504030201', '00'*18, '0000ff'*6])

    def test_mute_after_clear_pwm_skips_black_latch(self):
        self.assertEqual(self.run_frames(FRAME + DARK, MUTE_ON_WRITE='3'),
                         ['030201090807090807060504060504030201', '0000ff'*6])

    def test_uniform_red_preset_becomes_orange_with_pulse_amplitude(self):
        frames = ('F 150 0 0 150 0 0 150 0 0\n'
                  'F 120 0 0 120 0 0 120 0 0\n')
        self.assertEqual(self.run_frames(frames), ['003296'*6, '002878'*6, '00'*18])

    def test_mixed_red_zones_and_other_colors_preserve_input(self):
        frames = ('F 150 0 0 120 0 0 150 0 0\n'
                  'F 0 150 0 0 150 0 0 150 0\n')
        self.assertEqual(self.run_frames(frames),
                         ['000096000096000096000078000078000096', '009600'*6, '00'*18])

    def test_eof_signal_and_timeout_release_owned_frame(self):
        for ending in ('eof', 'signal', 'timeout'):
            with self.subTest(ending=ending):
                (self.root/'trace').unlink(missing_ok=True)
                process = self.start()
                process.stdin.write(FRAME)
                process.stdin.flush()
                self.wait_frames(1)
                if ending == 'signal':
                    process.send_signal(signal.SIGTERM)
                    process.communicate(timeout=3)
                elif ending == 'timeout':
                    process.wait(timeout=3)
                    process.communicate(timeout=1)
                else:
                    process.communicate(timeout=3)
                self.assertEqual(process.returncode, 0)
                self.assertEqual(self.frames()[-1], '00'*18)

    def test_transfer_error_exits_without_cleanup_writes(self):
        process = self.start(FAIL_WRITE='1')
        process.communicate(FRAME, timeout=3)
        self.assertEqual(process.returncode, 1)
        self.assertEqual(self.frames(), [])

    def test_lock_excludes_second_owner_and_preserves_inode(self):
        process = self.start()
        process.stdin.write(FRAME)
        process.stdin.flush()
        self.wait_frames(1)
        lock = self.root/'tmp/alisa-mini1-indicator.lock'
        inode = lock.stat().st_ino
        second = self.start()
        second.communicate(FRAME, timeout=3)
        self.assertEqual(second.returncode, 1)
        process.communicate(timeout=3)
        self.run_frames(FRAME)
        self.assertEqual(lock.stat().st_ino, inode)


if __name__ == '__main__':
    unittest.main()
