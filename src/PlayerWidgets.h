// Seek bar and spectrum meter for the main window.
#pragma once

#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QSlider>
#include <QStyle>
#include <QTimer>
#include <algorithm>
#include <cmath>

#include "main.h"
#include "samples.h"

// Slider that jumps to the clicked position and follows the mouse.
class JumpSlider : public QSlider
{
  public:
	explicit JumpSlider(QWidget* parent) : QSlider(Qt::Horizontal, parent) {}

  protected:
	void mousePressEvent(QMouseEvent* e) override
	{
		setSliderDown(true);
		follow(e);
	}
	void mouseMoveEvent(QMouseEvent* e) override { follow(e); }
	void mouseReleaseEvent(QMouseEvent*) override { setSliderDown(false); }

  private:
	void follow(QMouseEvent* e)
	{
		setValue(QStyle::sliderValueFromPosition(minimum(), maximum(), e->x(), width()));
	}
};

class SeekBar : public QWidget
{
  public:
	explicit SeekBar(QWidget* parent) : QWidget(parent)
	{
		auto* row = new QHBoxLayout(this);
		row->setContentsMargins(0, 0, 0, 0);
		m_now = new QLabel("0:00", this);
		m_total = new QLabel("0:00", this);
		m_slider = new JumpSlider(this);
		m_slider->setRange(0, 0);
		row->addWidget(m_now);
		row->addWidget(m_slider, 1);
		row->addWidget(m_total);
		connect(m_slider, &QSlider::sliderReleased, this, [this]() {
			if (Sampler* s = sb_getSampler())
				s->seek(m_slider->value() / 10.0);
		});
		connect(m_slider, &QSlider::valueChanged, this, [this](int v) { m_now->setText(format(v / 10.0)); });
		auto* timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() { refresh(); });
		timer->start(200);
	}

  private:
	static QString format(double seconds)
	{
		const int s = (int)seconds;
		return QString("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
	}

	void refresh()
	{
		Sampler* s = sb_getSampler();
		if (!s || m_slider->isSliderDown())
			return;
		const double total = s->durationSeconds();
		m_slider->setEnabled(total > 0);
		m_total->setText(format(total));
		m_slider->setMaximum((int)(total * 10));
		m_slider->setValue((int)(std::min(s->positionSeconds(), total) * 10));
	}

	JumpSlider* m_slider;
	QLabel* m_now;
	QLabel* m_total;
};

// Animated equalizer bars that follow the sound being played.
class SpectrumWidget : public QWidget
{
  public:
	explicit SpectrumWidget(QWidget* parent) : QWidget(parent)
	{
		setMinimumSize(90, 24);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setFixedHeight(28);
		auto* timer = new QTimer(this);
		connect(timer, &QTimer::timeout, this, [this]() { refresh(); });
		timer->start(33);
	}

  protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		const double step = (double)width() / Bars;
		for (int i = 0; i < Bars; i++)
		{
			const int h = 2 + (int)(m_level[i] * (height() - 2));
			const QColor color = QColor::fromHsvF(0.52 + 0.27 * i / Bars, 0.85, 0.95);
			p.fillRect(QRectF(i * step + 1, height() - h, std::max(1.0, step - 2), h), color);
		}
	}

  private:
	static const int Bars = 24;

	void refresh()
	{
		float data[Sampler::ScopeSize];
		Sampler* s = sb_getSampler();
		const bool playing = s && s->copyScope(data);
		bool changed = false;
		for (int i = 0; i < Bars; i++)
		{
			float target = 0;
			if (playing)
			{
				// Goertzel filter, bars spaced logarithmically from 60 Hz to 12 kHz
				const double freq = 60.0 * std::pow(200.0, (double)i / (Bars - 1));
				const double coeff = 2.0 * std::cos(2.0 * 3.14159265 * freq / 48000.0);
				double q1 = 0, q2 = 0;
				for (int n = 0; n < Sampler::ScopeSize; n++)
				{
					const double window = 0.5 - 0.5 * std::cos(2.0 * 3.14159265 * n / (Sampler::ScopeSize - 1));
					const double q0 = coeff * q1 - q2 + data[n] * window;
					q2 = q1;
					q1 = q0;
				}
				const double amp = std::sqrt(std::max(0.0, q1 * q1 + q2 * q2 - coeff * q1 * q2)) /
								   (Sampler::ScopeSize / 4.0);
				const double db = 20.0 * std::log10(amp / 32768.0 + 1e-9);
				target = (float)std::min(1.0, std::max(0.0, (db + 55.0) / 45.0));
			}
			const float next = std::max(target, m_level[i] - 0.06f);
			changed = changed || next != m_level[i];
			m_level[i] = next;
		}
		if (changed)
			update();
	}

	float m_level[Bars] = {};
};
