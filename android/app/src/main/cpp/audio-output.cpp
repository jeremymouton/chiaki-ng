// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "audio-output.h"

#include "circular-buf.hpp"

#include <chiaki/log.h>
#include <chiaki/thread.h>

#include <oboe/Oboe.h>

#include <atomic>

#define BUFFER_CHUNK_SIZE 1024
#define BUFFER_CHUNKS_COUNT 32
// One log line per this many 10 ms frames, as the installed build can only be read through logcat.
#define WAITING_LOG_FRAMES 6000
// Audio that stayed in the buffer through every dip of a window is delay nothing needs: a backlog of
// `trigger` frames or more is dropped down to `keep`. A Wi-Fi stall delivers its audio at once and
// leaves its whole length waiting, which the three-second window removes; the half-minute one takes
// what little builds up otherwise. A 5 s window dropping to one frame cost the Chromecast 20 ms every
// 30 to 70 s for nothing.
struct AudioSpare
{
	uint32_t window, trigger, keep;
	uint64_t min = UINT64_MAX;
	uint32_t frames = 0;
};

using AudioBuffer = CircularBuffer<BUFFER_CHUNKS_COUNT, BUFFER_CHUNK_SIZE>;

class AudioOutput;

class AudioOutputCallback: public oboe::AudioStreamCallback
{
private:
	AudioOutput *audio_output;

public:
	AudioOutputCallback(AudioOutput *audio_output) : audio_output(audio_output) {}
	oboe::DataCallbackResult onAudioReady(oboe::AudioStream *stream, void *audioData, int32_t numFrames) override;
	void onErrorBeforeClose(oboe::AudioStream *stream, oboe::Result error) override;
	void onErrorAfterClose(oboe::AudioStream *stream, oboe::Result error) override;
};

struct AudioOutput
{
	ChiakiLog *log;
	oboe::ManagedStream stream;
	AudioOutputCallback stream_callback;
	AudioBuffer buf;
	// Bytes put into buf and bytes the stream took out; the difference is waiting to be played.
	std::atomic<uint64_t> pushed{0};
	std::atomic<uint64_t> popped{0};
	uint32_t bytes_per_ms = 0;
	uint64_t waiting_sum = 0;
	uint64_t waiting_min = UINT64_MAX;
	uint64_t waiting_max = 0;
	uint32_t waiting_frames = 0;
	AudioSpare spare[2] = {{300, 5, 2}, {3000, 3, 1}};
	uint32_t frames_to_skip = 0;

	AudioOutput() : stream_callback(this) {}
};

extern "C" void *android_chiaki_audio_output_new(ChiakiLog *log)
{
	auto r = new AudioOutput();
	r->log = log;
	return r;
}

extern "C" void android_chiaki_audio_output_free(void *audio_output)
{
	if(!audio_output)
		return;
	auto ao = reinterpret_cast<AudioOutput *>(audio_output);
	ao->stream = nullptr;
	delete ao;
}

extern "C" void android_chiaki_audio_output_settings(uint32_t channels, uint32_t rate, void *audio_output)
{
	auto ao = reinterpret_cast<AudioOutput *>(audio_output);
	ao->bytes_per_ms = channels * sizeof(int16_t) * rate / 1000;

	oboe::AudioStreamBuilder builder;
	builder.setPerformanceMode(oboe::PerformanceMode::LowLatency)
		->setSharingMode(oboe::SharingMode::Exclusive)
		->setFormat(oboe::AudioFormat::I16)
		->setChannelCount(channels)
		->setSampleRate(rate)
		->setCallback(&ao->stream_callback);

	auto result = builder.openManagedStream(ao->stream);
	if(result == oboe::Result::OK)
		CHIAKI_LOGI(ao->log, "Audio Output opened Oboe stream: %d frames per burst, buffer %d of %d frames",
			ao->stream->getFramesPerBurst(), ao->stream->getBufferSizeInFrames(), ao->stream->getBufferCapacityInFrames());
	else
		CHIAKI_LOGE(ao->log, "Audio Output failed to open Oboe stream: %s", oboe::convertToText(result));

	result = ao->stream->start();
	if(result == oboe::Result::OK)
		CHIAKI_LOGI(ao->log, "Audio Output started Oboe stream");
	else
		CHIAKI_LOGE(ao->log, "Audio Output failed to start Oboe stream: %s", oboe::convertToText(result));
}

extern "C" void android_chiaki_audio_output_frame(int16_t *buf, size_t samples_count, void *audio_output)
{
	auto ao = reinterpret_cast<AudioOutput *>(audio_output);

	size_t buf_size = samples_count * sizeof(int16_t);
	if(ao->frames_to_skip)
	{
		ao->frames_to_skip--;
		return;
	}
	size_t pushed = ao->buf.Push(reinterpret_cast<uint8_t *>(buf), buf_size);
	if(pushed < buf_size)
		CHIAKI_LOGW(ao->log, "Audio Output Buffer Overflow!");

	uint64_t waiting = (ao->pushed += pushed) - ao->popped;
	ao->waiting_sum += waiting;
	if(waiting < ao->waiting_min)
		ao->waiting_min = waiting;
	if(waiting > ao->waiting_max)
		ao->waiting_max = waiting;
	for(auto &spare : ao->spare)
	{
		if(waiting < spare.min)
			spare.min = waiting;
		if(++spare.frames < spare.window)
			continue;
		if(spare.min >= spare.trigger * buf_size && !ao->frames_to_skip)
		{
			ao->frames_to_skip = (uint32_t)(spare.min / buf_size) - spare.keep;
			CHIAKI_LOGI(ao->log, "Audio was %u ms behind, dropping that much", ao->frames_to_skip * 10);
		}
		spare.min = UINT64_MAX;
		spare.frames = 0;
	}
	if(++ao->waiting_frames == WAITING_LOG_FRAMES && ao->bytes_per_ms)
	{
		CHIAKI_LOGI(ao->log, "Audio waiting to play: %.0f ms average, %.0f ms least, %.0f ms most over %u frames",
			(double)ao->waiting_sum / ao->waiting_frames / ao->bytes_per_ms, (double)ao->waiting_min / ao->bytes_per_ms,
			(double)ao->waiting_max / ao->bytes_per_ms, ao->waiting_frames);
		ao->waiting_sum = 0;
		ao->waiting_min = UINT64_MAX;
		ao->waiting_max = 0;
		ao->waiting_frames = 0;
	}
}

oboe::DataCallbackResult AudioOutputCallback::onAudioReady(oboe::AudioStream *stream, void *audio_data, int32_t num_frames)
{
	if(stream->getFormat() != oboe::AudioFormat::I16)
	{
		CHIAKI_LOGE(audio_output->log, "Oboe stream has invalid format in callback");
		return oboe::DataCallbackResult::Stop;
	}

	int32_t bytes_per_frame = stream->getBytesPerFrame();
	size_t buf_size_requested = static_cast<size_t>(bytes_per_frame * num_frames);
	auto buf = reinterpret_cast<uint8_t *>(audio_data);

	size_t buf_size_delivered = audio_output->buf.Pop(buf, buf_size_requested);
	audio_output->popped += buf_size_delivered;
	//CHIAKI_LOGW(audio_output->log, "Delivered %llu", (unsigned long long)buf_size_delivered);

	if(buf_size_delivered < buf_size_requested)
	{
		CHIAKI_LOGV(audio_output->log, "Audio Output Buffer Underflow!");
		memset(buf + buf_size_delivered, 0, buf_size_requested - buf_size_delivered);
	}

	return oboe::DataCallbackResult::Continue;
}

void AudioOutputCallback::onErrorBeforeClose(oboe::AudioStream *stream, oboe::Result error)
{
	CHIAKI_LOGE(audio_output->log, "Oboe reported error before close: %s", oboe::convertToText(error));
}

void AudioOutputCallback::onErrorAfterClose(oboe::AudioStream *stream, oboe::Result error)
{
	CHIAKI_LOGE(audio_output->log, "Oboe reported error after close: %s", oboe::convertToText(error));
}
