// Bass boost and "studio" processing for interleaved stereo audio (48 kHz).
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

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
		m_air.shelf(4500.0f, 6.0f, true);
		m_mud.shelf(350.0f, -3.0f, false);
	}

	void configure(int bassDb, bool studio, int echo)
	{
		if (echo != m_echo)
		{
			if (m_echo == 0)
				std::fill(m_delay.begin(), m_delay.end(), 0.0f);
			m_echo = echo;
		}
		if (bassDb != m_bassDb)
		{
			m_bassDb = bassDb;
			// slider 0..12 gives up to +18 dB
			m_bass.shelf(140.0f, 1.5f * bassDb, false);
			// a little less overall level leaves room for the bass
			m_trim = std::pow(10.0f, -0.25f * bassDb / 20.0f);
		}
		m_studio = studio;
	}

	void reset()
	{
		m_bass.reset();
		m_rumble.reset();
		m_air.reset();
		m_mud.reset();
		m_limit = 0;
		m_env = 0;
		std::fill(m_delay.begin(), m_delay.end(), 0.0f);
	}

	// l and r are in 16 bit sample units. Call this after the volume limiter,
	// otherwise the limiter takes the added level away again.
	void process(float& l, float& r)
	{
		if (m_bassDb == 0 && !m_studio && m_echo == 0)
			return;
		if (m_bassDb > 0)
		{
			l = m_bass.run(l, 0) * m_trim;
			r = m_bass.run(r, 1) * m_trim;
		}
		if (m_studio)
		{
			l = m_air.run(m_mud.run(m_rumble.run(l, 0), 0), 0);
			r = m_air.run(m_mud.run(m_rumble.run(r, 1), 1), 1);
			// wider stereo image
			const float mid = 0.5f * (l + r), side = 0.75f * (l - r);
			l = mid + side;
			r = mid - side;
			// 2.5:1 compressor, linked stereo, with make-up gain
			const float level = std::max(std::fabs(l), std::fabs(r));
			m_env += (level > m_env ? 0.004f : 0.00012f) * (level - m_env);
			float gain = 1.6f;
			if (m_env > 6000.0f)
				gain *= std::pow(m_env / 6000.0f, -0.6f);
			l *= gain;
			r *= gain;
		}
		if (m_echo > 0)
		{
			// repeats every 250 ms; level 1..10 sets volume and number of repeats
			const float wet = 0.06f * m_echo, feedback = 0.2f + 0.035f * m_echo;
			const float dl = m_delay[m_pos], dr = m_delay[m_pos + 1];
			m_delay[m_pos] = l + dl * feedback;
			m_delay[m_pos + 1] = r + dr * feedback;
			m_pos = (m_pos + 2) % m_delay.size();
			l += dl * wet;
			r += dr * wet;
		}
		// Peak limiter near full scale so the result never clips
		const float peak = std::max(std::fabs(l), std::fabs(r));
		m_limit = std::max(peak, m_limit * 0.9995f);
		if (m_limit > 31000.0f)
		{
			l *= 31000.0f / m_limit;
			r *= 31000.0f / m_limit;
		}
	}

  private:
	Biquad m_bass, m_rumble, m_air, m_mud;
	float m_trim = 1, m_limit = 0;
	float m_env = 0;
	int m_bassDb = 0;
	int m_echo = 0;
	std::vector<float> m_delay = std::vector<float>(2 * 12000, 0.0f);
	size_t m_pos = 0;
	bool m_studio = false;
};
