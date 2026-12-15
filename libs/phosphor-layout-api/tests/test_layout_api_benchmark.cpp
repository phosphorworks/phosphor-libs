// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later

#include <PhosphorLayoutApi/AspectRatioClass.h>
#include <PhosphorLayoutApi/CompositeLayoutSource.h>
#include <PhosphorLayoutApi/ILayoutSource.h>
#include <PhosphorLayoutApi/LayoutPreview.h>

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QLatin1String>
#include <QRectF>
#include <QString>
#include <QTest>
#include <QVector>

#include <array>
#include <cstddef>
#include <memory>
#include <utility>

using namespace PhosphorLayout;

namespace {

class StubLayoutSource : public ILayoutSource
{
    Q_OBJECT
public:
    explicit StubLayoutSource(QVector<LayoutPreview> previews, QObject* parent = nullptr)
        : ILayoutSource(parent)
        , m_previews(std::move(previews))
    {
    }

    QVector<LayoutPreview> availableLayouts() const override
    {
        return m_previews;
    }

    LayoutPreview previewAt(const QString& id, int, const QSize&) override
    {
        for (const LayoutPreview& p : m_previews) {
            if (p.id == id) {
                return p;
            }
        }
        return {};
    }

private:
    QVector<LayoutPreview> m_previews;
};

QVector<LayoutPreview> makePreviews(const QString& prefix, int count)
{
    QVector<LayoutPreview> list;
    list.reserve(count);
    for (int i = 0; i < count; ++i) {
        LayoutPreview p;
        p.id = prefix + QString::number(i);
        p.displayName = QStringLiteral("Layout %1").arg(i);
        p.description = QStringLiteral("Sample layout description %1").arg(i);
        p.zones = {QRectF(0.0, 0.0, 0.5, 1.0), QRectF(0.5, 0.0, 0.5, 1.0)};
        p.zoneNumbers = {1, 2};
        p.zoneCount = 2;
        list.append(std::move(p));
    }
    return list;
}

} // namespace

class TestLayoutApiBenchmark : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void composite_setSources_noop_8()
    {
        std::array<std::unique_ptr<StubLayoutSource>, 8> owned;
        QVector<ILayoutSource*> raw;
        raw.reserve(8);
        for (int i = 0; i < 8; ++i) {
            owned[static_cast<std::size_t>(i)] =
                std::make_unique<StubLayoutSource>(makePreviews(QStringLiteral("src%1_").arg(i), 2));
            raw.append(owned[static_cast<std::size_t>(i)].get());
        }
        CompositeLayoutSource composite;
        composite.setSources(raw);

        QBENCHMARK {
            composite.setSources(raw);
        }
        QCOMPARE(composite.availableLayouts().size(), 16);
    }

    void composite_addRemove_4sources()
    {
        std::array<std::unique_ptr<StubLayoutSource>, 4> owned;
        for (int i = 0; i < 4; ++i) {
            owned[static_cast<std::size_t>(i)] =
                std::make_unique<StubLayoutSource>(makePreviews(QStringLiteral("s%1_").arg(i), 2));
        }
        CompositeLayoutSource composite;
        QBENCHMARK {
            for (const auto& s : owned) {
                composite.addSource(s.get());
            }
            for (const auto& s : owned) {
                composite.removeSource(s.get());
            }
        }
        QVERIFY(composite.availableLayouts().isEmpty());
    }

    void composite_availableLayouts_singleSource32()
    {
        StubLayoutSource single(makePreviews(QStringLiteral("single_"), 32));
        CompositeLayoutSource composite;
        composite.addSource(&single);

        int count = 0;
        QBENCHMARK {
            const auto layouts = composite.availableLayouts();
            count = static_cast<int>(layouts.size());
        }
        QCOMPARE(count, 32);
    }

    void aspectRatio_fromJsonValue_64()
    {
        const QJsonObject parsed =
            QJsonDocument::fromJson(
                R"({"a":"standard","b":"ultrawide","c":"super-ultrawide","d":"portrait","e":"any","f":2,"g":"unknown","h":null})")
                .object();
        const std::array<QJsonValue, 8> values = {
            parsed.value(QLatin1String("a")), parsed.value(QLatin1String("b")), parsed.value(QLatin1String("c")),
            parsed.value(QLatin1String("d")), parsed.value(QLatin1String("e")), parsed.value(QLatin1String("f")),
            parsed.value(QLatin1String("g")), parsed.value(QLatin1String("h")),
        };
        int sum = 0;
        QBENCHMARK {
            int acc = 0;
            for (int r = 0; r < 8; ++r) {
                for (const QJsonValue& v : values) {
                    acc += static_cast<int>(ScreenClassification::fromJsonValue(v));
                }
            }
            sum = acc;
        }
        QCOMPARE(sum, 8 * (1 + 2 + 3 + 4 + 0 + 2 + 0 + 0));
    }
};

QTEST_GUILESS_MAIN(TestLayoutApiBenchmark)

#include "test_layout_api_benchmark.moc"
