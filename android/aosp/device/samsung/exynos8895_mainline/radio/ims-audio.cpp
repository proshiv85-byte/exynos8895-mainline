// The sound of a VoLTE call for imsd.py, instead of PulseAudio's pacat and parec:
//   ims-audio play|rec <rate>     16-bit mono PCM from standard input, or to standard output
// Android routes it as a voice call: earpiece, speaker, headphones, call volume, mute.
#define LOG_TAG "ims-audio"
#include <aaudio/AAudio.h>
#include <errno.h>
#include <log/log.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

static AAudioStream* openStream(bool play, int rate) {
    AAudioStreamBuilder* b = nullptr;
    AAudioStream* s = nullptr;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) return nullptr;
    AAudioStreamBuilder_setDirection(b, play ? AAUDIO_DIRECTION_OUTPUT : AAUDIO_DIRECTION_INPUT);
    AAudioStreamBuilder_setSampleRate(b, rate);
    AAudioStreamBuilder_setChannelCount(b, 1);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_NONE);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_VOICE_COMMUNICATION);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_SPEECH);
    AAudioStreamBuilder_setInputPreset(b, AAUDIO_INPUT_PRESET_VOICE_COMMUNICATION);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, &s);
    AAudioStreamBuilder_delete(b);
    if (r == AAUDIO_OK) r = AAudioStream_requestStart(s);
    if (r != AAUDIO_OK) {
        ALOGE("cannot open: %s", AAudio_convertResultToText(r));
        if (s) AAudioStream_close(s);
        return nullptr;
    }
    ALOGI("%s at %d Hz, device %d", play ? "playing" : "recording", rate,
          AAudioStream_getDeviceId(s));
    return s;
}

int main(int argc, char** argv) {
    const int rate = argc == 3 ? atoi(argv[2]) : 0;
    const bool play = argc == 3 && !strcmp(argv[1], "play");
    if (rate < 8000 || rate > 48000 || (!play && strcmp(argv[1], "rec"))) return 2;
    signal(SIGPIPE, SIG_DFL);
    const int frames = rate / 50;
    std::vector<int16_t> buf(frames);
    AAudioStream* s = nullptr;
    int failures = 0;
    size_t have = 0;  // bytes, a pipe may split a frame
    while (true) {
        // opened again when the route changes (the stream is disconnected then)
        if (!s && !(s = openStream(play, rate))) {
            if (++failures > 50) return 1;
            usleep(100000);
            continue;
        }
        failures = 0;
        if (play) {
            ssize_t n = read(0, (char*)buf.data() + have, buf.size() * 2 - have);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            have += n;
            aaudio_result_t r = AAudioStream_write(s, buf.data(), have / 2, 200000000);
            if (have & 1) ((char*)buf.data())[0] = ((char*)buf.data())[have - 1];
            have &= 1;
            if (r >= 0) continue;
        } else {
            aaudio_result_t r = AAudioStream_read(s, buf.data(), frames, 200000000);
            struct pollfd p = {.fd = 1, .events = 0};
            if (poll(&p, 1, 0) > 0 && (p.revents & POLLERR)) break;  // imsd closed it
            if (r > 0 && write(1, buf.data(), r * 2) < 0) break;
            if (r >= 0) continue;
        }
        AAudioStream_close(s);
        s = nullptr;
    }
    if (s) AAudioStream_close(s);
    return 0;
}
