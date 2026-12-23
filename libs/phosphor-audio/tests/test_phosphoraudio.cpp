// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorAudio/AudioDefaults.h>
#include <PhosphorAudio/IAudioSpectrumProvider.h>
#include <PhosphorAudio/PipeWireSpectrumProvider.h>

#include <QByteArray>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <limits>
#include <memory>

using PhosphorAudio::ChannelMode;
using PhosphorAudio::PipeWireSpectrumProvider;
using PhosphorAudio::SpectrumOptions;

namespace {

class ScopedEnvVar
{
public:
    ScopedEnvVar(const char* name, const QByteArray& value)
        : m_name(name)
        , m_hadOld(qEnvironmentVariableIsSet(name))
        , m_oldValue(qgetenv(name))
    {
        qputenv(m_name, value);
    }

    explicit ScopedEnvVar(const char* name)
        : m_name(name)
        , m_hadOld(qEnvironmentVariableIsSet(name))
        , m_oldValue(qgetenv(name))
    {
        qunsetenv(m_name);
    }

    ~ScopedEnvVar()
    {
        if (m_hadOld) {
            qputenv(m_name, m_oldValue);
        } else {
            qunsetenv(m_name);
        }
    }

private:
    const char* m_name;
    bool m_hadOld;
    QByteArray m_oldValue;
};

} // namespace

class TestPhosphorAudio : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void testDefaults()
    {
        QCOMPARE(PhosphorAudio::Defaults::MinBars, 16);
        QCOMPARE(PhosphorAudio::Defaults::MaxBars, 256);
        QVERIFY(PhosphorAudio::Defaults::MinBars % 2 == 0);
        QVERIFY(PhosphorAudio::Defaults::MaxBars % 2 == 0);
        // The cutoff ranges must stay disjoint so lower < higher holds for any
        // in-range pair.
        QVERIFY(PhosphorAudio::Defaults::MaxLowerCutoffHz < PhosphorAudio::Defaults::MinHigherCutoffHz);
    }

    void testExtraSmoothingFromPercent()
    {
        QCOMPARE(PhosphorAudio::extraSmoothingFromPercent(0), 0.0);
        QCOMPARE(PhosphorAudio::extraSmoothingFromPercent(50), 0.5);
        QCOMPARE(PhosphorAudio::extraSmoothingFromPercent(95), 0.95);
    }

    void testChannelModeStrings()
    {
        using PhosphorAudio::channelModeFromString;
        using PhosphorAudio::channelModeToString;
        const auto modes = {ChannelMode::Stereo, ChannelMode::MonoAverage, ChannelMode::MonoLeft,
                            ChannelMode::MonoRight};
        for (const ChannelMode mode : modes) {
            QCOMPARE(channelModeFromString(channelModeToString(mode)), mode);
        }
        QCOMPARE(channelModeFromString(QStringLiteral("garbage")), ChannelMode::Stereo);
    }

    void testProviderConstruction()
    {
        PipeWireSpectrumProvider provider;
        QVERIFY(!provider.isRunning());
        const SpectrumOptions opts = provider.options();
        QCOMPARE(opts.barCount, PhosphorAudio::Defaults::DefaultBarCount);
        QCOMPARE(opts.framerate, PhosphorAudio::Defaults::DefaultFramerate);
        QCOMPARE(opts.autosens, PhosphorAudio::Defaults::DefaultAutosens);
        QCOMPARE(opts.sensitivity, PhosphorAudio::Defaults::DefaultSensitivity);
        QCOMPARE(opts.noiseReduction, PhosphorAudio::Defaults::DefaultNoiseReduction);
        QCOMPARE(opts.lowerCutoffHz, PhosphorAudio::Defaults::DefaultLowerCutoffHz);
        QCOMPARE(opts.higherCutoffHz, PhosphorAudio::Defaults::DefaultHigherCutoffHz);
        QCOMPARE(opts.channelMode, ChannelMode::Stereo);
        QVERIFY(!opts.monstercat);
        QVERIFY(!opts.waves);
        QVERIFY(!opts.reverse);
        QCOMPARE(opts.extraSmoothing, PhosphorAudio::Defaults::DefaultExtraSmoothing);
        QCOMPARE(opts.inputSource, QStringLiteral("auto"));
        QVERIFY(provider.spectrum().isEmpty());
        QVERIFY(provider.spectrumSpan().empty());
    }

    void testBarCountClamping()
    {
        PipeWireSpectrumProvider provider;
        SpectrumOptions opts = provider.options();

        opts.barCount = 8;
        provider.setOptions(opts);
        QCOMPARE(provider.options().barCount, PhosphorAudio::Defaults::MinBars);

        opts.barCount = 512;
        provider.setOptions(opts);
        QCOMPARE(provider.options().barCount, PhosphorAudio::Defaults::MaxBars);

        opts.barCount = std::numeric_limits<int>::max();
        provider.setOptions(opts);
        QCOMPARE(provider.options().barCount, PhosphorAudio::Defaults::MaxBars);

        opts.barCount = 33;
        provider.setOptions(opts);
        QCOMPARE(provider.options().barCount, 34);
    }

    void testFramerateClamping()
    {
        PipeWireSpectrumProvider provider;
        SpectrumOptions opts = provider.options();

        opts.framerate = 10;
        provider.setOptions(opts);
        QCOMPARE(provider.options().framerate, PhosphorAudio::Defaults::MinFramerate);

        opts.framerate = 200;
        provider.setOptions(opts);
        QCOMPARE(provider.options().framerate, PhosphorAudio::Defaults::MaxFramerate);

        opts.framerate = 90;
        provider.setOptions(opts);
        QCOMPARE(provider.options().framerate, 90);
    }

    void testAnalysisRangeClamping()
    {
        PipeWireSpectrumProvider provider;
        SpectrumOptions opts = provider.options();
        opts.sensitivity = 5000;
        opts.noiseReduction = -3;
        opts.lowerCutoffHz = 1;
        opts.higherCutoffHz = 96000;
        opts.extraSmoothing = 2.0;
        provider.setOptions(opts);

        const SpectrumOptions applied = provider.options();
        QCOMPARE(applied.sensitivity, PhosphorAudio::Defaults::MaxSensitivity);
        QCOMPARE(applied.noiseReduction, PhosphorAudio::Defaults::MinNoiseReduction);
        QCOMPARE(applied.lowerCutoffHz, PhosphorAudio::Defaults::MinLowerCutoffHz);
        QCOMPARE(applied.higherCutoffHz, PhosphorAudio::Defaults::MaxHigherCutoffHz);
        QCOMPARE(applied.extraSmoothing, PhosphorAudio::Defaults::MaxExtraSmoothing);
        QVERIFY(applied.lowerCutoffHz < applied.higherCutoffHz);

        // Non-finite extraSmoothing falls back to the canonical default so
        // SpectrumOptions::operator== stays reflexive.
        SpectrumOptions nanOpts;
        nanOpts.extraSmoothing = std::numeric_limits<double>::quiet_NaN();
        const SpectrumOptions normalizedNan = PipeWireSpectrumProvider::normalizedOptions(nanOpts);
        QCOMPARE(normalizedNan.extraSmoothing, PhosphorAudio::Defaults::DefaultExtraSmoothing);
        QVERIFY(normalizedNan == normalizedNan);

        SpectrumOptions infOpts;
        infOpts.extraSmoothing = std::numeric_limits<double>::infinity();
        const SpectrumOptions normalizedInf = PipeWireSpectrumProvider::normalizedOptions(infOpts);
        QCOMPARE(normalizedInf.extraSmoothing, PhosphorAudio::Defaults::DefaultExtraSmoothing);
        QVERIFY(normalizedInf == normalizedInf);
    }

    void testInputSourceSanitization()
    {
        SpectrumOptions opts;
        opts.inputSource = QStringLiteral("  alsa_output.pci\n\t\r.analog-stereo  ");
        const SpectrumOptions normalized = PipeWireSpectrumProvider::normalizedOptions(opts);
        QVERIFY(!normalized.inputSource.contains(QLatin1Char('\n')));
        QVERIFY(!normalized.inputSource.contains(QLatin1Char('\r')));
        QVERIFY(!normalized.inputSource.contains(QLatin1Char('\t')));
        QCOMPARE(normalized.inputSource, QStringLiteral("alsa_output.pci.analog-stereo"));

        SpectrumOptions blank;
        blank.inputSource = QStringLiteral("   \n\t  ");
        QCOMPARE(PipeWireSpectrumProvider::normalizedOptions(blank).inputSource, QStringLiteral("auto"));
    }

    void testInterfacePolymorphism()
    {
        PipeWireSpectrumProvider concrete;
        PhosphorAudio::IAudioSpectrumProvider* iface = &concrete;
        QVERIFY(!iface->isRunning());
        QCOMPARE(iface->options().barCount, PhosphorAudio::Defaults::DefaultBarCount);

        SpectrumOptions opts = iface->options();
        opts.channelMode = ChannelMode::MonoAverage;
        opts.monstercat = true;
        iface->setOptions(opts);
        QCOMPARE(iface->options().channelMode, ChannelMode::MonoAverage);
        QVERIFY(iface->options().monstercat);
    }

    void testGracefulDegradationWithoutPipeWire()
    {
        QTemporaryDir emptyRuntimeDir;
        QVERIFY(emptyRuntimeDir.isValid());
        const ScopedEnvVar clearRemote("PIPEWIRE_REMOTE");
        const ScopedEnvVar clearPwRuntime("PIPEWIRE_RUNTIME_DIR");
        const ScopedEnvVar setXdgRuntime("XDG_RUNTIME_DIR", emptyRuntimeDir.path().toLocal8Bit());

        PipeWireSpectrumProvider provider;
        QVERIFY(!provider.isAvailable());
        QVERIFY(!provider.isRunning());

        QSignalSpy errorSpy(&provider, &PhosphorAudio::IAudioSpectrumProvider::errorOccurred);
        QSignalSpy runningSpy(&provider, &PhosphorAudio::IAudioSpectrumProvider::runningChanged);

        // Rapid start/stop cycles without a PipeWire daemon must never hang,
        // crash, or enter the running state.
        for (int i = 0; i < 5; ++i) {
            provider.start();
            QVERIFY(!provider.isRunning());
            provider.stop();
            QVERIFY(!provider.isRunning());
        }

        QCOMPARE(errorSpy.count(), 5);
        QCOMPARE(runningSpy.count(), 0);
        QVERIFY(provider.spectrum().isEmpty());
        QVERIFY(provider.spectrumSpan().empty());

        // Destroy right after a failed start while options change.
        auto transient = std::make_unique<PipeWireSpectrumProvider>();
        SpectrumOptions opts = transient->options();
        opts.inputSource = QStringLiteral("nonexistent.sink");
        transient->setOptions(opts);
        transient->start();
        QVERIFY(!transient->isRunning());
        transient.reset();
    }
};

QTEST_MAIN(TestPhosphorAudio)

#include "test_phosphoraudio.moc"
