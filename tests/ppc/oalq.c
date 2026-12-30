/* oalq: OpenAL - device and context, strings, buffers from PCM (8/16-bit, mono/stereo), sources (gain 0: silent),
   playback state and offsets over time, queued buffers, 3D parameters, errors. */
#include <OpenAL/al.h>
#include <OpenAL/alc.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <unistd.h>
#include <sys/time.h>

static double now(void) {
    struct timeval t;
    gettimeofday(&t, 0);
    return t.tv_sec + t.tv_usec / 1e6;
}

static const char *st(ALint s) {
    return s == AL_INITIAL   ? "initial"
           : s == AL_PLAYING ? "playing"
           : s == AL_PAUSED  ? "paused"
           : s == AL_STOPPED ? "stopped"
                             : "?";
}

int main(void) {
    ALCdevice *d = alcOpenDevice(NULL);
    ALCcontext *c;
    ALuint buf[4], src, qs;
    ALint v, fmt, i;
    short pcm16[22050];
    unsigned char pcm8[11025];
    float f, pos[3];
    double t0;
    int k;
    setvbuf(stdout, 0, _IONBF, 0);
    printf("device %s\n", d ? "open" : "none");
    if (!d) return 1;
    c = alcCreateContext(d, NULL);
    printf("context %s, current %d\n", c ? "made" : "none", alcMakeContextCurrent(c));
    printf("AL_VERSION %s\nAL_VENDOR %s\nAL_RENDERER %s\n", alGetString(AL_VERSION), alGetString(AL_VENDOR),
        alGetString(AL_RENDERER));
    printf("ALC extensions present: ALC_EXT_capture %d, AL_EXT_float32 %d\n",
        alcIsExtensionPresent(d, "ALC_EXT_capture"), alIsExtensionPresent("AL_EXT_float32"));
    alcGetIntegerv(d, ALC_MAJOR_VERSION, 1, &v);
    printf("ALC version %d", v);
    alcGetIntegerv(d, ALC_MINOR_VERSION, 1, &v);
    printf(".%d\n", v);
    for (k = 0; k < 22050; k++) pcm16[k] = (short)(8000 * sin(k * 2 * M_PI * 440 / 22050.0));
    for (k = 0; k < 11025; k++) pcm8[k] = (unsigned char)(128 + 60 * sin(k * 2 * M_PI * 440 / 11025.0));
    alGenBuffers(4, buf);
    printf("gen buffers: error %#x, valid %d\n", alGetError(), alIsBuffer(buf[0]));
    alBufferData(buf[0], AL_FORMAT_MONO16, pcm16, sizeof pcm16, 22050);
    alBufferData(buf[1], AL_FORMAT_MONO8, pcm8, sizeof pcm8, 11025);
    alBufferData(buf[2], AL_FORMAT_STEREO16, pcm16, sizeof pcm16, 44100);
    alBufferData(buf[3], AL_FORMAT_MONO16, pcm16, 4410, 22050);
    printf("buffer data: error %#x\n", alGetError());
    for (k = 0; k < 4; k++) {
        ALint fr, bits, ch, sz;
        alGetBufferi(buf[k], AL_FREQUENCY, &fr);
        alGetBufferi(buf[k], AL_BITS, &bits);
        alGetBufferi(buf[k], AL_CHANNELS, &ch);
        alGetBufferi(buf[k], AL_SIZE, &sz);
        printf("  buffer %d: %d Hz, %d bits, %d channels, %d bytes\n", k, fr, bits, ch, sz);
    }
    alBufferData(buf[0], 0x1234, pcm16, 100, 22050);
    printf("bad format: error %#x\n", alGetError());
    alGenSources(1, &src);
    alSourcef(src, AL_GAIN, 0.0f);
    alSourcei(src, AL_BUFFER, buf[0]);
    alGetSourcei(src, AL_BUFFER, &v);
    printf("source buffer set %d, state %s\n", v == (ALint)buf[0], (alGetSourcei(src, AL_SOURCE_STATE, &i), st(i)));
    pos[0] = 1;
    pos[1] = 2;
    pos[2] = -3;
    alSourcefv(src, AL_POSITION, pos);
    alSourcef(src, AL_PITCH, 2.0f);
    alSourcef(src, AL_REFERENCE_DISTANCE, 5.0f);
    alSourcei(src, AL_LOOPING, AL_FALSE);
    memset(pos, 0, sizeof pos);
    alGetSourcefv(src, AL_POSITION, pos);
    alGetSourcef(src, AL_PITCH, &f);
    printf("source position %.1f %.1f %.1f, pitch %.1f\n", pos[0], pos[1], pos[2], f);
    alListener3f(AL_POSITION, 0, 0, 0);
    alListenerf(AL_GAIN, 1.0f);
    alDistanceModel(AL_INVERSE_DISTANCE_CLAMPED);
    alGetIntegerv(AL_DISTANCE_MODEL, &v);
    printf("distance model %#x, error %#x\n", v, alGetError());
    /* pitch 2: the 1 s buffer plays in about 0.5 s */
    t0 = now();
    alSourcePlay(src);
    alGetSourcei(src, AL_SOURCE_STATE, &i);
    printf("after play: %s\n", st(i));
    usleep(200000);
    alGetSourcei(src, AL_SAMPLE_OFFSET, &v);
    alGetSourcei(src, AL_SOURCE_STATE, &i);
    printf("at 0.2 s: %s, offset %s\n", st(i), v > 2000 && v < 22050 ? "moving" : "wrong");
    alSourcePause(src);
    alGetSourcei(src, AL_SOURCE_STATE, &i);
    printf("paused: %s\n", st(i));
    alSourcePlay(src);
    do {
        usleep(20000);
        alGetSourcei(src, AL_SOURCE_STATE, &i);
    } while (i == AL_PLAYING && now() - t0 < 5);
    printf("ended: %s after %s\n", st(i),
        now() - t0 > 0.35 && now() - t0 < 1.5 ? "about half a second" : "the wrong time");
    alSourceRewind(src);
    alGetSourcei(src, AL_SOURCE_STATE, &i);
    printf("rewound: %s\n", st(i));
    /* streaming: queue three buffers */
    alGenSources(1, &qs);
    alSourcef(qs, AL_GAIN, 0.0f);
    alSourceQueueBuffers(qs, 1, &buf[3]);
    alSourceQueueBuffers(qs, 1, &buf[1]);
    alSourceQueueBuffers(qs, 1, &buf[3]);
    alGetSourcei(qs, AL_BUFFERS_QUEUED, &v);
    printf("queued %d, error %#x\n", v, alGetError());
    t0 = now();
    alSourcePlay(qs);
    do {
        usleep(20000);
        alGetSourcei(qs, AL_SOURCE_STATE, &i);
    } while (i == AL_PLAYING && now() - t0 < 5);
    alGetSourcei(qs, AL_BUFFERS_PROCESSED, &v);
    {
        double el = now() - t0;
        printf("queue ended: %s, processed %d, %s\n", st(i), v, el > 0.4 && el < 2.5 ? "in time" : "wrong time");
        fprintf(stderr, "(queue %.2f s)\n", el);
    }
    {
        ALuint got[3];
        alSourceUnqueueBuffers(qs, 3, got);
        printf("unqueued: error %#x, first %d\n", alGetError(), got[0] == buf[3]);
    }
    alSourcei(src, AL_BUFFER, 0);
    alDeleteSources(1, &src);
    alDeleteSources(1, &qs);
    alGetError();
    alDeleteBuffers(4, buf);
    printf("deleted: buffer valid %d\n", alIsBuffer(buf[0]));
    fmt = alGetEnumValue("AL_FORMAT_MONO_FLOAT32");
    printf("enum AL_FORMAT_MONO_FLOAT32 %#x\n", fmt);
    alcMakeContextCurrent(NULL);
    alcDestroyContext(c);
    printf("close %d\n", alcCloseDevice(d));
    return 0;
}
