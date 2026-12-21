// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// White-box disconnect tests exercising WaylandConnectionState::markClosed() on
// live ExtImageCopyCaptureSession, in-flight ExtImageCopyCaptureFrame, and ShmBuffer.

#include <PhosphorWayland/ExtForeignToplevelList.h>
#include <PhosphorWayland/ExtImageCaptureSource.h>
#include <PhosphorWayland/ExtImageCopyCapture.h>
#include <PhosphorWayland/ShmBuffer.h>

#include "FakeWaylandServer.h"
#include "ext-foreign-toplevel-list-v1-server-protocol.h"
#include "ext-image-capture-source-v1-server-protocol.h"
#include "ext-image-copy-capture-v1-server-protocol.h"
#include "waylandconnectionstate_internal.h"

#include <QColor>
#include <QImage>
#include <QSignalSpy>
#include <QSize>
#include <QStringList>
#include <QTest>

#include <wayland-client-protocol.h>
#include <wayland-client.h>
#include <wayland-server-protocol.h>
#include <wayland-server.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

using PhosphorWayland::ExtForeignToplevelList;
using PhosphorWayland::ExtImageCaptureSource;
using PhosphorWayland::ExtImageCaptureSourceManager;
using PhosphorWayland::ExtImageCopyCaptureFrame;
using PhosphorWayland::ExtImageCopyCaptureManager;
using PhosphorWayland::ExtImageCopyCaptureSession;
using PhosphorWayland::ShmBuffer;

namespace {

class DisconnectCompositor : public FakeWaylandServer
{
public:
    DisconnectCompositor()
    {
        wl_display_init_shm(display);
        toplevelListGlobal =
            wl_global_create(display, &ext_foreign_toplevel_list_v1_interface, 1, this, &bindToplevelList);
        toplevelSourceGlobal = wl_global_create(
            display, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1, this, &bindToplevelSourceMgr);
        captureManagerGlobal =
            wl_global_create(display, &ext_image_copy_capture_manager_v1_interface, 1, this, &bindCaptureMgr);
    }

    ~DisconnectCompositor()
    {
        shutdown();
        if (captureManagerGlobal) {
            wl_global_destroy(captureManagerGlobal);
        }
        if (toplevelSourceGlobal) {
            wl_global_destroy(toplevelSourceGlobal);
        }
        if (toplevelListGlobal) {
            wl_global_destroy(toplevelListGlobal);
        }
    }

    void sendToplevel(const char* id)
    {
        if (!toplevelListRes) {
            return;
        }
        wl_resource* hres = wl_resource_create(client, &ext_foreign_toplevel_handle_v1_interface, 1, 0);
        static constexpr struct ext_foreign_toplevel_handle_v1_interface kHandleImpl = {
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(hres, &kHandleImpl, this, nullptr);
        ext_foreign_toplevel_list_v1_send_toplevel(toplevelListRes, hres);
        ext_foreign_toplevel_handle_v1_send_identifier(hres, id);
        ext_foreign_toplevel_handle_v1_send_title(hres, "Doc");
        ext_foreign_toplevel_handle_v1_send_app_id(hres, "org.example.Doc");
        ext_foreign_toplevel_handle_v1_send_done(hres);
    }

    void sendConstraints(uint32_t w, uint32_t h)
    {
        if (!sessionRes) {
            return;
        }
        ext_image_copy_capture_session_v1_send_buffer_size(sessionRes, w, h);
        ext_image_copy_capture_session_v1_send_shm_format(sessionRes, WL_SHM_FORMAT_ARGB8888);
        ext_image_copy_capture_session_v1_send_done(sessionRes);
    }

    wl_global* toplevelListGlobal = nullptr;
    wl_global* toplevelSourceGlobal = nullptr;
    wl_global* captureManagerGlobal = nullptr;
    wl_resource* toplevelListRes = nullptr;
    wl_resource* sessionRes = nullptr;
    wl_resource* frameRes = nullptr;

private:
    static void bindToplevelList(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<DisconnectCompositor*>(data);
        wl_resource* res =
            wl_resource_create(wlClient, &ext_foreign_toplevel_list_v1_interface, static_cast<int>(version), id);
        static constexpr struct ext_foreign_toplevel_list_v1_interface kImpl = {
            .stop =
                [](wl_client*, wl_resource* r) {
                    ext_foreign_toplevel_list_v1_send_finished(r);
                },
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kImpl, self, [](wl_resource* r) {
            auto* comp = static_cast<DisconnectCompositor*>(wl_resource_get_user_data(r));
            if (comp && comp->toplevelListRes == r) {
                comp->toplevelListRes = nullptr;
            }
        });
        self->toplevelListRes = res;
    }

    static void bindToplevelSourceMgr(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        wl_resource* res = wl_resource_create(wlClient, &ext_foreign_toplevel_image_capture_source_manager_v1_interface,
                                              static_cast<int>(version), id);
        static constexpr struct ext_foreign_toplevel_image_capture_source_manager_v1_interface kImpl = {
            .create_source =
                [](wl_client* c, wl_resource*, uint32_t sourceId, wl_resource*) {
                    wl_resource* src = wl_resource_create(c, &ext_image_capture_source_v1_interface, 1, sourceId);
                    static constexpr struct ext_image_capture_source_v1_interface kSrcImpl = {
                        .destroy =
                            [](wl_client*, wl_resource* r) {
                                wl_resource_destroy(r);
                            },
                    };
                    wl_resource_set_implementation(src, &kSrcImpl, nullptr, nullptr);
                },
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kImpl, data, nullptr);
    }

    static void bindCaptureMgr(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<DisconnectCompositor*>(data);
        wl_resource* res =
            wl_resource_create(wlClient, &ext_image_copy_capture_manager_v1_interface, static_cast<int>(version), id);
        static constexpr struct ext_image_copy_capture_manager_v1_interface kImpl = {
            .create_session = &handleCreateSession,
            .create_pointer_cursor_session = [](wl_client*, wl_resource*, uint32_t, wl_resource*, wl_resource*) { },
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kImpl, self, nullptr);
    }

    static void handleCreateSession(wl_client* wlClient, wl_resource* mgrRes, uint32_t sessionId, wl_resource*,
                                    uint32_t)
    {
        auto* self = static_cast<DisconnectCompositor*>(wl_resource_get_user_data(mgrRes));
        wl_resource* res = wl_resource_create(wlClient, &ext_image_copy_capture_session_v1_interface, 1, sessionId);
        static constexpr struct ext_image_copy_capture_session_v1_interface kImpl = {
            .create_frame = &handleCreateFrame,
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kImpl, self, [](wl_resource* r) {
            auto* comp = static_cast<DisconnectCompositor*>(wl_resource_get_user_data(r));
            if (comp && comp->sessionRes == r) {
                comp->sessionRes = nullptr;
            }
        });
        self->sessionRes = res;
    }

    static void handleCreateFrame(wl_client* wlClient, wl_resource* sessRes, uint32_t frameId)
    {
        auto* self = static_cast<DisconnectCompositor*>(wl_resource_get_user_data(sessRes));
        wl_resource* res = wl_resource_create(wlClient, &ext_image_copy_capture_frame_v1_interface, 1, frameId);
        static constexpr struct ext_image_copy_capture_frame_v1_interface kImpl = {
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
            .attach_buffer = [](wl_client*, wl_resource*, wl_resource*) { },
            .damage_buffer = [](wl_client*, wl_resource*, int32_t, int32_t, int32_t, int32_t) { },
            .capture = [](wl_client*, wl_resource*) { },
        };
        wl_resource_set_implementation(res, &kImpl, self, [](wl_resource* r) {
            auto* comp = static_cast<DisconnectCompositor*>(wl_resource_get_user_data(r));
            if (comp && comp->frameRes == r) {
                comp->frameRes = nullptr;
            }
        });
        self->frameRes = res;
    }
};

} // namespace

class TestCaptureConnection : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void markClosedNotifiesFrameThenSessionAndPreservesShmReadback()
    {
        DisconnectCompositor comp;

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        comp.sendToplevel("id-disc");
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr.createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());

        comp.sendConstraints(4, 4);
        QVERIFY(comp.pump());

        ShmBuffer buf = session->createShmBuffer();
        QVERIFY(buf.isValid());
        auto* pixels = reinterpret_cast<uint32_t*>(buf.data());
        pixels[0] = 0xff336699u;

        auto frame = session->createFrame();
        QVERIFY(frame != nullptr);
        QVERIFY(frame->attachBuffer(buf));
        QVERIFY(frame->capture());
        QVERIFY(comp.pump());

        QStringList order;
        QSignalSpy frameFailSpy(frame.get(), &ExtImageCopyCaptureFrame::failed);
        QSignalSpy sessionStoppedChangedSpy(session.get(), &ExtImageCopyCaptureSession::stoppedChanged);
        QSignalSpy sessionStoppedSpy(session.get(), &ExtImageCopyCaptureSession::stopped);
        connect(frame.get(), &ExtImageCopyCaptureFrame::failed, frame.get(),
                [&](ExtImageCopyCaptureFrame::FailureReason) {
                    order.append(QStringLiteral("frame"));
                });
        connect(session.get(), &ExtImageCopyCaptureSession::stopped, session.get(), [&] {
            order.append(QStringLiteral("session"));
        });

        auto conn = PhosphorWayland::shmBufferConnection(buf);
        QVERIFY(conn != nullptr);
        conn->markClosed();

        // Child frame is notified before parent session.
        QCOMPARE(order, QStringList({QStringLiteral("frame"), QStringLiteral("session")}));
        QCOMPARE(frameFailSpy.count(), 1);
        QCOMPARE(
            frame->failureReason(),
            std::optional<ExtImageCopyCaptureFrame::FailureReason>(ExtImageCopyCaptureFrame::FailureReason::Stopped));
        QVERIFY(frame->isFinished());
        QVERIFY(!frame->isReady());
        QVERIFY(session->isStopped());
        QVERIFY(!session->hasActiveFrame());
        QCOMPARE(sessionStoppedChangedSpy.count(), 1);
        QCOMPARE(sessionStoppedSpy.count(), 1);

        // ShmBuffer is no longer valid for Wayland requests, yet already-captured pixels remain readable.
        QVERIFY(!buf.isValid());
        QCOMPARE(buf.rawBuffer(), nullptr);
        QVERIFY(buf.data() != nullptr);
        QCOMPARE(buf.copyToImage().pixel(0, 0), qRgba(0x33, 0x66, 0x99, 0xff));

        // Second markClosed() is idempotent.
        conn->markClosed();
        QCOMPARE(frameFailSpy.count(), 1);
        QCOMPARE(sessionStoppedSpy.count(), 1);
    }

    void reentrantDestructionDuringMarkClosedIsSafe()
    {
        DisconnectCompositor comp;

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        comp.sendToplevel("id-reent-close");
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr.createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());
        comp.sendConstraints(4, 4);
        QVERIFY(comp.pump());

        ShmBuffer buf = session->createShmBuffer();
        auto frame = session->createFrame();
        QVERIFY(frame != nullptr);
        QVERIFY(frame->attachBuffer(buf));
        QVERIFY(frame->capture());
        QVERIFY(comp.pump());

        bool destroyedBoth = false;
        connect(frame.get(), &ExtImageCopyCaptureFrame::failed, frame.get(),
                [&](ExtImageCopyCaptureFrame::FailureReason) {
                    destroyedBoth = true;
                    frame.reset();
                    session.reset();
                });

        auto conn = PhosphorWayland::shmBufferConnection(buf);
        QVERIFY(conn != nullptr);
        conn->markClosed();

        QVERIFY(destroyedBoth);
        QCOMPARE(frame.get(), nullptr);
        QCOMPARE(session.get(), nullptr);
    }

    void abandonConnectionClearsManagerStateBeforeCallbacksAndSurvivesManagerDelete()
    {
        DisconnectCompositor comp;

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        auto capMgr = std::make_unique<ExtImageCopyCaptureManager>(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());
        QVERIFY(capMgr->isAvailable());
        QVERIFY(capMgr->hasShm());

        comp.sendToplevel("id-abandon-mgr");
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr->createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());
        comp.sendConstraints(4, 4);
        QVERIFY(comp.pump());

        ShmBuffer buf = session->createShmBuffer();
        auto frame = session->createFrame();
        QVERIFY(frame != nullptr);
        QVERIFY(frame->attachBuffer(buf));
        QVERIFY(frame->capture());
        QVERIFY(comp.pump());

        bool availInFrameSlot = true;
        bool shmInFrameSlot = true;
        bool availInSessionSlot = true;
        bool shmInSessionSlot = true;
        bool sessionStoppedFired = false;

        connect(frame.get(), &ExtImageCopyCaptureFrame::failed, frame.get(),
                [&](ExtImageCopyCaptureFrame::FailureReason) {
                    availInFrameSlot = capMgr->isAvailable();
                    shmInFrameSlot = capMgr->hasShm();
                });
        connect(session.get(), &ExtImageCopyCaptureSession::stopped, session.get(), [&] {
            sessionStoppedFired = true;
            availInSessionSlot = capMgr->isAvailable();
            shmInSessionSlot = capMgr->hasShm();
        });

        QSignalSpy availSpy(capMgr.get(), &ExtImageCopyCaptureManager::availableChanged);
        PhosphorWayland::abandonCaptureManagerConnection(*capMgr, true);

        QVERIFY(!availInFrameSlot);
        QVERIFY(!shmInFrameSlot);
        QVERIFY(sessionStoppedFired);
        QVERIFY(!availInSessionSlot);
        QVERIFY(!shmInSessionSlot);
        QCOMPARE(availSpy.count(), 1);
        QCOMPARE(availSpy.at(0).at(0).toBool(), false);

        // Now verify deleting the manager inside frame->failed() during abandonConnection() does not UAF.
        auto capMgr2 = std::make_unique<ExtImageCopyCaptureManager>(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());
        QVERIFY(capMgr2->isAvailable());
        QVERIFY(capMgr2->hasShm());

        auto session2 = capMgr2->createSession(src);
        QVERIFY(session2 != nullptr);
        QVERIFY(comp.pump());
        comp.sendConstraints(4, 4);
        QVERIFY(comp.pump());

        ShmBuffer buf2 = session2->createShmBuffer();
        auto frame2 = session2->createFrame();
        QVERIFY(frame2 != nullptr);
        QVERIFY(frame2->attachBuffer(buf2));
        QVERIFY(frame2->capture());
        QVERIFY(comp.pump());

        bool deletedManagerInFrameSlot = false;
        bool availBeforeDelete = true;
        bool shmBeforeDelete = true;
        bool session2StoppedFired = false;

        connect(frame2.get(), &ExtImageCopyCaptureFrame::failed, frame2.get(),
                [&](ExtImageCopyCaptureFrame::FailureReason) {
                    availBeforeDelete = capMgr2->isAvailable();
                    shmBeforeDelete = capMgr2->hasShm();
                    deletedManagerInFrameSlot = true;
                    capMgr2.reset();
                });
        connect(session2.get(), &ExtImageCopyCaptureSession::stopped, session2.get(), [&] {
            session2StoppedFired = true;
        });

        PhosphorWayland::abandonCaptureManagerConnection(*capMgr2, true);

        QVERIFY(deletedManagerInFrameSlot);
        QVERIFY(!availBeforeDelete);
        QVERIFY(!shmBeforeDelete);
        QCOMPARE(capMgr2.get(), nullptr);
        QVERIFY(session2StoppedFired);
        QVERIFY(session2->isStopped());
    }
};

QTEST_MAIN(TestCaptureConnection)
#include "test_captureconnection.moc"
