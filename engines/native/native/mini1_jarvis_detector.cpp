#include "mini1_mic.hpp"
#include "station_wake_ipc.hpp"
#include <pocketsphinx.h>

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <memory>

namespace {
volatile std::sig_atomic_t stopping = 0;

void report(const char *event) {
    if (std::puts(event) == EOF || std::fflush(stdout) != 0)
        throw std::runtime_error("wake_detector_output_failed");
}
}

int main(int argc, char **argv) {
    using namespace station_wake;
    using Clock = std::chrono::steady_clock;
    if (argc != 4) return 2;
    std::signal(SIGINT, +[](int) { stopping = 1; });
    std::signal(SIGTERM, +[](int) { stopping = 1; });
    std::signal(SIGPIPE, SIG_IGN);

    try {
        const int flags = fcntl(STDIN_FILENO, F_GETFL);
        if (flags < 0 || fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) < 0)
            throw std::runtime_error("wake_detector_control_failed");

        std::unique_ptr<ps_config_t, decltype(&ps_config_free)> config(
            ps_config_init(nullptr), ps_config_free);
        if (!config) throw std::runtime_error("wake_detector_config_failed");
        ps_config_set_str(config.get(), "hmm", argv[1]);
        ps_config_set_str(config.get(), "dict", argv[2]);
        ps_config_set_str(config.get(), "kws", argv[3]);
        ps_config_set_float(config.get(), "kws_threshold", 1e-30);
        ps_config_set_str(config.get(), "loglevel", "ERROR");
        std::unique_ptr<ps_decoder_t, decltype(&ps_free)> decoder(
            ps_init(config.get()), ps_free);
        if (!decoder) throw std::runtime_error("wake_detector_init_failed");

        Reader audio(Stream::audio);
        bool armed = false, ready = false, decoding = false;
        auto last_pcm = Clock::now();
        auto reset = [&] {
            if (decoding && ps_end_utt(decoder.get()) < 0)
                throw std::runtime_error("wake_detector_reset_failed");
            decoding = false;
        };
        auto controls = [&] {
            char commands[64];
            const auto count = read(STDIN_FILENO, commands, sizeof(commands));
            if (count == 0) return false;
            if (count < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return true;
                throw std::runtime_error("wake_detector_control_failed");
            }
            for (ssize_t index = 0; index < count; ++index) {
                if (commands[index] == 'D') {
                    armed = false;
                    reset();
                } else if (commands[index] == 'A') {
                    armed = true;
                } else {
                    throw std::runtime_error("wake_detector_invalid_control");
                }
            }
            return true;
        };

        while (!stopping) {
            if (!controls()) break;
            if (!armed || !mini1_microphone_enabled()) reset();

            Envelope packet;
            const auto result = audio.read(packet, 100);
            if (result == ReadStatus::disconnected)
                throw std::runtime_error("wake_detector_audio_disconnected");
            if (Clock::now() - last_pcm > std::chrono::seconds(3))
                throw std::runtime_error("wake_detector_audio_stale");
            if (!controls()) break;
            if (result != ReadStatus::message) continue;

            decode_audio(packet, [&](Bytes pcm) {
                if (pcm.empty()) return;
                last_pcm = Clock::now();
                if (!ready) {
                    report("ready");
                    ready = true;
                }
                if (!armed || !mini1_microphone_enabled()) {
                    reset();
                    return;
                }
                if (!decoding) {
                    if (ps_start_utt(decoder.get()) < 0)
                        throw std::runtime_error("wake_detector_start_failed");
                    decoding = true;
                }
                while (!pcm.empty()) {
                    std::array<std::int16_t, 320> frame{};
                    const auto bytes = std::min(pcm.size(), sizeof(frame));
                    std::memcpy(frame.data(), pcm.data(), bytes);
                    pcm.remove_prefix(bytes);
                    if (ps_process_raw(decoder.get(), frame.data(), bytes / 2, false, false) < 0)
                        throw std::runtime_error("wake_detector_process_failed");
                }
                const char *hypothesis = ps_get_hyp(decoder.get(), nullptr);
                if (hypothesis && *hypothesis) {
                    armed = false;
                    reset();
                    if (mini1_microphone_enabled()) report("detected");
                }
            });
        }
        reset();
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
