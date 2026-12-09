// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "video-decoder.h"

#include <jni.h>

#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>
#include <android/native_window_jni.h>

#include <dlfcn.h>
#include <string.h>
#include <time.h>

#define INPUT_BUFFER_TIMEOUT_MS 10
#define DELAY_LOG_FRAMES 1800
// The Xiaomi TV box's decoder takes its input slots for about 300 ms while it allocates its
// output buffers. Frames dropped then leave every later frame without its reference, so until
// the first frame is decoded, wait for a slot instead.
#define STARTUP_INPUT_BUFFER_TIMEOUT_MS 1000
// A tunneled decoder hands out no output buffers, so its output thread only wakes to check for shutdown.
#define TUNNELED_OUTPUT_POLL_US 100000

typedef void (*FrameRenderedCallback)(AMediaCodec *codec, void *user, int64_t media_time_us, int64_t system_ns);
typedef media_status_t (*SetOnFrameRenderedCallback)(AMediaCodec *codec, FrameRenderedCallback callback, void *user);
typedef media_status_t (*SetParameters)(AMediaCodec *codec, const AMediaFormat *params);

static void *android_chiaki_video_decoder_output_thread_func(void *user);

static int64_t now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}

ChiakiErrorCode android_chiaki_video_decoder_init(AndroidChiakiVideoDecoder *decoder, ChiakiLog *log, int32_t target_width, int32_t target_height, ChiakiCodec codec)
{
	decoder->log = log;
	decoder->codec = NULL;
	decoder->timestamp_cur = 0;
	decoder->target_width = target_width;
	decoder->target_height = target_height;
	decoder->target_codec = codec;
	decoder->tunneled = false;
	decoder->shutdown_output = false;
	decoder->decode_delay = (AndroidChiakiDelayStats){ .name = "Video decode delay" };
	return chiaki_mutex_init(&decoder->codec_mutex, false);
}

static void kill_decoder(AndroidChiakiVideoDecoder *decoder)
{
	chiaki_mutex_lock(&decoder->codec_mutex);
	decoder->shutdown_output = true;
	ssize_t codec_buf_index = AMediaCodec_dequeueInputBuffer(decoder->codec, 1000);
	if(codec_buf_index >= 0)
	{
		CHIAKI_LOGI(decoder->log, "Video Decoder sending EOS buffer");
		AMediaCodec_queueInputBuffer(decoder->codec, (size_t)codec_buf_index, 0, 0, decoder->timestamp_cur++, AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
		AMediaCodec_stop(decoder->codec);
		chiaki_mutex_unlock(&decoder->codec_mutex);
		chiaki_thread_join(&decoder->output_thread, NULL);
	}
	else
	{
		CHIAKI_LOGE(decoder->log, "Failed to get input buffer for shutting down Video Decoder!");
		AMediaCodec_stop(decoder->codec);
		chiaki_mutex_unlock(&decoder->codec_mutex);
	}
	AMediaCodec_delete(decoder->codec);
	decoder->codec = NULL;
	decoder->shutdown_output = false;
}

void android_chiaki_video_decoder_fini(AndroidChiakiVideoDecoder *decoder)
{
	if(decoder->codec)
		kill_decoder(decoder);
	chiaki_mutex_fini(&decoder->codec_mutex);
}

static void delay_stats_add(AndroidChiakiDelayStats *stats, ChiakiLog *log, int64_t delay_us)
{
	stats->sum_us += delay_us;
	if(delay_us > stats->max_us)
		stats->max_us = delay_us;
	if(++stats->frames < DELAY_LOG_FRAMES)
		return;
	CHIAKI_LOGI(log, "%s: %.1f ms average, %.1f ms longest over %u frames",
		stats->name, stats->sum_us / 1000.0 / stats->frames, stats->max_us / 1000.0, stats->frames);
	stats->sum_us = 0;
	stats->max_us = 0;
	stats->frames = 0;
}

static int64_t queued_at_us(AndroidChiakiVideoDecoder *decoder, int64_t timestamp)
{
	return __atomic_load_n(&decoder->queued_us[timestamp % ANDROID_CHIAKI_VIDEO_DECODER_PENDING_MAX], __ATOMIC_ACQUIRE);
}

static void frame_rendered(AMediaCodec *codec, void *user, int64_t media_time_us, int64_t system_ns)
{
	AndroidChiakiVideoDecoder *decoder = user;
	__atomic_store_n(&decoder->decoding, true, __ATOMIC_RELEASE);
	delay_stats_add(&decoder->screen_delay, decoder->log, system_ns / 1000 - queued_at_us(decoder, media_time_us));
}

// For media functions newer than the app's oldest supported system.
static void *mediandk_function(const char *name)
{
	void *mediandk = dlopen("libmediandk.so", RTLD_NOW);
	return mediandk ? dlsym(mediandk, name) : NULL;
}

static void watch_frames_rendered(AndroidChiakiVideoDecoder *decoder)
{
	SetOnFrameRenderedCallback set_callback = mediandk_function("AMediaCodec_setOnFrameRenderedCallback");
	if(!set_callback || set_callback(decoder->codec, frame_rendered, decoder) != AMEDIA_OK)
		CHIAKI_LOGI(decoder->log, "This system does not report when video frames reach the screen");
}

// Without it a tunneled decoder may hold the first frame until an audio clock starts.
static void show_first_frame_at_once(AndroidChiakiVideoDecoder *decoder)
{
	SetParameters set_parameters = mediandk_function("AMediaCodec_setParameters");
	if(!set_parameters)
		return;
	AMediaFormat *params = AMediaFormat_new();
	AMediaFormat_setInt32(params, "tunnel-peek", 1);
	media_status_t r = set_parameters(decoder->codec, params);
	AMediaFormat_delete(params);
	if(r != AMEDIA_OK)
		CHIAKI_LOGW(decoder->log, "The decoder refused tunnel peek: %d", (int)r);
}

static AMediaFormat *decoder_format(AndroidChiakiVideoDecoder *decoder, const char *mime)
{
	AMediaFormat *format = AMediaFormat_new();
	AMediaFormat_setString(format, AMEDIAFORMAT_KEY_MIME, mime);
	AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_WIDTH, decoder->target_width);
	AMediaFormat_setInt32(format, AMEDIAFORMAT_KEY_HEIGHT, decoder->target_height);
	// AMEDIAFORMAT_KEY_LOW_LATENCY, declared from API 30; older systems ignore the key.
	AMediaFormat_setInt32(format, "low-latency", 1);
	if(decoder->target_codec == CHIAKI_CODEC_H265_HDR)
	{
		// MediaFormat's COLOR_STANDARD_BT2020, COLOR_TRANSFER_ST2084 and COLOR_RANGE_LIMITED,
		// for a decoder that does not take them from the stream.
		AMediaFormat_setInt32(format, "color-standard", 6);
		AMediaFormat_setInt32(format, "color-transfer", 6);
		AMediaFormat_setInt32(format, "color-range", 2);
	}
	// Without an audio sync id, which only Java's MediaCodec can get, Codec2 tunnels with
	// realtime sync.
	if(decoder->tunneled)
		AMediaFormat_setInt32(format, "feature-tunneled-playback", 1);
	return format;
}

static media_status_t configure_decoder(AndroidChiakiVideoDecoder *decoder, const char *mime)
{
	decoder->codec = AMediaCodec_createDecoderByType(mime);
	if(!decoder->codec)
	{
		CHIAKI_LOGE(decoder->log, "Failed to create AMediaCodec for mime type %s", mime);
		return AMEDIA_ERROR_UNKNOWN;
	}
	AMediaFormat *format = decoder_format(decoder, mime);
	media_status_t r = AMediaCodec_configure(decoder->codec, format, decoder->window, NULL, 0);
	AMediaFormat_delete(format);
	if(r != AMEDIA_OK)
	{
		AMediaCodec_delete(decoder->codec);
		decoder->codec = NULL;
	}
	return r;
}

void android_chiaki_video_decoder_set_surface(AndroidChiakiVideoDecoder *decoder, JNIEnv *env, jobject surface, bool tunneled)
{
	chiaki_mutex_lock(&decoder->codec_mutex);

	if(!surface)
	{
		if(decoder->codec)
		{
			kill_decoder(decoder);
			CHIAKI_LOGI(decoder->log, "Decoder shut down after surface was removed");
		}
		return;
	}

	if(decoder->codec)
	{
#if __ANDROID_API__ >= 23
		ANativeWindow *new_window = ANativeWindow_fromSurface(env, surface);
		if(new_window == decoder->window)
		{
			ANativeWindow_release(new_window);
			goto beach;
		}
		CHIAKI_LOGI(decoder->log, "Video decoder already initialized, swapping surface");
		AMediaCodec_setOutputSurface(decoder->codec, new_window);
		ANativeWindow_release(decoder->window);
		decoder->window = new_window;
#else
		CHIAKI_LOGE(decoder->log, "Video Decoder already initialized");
#endif
		goto beach;
	}

	decoder->window = ANativeWindow_fromSurface(env, surface);

	const char *mime = chiaki_codec_is_h265(decoder->target_codec) ? "video/hevc" : "video/avc";
	decoder->tunneled = tunneled;
	CHIAKI_LOGI(decoder->log, "Initializing decoder with mime %s%s", mime, tunneled ? ", tunneled" : "");

	decoder->parameter_sets_sent = false;
	__atomic_store_n(&decoder->decoding, false, __ATOMIC_RELEASE);
	media_status_t r = configure_decoder(decoder, mime);
	if(r != AMEDIA_OK && decoder->tunneled)
	{
		CHIAKI_LOGW(decoder->log, "The decoder refused tunneled mode (%d), using the regular path", (int)r);
		decoder->tunneled = false;
		r = configure_decoder(decoder, mime);
	}
	if(r != AMEDIA_OK)
	{
		CHIAKI_LOGE(decoder->log, "AMediaCodec_configure() failed: %d", (int)r);
		goto error_surface;
	}
	decoder->screen_delay = (AndroidChiakiDelayStats){
		.name = decoder->tunneled ? "Video decoder input to screen, tunneled" : "Video decoder input to screen" };
	watch_frames_rendered(decoder);

	r = AMediaCodec_start(decoder->codec);
	if(r != AMEDIA_OK)
	{
		CHIAKI_LOGE(decoder->log, "AMediaCodec_start() failed: %d", (int)r);
		goto error_codec;
	}
	if(decoder->tunneled)
		show_first_frame_at_once(decoder);

	ChiakiErrorCode err = chiaki_thread_create(&decoder->output_thread, android_chiaki_video_decoder_output_thread_func, decoder);
	if(err != CHIAKI_ERR_SUCCESS)
	{
		CHIAKI_LOGE(decoder->log, "Failed to create output thread for AMediaCodec");
		goto error_codec;
	}

	goto beach;

error_codec:
	AMediaCodec_delete(decoder->codec);
	decoder->codec = NULL;

error_surface:
	ANativeWindow_release(decoder->window);
	decoder->window = NULL;

beach:
	chiaki_mutex_unlock(&decoder->codec_mutex);
}

/**
 * Size of the parameter sets (VPS, SPS, PPS) leading an Annex B sample, up to its first slice
 * or its end, or 0 when there is no SPS before it. Chiaki delivers them as a sample of their own.
 */
static size_t parameter_sets_size(const uint8_t *buf, size_t size, bool h265)
{
	bool sps = false;
	for(size_t i = 0; i + 3 < size; i++)
	{
		if(buf[i] != 0 || buf[i + 1] != 0 || buf[i + 2] != 1)
			continue;
		uint8_t header = buf[i + 3];
		int type = h265 ? (header >> 1) & 0x3f : header & 0x1f;
		if(h265 ? type < 32 : (type >= 1 && type <= 5))
		{
			// The leading zero of a four-byte start code belongs to the slice.
			size_t slice = i > 0 && buf[i - 1] == 0 ? i - 1 : i;
			return sps ? slice : 0;
		}
		if(type == (h265 ? 33 : 7))
			sps = true;
		i += 2;
	}
	return sps ? size : 0;
}

/**
 * The Amlogic HEVC decoder of the Xiaomi TV box rejects every frame of a stream whose parameter
 * sets came in as ordinary input: a black picture. Queuing them as codec config, as Moonlight
 * does, fixes that. Returns how much of [buf] went in that way.
 */
static size_t send_parameter_sets(AndroidChiakiVideoDecoder *decoder, uint8_t *buf, size_t buf_size, int64_t timeout_us)
{
	size_t size = parameter_sets_size(buf, buf_size, chiaki_codec_is_h265(decoder->target_codec));
	if(!size)
		return 0;
	ssize_t index = AMediaCodec_dequeueInputBuffer(decoder->codec, timeout_us);
	if(index < 0)
		return 0;
	size_t capacity;
	uint8_t *codec_buf = AMediaCodec_getInputBuffer(decoder->codec, (size_t)index, &capacity);
	if(size > capacity)
		size = capacity;
	memcpy(codec_buf, buf, size);
	AMediaCodec_queueInputBuffer(decoder->codec, (size_t)index, 0, size, decoder->timestamp_cur++, AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG);
	decoder->parameter_sets_sent = true;
	return size;
}

bool android_chiaki_video_decoder_video_sample(uint8_t *buf, size_t buf_size, int32_t frames_lost, bool frame_recovered, void *user)
{
	bool r = true;
	AndroidChiakiVideoDecoder *decoder = user;
	chiaki_mutex_lock(&decoder->codec_mutex);

	if(!decoder->codec)
	{
		CHIAKI_LOGE(decoder->log, "Received video data, but decoder is not initialized!");
		goto beach;
	}

	int64_t timeout_us = (__atomic_load_n(&decoder->decoding, __ATOMIC_ACQUIRE) ? INPUT_BUFFER_TIMEOUT_MS : STARTUP_INPUT_BUFFER_TIMEOUT_MS) * 1000;
	if(!decoder->parameter_sets_sent)
	{
		size_t sent = send_parameter_sets(decoder, buf, buf_size, timeout_us);
		buf += sent;
		buf_size -= sent;
	}

	while(buf_size > 0)
	{
		ssize_t codec_buf_index = AMediaCodec_dequeueInputBuffer(decoder->codec, timeout_us);
		if(codec_buf_index < 0)
		{
			CHIAKI_LOGE(decoder->log, "Failed to get input buffer");
			r = false;
			goto beach;
		}

		size_t codec_buf_size;
		uint8_t *codec_buf = AMediaCodec_getInputBuffer(decoder->codec, (size_t)codec_buf_index, &codec_buf_size);
		size_t codec_sample_size = buf_size;
		if(codec_sample_size > codec_buf_size)
		{
			//CHIAKI_LOGD(decoder->log, "Sample is bigger than buffer, splitting");
			codec_sample_size = codec_buf_size;
		}
		memcpy(codec_buf, buf, codec_sample_size);
		__atomic_store_n(&decoder->queued_us[decoder->timestamp_cur % ANDROID_CHIAKI_VIDEO_DECODER_PENDING_MAX], now_us(), __ATOMIC_RELEASE);
		media_status_t r = AMediaCodec_queueInputBuffer(decoder->codec, (size_t)codec_buf_index, 0, codec_sample_size, decoder->timestamp_cur++, 0); // timestamp just raised by 1 for maximum realtime
		if(r != AMEDIA_OK)
		{
			CHIAKI_LOGE(decoder->log, "AMediaCodec_queueInputBuffer() failed: %d", (int)r);
		}
		buf += codec_sample_size;
		buf_size -= codec_sample_size;

	}

beach:
	chiaki_mutex_unlock(&decoder->codec_mutex);
	return r;
}

static void *android_chiaki_video_decoder_output_thread_func(void *user)
{
	AndroidChiakiVideoDecoder *decoder = user;

	while(1)
	{
		AMediaCodecBufferInfo info;
		ssize_t status = AMediaCodec_dequeueOutputBuffer(decoder->codec, &info, decoder->tunneled ? TUNNELED_OUTPUT_POLL_US : -1);
		if(status >= 0)
		{
			if(info.size != 0)
				delay_stats_add(&decoder->decode_delay, decoder->log, now_us() - queued_at_us(decoder, info.presentationTimeUs));
			AMediaCodec_releaseOutputBuffer(decoder->codec, (size_t)status, info.size != 0);
			__atomic_store_n(&decoder->decoding, true, __ATOMIC_RELEASE);
			if(info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM)
			{
				CHIAKI_LOGI(decoder->log, "AMediaCodec reported EOS");
				break;
			}
		}
		else if(status == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED)
		{
			AMediaFormat *format = AMediaCodec_getOutputFormat(decoder->codec);
			CHIAKI_LOGI(decoder->log, "Video decoder output: %s", AMediaFormat_toString(format));
			AMediaFormat_delete(format);
		}
		else
		{
			chiaki_mutex_lock(&decoder->codec_mutex);
			bool shutdown = decoder->shutdown_output;
			chiaki_mutex_unlock(&decoder->codec_mutex);
			if(shutdown)
			{
				CHIAKI_LOGI(decoder->log, "Video Decoder Output Thread detected shutdown after reported error");
				break;
			}
		}
	}

	CHIAKI_LOGI(decoder->log, "Video Decoder Output Thread exiting");

	return NULL;
}