// SPDX-License-Identifier: Apache-2.0
/*
 * Audio HAL for the Android test boot on the mainline kernel (Galaxy S8+).
 *
 * Samsung's audio.primary.exynos8895 is written for the 4.4 kernel's ABOX
 * driver: its PCM devices, buffer layout and mixer controls don't exist on
 * mainline, so AudioFlinger got no output. This one plays through the
 * mainline card "dream" (card 0): one PCM (device 0), 48 kHz stereo
 * S16, 2 periods (the ABOX DMA ring reports its position per half), and the
 * card's "Output" control picks the loudspeaker or the headphones.
 *
 * Plain ALSA ioctls, no tinyalsa: the HAL service is 32-bit and links only
 * against liblog. Capture isn't supported by the kernel yet; inputs return
 * silence so that apps asking for the microphone keep working.
 */
#define LOG_TAG "audio_hw_mainline"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <sound/asound.h>
#include <log/log.h>
#include <hardware/audio.h>
#include <hardware/hardware.h>
#include <system/audio.h>

#define CTL_DEV		"/dev/snd/controlC0"
#define PCM_DEV		"/dev/snd/pcmC0D0p"
#define RATE		48000
#define CHANNELS	2
#define FRAME_BYTES	(CHANNELS * 2)
#define PERIOD		960	/* 20 ms */
#define PERIODS		2	/* all the ABOX driver allows */
#define BUFFER		(PERIOD * PERIODS)

struct mainline_out {
	struct audio_stream_out stream;
	pthread_mutex_t lock;
	int fd;			/* PCM, -1 in standby */
	bool headphones;
	uint64_t written;	/* frames, since the stream opened */
};

struct mainline_in {
	struct audio_stream_in stream;
	uint32_t rate;
	audio_channel_mask_t mask;
	struct timespec next;	/* pacing of the silent reads */
	int64_t frames;
};

struct mainline_dev {
	struct audio_hw_device dev;
	pthread_mutex_t lock;
	struct mainline_out *out;
	bool mic_mute;
};

/* ---- mixer ---- */

static int ctl_find(int fd, const char *name, struct snd_ctl_elem_info *info)
{
	struct snd_ctl_elem_list list = { 0 };
	struct snd_ctl_elem_id *ids;
	unsigned int i;
	int ret = -ENOENT;

	if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0)
		return -errno;
	ids = calloc(list.count, sizeof(*ids));
	if (!ids)
		return -ENOMEM;
	list.space = list.count;
	list.pids = ids;
	if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_LIST, &list) < 0) {
		ret = -errno;
		goto out;
	}
	for (i = 0; i < list.used; i++) {
		if (strcmp((const char *)ids[i].name, name))
			continue;
		memset(info, 0, sizeof(*info));
		info->id.numid = ids[i].numid;
		ret = ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, info) < 0 ? -errno : 0;
		break;
	}
out:
	free(ids);
	return ret;
}

/* an enum control to one of its item names, or a bool/int control to a value,
 * on all its channels */
static int ctl_set(int fd, const char *name, const char *item, long value)
{
	struct snd_ctl_elem_info info;
	struct snd_ctl_elem_value v;
	unsigned int i, n;
	int ret = ctl_find(fd, name, &info);

	if (ret) {
		ALOGE("mixer control '%s': %s", name, strerror(-ret));
		return ret;
	}
	memset(&v, 0, sizeof(v));
	v.id.numid = info.id.numid;
	if (item) {
		n = info.value.enumerated.items;
		for (i = 0; i < n; i++) {
			info.value.enumerated.item = i;
			if (ioctl(fd, SNDRV_CTL_IOCTL_ELEM_INFO, &info) == 0 &&
			    !strcmp(info.value.enumerated.name, item))
				break;
		}
		if (i == n) {
			ALOGE("mixer control '%s' has no item '%s'", name, item);
			return -EINVAL;
		}
		for (n = 0; n < info.count; n++)
			v.value.enumerated.item[n] = i;
	} else {
		for (n = 0; n < info.count; n++)
			v.value.integer.value[n] = value;
	}
	return ioctl(fd, SNDRV_CTL_IOCTL_ELEM_WRITE, &v) < 0 ? -errno : 0;
}

static void mixer_route(bool headphones)
{
	int fd = open(CTL_DEV, O_RDWR | O_CLOEXEC);

	if (fd < 0) {
		ALOGE("%s: %s", CTL_DEV, strerror(errno));
		return;
	}
	if (headphones) {
		/* CS47L93 AIF1 -> HPOUT2 (the 3.5 mm jack) */
		ctl_set(fd, "HPOUT2L Input 1", "AIF1RX1", 0);
		ctl_set(fd, "HPOUT2R Input 1", "AIF1RX2", 0);
		ctl_set(fd, "HPOUT2 Digital Switch", NULL, 1);
	}
	ctl_set(fd, "Output", headphones ? "Headphones" : "Speaker", 0);
	close(fd);
}

/* ---- PCM ---- */

static struct snd_mask *hw_mask(struct snd_pcm_hw_params *p, int n)
{
	return &p->masks[n - SNDRV_PCM_HW_PARAM_FIRST_MASK];
}

static struct snd_interval *hw_interval(struct snd_pcm_hw_params *p, int n)
{
	return &p->intervals[n - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
}

static void hw_set_mask(struct snd_pcm_hw_params *p, int n, unsigned int bit)
{
	struct snd_mask *m = hw_mask(p, n);

	memset(m->bits, 0, sizeof(m->bits));
	m->bits[bit >> 5] |= 1u << (bit & 31);
}

static void hw_set_int(struct snd_pcm_hw_params *p, int n, unsigned int val)
{
	struct snd_interval *i = hw_interval(p, n);

	i->min = i->max = val;
	i->integer = 1;
}

static int pcm_open_out(void)
{
	struct snd_pcm_hw_params hw;
	struct snd_pcm_sw_params sw;
	int fd, n;

	fd = open(PCM_DEV, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		ALOGE("%s: %s", PCM_DEV, strerror(errno));
		return -errno;
	}

	memset(&hw, 0, sizeof(hw));
	for (n = SNDRV_PCM_HW_PARAM_FIRST_MASK; n <= SNDRV_PCM_HW_PARAM_LAST_MASK; n++)
		memset(hw_mask(&hw, n)->bits, 0xff, sizeof(hw_mask(&hw, n)->bits));
	for (n = SNDRV_PCM_HW_PARAM_FIRST_INTERVAL; n <= SNDRV_PCM_HW_PARAM_LAST_INTERVAL; n++)
		hw_interval(&hw, n)->max = UINT_MAX;
	hw.rmask = ~0u;
	hw.info = ~0u;
	hw_set_mask(&hw, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
	hw_set_mask(&hw, SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S16_LE);
	hw_set_mask(&hw, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
	hw_set_int(&hw, SNDRV_PCM_HW_PARAM_SAMPLE_BITS, 16);
	hw_set_int(&hw, SNDRV_PCM_HW_PARAM_FRAME_BITS, 16 * CHANNELS);
	hw_set_int(&hw, SNDRV_PCM_HW_PARAM_CHANNELS, CHANNELS);
	hw_set_int(&hw, SNDRV_PCM_HW_PARAM_RATE, RATE);
	hw_set_int(&hw, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, PERIOD);
	hw_set_int(&hw, SNDRV_PCM_HW_PARAM_PERIODS, PERIODS);
	if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) < 0) {
		ALOGE("hw params: %s", strerror(errno));
		goto fail;
	}

	memset(&sw, 0, sizeof(sw));
	sw.tstamp_mode = SNDRV_PCM_TSTAMP_ENABLE;
	sw.period_step = 1;
	sw.avail_min = PERIOD;
	sw.start_threshold = BUFFER;	/* start once the ring is full */
	sw.stop_threshold = BUFFER;	/* an underrun stops it (EPIPE) */
	sw.boundary = BUFFER;
	while (sw.boundary * 2 <= (unsigned long)LONG_MAX - BUFFER)
		sw.boundary *= 2;
	if (ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) < 0) {
		ALOGE("sw params: %s", strerror(errno));
		goto fail;
	}
	if (ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) < 0) {
		ALOGE("prepare: %s", strerror(errno));
		goto fail;
	}
	return fd;
fail:
	n = -errno;
	close(fd);
	return n;
}

/* ---- output stream ---- */

static uint32_t out_get_sample_rate(const struct audio_stream *s) { return RATE; }
static int out_set_sample_rate(struct audio_stream *s, uint32_t r) { return -ENOSYS; }
static size_t out_get_buffer_size(const struct audio_stream *s) { return PERIOD * FRAME_BYTES; }
static audio_channel_mask_t out_get_channels(const struct audio_stream *s) { return AUDIO_CHANNEL_OUT_STEREO; }
static audio_format_t out_get_format(const struct audio_stream *s) { return AUDIO_FORMAT_PCM_16_BIT; }
static int out_set_format(struct audio_stream *s, audio_format_t f) { return -ENOSYS; }
static int out_dump(const struct audio_stream *s, int fd) { return 0; }
static char *out_get_parameters(const struct audio_stream *s, const char *keys) { return strdup(""); }
static int out_add_effect(const struct audio_stream *s, effect_handle_t e) { return 0; }
static uint32_t out_get_latency(const struct audio_stream_out *s) { return BUFFER * 1000 / RATE; }
static int out_set_volume(struct audio_stream_out *s, float l, float r) { return -ENOSYS; }
static int out_get_next_write_timestamp(const struct audio_stream_out *s, int64_t *t) { return -ENOSYS; }

static int out_standby(struct audio_stream *s)
{
	struct mainline_out *out = (struct mainline_out *)s;

	pthread_mutex_lock(&out->lock);
	if (out->fd >= 0) {
		close(out->fd);	/* drops the stream: the amp and DSP path power down */
		out->fd = -1;
	}
	pthread_mutex_unlock(&out->lock);
	return 0;
}

static bool routing_headphones(const char *kv, bool *hp)
{
	const char *r = strstr(kv, AUDIO_PARAMETER_STREAM_ROUTING "=");
	unsigned long dev;

	if (!r)
		return false;
	dev = strtoul(r + strlen(AUDIO_PARAMETER_STREAM_ROUTING) + 1, NULL, 10);
	if (!dev)
		return false;
	*hp = dev & (AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE);
	return true;
}

static int out_set_parameters(struct audio_stream *s, const char *kv)
{
	struct mainline_out *out = (struct mainline_out *)s;
	bool hp;

	if (!routing_headphones(kv, &hp))
		return 0;
	pthread_mutex_lock(&out->lock);
	if (hp != out->headphones) {
		out->headphones = hp;
		mixer_route(hp);
		ALOGI("output: %s", hp ? "headphones" : "speaker");
	}
	pthread_mutex_unlock(&out->lock);
	return 0;
}

static ssize_t out_write(struct audio_stream_out *s, const void *buf, size_t bytes)
{
	struct mainline_out *out = (struct mainline_out *)s;
	struct snd_xferi x = { .buf = (void *)buf, .frames = bytes / FRAME_BYTES };
	int tries;

	pthread_mutex_lock(&out->lock);
	if (out->fd < 0) {
		out->fd = pcm_open_out();
		if (out->fd < 0) {
			out->fd = -1;
			pthread_mutex_unlock(&out->lock);
			usleep(bytes * 1000000 / FRAME_BYTES / RATE);	/* keep time */
			return bytes;
		}
	}
	for (tries = 0; tries < 2; tries++) {
		if (ioctl(out->fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) == 0)
			break;
		if (errno != EPIPE) {
			ALOGE("write: %s", strerror(errno));
			break;
		}
		ioctl(out->fd, SNDRV_PCM_IOCTL_PREPARE);	/* underrun */
	}
	out->written += bytes / FRAME_BYTES;
	pthread_mutex_unlock(&out->lock);
	return bytes;
}

static int out_get_presentation_position(const struct audio_stream_out *s,
					 uint64_t *frames, struct timespec *ts)
{
	struct mainline_out *out = (struct mainline_out *)s;
	snd_pcm_sframes_t delay = 0;
	int ret = -ENODATA;

	pthread_mutex_lock(&out->lock);
	if (out->fd >= 0 && ioctl(out->fd, SNDRV_PCM_IOCTL_DELAY, &delay) == 0 &&
	    delay >= 0 && (uint64_t)delay <= out->written) {
		*frames = out->written - delay;
		clock_gettime(CLOCK_MONOTONIC, ts);
		ret = 0;
	}
	pthread_mutex_unlock(&out->lock);
	return ret;
}

static int out_get_render_position(const struct audio_stream_out *s, uint32_t *dsp_frames)
{
	uint64_t frames;
	struct timespec ts;

	if (out_get_presentation_position(s, &frames, &ts))
		return -ENODATA;
	*dsp_frames = frames;
	return 0;
}

/* ---- input stream: silence ---- */

static uint32_t in_get_sample_rate(const struct audio_stream *s) { return ((struct mainline_in *)s)->rate; }
static int in_set_sample_rate(struct audio_stream *s, uint32_t r) { return -ENOSYS; }
static audio_channel_mask_t in_get_channels(const struct audio_stream *s) { return ((struct mainline_in *)s)->mask; }
static audio_format_t in_get_format(const struct audio_stream *s) { return AUDIO_FORMAT_PCM_16_BIT; }
static int in_set_format(struct audio_stream *s, audio_format_t f) { return -ENOSYS; }
static int in_standby(struct audio_stream *s) { ((struct mainline_in *)s)->next.tv_sec = 0; return 0; }
static int in_dump(const struct audio_stream *s, int fd) { return 0; }
static int in_set_parameters(struct audio_stream *s, const char *kv) { return 0; }
static char *in_get_parameters(const struct audio_stream *s, const char *keys) { return strdup(""); }
static int in_set_gain(struct audio_stream_in *s, float gain) { return 0; }
static uint32_t in_get_input_frames_lost(struct audio_stream_in *s) { return 0; }

static size_t in_frame_bytes(const struct mainline_in *in)
{
	return audio_channel_count_from_in_mask(in->mask) * 2;
}

static size_t in_get_buffer_size(const struct audio_stream *s)
{
	const struct mainline_in *in = (const struct mainline_in *)s;

	return in->rate / 50 * in_frame_bytes(in);	/* 20 ms */
}

static ssize_t in_read(struct audio_stream_in *s, void *buf, size_t bytes)
{
	struct mainline_in *in = (struct mainline_in *)s;
	int64_t ns = (int64_t)(bytes / in_frame_bytes(in)) * 1000000000 / in->rate;

	memset(buf, 0, bytes);
	if (!in->next.tv_sec)
		clock_gettime(CLOCK_MONOTONIC, &in->next);
	in->next.tv_nsec += ns;
	in->next.tv_sec += in->next.tv_nsec / 1000000000;
	in->next.tv_nsec %= 1000000000;
	clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &in->next, NULL);
	in->frames += bytes / in_frame_bytes(in);
	return bytes;
}

static int in_get_capture_position(const struct audio_stream_in *s, int64_t *frames, int64_t *time)
{
	const struct mainline_in *in = (const struct mainline_in *)s;
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	*frames = in->frames;
	*time = ts.tv_sec * 1000000000LL + ts.tv_nsec;
	return 0;
}

/* ---- device ---- */

static int adev_open_output_stream(struct audio_hw_device *d, audio_io_handle_t handle,
				   audio_devices_t devices, audio_output_flags_t flags,
				   struct audio_config *config, struct audio_stream_out **stream_out,
				   const char *address)
{
	struct mainline_dev *dev = (struct mainline_dev *)d;
	struct mainline_out *out;

	*stream_out = NULL;
	/* one PCM: only the primary output, AudioFlinger mixes everything into it */
	if (!(flags & AUDIO_OUTPUT_FLAG_PRIMARY))
		return -ENOSYS;
	if (config->sample_rate != RATE || config->channel_mask != AUDIO_CHANNEL_OUT_STEREO ||
	    config->format != AUDIO_FORMAT_PCM_16_BIT) {
		config->sample_rate = RATE;
		config->channel_mask = AUDIO_CHANNEL_OUT_STEREO;
		config->format = AUDIO_FORMAT_PCM_16_BIT;
		return -EINVAL;
	}
	pthread_mutex_lock(&dev->lock);
	if (dev->out) {
		pthread_mutex_unlock(&dev->lock);
		return -EBUSY;
	}
	out = calloc(1, sizeof(*out));
	if (!out) {
		pthread_mutex_unlock(&dev->lock);
		return -ENOMEM;
	}
	pthread_mutex_init(&out->lock, NULL);
	out->fd = -1;
	out->headphones = devices & (AUDIO_DEVICE_OUT_WIRED_HEADSET | AUDIO_DEVICE_OUT_WIRED_HEADPHONE);
	mixer_route(out->headphones);

	out->stream.common.get_sample_rate = out_get_sample_rate;
	out->stream.common.set_sample_rate = out_set_sample_rate;
	out->stream.common.get_buffer_size = out_get_buffer_size;
	out->stream.common.get_channels = out_get_channels;
	out->stream.common.get_format = out_get_format;
	out->stream.common.set_format = out_set_format;
	out->stream.common.standby = out_standby;
	out->stream.common.dump = out_dump;
	out->stream.common.set_parameters = out_set_parameters;
	out->stream.common.get_parameters = out_get_parameters;
	out->stream.common.add_audio_effect = out_add_effect;
	out->stream.common.remove_audio_effect = out_add_effect;
	out->stream.get_latency = out_get_latency;
	out->stream.set_volume = out_set_volume;
	out->stream.write = out_write;
	out->stream.get_render_position = out_get_render_position;
	out->stream.get_next_write_timestamp = out_get_next_write_timestamp;
	out->stream.get_presentation_position = out_get_presentation_position;

	dev->out = out;
	pthread_mutex_unlock(&dev->lock);
	*stream_out = &out->stream;
	ALOGI("primary output open (%s)", out->headphones ? "headphones" : "speaker");
	return 0;
}

static void adev_close_output_stream(struct audio_hw_device *d, struct audio_stream_out *s)
{
	struct mainline_dev *dev = (struct mainline_dev *)d;
	struct mainline_out *out = (struct mainline_out *)s;

	out_standby(&s->common);
	pthread_mutex_lock(&dev->lock);
	if (dev->out == out)
		dev->out = NULL;
	pthread_mutex_unlock(&dev->lock);
	pthread_mutex_destroy(&out->lock);
	free(out);
}

static int adev_open_input_stream(struct audio_hw_device *d, audio_io_handle_t handle,
				  audio_devices_t devices, struct audio_config *config,
				  struct audio_stream_in **stream_in, audio_input_flags_t flags,
				  const char *address, audio_source_t source)
{
	struct mainline_in *in;

	*stream_in = NULL;
	if (config->format != AUDIO_FORMAT_PCM_16_BIT ||
	    (config->channel_mask != AUDIO_CHANNEL_IN_MONO &&
	     config->channel_mask != AUDIO_CHANNEL_IN_STEREO) ||
	    config->sample_rate < 8000 || config->sample_rate > 48000) {
		config->format = AUDIO_FORMAT_PCM_16_BIT;
		config->channel_mask = AUDIO_CHANNEL_IN_MONO;
		config->sample_rate = RATE;
		return -EINVAL;
	}
	in = calloc(1, sizeof(*in));
	if (!in)
		return -ENOMEM;
	in->rate = config->sample_rate;
	in->mask = config->channel_mask;
	in->stream.common.get_sample_rate = in_get_sample_rate;
	in->stream.common.set_sample_rate = in_set_sample_rate;
	in->stream.common.get_buffer_size = in_get_buffer_size;
	in->stream.common.get_channels = in_get_channels;
	in->stream.common.get_format = in_get_format;
	in->stream.common.set_format = in_set_format;
	in->stream.common.standby = in_standby;
	in->stream.common.dump = in_dump;
	in->stream.common.set_parameters = in_set_parameters;
	in->stream.common.get_parameters = in_get_parameters;
	in->stream.common.add_audio_effect = out_add_effect;
	in->stream.common.remove_audio_effect = out_add_effect;
	in->stream.set_gain = in_set_gain;
	in->stream.read = in_read;
	in->stream.get_input_frames_lost = in_get_input_frames_lost;
	in->stream.get_capture_position = in_get_capture_position;
	*stream_in = &in->stream;
	return 0;
}

static void adev_close_input_stream(struct audio_hw_device *d, struct audio_stream_in *s)
{
	free(s);
}

static int adev_init_check(const struct audio_hw_device *d) { return 0; }
static int adev_set_voice_volume(struct audio_hw_device *d, float v) { return 0; }
static int adev_set_master_volume(struct audio_hw_device *d, float v) { return -ENOSYS; }
static int adev_get_master_volume(struct audio_hw_device *d, float *v) { return -ENOSYS; }
static int adev_set_master_mute(struct audio_hw_device *d, bool m) { return -ENOSYS; }
static int adev_get_master_mute(struct audio_hw_device *d, bool *m) { return -ENOSYS; }
static int adev_set_mode(struct audio_hw_device *d, audio_mode_t mode) { return 0; }
static int adev_set_parameters(struct audio_hw_device *d, const char *kv) { return 0; }
static char *adev_get_parameters(const struct audio_hw_device *d, const char *keys) { return strdup(""); }
static int adev_dump(const struct audio_hw_device *d, int fd) { return 0; }

static int adev_set_mic_mute(struct audio_hw_device *d, bool state)
{
	((struct mainline_dev *)d)->mic_mute = state;
	return 0;
}

static int adev_get_mic_mute(const struct audio_hw_device *d, bool *state)
{
	*state = ((const struct mainline_dev *)d)->mic_mute;
	return 0;
}

static size_t adev_get_input_buffer_size(const struct audio_hw_device *d,
					 const struct audio_config *config)
{
	return config->sample_rate / 50 * audio_channel_count_from_in_mask(config->channel_mask) * 2;
}

static int adev_close(hw_device_t *device)
{
	free(device);
	return 0;
}

static int adev_open(const hw_module_t *module, const char *name, hw_device_t **device)
{
	struct mainline_dev *dev;

	if (strcmp(name, AUDIO_HARDWARE_INTERFACE))
		return -EINVAL;
	dev = calloc(1, sizeof(*dev));
	if (!dev)
		return -ENOMEM;
	pthread_mutex_init(&dev->lock, NULL);
	dev->dev.common.tag = HARDWARE_DEVICE_TAG;
	/* 2.0: no audio patches, AudioFlinger routes with "routing=" */
	dev->dev.common.version = AUDIO_DEVICE_API_VERSION_2_0;
	dev->dev.common.module = (struct hw_module_t *)module;
	dev->dev.common.close = adev_close;
	dev->dev.init_check = adev_init_check;
	dev->dev.set_voice_volume = adev_set_voice_volume;
	dev->dev.set_master_volume = adev_set_master_volume;
	dev->dev.get_master_volume = adev_get_master_volume;
	dev->dev.set_master_mute = adev_set_master_mute;
	dev->dev.get_master_mute = adev_get_master_mute;
	dev->dev.set_mode = adev_set_mode;
	dev->dev.set_mic_mute = adev_set_mic_mute;
	dev->dev.get_mic_mute = adev_get_mic_mute;
	dev->dev.set_parameters = adev_set_parameters;
	dev->dev.get_parameters = adev_get_parameters;
	dev->dev.get_input_buffer_size = adev_get_input_buffer_size;
	dev->dev.open_output_stream = adev_open_output_stream;
	dev->dev.close_output_stream = adev_close_output_stream;
	dev->dev.open_input_stream = adev_open_input_stream;
	dev->dev.close_input_stream = adev_close_input_stream;
	dev->dev.dump = adev_dump;
	*device = &dev->dev.common;
	ALOGI("mainline audio HAL: card 0 (dream)");
	return 0;
}

static struct hw_module_methods_t hal_module_methods = {
	.open = adev_open,
};

struct audio_module HAL_MODULE_INFO_SYM = {
	.common = {
		.tag = HARDWARE_MODULE_TAG,
		.module_api_version = AUDIO_MODULE_API_VERSION_0_1,
		.hal_api_version = HARDWARE_HAL_API_VERSION,
		.id = AUDIO_HARDWARE_MODULE_ID,
		.name = "Exynos 8895 mainline audio HAL",
		.author = "exynos8895-mainline",
		.methods = &hal_module_methods,
	},
};
