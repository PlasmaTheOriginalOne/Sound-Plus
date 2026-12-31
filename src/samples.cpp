// src/samples.cpp
//----------------------------------
// RP Soundboard Source Code
// Copyright (c) 2015 Marius Graefe
// All rights reserved
// Contact: rp_soundboard@mgraefe.de
//----------------------------------


#include "common.h"

#include "inputfile.h"
#include "samples.h"
#include <cmath>
#include "SoundInfo.h"
#include "ts3log.h"
#include "HighResClock.h"

#include <queue>
#include <vector>
#include <cassert>
#include <math.h>

// #define MEASURE_PERFORMANCE

using std::queue;
using std::vector;

static_assert(sizeof(short) == 2, "Short is weird size");

#if defined(_MSC_VER)
#define ALIGNED_(x) __declspec(align(x))
#elif defined(__GNUC__)
#define ALIGNED_(x) __attribute__ ((aligned(x)))
#else
#error Unknown compiler
#endif

#define ALIGNED_STACK_ARRAY(name, size, alignment) name[size] ALIGNED_(alignment)

#define MAX_SAMPLEBUFFER_SIZE (48000 * 5)
#define AMP_THRESH (SHRT_MAX / 2)


Sampler::Sampler() :
	m_sbCapture(2, MAX_SAMPLEBUFFER_SIZE),
	m_sbPlayback(2, MAX_SAMPLEBUFFER_SIZE),
	m_sampleProducerThread(),
	m_inputFile(nullptr),
	m_peakMeterCapture(0.01f, 0.00005f, 24000),
	m_peakMeterPlayback(0.01f, 0.00005f, 24000),
	m_volumeDivider(1),
	m_globalDbSettingLocal(-1.0),
	m_globalDbSettingRemote(-1.0),
	m_soundDbSetting(0.0),
	m_state(eSILENT),
	m_localPlayback(true)
{
	/* Ensure resources are loaded */
	Q_INIT_RESOURCE(qtres);

	assert(m_state.is_lock_free());
}


Sampler::~Sampler() {}


void Sampler::init()
{
	m_sampleProducerThread.addBuffer(&m_sbCapture);
	m_sampleProducerThread.addBuffer(&m_sbPlayback, m_localPlayback);
	m_sampleProducerThread.start();
}


void Sampler::shutdown()
{
	std::lock_guard<std::mutex> Lock(m_mutex);

	if (m_inputFile)
	{
		m_inputFile->close();
		delete m_inputFile;
		m_inputFile = nullptr;
	}

	m_sampleProducerThread.stop();
}


#ifdef MEASURE_PERFORMANCE
size_t g_perfMeasureCount = 0;
double g_perfMeasurement = 0.0;
#endif

int Sampler::fetchSamples(
	SampleBuffer& sb, PeakMeter& pm, short* samples, int count, int channels, bool eraseConsumed, int ciLeft,
	int ciRight, bool overLeft, bool overRight
)
{
	if (m_state == ePAUSED)
		return 0;

	SampleBuffer::Lock sbl(sb.getMutex());

	if (sb.avail() == 0)
		return 0;

	if (overLeft)
	{
		if (channels == 1)
			memset(samples, 0, count * sizeof(short));
		else
			for (int i = 0; i < count; i++)
				samples[i * channels + ciLeft] = 0;
	}

	if (overRight && channels > 1)
		for (int i = 0; i < count; i++)
			samples[i * channels + ciRight] = 0;

	// Slowed: read the source slower than the output, 3 % per step
	const double rate = 1.0 - 0.03 * m_extra[4];
	double& frac = (&sb == &m_sbCapture) ? m_fracCapture : m_fracPlayback;
	const int avail = sb.avail();
	const int write = std::min(count, std::max(1, (int)std::ceil((avail - frac) / rate)));
	const int consumed = std::min(avail, (int)(frac + write * rate));

	const short* const in = sb.getBufferData();
	short* const out = samples;

#ifdef MEASURE_PERFORMANCE
	std::chrono::time_point<HighResClock> start, end;
	start = HighResClock::now();
#endif

	AudioEnhancer& fx = (&sb == &m_sbCapture) ? m_fxCapture : m_fxPlayback;
	fx.configure(m_bassDb, m_studio, m_echo, m_extra[0], m_extra[1], m_extra[2], m_extra[3] != 0);
	// position and equalizer follow the buffer that drives playback
	const bool primary = (m_state == ePLAYING_PREVIEW) == (&sb == &m_sbPlayback);
	if (primary)
		m_played += consumed;
	auto scope = [this, primary](float v) {
		if (primary)
		{
			m_scope[m_scopePos] = v;
			m_scopePos = (m_scopePos + 1) % ScopeSize;
		}
	};

	// linear interpolation between neighbouring source frames
	auto source = [&](int i, int ch) {
		const double pos = frac + i * rate;
		const int n = std::min((int)pos, avail - 1);
		const int next = std::min(n + 1, avail - 1);
		const float t = (float)(pos - (int)pos);
		return m_volumeFactor * (in[n * 2 + ch] + t * (in[next * 2 + ch] - in[n * 2 + ch]));
	};

	if (channels == 1)
	{
		for (int i = 0; i < write; i++)
		{
			float l = source(i, 0), r = source(i, 1);
			// volume limiter first, effects afterwards so they stay audible
			pm.process(out[i] + (l + r) * 0.5f);
			const float level = pm.getOutput();
			const float gain = level > AMP_THRESH ? AMP_THRESH / level : 1.0f;
			l *= gain;
			r *= gain;
			fx.process(l, r);
			scope((l + r) * 0.5f);
			out[i] = pm.limit(out[i] * gain + (l + r) * 0.5f, 1.0e9f);
		}
	}
	else
	{
		for (int i = 0; i < write; i++)
		{
			float l = source(i, 0), r = source(i, 1);
			const float mix0 = out[i * channels + ciLeft] + l;
			const float mix1 = out[i * channels + ciRight] + r;
			pm.process(fabs(mix0) > fabs(mix1) ? mix0 : mix1);
			const float level = pm.getOutput();
			const float gain = level > AMP_THRESH ? AMP_THRESH / level : 1.0f;
			l *= gain;
			r *= gain;
			fx.process(l, r);
			scope((l + r) * 0.5f);
			const float other0 = out[i * channels + ciLeft] * gain;
			const float other1 = out[i * channels + ciRight] * gain;
			out[i * channels + ciLeft] = pm.limit(other0 + l, 1.0e9f);
			out[i * channels + ciRight] = pm.limit(other1 + r, 1.0e9f);
		}
	}

	frac = consumed < avail ? frac + write * rate - consumed : 0.0;
	sb.consume(nullptr, consumed, true);

#ifdef MEASURE_PERFORMANCE
	end = HighResClock::now();
	std::chrono::duration<double> elapsed = end - start;
	g_perfMeasurement += elapsed.count();
	if (++g_perfMeasureCount >= 1000)
	{
		logInfo(
			"Avg. time in fetchSamples: %f us, volume: %f, limiter: %f",
			g_perfMeasurement / (double)g_perfMeasureCount * 1000000.0, m_volumeFactor,
			std::min(AMP_THRESH / m_peakMeterPlayback.getOutput(), 1.0f)
		);
		g_perfMeasureCount = 0;
		g_perfMeasurement = 0.0;
	}
#endif
	return write;
}


int Sampler::findChannelId(unsigned int channel, const unsigned int* channelSpeakerArray, int count)
{
	for (int i = 0; i < count; i++)
		if (channelSpeakerArray[i] & channel)
			return i;
	return 0;
}


int Sampler::fetchInputSamples(short* samples, int count, int channels, bool* finished)
{
	std::lock_guard<std::mutex> Lock(m_mutex);

	setVolumeDb(m_globalDbSettingRemote + m_soundDbSetting);
	int written =
		fetchSamples(m_sbCapture, m_peakMeterCapture, samples, count, channels, true, 0, 1, m_muteMyself, m_muteMyself);

	if (m_state == ePLAYING && m_inputFile && m_inputFile->done())
	{
		SampleBuffer::Lock sbl(m_sbCapture.getMutex());
		if (m_sbCapture.avail() == 0)
		{
			m_state = eSILENT;
			if (finished)
				*finished = true;
			emit onStopPlaying();
		}
	}

	return written;
}


int Sampler::fetchOutputSamples(
	short* samples, int count, int channels, const unsigned int* channelSpeakerArray, unsigned int* channelFillMask
)
{
	std::lock_guard<std::mutex> Lock(m_mutex);

	const unsigned int bitMaskLeft = SPEAKER_FRONT_LEFT | SPEAKER_HEADPHONES_LEFT;
	const unsigned int bitMaskRight = SPEAKER_FRONT_RIGHT | SPEAKER_HEADPHONES_RIGHT;
	int ciLeft = findChannelId(bitMaskLeft, channelSpeakerArray, channels);
	int ciRight = findChannelId(bitMaskRight, channelSpeakerArray, channels);
	setVolumeDb(m_globalDbSettingLocal + m_soundDbSetting);
	int written = fetchSamples(
		m_sbPlayback, m_peakMeterPlayback, samples, count, channels, true, ciLeft, ciRight,
		(*channelFillMask & bitMaskLeft) == 0, (*channelFillMask & bitMaskRight) == 0
	);

	if (written > 0)
		*channelFillMask |= (bitMaskLeft | bitMaskRight);

	if (m_state == ePLAYING_PREVIEW && m_inputFile && m_inputFile->done())
	{
		SampleBuffer::Lock sbl(m_sbPlayback.getMutex());
		if (m_sbPlayback.avail() == 0)
		{
			m_state = eSILENT;
			emit onStopPlaying();
		}
	}

	return written;
}


bool Sampler::playFile(const SoundInfo& sound)
{
	return playSoundInternal(sound, false);
}


bool Sampler::playPreview(const SoundInfo& sound)
{
	return playSoundInternal(sound, true);
}


void Sampler::stopPlayback()
{
	std::lock_guard<std::mutex> Lock(m_mutex);
	stopSoundInternal();
}

#define VOLUMESCALER_EXPONENT 1.0
#define VOLUMESCALER_DB_MIN -28.0
void Sampler::setVolumeRemote(int vol)
{
	double v = (double)vol / 100.0;
	double db = pow(1.0 - v, VOLUMESCALER_EXPONENT) * VOLUMESCALER_DB_MIN;
	m_globalDbSettingRemote = db;
	setVolumeDb(m_globalDbSettingRemote + m_soundDbSetting);
}


void Sampler::setVolumeLocal(int vol)
{
	double v = (double)vol / 100.0;
	double db = pow(1.0 - v, VOLUMESCALER_EXPONENT) * VOLUMESCALER_DB_MIN;
	m_globalDbSettingLocal = db;
	setVolumeDb(m_globalDbSettingLocal + m_soundDbSetting);
}


void Sampler::setLocalPlayback(bool enabled)
{
	m_localPlayback = enabled;
	m_sampleProducerThread.setBufferEnabled(&m_sbPlayback, enabled);
}


void Sampler::setMuteMyself(bool enabled)
{
	m_muteMyself = enabled;
}


void Sampler::setBassBoost(int db)
{
	m_bassDb = db;
}


void Sampler::setEcho(int level)
{
	m_echo = level;
}


void Sampler::setExtraFx(int id, int value)
{
	if (id >= 0 && id < 5)
		m_extra[id] = value;
}


void Sampler::seek(double seconds)
{
	std::lock_guard<std::mutex> Lock(m_mutex);
	if (!m_inputFile || m_state == eSILENT)
		return;

	seconds = std::max(0.0, std::min(seconds, m_duration - 0.2));
	// stops the producer while the file position changes
	m_sampleProducerThread.setSource(nullptr);
	if (m_inputFile->seek(m_startTime + seconds) == 0)
	{
		SampleBuffer::Lock sblc(m_sbCapture.getMutex());
		SampleBuffer::Lock sblp(m_sbPlayback.getMutex());
		m_sbCapture.consume(nullptr, m_sbCapture.avail());
		m_sbPlayback.consume(nullptr, m_sbPlayback.avail());
		m_played = (long long)(seconds * 48000.0);
	}
	m_sampleProducerThread.setSource(m_inputFile);
}


double Sampler::positionSeconds()
{
	std::lock_guard<std::mutex> Lock(m_mutex);
	return m_state == eSILENT ? 0.0 : m_played / 48000.0;
}


double Sampler::durationSeconds()
{
	std::lock_guard<std::mutex> Lock(m_mutex);
	return m_state == eSILENT ? 0.0 : m_duration;
}


bool Sampler::copyScope(float* dest)
{
	std::lock_guard<std::mutex> Lock(m_mutex);
	if (m_state != ePLAYING && m_state != ePLAYING_PREVIEW)
		return false;
	for (int i = 0; i < ScopeSize; i++)
		dest[i] = m_scope[(m_scopePos + i) % ScopeSize];
	return true;
}


void Sampler::setStudioMode(bool enabled)
{
	m_studio = enabled;
}


void Sampler::setVolumeDb(double decibel)
{
	double factor = pow(10.0, decibel / 10.0);
	m_volumeFactor = (float)factor;
	m_volumeDivider = (int)(factor * (1 << volumeScaleExp) + 0.5);
}


void Sampler::stopSoundInternal()
{
	if (m_inputFile)
	{
		m_state = eSILENT;
		m_sampleProducerThread.setSource(nullptr);
		m_inputFile->close();
		delete m_inputFile;
		m_inputFile = nullptr;

		// Clear buffers
		SampleBuffer::Lock sblc(m_sbCapture.getMutex());
		SampleBuffer::Lock sblp(m_sbPlayback.getMutex());
		m_sbCapture.consume(nullptr, m_sbCapture.avail());
		m_sbPlayback.consume(nullptr, m_sbPlayback.avail());

		emit onStopPlaying();
	}
}


bool Sampler::playSoundInternal(const SoundInfo& sound, bool preview)
{
	std::lock_guard<std::mutex> Lock(m_mutex);

	stopSoundInternal();

	m_inputFile = CreateInputFileFFmpeg();

	if (m_inputFile->open(sound.filename.toUtf8(), sound.getStartTime(), sound.getPlayTime()) != 0)
	{
		delete m_inputFile;
		m_inputFile = nullptr;
		return false;
	}

	m_soundDbSetting = (double)sound.volume;
	m_played = 0;
	m_startTime = std::max(0.0, sound.getStartTime());
	m_duration = std::max(0.0, m_inputFile->outputSamplesEstimation() / 48000.0 - m_startTime);
	if (sound.getPlayTime() > 0.0)
		m_duration = std::min(m_duration, sound.getPlayTime());
	m_fxCapture.reset();
	m_fxPlayback.reset();
	setVolumeDb(m_globalDbSettingLocal + m_soundDbSetting);

	SampleBuffer::Lock sblc(m_sbCapture.getMutex());
	SampleBuffer::Lock sblp(m_sbPlayback.getMutex());

	// Clear buffers
	m_sbCapture.consume(nullptr, m_sbCapture.avail());
	m_sbPlayback.consume(nullptr, m_sbPlayback.avail());

	if (preview)
	{
		m_state = ePLAYING_PREVIEW;
		m_sampleProducerThread.setBufferEnabled(&m_sbCapture, false);
		m_sampleProducerThread.setBufferEnabled(&m_sbPlayback, true);
	}
	else
	{
		m_state = ePLAYING;
		m_sampleProducerThread.setBufferEnabled(&m_sbCapture, true);
	}

	m_sampleProducerThread.setSource(m_inputFile);

	emit onStartPlaying(preview, sound.filename);

	return true;
}


void Sampler::pausePlayback()
{
	std::lock_guard<std::mutex> Lock(m_mutex);
	if (m_state == ePLAYING)
	{
		m_state = ePAUSED;
		emit onPausePlaying();
	}
}


void Sampler::unpausePlayback()
{
	std::lock_guard<std::mutex> Lock(m_mutex);
	if (m_state == ePAUSED)
	{
		m_state = ePLAYING;
		emit onUnpausePlaying();
	}
}
