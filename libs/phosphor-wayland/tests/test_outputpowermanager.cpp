// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// OutputPowerManager against an in-process libwayland server serving
// wl_output and zwlr_output_power_manager_v1 over a socket pair. Both ends
// run on the test thread, and pump() exchanges messages so every test drives
// real Wayland wire traffic without a compositor.

#include <PhosphorWayland/OutputPowerManager.h>

#include "wlr-output-power-management-unstable-v1-server-protocol.h"

#include <QList>
#include <QPair>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTest>

#include <wayland-client.h>
#include <wayland-server-protocol.h>
#include <wayland-server.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <poll.h>
#include <sys/socket.h>
#include <vector>

using PhosphorWayland::OutputPowerManager;

namespace {

class FakeCompositor
{
    Q_DISABLE_COPY_MOVE(FakeCompositor)

public:
    struct OutputSpec
    {
        FakeCompositor* compositor = nullptr;
        QString name;
        uint32_t version = 4;
        uint32_t initialMode = ZWLR_OUTPUT_POWER_V1_MODE_ON;
        bool deferName = false;
        wl_global* global = nullptr;
        wl_resource* outputRes = nullptr;
        wl_resource* powerRes = nullptr;
        bool failOnGet = false;
        bool failOnSetMode = false;
    };

    struct PowerBinding
    {
        FakeCompositor* compositor = nullptr;
        OutputSpec* spec = nullptr;
        wl_resource* resource = nullptr;
    };

    FakeCompositor()
    {
        display = wl_display_create();
        if (!display) {
            qFatal("wl_display_create failed");
        }
        int fds[2];
        if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) != 0) {
            qFatal("socketpair failed");
        }
        client = wl_client_create(display, fds[0]);
        if (!client) {
            qFatal("wl_client_create failed");
        }
        clientDisplay = wl_display_connect_to_fd(fds[1]);
        if (!clientDisplay) {
            qFatal("wl_display_connect_to_fd failed");
        }
    }

    ~FakeCompositor()
    {
        for (auto& spec : outputs) {
            if (spec->global) {
                wl_global_destroy(spec->global);
                spec->global = nullptr;
            }
        }
        if (managerGlobal) {
            wl_global_destroy(managerGlobal);
            managerGlobal = nullptr;
        }
        if (clientDisplay) {
            wl_display_disconnect(clientDisplay);
            clientDisplay = nullptr;
        }
        if (display) {
            wl_event_loop_dispatch(wl_display_get_event_loop(display), 0);
            wl_display_destroy(display);
            display = nullptr;
        }
    }

    void pump()
    {
        for (int round = 0; round < 8; ++round) {
            wl_display_flush(clientDisplay);
            wl_event_loop_dispatch(wl_display_get_event_loop(display), 0);
            wl_display_flush_clients(display);
            bool failed = false;
            while (wl_display_prepare_read(clientDisplay) != 0) {
                if (wl_display_dispatch_pending(clientDisplay) < 0) {
                    failed = true;
                    break;
                }
            }
            if (failed) {
                break;
            }
            pollfd fd{wl_display_get_fd(clientDisplay), POLLIN, 0};
            if (poll(&fd, 1, 0) > 0) {
                if (wl_display_read_events(clientDisplay) < 0) {
                    break;
                }
            } else {
                wl_display_cancel_read(clientDisplay);
            }
            if (wl_display_dispatch_pending(clientDisplay) < 0) {
                break;
            }
        }
        QCOMPARE(wl_display_get_error(clientDisplay), 0);
    }

    void advertiseManager()
    {
        managerGlobal =
            wl_global_create(display, &zwlr_output_power_manager_v1_interface, 1, this, &FakeCompositor::bindManager);
    }

    void withdrawManager()
    {
        if (managerGlobal) {
            wl_global_destroy(managerGlobal);
            managerGlobal = nullptr;
        }
    }

    OutputSpec* addOutput(const QString& name, uint32_t initialMode = ZWLR_OUTPUT_POWER_V1_MODE_ON,
                          uint32_t version = 4, bool deferName = false)
    {
        auto spec = std::make_unique<OutputSpec>();
        spec->compositor = this;
        spec->name = name;
        spec->version = version;
        spec->initialMode = initialMode;
        spec->deferName = deferName;
        spec->global = wl_global_create(display, &wl_output_interface, static_cast<int>(version), spec.get(),
                                        &FakeCompositor::bindOutput);
        OutputSpec* raw = spec.get();
        outputs.push_back(std::move(spec));
        return raw;
    }

    void sendDeferredOutputName(OutputSpec* spec)
    {
        if (spec && spec->outputRes && spec->version >= 4) {
            const QByteArray utf8 = spec->name.toUtf8();
            wl_output_send_name(spec->outputRes, utf8.constData());
            wl_output_send_done(spec->outputRes);
        }
    }

    void removeOutput(OutputSpec* spec)
    {
        if (spec && spec->global) {
            wl_global_destroy(spec->global);
            spec->global = nullptr;
        }
    }

    void sendMode(OutputSpec* spec, uint32_t mode)
    {
        if (spec && spec->powerRes) {
            zwlr_output_power_v1_send_mode(spec->powerRes, mode);
        }
    }

    void sendFailed(OutputSpec* spec)
    {
        if (spec && spec->powerRes) {
            zwlr_output_power_v1_send_failed(spec->powerRes);
        }
    }

    wl_display* display = nullptr;
    wl_client* client = nullptr;
    wl_display* clientDisplay = nullptr;
    wl_global* managerGlobal = nullptr;
    std::vector<std::unique_ptr<OutputSpec>> outputs;
    std::vector<std::unique_ptr<PowerBinding>> bindings;
    QList<QPair<QString, uint32_t>> setModeCalls;

    int managersBound = 0;
    int managersDestroyed = 0;
    int outputsBound = 0;
    int outputsDestroyed = 0;
    int powerHandlesCreated = 0;
    int powerHandlesDestroyed = 0;

private:
    static void bindOutput(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        auto* spec = static_cast<OutputSpec*>(data);
        auto* res = wl_resource_create(client, &wl_output_interface, static_cast<int>(version), id);
        static constexpr struct wl_output_interface kOutputImpl = {
            .release =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
        };
        wl_resource_set_implementation(res, &kOutputImpl, spec, [](wl_resource* resource) {
            auto* s = static_cast<OutputSpec*>(wl_resource_get_user_data(resource));
            if (s) {
                if (s->outputRes == resource) {
                    s->outputRes = nullptr;
                }
                ++s->compositor->outputsDestroyed;
            }
        });
        spec->outputRes = res;
        ++spec->compositor->outputsBound;

        wl_output_send_geometry(res, 0, 0, 500, 300, WL_OUTPUT_SUBPIXEL_UNKNOWN, "Example", "Virtual",
                                WL_OUTPUT_TRANSFORM_NORMAL);
        wl_output_send_mode(res, WL_OUTPUT_MODE_CURRENT, 1920, 1080, 60000);
        if (version >= 2) {
            wl_output_send_scale(res, 1);
        }
        if (version >= 4 && !spec->deferName) {
            const QByteArray utf8 = spec->name.toUtf8();
            wl_output_send_name(res, utf8.constData());
        }
        if (version >= 2 && !spec->deferName) {
            wl_output_send_done(res);
        }
    }

    static void bindManager(wl_client* client, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<FakeCompositor*>(data);
        auto* res = wl_resource_create(client, &zwlr_output_power_manager_v1_interface, static_cast<int>(version), id);
        static constexpr struct zwlr_output_power_manager_v1_interface kMgrImpl = {
            .get_output_power = &FakeCompositor::handleGetOutputPower,
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
        };
        wl_resource_set_implementation(res, &kMgrImpl, self, [](wl_resource* resource) {
            auto* comp = static_cast<FakeCompositor*>(wl_resource_get_user_data(resource));
            if (comp) {
                ++comp->managersDestroyed;
            }
        });
        ++self->managersBound;
    }

    static void handleGetOutputPower(wl_client* client, wl_resource* managerRes, uint32_t id, wl_resource* outputRes)
    {
        auto* self = static_cast<FakeCompositor*>(wl_resource_get_user_data(managerRes));
        auto* spec = static_cast<OutputSpec*>(wl_resource_get_user_data(outputRes));
        auto* powerRes =
            wl_resource_create(client, &zwlr_output_power_v1_interface, wl_resource_get_version(managerRes), id);

        auto binding = std::make_unique<PowerBinding>(PowerBinding{self, spec, powerRes});
        PowerBinding* raw = binding.get();
        self->bindings.push_back(std::move(binding));

        static constexpr struct zwlr_output_power_v1_interface kPowerImpl = {
            .set_mode = &FakeCompositor::handleSetMode,
            .destroy =
                [](wl_client*, wl_resource* resource) {
                    wl_resource_destroy(resource);
                },
        };
        wl_resource_set_implementation(powerRes, &kPowerImpl, raw, [](wl_resource* resource) {
            auto* b = static_cast<PowerBinding*>(wl_resource_get_user_data(resource));
            if (b) {
                if (b->spec && b->spec->powerRes == resource) {
                    b->spec->powerRes = nullptr;
                }
                ++b->compositor->powerHandlesDestroyed;
            }
        });
        ++self->powerHandlesCreated;

        if (!spec || spec->failOnGet) {
            zwlr_output_power_v1_send_failed(powerRes);
            return;
        }
        spec->powerRes = powerRes;
        zwlr_output_power_v1_send_mode(powerRes, spec->initialMode);
    }

    static void handleSetMode(wl_client*, wl_resource* resource, uint32_t mode)
    {
        auto* binding = static_cast<PowerBinding*>(wl_resource_get_user_data(resource));
        if (!binding || !binding->compositor || !binding->spec) {
            return;
        }
        binding->compositor->setModeCalls.append({binding->spec->name, mode});
        if (binding->spec->failOnSetMode) {
            zwlr_output_power_v1_send_failed(resource);
            return;
        }
        zwlr_output_power_v1_send_mode(resource, mode);
    }
};

} // namespace

class TestOutputPowerManager : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void unavailableWhenOffscreenOrNullDisplay()
    {
        OutputPowerManager offscreenMgr;
        QVERIFY(!offscreenMgr.isAvailable());
        QVERIFY(!offscreenMgr.property("available").toBool());
        QVERIFY(offscreenMgr.outputNames().isEmpty());
        QVERIFY(!offscreenMgr.mode(QStringLiteral("DP-1")).has_value());
        QVERIFY(!offscreenMgr.isOutputOn(QStringLiteral("DP-1")));
        QVERIFY(!offscreenMgr.setOutputPower(QStringLiteral("DP-1"), false));
        QVERIFY(!offscreenMgr.setAllOutputsPower(false));

        OutputPowerManager nullDisplayMgr(nullptr, nullptr);
        QVERIFY(!nullDisplayMgr.isAvailable());
        QVERIFY(nullDisplayMgr.outputNames().isEmpty());
        QVERIFY(!nullDisplayMgr.setAllOutputsPower(true));
    }

    void unavailableWhenGlobalAbsent()
    {
        FakeCompositor comp;
        comp.addOutput(QStringLiteral("DP-1"));

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        QSignalSpy availSpy(&mgr, &OutputPowerManager::availableChanged);
        comp.pump();

        QVERIFY(!mgr.isAvailable());
        QCOMPARE(availSpy.count(), 0);
        QVERIFY(mgr.outputNames().isEmpty());
        QVERIFY(!mgr.mode(QStringLiteral("DP-1")).has_value());
        QVERIFY(!mgr.setOutputPower(QStringLiteral("DP-1"), false));
        QVERIFY(!mgr.setAllOutputsPower(false));
        QCOMPARE(comp.managersBound, 0);
        QCOMPARE(comp.outputsBound, 1);
    }

    void bindAndReceiveInitialMode()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp1 = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);
        comp.addOutput(QStringLiteral("HDMI-A-1"), ZWLR_OUTPUT_POWER_V1_MODE_OFF);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        QSignalSpy availSpy(&mgr, &OutputPowerManager::availableChanged);
        QSignalSpy powerSpy(&mgr, &OutputPowerManager::outputPowerChanged);
        QSignalSpy outputsSpy(&mgr, &OutputPowerManager::outputsChanged);
        comp.pump();

        QVERIFY(mgr.isAvailable());
        QCOMPARE(availSpy.count(), 1);
        QCOMPARE(availSpy.at(0).at(0).toBool(), true);
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-1"), QStringLiteral("HDMI-A-1")}));
        QCOMPARE(mgr.mode(QStringLiteral("DP-1")),
                 std::optional<OutputPowerManager::Mode>(OutputPowerManager::Mode::On));
        QCOMPARE(mgr.mode(QStringLiteral("HDMI-A-1")),
                 std::optional<OutputPowerManager::Mode>(OutputPowerManager::Mode::Off));
        QVERIFY(mgr.isOutputOn(QStringLiteral("DP-1")));
        QVERIFY(!mgr.isOutputOn(QStringLiteral("HDMI-A-1")));
        QCOMPARE(powerSpy.count(), 2);
        QVERIFY(outputsSpy.count() >= 1);

        // Duplicate identical mode event must not re-emit outputPowerChanged.
        comp.sendMode(dp1, ZWLR_OUTPUT_POWER_V1_MODE_ON);
        comp.pump();
        QCOMPARE(powerSpy.count(), 2);
    }

    void setOutputPowerAndSetAllOutputsPower()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);
        comp.addOutput(QStringLiteral("HDMI-A-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();

        QSignalSpy powerSpy(&mgr, &OutputPowerManager::outputPowerChanged);

        // Unknown and empty screen names return false without sending anything.
        QVERIFY(!mgr.setOutputPower(QString(), false));
        QVERIFY(!mgr.setOutputPower(QStringLiteral("NO-SUCH-OUTPUT"), false));
        QVERIFY(comp.setModeCalls.isEmpty());

        // Single output off.
        QVERIFY(mgr.setOutputPower(QStringLiteral("DP-1"), false));
        comp.pump();
        QCOMPARE(comp.setModeCalls.size(), 1);
        QCOMPARE(comp.setModeCalls.at(0).first, QStringLiteral("DP-1"));
        QCOMPARE(comp.setModeCalls.at(0).second, uint32_t(ZWLR_OUTPUT_POWER_V1_MODE_OFF));
        QCOMPARE(mgr.mode(QStringLiteral("DP-1")),
                 std::optional<OutputPowerManager::Mode>(OutputPowerManager::Mode::Off));
        QVERIFY(!mgr.isOutputOn(QStringLiteral("DP-1")));
        QCOMPARE(powerSpy.count(), 1);
        QCOMPARE(powerSpy.at(0).at(0).toString(), QStringLiteral("DP-1"));
        QCOMPARE(powerSpy.at(0).at(1).toBool(), false);

        // All outputs off -> sends to both, only HDMI-A-1 transitions.
        comp.setModeCalls.clear();
        QVERIFY(mgr.setAllOutputsPower(false));
        comp.pump();
        QCOMPARE(comp.setModeCalls.size(), 2);
        QCOMPARE(mgr.mode(QStringLiteral("HDMI-A-1")),
                 std::optional<OutputPowerManager::Mode>(OutputPowerManager::Mode::Off));
        QCOMPARE(powerSpy.count(), 2);
        QCOMPARE(powerSpy.at(1).at(0).toString(), QStringLiteral("HDMI-A-1"));
        QCOMPARE(powerSpy.at(1).at(1).toBool(), false);

        // All outputs back on -> both transition.
        comp.setModeCalls.clear();
        QVERIFY(mgr.setAllOutputsPower(true));
        comp.pump();
        QCOMPARE(comp.setModeCalls.size(), 2);
        QVERIFY(mgr.isOutputOn(QStringLiteral("DP-1")));
        QVERIFY(mgr.isOutputOn(QStringLiteral("HDMI-A-1")));
        QCOMPARE(powerSpy.count(), 4);
    }

    void outputHotplugAddRemoveAndReplug()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp1 = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-1")}));

        QSignalSpy outputsSpy(&mgr, &OutputPowerManager::outputsChanged);
        QSignalSpy powerSpy(&mgr, &OutputPowerManager::outputPowerChanged);

        // Hot-add a second output.
        comp.addOutput(QStringLiteral("eDP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);
        comp.pump();
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-1"), QStringLiteral("eDP-1")}));
        QCOMPARE(powerSpy.count(), 1);
        QCOMPARE(powerSpy.at(0).at(0).toString(), QStringLiteral("eDP-1"));

        // Hot-remove DP-1.
        comp.removeOutput(dp1);
        comp.pump();
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("eDP-1")}));
        QVERIFY(!mgr.mode(QStringLiteral("DP-1")).has_value());
        QVERIFY(!mgr.setOutputPower(QStringLiteral("DP-1"), false));
        QCOMPARE(comp.powerHandlesDestroyed, 1);
        QCOMPARE(comp.outputsDestroyed, 1);
        QVERIFY(outputsSpy.count() >= 2);

        // Replug DP-1 as a new global.
        comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_OFF);
        comp.pump();
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("eDP-1"), QStringLiteral("DP-1")}));
        QCOMPARE(mgr.mode(QStringLiteral("DP-1")),
                 std::optional<OutputPowerManager::Mode>(OutputPowerManager::Mode::Off));
        QVERIFY(mgr.setOutputPower(QStringLiteral("DP-1"), true));
        comp.pump();
        QVERIFY(mgr.isOutputOn(QStringLiteral("DP-1")));
    }

    void failedEventCleansUpAndPreventsFurtherRequests()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp1 = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);
        comp.addOutput(QStringLiteral("HDMI-A-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();

        QSignalSpy failedSpy(&mgr, &OutputPowerManager::outputFailed);
        QSignalSpy outputsSpy(&mgr, &OutputPowerManager::outputsChanged);

        comp.sendFailed(dp1);
        comp.pump();

        QCOMPARE(failedSpy.count(), 1);
        QCOMPARE(failedSpy.at(0).at(0).toString(), QStringLiteral("DP-1"));
        QCOMPARE(outputsSpy.count(), 1);
        QCOMPARE(comp.powerHandlesDestroyed, 1);
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("HDMI-A-1")}));
        QVERIFY(!mgr.mode(QStringLiteral("DP-1")).has_value());
        QVERIFY(!mgr.isOutputOn(QStringLiteral("DP-1")));
        QVERIFY(!mgr.setOutputPower(QStringLiteral("DP-1"), false));

        // setAllOutputsPower skips the failed output and only targets HDMI-A-1.
        comp.setModeCalls.clear();
        QVERIFY(mgr.setAllOutputsPower(false));
        comp.pump();
        QCOMPARE(comp.setModeCalls.size(), 1);
        QCOMPARE(comp.setModeCalls.at(0).first, QStringLiteral("HDMI-A-1"));

        // Removing the failed output's wl_output global cleans up cleanly without double destroy.
        comp.removeOutput(dp1);
        comp.pump();
        QCOMPARE(comp.powerHandlesDestroyed, 1);
        QCOMPARE(comp.outputsDestroyed, 1);
    }

    void managerGlobalWithdrawAndReadvertise()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();
        QVERIFY(mgr.isAvailable());
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-1")}));

        QSignalSpy availSpy(&mgr, &OutputPowerManager::availableChanged);
        QSignalSpy outputsSpy(&mgr, &OutputPowerManager::outputsChanged);

        comp.withdrawManager();
        comp.pump();
        QVERIFY(!mgr.isAvailable());
        QCOMPARE(availSpy.count(), 1);
        QCOMPARE(availSpy.at(0).at(0).toBool(), false);
        QCOMPARE(outputsSpy.count(), 1);
        QVERIFY(mgr.outputNames().isEmpty());
        QVERIFY(!mgr.setOutputPower(QStringLiteral("DP-1"), false));
        QVERIFY(!mgr.setAllOutputsPower(false));
        QCOMPARE(comp.managersDestroyed, 1);
        QCOMPARE(comp.powerHandlesDestroyed, 1);

        // Re-advertise manager: re-acquires power handle for the existing output.
        comp.advertiseManager();
        comp.pump();
        QVERIFY(mgr.isAvailable());
        QCOMPARE(availSpy.count(), 2);
        QCOMPARE(availSpy.at(1).at(0).toBool(), true);
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-1")}));
        QVERIFY(mgr.isOutputOn(QStringLiteral("DP-1")));
        QVERIFY(mgr.setOutputPower(QStringLiteral("DP-1"), false));
        comp.pump();
        QVERIFY(!mgr.isOutputOn(QStringLiteral("DP-1")));
    }

    void modeBeforeOutputNameDefersSignalUntilNamed()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp2 = comp.addOutput(QStringLiteral("DP-2"), ZWLR_OUTPUT_POWER_V1_MODE_ON, 4, true);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        QSignalSpy powerSpy(&mgr, &OutputPowerManager::outputPowerChanged);
        QSignalSpy outputsSpy(&mgr, &OutputPowerManager::outputsChanged);
        comp.pump();

        // Mode arrived before name: no empty-name signal emitted.
        QCOMPARE(powerSpy.count(), 0);
        QCOMPARE(outputsSpy.count(), 0);
        QVERIFY(mgr.outputNames().isEmpty());

        // Deliver wl_output::name -> both outputsChanged and deferred outputPowerChanged fire.
        comp.sendDeferredOutputName(dp2);
        comp.pump();

        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-2")}));
        QCOMPARE(outputsSpy.count(), 1);
        QCOMPARE(powerSpy.count(), 1);
        QCOMPARE(powerSpy.at(0).at(0).toString(), QStringLiteral("DP-2"));
        QCOMPARE(powerSpy.at(0).at(1).toBool(), true);
        QVERIFY(mgr.isOutputOn(QStringLiteral("DP-2")));
    }

    void outputAddedBeforeManagerGlobal()
    {
        FakeCompositor comp;
        comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_OFF);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();
        QVERIFY(!mgr.isAvailable());
        QVERIFY(mgr.outputNames().isEmpty());

        QSignalSpy availSpy(&mgr, &OutputPowerManager::availableChanged);
        QSignalSpy outputsSpy(&mgr, &OutputPowerManager::outputsChanged);
        QSignalSpy powerSpy(&mgr, &OutputPowerManager::outputPowerChanged);

        comp.advertiseManager();
        comp.pump();

        QVERIFY(mgr.isAvailable());
        QCOMPARE(availSpy.count(), 1);
        QCOMPARE(outputsSpy.count(), 1);
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-1")}));
        QCOMPARE(powerSpy.count(), 1);
        QCOMPARE(powerSpy.at(0).at(0).toString(), QStringLiteral("DP-1"));
        QCOMPARE(powerSpy.at(0).at(1).toBool(), false);
    }

    void v3OutputUsesFallbackNameAndReleasesCleanly()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        comp.addOutput(QStringLiteral("ignored-on-v3"), ZWLR_OUTPUT_POWER_V1_MODE_ON, 3);

        {
            OutputPowerManager mgr(comp.clientDisplay, nullptr);
            comp.pump();

            QCOMPARE(mgr.outputNames().size(), 1);
            const QString fallbackName = mgr.outputNames().first();
            QVERIFY(fallbackName.startsWith(QStringLiteral("output-")));
            QVERIFY(mgr.isOutputOn(fallbackName));
            QVERIFY(mgr.setOutputPower(fallbackName, false));
            comp.pump();
            QVERIFY(!mgr.isOutputOn(fallbackName));
        }

        comp.pump();
        QCOMPARE(comp.powerHandlesDestroyed, comp.powerHandlesCreated);
        QCOMPARE(comp.outputsDestroyed, comp.outputsBound);
        QCOMPARE(comp.managersDestroyed, comp.managersBound);
    }

    void destructorCleansUpAllServerResources()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);
        comp.addOutput(QStringLiteral("HDMI-A-1"), ZWLR_OUTPUT_POWER_V1_MODE_OFF);

        {
            OutputPowerManager mgr(comp.clientDisplay, nullptr);
            comp.pump();
            QCOMPARE(comp.managersBound, 1);
            QCOMPARE(comp.outputsBound, 2);
            QCOMPARE(comp.powerHandlesCreated, 2);
        }

        comp.pump();
        QCOMPARE(comp.powerHandlesDestroyed, 2);
        QCOMPARE(comp.outputsDestroyed, 2);
        QCOMPARE(comp.managersDestroyed, 1);
    }

    void slotDestroyingManagerDuringSignalDoesNotCrash()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp1 = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);

        auto mgr = std::make_unique<OutputPowerManager>(comp.clientDisplay, nullptr);
        comp.pump();

        bool destroyedFromSlot = false;
        connect(mgr.get(), &OutputPowerManager::outputsChanged, mgr.get(), [&] {
            destroyedFromSlot = true;
            mgr.reset();
        });

        comp.sendFailed(dp1);
        comp.pump();

        QVERIFY(destroyedFromSlot);
        QCOMPARE(mgr.get(), nullptr);
        QCOMPARE(comp.powerHandlesDestroyed, 1);
        QCOMPARE(comp.outputsDestroyed, 1);
        QCOMPARE(comp.managersDestroyed, 1);
    }

    void v1AndV2OutputsTearDownWithoutWireError()
    {
        for (const uint32_t version : {1u, 2u}) {
            FakeCompositor comp;
            comp.advertiseManager();
            auto* out = comp.addOutput(QStringLiteral("ignored"), ZWLR_OUTPUT_POWER_V1_MODE_ON, version);

            {
                OutputPowerManager mgr(comp.clientDisplay, nullptr);
                comp.pump();

                QCOMPARE(mgr.outputNames().size(), 1);
                const QString fallbackName = mgr.outputNames().first();
                QVERIFY(fallbackName.startsWith(QStringLiteral("output-")));
                QVERIFY(mgr.isOutputOn(fallbackName));
                QVERIFY(mgr.setOutputPower(fallbackName, false));
                comp.pump();
                QVERIFY(!mgr.isOutputOn(fallbackName));

                // Removing the global tears down wl_output with wl_output_destroy (not release).
                comp.removeOutput(out);
                comp.pump();
                QVERIFY(mgr.outputNames().isEmpty());
                QCOMPARE(comp.powerHandlesDestroyed, comp.powerHandlesCreated);
            }

            comp.pump();
            QCOMPARE(comp.managersDestroyed, comp.managersBound);
            QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
        }
    }

    void failedOnGetBeforeOutputNameDefersFailedSignal()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp3 = comp.addOutput(QStringLiteral("DP-3"), ZWLR_OUTPUT_POWER_V1_MODE_ON, 4, true);
        dp3->failOnGet = true;

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        QSignalSpy failedSpy(&mgr, &OutputPowerManager::outputFailed);
        QSignalSpy outputsSpy(&mgr, &OutputPowerManager::outputsChanged);
        comp.pump();

        // Failed arrived before name: power proxy destroyed, signal deferred.
        QCOMPARE(comp.powerHandlesDestroyed, 1);
        QCOMPARE(failedSpy.count(), 0);
        QCOMPARE(outputsSpy.count(), 0);
        QVERIFY(mgr.outputNames().isEmpty());

        // Delivering wl_output::name flushes the deferred outputFailed signal without outputsChanged.
        comp.sendDeferredOutputName(dp3);
        comp.pump();

        QCOMPARE(failedSpy.count(), 1);
        QCOMPARE(failedSpy.at(0).at(0).toString(), QStringLiteral("DP-3"));
        QCOMPARE(outputsSpy.count(), 0);
        QVERIFY(mgr.outputNames().isEmpty());
        QVERIFY(!mgr.setOutputPower(QStringLiteral("DP-3"), true));
    }

    void failedOnSetModeCleansUpHandle()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp1 = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);
        dp1->failOnSetMode = true;

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();
        QVERIFY(mgr.isOutputOn(QStringLiteral("DP-1")));

        QSignalSpy failedSpy(&mgr, &OutputPowerManager::outputFailed);
        QSignalSpy outputsSpy(&mgr, &OutputPowerManager::outputsChanged);

        QVERIFY(mgr.setOutputPower(QStringLiteral("DP-1"), false));
        comp.pump();

        QCOMPARE(comp.powerHandlesDestroyed, 1);
        QCOMPARE(outputsSpy.count(), 1);
        QCOMPARE(failedSpy.count(), 1);
        QCOMPARE(failedSpy.at(0).at(0).toString(), QStringLiteral("DP-1"));
        QVERIFY(mgr.outputNames().isEmpty());
        QVERIFY(!mgr.mode(QStringLiteral("DP-1")).has_value());
        QVERIFY(!mgr.setOutputPower(QStringLiteral("DP-1"), true));
    }

    void duplicateOutputNamesHandledCleanly()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* first = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);
        auto* second = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_OFF);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();

        // outputNames() deduplicates. mode() prefers the newest live output.
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-1")}));
        QCOMPARE(mgr.mode(QStringLiteral("DP-1")),
                 std::optional<OutputPowerManager::Mode>(OutputPowerManager::Mode::Off));
        QVERIFY(!mgr.isOutputOn(QStringLiteral("DP-1")));

        // setOutputPower() sends set_mode to every matching live handle.
        comp.setModeCalls.clear();
        QVERIFY(mgr.setOutputPower(QStringLiteral("DP-1"), true));
        comp.pump();
        QCOMPARE(comp.setModeCalls.size(), 2);
        QCOMPARE(comp.setModeCalls.at(0), qMakePair(QStringLiteral("DP-1"), uint32_t(ZWLR_OUTPUT_POWER_V1_MODE_ON)));
        QCOMPARE(comp.setModeCalls.at(1), qMakePair(QStringLiteral("DP-1"), uint32_t(ZWLR_OUTPUT_POWER_V1_MODE_ON)));
        QVERIFY(mgr.isOutputOn(QStringLiteral("DP-1")));

        // Removing the older global leaves the newer one active.
        comp.removeOutput(first);
        comp.pump();
        QCOMPARE(mgr.outputNames(), QStringList({QStringLiteral("DP-1")}));
        QVERIFY(mgr.isOutputOn(QStringLiteral("DP-1")));

        comp.removeOutput(second);
        comp.pump();
        QVERIFY(mgr.outputNames().isEmpty());
    }

    void invalidWireModeIsIgnored()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp1 = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();

        QSignalSpy powerSpy(&mgr, &OutputPowerManager::outputPowerChanged);
        comp.sendMode(dp1, 99u);
        comp.pump();

        QCOMPARE(powerSpy.count(), 0);
        QCOMPARE(mgr.mode(QStringLiteral("DP-1")),
                 std::optional<OutputPowerManager::Mode>(OutputPowerManager::Mode::On));
    }

    void reentrantSetOutputPowerFromSignalSlot()
    {
        FakeCompositor comp;
        comp.advertiseManager();
        auto* dp1 = comp.addOutput(QStringLiteral("DP-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);
        comp.addOutput(QStringLiteral("HDMI-A-1"), ZWLR_OUTPUT_POWER_V1_MODE_ON);

        OutputPowerManager mgr(comp.clientDisplay, nullptr);
        comp.pump();

        bool reentered = false;
        bool reentrantSetOk = false;
        connect(&mgr, &OutputPowerManager::outputPowerChanged, &mgr, [&](const QString& screenName, bool on) {
            if (screenName == QStringLiteral("DP-1") && !on && !reentered) {
                reentered = true;
                reentrantSetOk = mgr.setOutputPower(QStringLiteral("HDMI-A-1"), false);
            }
        });

        comp.sendMode(dp1, ZWLR_OUTPUT_POWER_V1_MODE_OFF);
        comp.pump();

        QVERIFY(reentered);
        QVERIFY(reentrantSetOk);
        QVERIFY(!mgr.isOutputOn(QStringLiteral("DP-1")));
        QVERIFY(!mgr.isOutputOn(QStringLiteral("HDMI-A-1")));
    }
};

QTEST_MAIN(TestOutputPowerManager)
#include "test_outputpowermanager.moc"
