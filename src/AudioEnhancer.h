// Bass boost and "studio" processing for interleaved stereo audio (48 kHz).
#pragma once
#include <algorithm>
#include <cmath>

class AudioEnhancer
{
	struct Biquad
	{
		float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
		float z1[2] = {0, 0}, z2[2] = {0, 0};
		float run(float x, int ch)
		{
			float y = b0 * x + z1[ch];
			z1[ch] = b1 * x - a1 * y + z2[ch];
			z2[ch] = b2 * x - a2 * y;
			return y;
		}
		void reset() { z1[0] = z1[1] = z2[0] = z2[1] = 0; }
		void set(float B0, float B1, float B2, float A0, float A1, float A2)
		{
			b0 = B0 / A0; b1 = B1 / A0; b2 = B2 / A0; a1 = A1 / A0; a2 = A2 / A0;
		}
		// RBJ cookbook shelves, slope 1. high == true gives a high shelf.
		void shelf(float freq, float db, bool high)
		{
			const float A = std::pow(10.0f, db / 40.0f);
			const float w = 2.0f * 3.14159265f * freq / 48000.0f;
			const float c = std::cos(w), k = 2.0f * std::sqrt(A) * std::sin(w) * 0.70710678f;
			const float s = high ? -1.0f : 1.0f;
			set(A * ((A + 1) - s * (A - 1) * c + k), s * 2 * A * ((A - 1) - s * (A + 1) * c),
				A * ((A + 1) - s * (A - 1) * c - k), (A + 1) + s * (A - 1) * c + k,
				-s * 2 * ((A - 1) + s * (A + 1) * c), (A + 1) + s * (A - 1) * c - k);
		}
		void highpass(float freq)
		{
			const float w = 2.0f * 3.14159265f * freq / 48000.0f;
			const float c = std::cos(w), al = std::sin(w) * 0.70710678f;
			set((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + al, -2 * c, 1 - al);
		}
	};

  public:
	AudioEnhancer()
	{
		m_rumble.highpass(30.0f);
		m_air.shelf(8000.0f, 3.0f, true);
	}

	void configure(int bassDb, bool studio)
	{
		if (bassDb != m_bassDb)
		{
			m_bassDb = bassDb;
			m_bass.shelf(110.0f, (float)bassDb, false);
		}
		m_studio = studio;
	}

	void reset()
	{
		m_bass.reset();
		m_rumble.reset();
		m_air.reset();
		m_env = 0;
	}

	// l and r are in 16 bit sample units.
	void process(float& l, float& r)
	{
		if (m_bassDb > 0)
		{
			l = m_bass.run(l, 0);
			r = m_bass.run(r, 1);
		}
		if (!m_studio)
			return;
		l = m_air.run(m_rumble.run(l, 0), 0);
		r = m_air.run(m_rumble.run(r, 1), 1);
		// Gentle 2.5:1 compressor, linked stereo, with make-up gain.
		const float peak = std::max(std::fabs(l), std::fabs(r));
		m_env += (peak > m_env ? 0.004f : 0.00012f) * (peak - m_env);
		const float threshold = 6000.0f;
		float gain = 1.4f;
		if (m_env > threshold)
			gain *= std::pow(m_env / threshold, -0.6f);
		l *= gain;
		r *= gain;
	}

  private:
	Biquad m_bass, m_rumble, m_air;
	float m_env = 0;
	int m_bassDb = 0;
	bool m_studio = false;
};
