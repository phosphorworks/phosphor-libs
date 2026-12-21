// SPDX-FileCopyrightText: 2026 Phosphor Works Team
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// End-to-end protocol tests for ExtImageCaptureSource, ShmBuffer, and
// ExtImageCopyCapture against an in-process libwayland server over a socket pair.

#include <PhosphorWayland/ExtForeignToplevelList.h>
#include <PhosphorWayland/ExtImageCaptureSource.h>
#include <PhosphorWayland/ExtImageCopyCapture.h>
#include <PhosphorWayland/ShmBuffer.h>

#include "FakeWaylandServer.h"
#include "ext-foreign-toplevel-list-v1-server-protocol.h"
#include "ext-image-capture-source-v1-server-protocol.h"
#include "ext-image-copy-capture-v1-server-protocol.h"

#include <QColor>
#include <QImage>
#include <QList>
#include <QPair>
#include <QRect>
#include <QSignalSpy>
#include <QSize>
#include <QTest>

#include <wayland-client-protocol.h>
#include <wayland-client.h>
#include <wayland-server-protocol.h>
#include <wayland-server.h>

#include <sys/sysmacros.h>
#include <sys/types.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

using PhosphorWayland::ExtForeignToplevelHandle;
using PhosphorWayland::ExtForeignToplevelList;
using PhosphorWayland::ExtImageCaptureSource;
using PhosphorWayland::ExtImageCaptureSourceManager;
using PhosphorWayland::ExtImageCopyCaptureFrame;
using PhosphorWayland::ExtImageCopyCaptureManager;
using PhosphorWayland::ExtImageCopyCaptureSession;
using PhosphorWayland::ShmBuffer;

namespace {

constexpr uint32_t kDrmFormatXrgb8888 = 0x34325258u; // 'XR24'
constexpr uint32_t kDrmFormatArgb8888 = 0x34325241u; // 'AR24'
constexpr uint64_t kDrmModLinear = 0u;
constexpr uint64_t kDrmModInvalid = 0x00ffffffffffffffULL;

class FakeCaptureCompositor : public FakeWaylandServer
{
public:
    struct SourceRecord
    {
        FakeCaptureCompositor* comp = nullptr;
        wl_resource* resource = nullptr;
        bool isOutput = false;
        wl_resource* targetRes = nullptr;
    };

    struct SessionRecord
    {
        FakeCaptureCompositor* comp = nullptr;
        wl_resource* resource = nullptr;
        wl_resource* sourceRes = nullptr;
        uint32_t options = 0;
        wl_resource* activeFrame = nullptr;
    };

    struct FrameRecord
    {
        FakeCaptureCompositor* comp = nullptr;
        SessionRecord* session = nullptr;
        wl_resource* resource = nullptr;
        wl_resource* attachedBuffer = nullptr;
        QList<QRect> clientDamage;
        bool captured = false;
    };

    FakeCaptureCompositor()
    {
        wl_display_init_shm(display);
        wl_display_add_shm_format(display, WL_SHM_FORMAT_ABGR8888);
        wl_display_add_shm_format(display, WL_SHM_FORMAT_XBGR8888);
        wl_display_add_shm_format(display, WL_SHM_FORMAT_RGB565);
        wl_display_add_shm_format(display, WL_SHM_FORMAT_BGR888);
    }

    ~FakeCaptureCompositor()
    {
        shutdown();
        withdrawAllGlobals();
    }

    void advertiseAllGlobals()
    {
        advertiseOutputGlobal();
        advertiseToplevelListGlobal();
        advertiseOutputSourceGlobal();
        advertiseToplevelSourceGlobal();
        advertiseCaptureManagerGlobal();
    }

    void advertiseOutputGlobal()
    {
        if (!outputGlobal) {
            outputGlobal = wl_global_create(display, &wl_output_interface, 4, this, &FakeCaptureCompositor::bindOutput);
        }
    }

    void advertiseToplevelListGlobal()
    {
        if (!toplevelListGlobal) {
            toplevelListGlobal = wl_global_create(display, &ext_foreign_toplevel_list_v1_interface, 1, this,
                                                  &FakeCaptureCompositor::bindToplevelList);
        }
    }

    wl_global* advertiseOutputSourceGlobal()
    {
        wl_global* g = wl_global_create(display, &ext_output_image_capture_source_manager_v1_interface, 1, this,
                                        &FakeCaptureCompositor::bindOutputSourceMgr);
        outputSourceGlobals.push_back(g);
        return g;
    }

    void withdrawOutputSourceGlobal(wl_global* g)
    {
        if (std::erase(outputSourceGlobals, g) > 0) {
            wl_global_destroy(g);
        }
    }

    void withdrawAllOutputSourceGlobals()
    {
        for (wl_global* g : std::exchange(outputSourceGlobals, {})) {
            wl_global_destroy(g);
        }
    }

    wl_global* advertiseToplevelSourceGlobal()
    {
        wl_global* g = wl_global_create(display, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1,
                                        this, &FakeCaptureCompositor::bindToplevelSourceMgr);
        toplevelSourceGlobals.push_back(g);
        return g;
    }

    void withdrawToplevelSourceGlobal(wl_global* g)
    {
        if (std::erase(toplevelSourceGlobals, g) > 0) {
            wl_global_destroy(g);
        }
    }

    void withdrawAllToplevelSourceGlobals()
    {
        for (wl_global* g : std::exchange(toplevelSourceGlobals, {})) {
            wl_global_destroy(g);
        }
    }

    wl_global* advertiseCaptureManagerGlobal()
    {
        wl_global* g = wl_global_create(display, &ext_image_copy_capture_manager_v1_interface, 1, this,
                                        &FakeCaptureCompositor::bindCaptureMgr);
        captureManagerGlobals.push_back(g);
        return g;
    }

    void withdrawCaptureManagerGlobal(wl_global* g)
    {
        if (std::erase(captureManagerGlobals, g) > 0) {
            wl_global_destroy(g);
        }
    }

    void withdrawAllCaptureManagerGlobals()
    {
        for (wl_global* g : std::exchange(captureManagerGlobals, {})) {
            wl_global_destroy(g);
        }
    }

    void withdrawAllGlobals()
    {
        withdrawAllCaptureManagerGlobals();
        withdrawAllToplevelSourceGlobals();
        withdrawAllOutputSourceGlobals();
        if (toplevelListGlobal) {
            wl_global_destroy(toplevelListGlobal);
            toplevelListGlobal = nullptr;
        }
        if (outputGlobal) {
            wl_global_destroy(outputGlobal);
            outputGlobal = nullptr;
        }
    }

    wl_resource* sendToplevel(const char* id, const char* title, const char* appId)
    {
        if (!toplevelListRes) {
            return nullptr;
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
        ext_foreign_toplevel_handle_v1_send_title(hres, title);
        ext_foreign_toplevel_handle_v1_send_app_id(hres, appId);
        ext_foreign_toplevel_handle_v1_send_done(hres);
        return hres;
    }

    void sendSessionConstraints(SessionRecord* session, uint32_t width, uint32_t height,
                                const QList<uint32_t>& shmFormats, std::optional<dev_t> dmabufDev = std::nullopt,
                                const QList<QPair<uint32_t, QList<uint64_t>>>& dmabufFormats = {})
    {
        if (!session || !session->resource) {
            return;
        }
        ext_image_copy_capture_session_v1_send_buffer_size(session->resource, width, height);
        for (const uint32_t fmt : shmFormats) {
            ext_image_copy_capture_session_v1_send_shm_format(session->resource, fmt);
        }
        if (dmabufDev.has_value()) {
            wl_array arr;
            wl_array_init(&arr);
            void* dst = wl_array_add(&arr, sizeof(dev_t));
            std::memcpy(dst, &(*dmabufDev), sizeof(dev_t));
            ext_image_copy_capture_session_v1_send_dmabuf_device(session->resource, &arr);
            wl_array_release(&arr);
        }
        for (const auto& entry : dmabufFormats) {
            wl_array arr;
            wl_array_init(&arr);
            for (const uint64_t mod : entry.second) {
                void* dst = wl_array_add(&arr, sizeof(uint64_t));
                std::memcpy(dst, &mod, sizeof(uint64_t));
            }
            ext_image_copy_capture_session_v1_send_dmabuf_format(session->resource, entry.first, &arr);
            wl_array_release(&arr);
        }
        ext_image_copy_capture_session_v1_send_done(session->resource);
    }

    void fillShmBufferAndReady(FrameRecord* frame, uint32_t argbPixel, uint32_t transform,
                               const QList<QRect>& damageRects, uint64_t tvSec, uint32_t tvNsec)
    {
        if (!frame || !frame->resource) {
            return;
        }
        if (frame->attachedBuffer) {
            if (wl_shm_buffer* shmBuf = wl_shm_buffer_get(frame->attachedBuffer)) {
                wl_shm_buffer_begin_access(shmBuf);
                const int32_t w = wl_shm_buffer_get_width(shmBuf);
                const int32_t h = wl_shm_buffer_get_height(shmBuf);
                const int32_t stride = wl_shm_buffer_get_stride(shmBuf);
                auto* base = static_cast<uint8_t*>(wl_shm_buffer_get_data(shmBuf));
                for (int32_t y = 0; y < h; ++y) {
                    auto* row = reinterpret_cast<uint32_t*>(base + static_cast<std::size_t>(y) * stride);
                    for (int32_t x = 0; x < w; ++x) {
                        row[x] = argbPixel;
                    }
                }
                wl_shm_buffer_end_access(shmBuf);
            }
        }
        ext_image_copy_capture_frame_v1_send_transform(frame->resource, transform);
        for (const QRect& r : damageRects) {
            ext_image_copy_capture_frame_v1_send_damage(frame->resource, r.x(), r.y(), r.width(), r.height());
        }
        ext_image_copy_capture_frame_v1_send_presentation_time(frame->resource, static_cast<uint32_t>(tvSec >> 32),
                                                               static_cast<uint32_t>(tvSec & 0xffffffffu), tvNsec);
        ext_image_copy_capture_frame_v1_send_ready(frame->resource);
    }

    void failFrame(FrameRecord* frame, uint32_t reason)
    {
        if (frame && frame->resource) {
            ext_image_copy_capture_frame_v1_send_failed(frame->resource, reason);
        }
    }

    void stopSession(SessionRecord* session)
    {
        if (session && session->resource) {
            ext_image_copy_capture_session_v1_send_stopped(session->resource);
        }
    }

    wl_global* outputGlobal = nullptr;
    wl_global* toplevelListGlobal = nullptr;
    std::vector<wl_global*> outputSourceGlobals;
    std::vector<wl_global*> toplevelSourceGlobals;
    std::vector<wl_global*> captureManagerGlobals;
    wl_resource* toplevelListRes = nullptr;

    std::vector<std::unique_ptr<SourceRecord>> sources;
    std::vector<std::unique_ptr<SessionRecord>> sessions;
    std::vector<std::unique_ptr<FrameRecord>> frames;

    int outputManagersBound = 0;
    int toplevelManagersBound = 0;
    int captureManagersBound = 0;
    int sourcesCreated = 0;
    int sourcesDestroyed = 0;
    int sessionsCreated = 0;
    int sessionsDestroyed = 0;
    int framesCreated = 0;
    int framesDestroyed = 0;
    int captureRequests = 0;

private:
    static void bindOutput(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        wl_resource* res = wl_resource_create(wlClient, &wl_output_interface, static_cast<int>(version), id);
        static constexpr struct wl_output_interface kOutputImpl = {
            .release =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kOutputImpl, data, nullptr);
        wl_output_send_name(res, "DP-1");
        wl_output_send_done(res);
    }

    static void bindToplevelList(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<FakeCaptureCompositor*>(data);
        wl_resource* res =
            wl_resource_create(wlClient, &ext_foreign_toplevel_list_v1_interface, static_cast<int>(version), id);
        static constexpr struct ext_foreign_toplevel_list_v1_interface kListImpl = {
            .stop =
                [](wl_client*, wl_resource* r) {
                    ext_foreign_toplevel_list_v1_send_finished(r);
                },
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kListImpl, self, [](wl_resource* r) {
            auto* comp = static_cast<FakeCaptureCompositor*>(wl_resource_get_user_data(r));
            if (comp && comp->toplevelListRes == r) {
                comp->toplevelListRes = nullptr;
            }
        });
        self->toplevelListRes = res;
    }

    static void bindOutputSourceMgr(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<FakeCaptureCompositor*>(data);
        wl_resource* res = wl_resource_create(wlClient, &ext_output_image_capture_source_manager_v1_interface,
                                              static_cast<int>(version), id);
        static constexpr struct ext_output_image_capture_source_manager_v1_interface kImpl = {
            .create_source = &FakeCaptureCompositor::handleCreateOutputSource,
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kImpl, self, nullptr);
        ++self->outputManagersBound;
    }

    static void bindToplevelSourceMgr(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<FakeCaptureCompositor*>(data);
        wl_resource* res = wl_resource_create(wlClient, &ext_foreign_toplevel_image_capture_source_manager_v1_interface,
                                              static_cast<int>(version), id);
        static constexpr struct ext_foreign_toplevel_image_capture_source_manager_v1_interface kImpl = {
            .create_source = &FakeCaptureCompositor::handleCreateToplevelSource,
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kImpl, self, nullptr);
        ++self->toplevelManagersBound;
    }

    static void createSourceCommon(FakeCaptureCompositor* self, wl_client* wlClient, uint32_t sourceId, bool isOutput,
                                   wl_resource* targetRes)
    {
        wl_resource* srcRes = wl_resource_create(wlClient, &ext_image_capture_source_v1_interface, 1, sourceId);
        auto rec = std::make_unique<SourceRecord>(SourceRecord{self, srcRes, isOutput, targetRes});
        SourceRecord* raw = rec.get();
        self->sources.push_back(std::move(rec));
        static constexpr struct ext_image_capture_source_v1_interface kSrcImpl = {
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(srcRes, &kSrcImpl, raw, [](wl_resource* r) {
            auto* sr = static_cast<SourceRecord*>(wl_resource_get_user_data(r));
            if (sr && sr->comp) {
                sr->resource = nullptr;
                ++sr->comp->sourcesDestroyed;
            }
        });
        ++self->sourcesCreated;
    }

    static void handleCreateOutputSource(wl_client* wlClient, wl_resource* mgrRes, uint32_t sourceId,
                                         wl_resource* outputRes)
    {
        auto* self = static_cast<FakeCaptureCompositor*>(wl_resource_get_user_data(mgrRes));
        createSourceCommon(self, wlClient, sourceId, true, outputRes);
    }

    static void handleCreateToplevelSource(wl_client* wlClient, wl_resource* mgrRes, uint32_t sourceId,
                                           wl_resource* toplevelRes)
    {
        auto* self = static_cast<FakeCaptureCompositor*>(wl_resource_get_user_data(mgrRes));
        createSourceCommon(self, wlClient, sourceId, false, toplevelRes);
    }

    static void bindCaptureMgr(wl_client* wlClient, void* data, uint32_t version, uint32_t id)
    {
        auto* self = static_cast<FakeCaptureCompositor*>(data);
        wl_resource* res =
            wl_resource_create(wlClient, &ext_image_copy_capture_manager_v1_interface, static_cast<int>(version), id);
        static constexpr struct ext_image_copy_capture_manager_v1_interface kImpl = {
            .create_session = &FakeCaptureCompositor::handleCreateSession,
            .create_pointer_cursor_session =
                [](wl_client*, wl_resource* mgr, uint32_t, wl_resource*, wl_resource*) {
                    wl_resource_post_error(mgr, EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_ERROR_INVALID_OPTION, "unused");
                },
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(res, &kImpl, self, nullptr);
        ++self->captureManagersBound;
    }

    static void handleCreateSession(wl_client* wlClient, wl_resource* mgrRes, uint32_t sessionId,
                                    wl_resource* sourceRes, uint32_t options)
    {
        auto* self = static_cast<FakeCaptureCompositor*>(wl_resource_get_user_data(mgrRes));
        if ((options & ~EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS) != 0) {
            wl_resource_post_error(mgrRes, EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_ERROR_INVALID_OPTION, "invalid option");
            return;
        }
        wl_resource* sessRes = wl_resource_create(wlClient, &ext_image_copy_capture_session_v1_interface, 1, sessionId);
        auto rec = std::make_unique<SessionRecord>(SessionRecord{self, sessRes, sourceRes, options, nullptr});
        SessionRecord* raw = rec.get();
        self->sessions.push_back(std::move(rec));

        static constexpr struct ext_image_copy_capture_session_v1_interface kSessImpl = {
            .create_frame = &FakeCaptureCompositor::handleCreateFrame,
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
        };
        wl_resource_set_implementation(sessRes, &kSessImpl, raw, [](wl_resource* r) {
            auto* sr = static_cast<SessionRecord*>(wl_resource_get_user_data(r));
            if (sr && sr->comp) {
                sr->resource = nullptr;
                ++sr->comp->sessionsDestroyed;
            }
        });
        ++self->sessionsCreated;
    }

    static void handleCreateFrame(wl_client* wlClient, wl_resource* sessRes, uint32_t frameId)
    {
        auto* session = static_cast<SessionRecord*>(wl_resource_get_user_data(sessRes));
        if (session->activeFrame) {
            wl_resource_post_error(sessRes, EXT_IMAGE_COPY_CAPTURE_SESSION_V1_ERROR_DUPLICATE_FRAME, "duplicate frame");
            return;
        }
        wl_resource* frameRes = wl_resource_create(wlClient, &ext_image_copy_capture_frame_v1_interface, 1, frameId);
        auto rec = std::make_unique<FrameRecord>(FrameRecord{session->comp, session, frameRes, nullptr, {}, false});
        FrameRecord* raw = rec.get();
        session->activeFrame = frameRes;
        session->comp->frames.push_back(std::move(rec));

        static constexpr struct ext_image_copy_capture_frame_v1_interface kFrameImpl = {
            .destroy =
                [](wl_client*, wl_resource* r) {
                    wl_resource_destroy(r);
                },
            .attach_buffer = &FakeCaptureCompositor::handleAttachBuffer,
            .damage_buffer = &FakeCaptureCompositor::handleDamageBuffer,
            .capture = &FakeCaptureCompositor::handleCapture,
        };
        wl_resource_set_implementation(frameRes, &kFrameImpl, raw, [](wl_resource* r) {
            auto* fr = static_cast<FrameRecord*>(wl_resource_get_user_data(r));
            if (fr) {
                if (fr->session && fr->session->activeFrame == r) {
                    fr->session->activeFrame = nullptr;
                }
                fr->resource = nullptr;
                if (fr->comp) {
                    ++fr->comp->framesDestroyed;
                }
            }
        });
        ++session->comp->framesCreated;
    }

    static void handleAttachBuffer(wl_client*, wl_resource* frameRes, wl_resource* bufferRes)
    {
        auto* fr = static_cast<FrameRecord*>(wl_resource_get_user_data(frameRes));
        if (fr->captured) {
            wl_resource_post_error(frameRes, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_ALREADY_CAPTURED,
                                   "attach after capture");
            return;
        }
        fr->attachedBuffer = bufferRes;
    }

    static void handleDamageBuffer(wl_client*, wl_resource* frameRes, int32_t x, int32_t y, int32_t w, int32_t h)
    {
        auto* fr = static_cast<FrameRecord*>(wl_resource_get_user_data(frameRes));
        if (fr->captured) {
            wl_resource_post_error(frameRes, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_ALREADY_CAPTURED,
                                   "damage after capture");
            return;
        }
        if (x < 0 || y < 0 || w <= 0 || h <= 0) {
            wl_resource_post_error(frameRes, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_INVALID_BUFFER_DAMAGE,
                                   "invalid buffer damage");
            return;
        }
        fr->clientDamage.append(QRect(x, y, w, h));
    }

    static void handleCapture(wl_client*, wl_resource* frameRes)
    {
        auto* fr = static_cast<FrameRecord*>(wl_resource_get_user_data(frameRes));
        if (fr->captured) {
            wl_resource_post_error(frameRes, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_ALREADY_CAPTURED,
                                   "already captured");
            return;
        }
        if (!fr->attachedBuffer) {
            wl_resource_post_error(frameRes, EXT_IMAGE_COPY_CAPTURE_FRAME_V1_ERROR_NO_BUFFER, "no buffer attached");
            return;
        }
        fr->captured = true;
        ++fr->comp->captureRequests;
    }
};

struct OutputFinder
{
    struct wl_output* output = nullptr;

    static void onGlobal(void* data, struct wl_registry* reg, uint32_t name, const char* iface, uint32_t ver)
    {
        auto* self = static_cast<OutputFinder*>(data);
        if (!self->output && std::strcmp(iface, wl_output_interface.name) == 0) {
            self->output =
                static_cast<struct wl_output*>(wl_registry_bind(reg, name, &wl_output_interface, std::min(ver, 4u)));
        }
    }

    static void onGlobalRemove(void*, struct wl_registry*, uint32_t)
    {
    }
};

} // namespace

class TestExtImageCopyCapture : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void inertWhenOffscreenOrNullDisplay()
    {
        ExtImageCaptureSourceManager srcOffscreen;
        QVERIFY(!srcOffscreen.isOutputSourceSupported());
        QVERIFY(!srcOffscreen.isToplevelSourceSupported());
        QVERIFY(!srcOffscreen.createOutputSource(static_cast<struct wl_output*>(nullptr)).isValid());
        QVERIFY(!srcOffscreen.createToplevelSource(static_cast<const ExtForeignToplevelHandle*>(nullptr)).isValid());

        ExtImageCopyCaptureManager capOffscreen;
        QVERIFY(!capOffscreen.isAvailable());
        QVERIFY(!capOffscreen.hasShm());
        QCOMPARE(capOffscreen.shm(), nullptr);
        QVERIFY(!capOffscreen.createShmBuffer(QSize(4, 4), WL_SHM_FORMAT_ARGB8888).isValid());
        QCOMPARE(capOffscreen.createSession(ExtImageCaptureSource{}).get(), nullptr);

        ExtImageCaptureSourceManager srcNull(nullptr, nullptr);
        QVERIFY(!srcNull.isOutputSourceSupported());
        QVERIFY(!srcNull.isToplevelSourceSupported());

        ExtImageCopyCaptureManager capNull(nullptr, nullptr);
        QVERIFY(!capNull.isAvailable());
    }

    void shmBufferFormatSelectionAndValidation()
    {
        QCOMPARE(ShmBuffer::qImageFormatForShmFormat(WL_SHM_FORMAT_ARGB8888), QImage::Format_ARGB32_Premultiplied);
        QCOMPARE(ShmBuffer::qImageFormatForShmFormat(WL_SHM_FORMAT_XRGB8888), QImage::Format_RGB32);
        QCOMPARE(ShmBuffer::qImageFormatForShmFormat(WL_SHM_FORMAT_ABGR8888), QImage::Format_RGBA8888_Premultiplied);
        QCOMPARE(ShmBuffer::qImageFormatForShmFormat(WL_SHM_FORMAT_XBGR8888), QImage::Format_RGBX8888);
        QCOMPARE(ShmBuffer::qImageFormatForShmFormat(WL_SHM_FORMAT_RGB565), QImage::Format_RGB16);
        QCOMPARE(ShmBuffer::qImageFormatForShmFormat(0xdeadbeefu), QImage::Format_Invalid);

        // WL_SHM_FORMAT_ARGB8888 == 0 must be returned as engaged optional(0).
        const auto argb = ShmBuffer::choosePreferredShmFormat({WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_ARGB8888});
        QVERIFY(argb.has_value());
        QCOMPARE(*argb, uint32_t(WL_SHM_FORMAT_ARGB8888));

        const auto xrgb = ShmBuffer::choosePreferredShmFormat({WL_SHM_FORMAT_RGB565, WL_SHM_FORMAT_XRGB8888});
        QVERIFY(xrgb.has_value());
        QCOMPARE(*xrgb, uint32_t(WL_SHM_FORMAT_XRGB8888));

        const auto none = ShmBuffer::choosePreferredShmFormat({0xdeadbeefu});
        QVERIFY(!none.has_value());

        // Null wl_shm, invalid sizes, and overflow sizes return invalid ShmBuffer.
        QVERIFY(!ShmBuffer::create(nullptr, QSize(16, 16), WL_SHM_FORMAT_ARGB8888).isValid());

        FakeCaptureCompositor comp;
        ExtImageCopyCaptureManager mgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());
        QVERIFY(mgr.hasShm());
        QVERIFY(!mgr.createShmBuffer(QSize(0, 10), WL_SHM_FORMAT_ARGB8888).isValid());
        QVERIFY(!mgr.createShmBuffer(QSize(-4, 10), WL_SHM_FORMAT_ARGB8888).isValid());
        QVERIFY(!mgr.createShmBuffer(QSize(100000, 100000), WL_SHM_FORMAT_ARGB8888).isValid());
        QVERIFY(!mgr.createShmBuffer(QSize(8, 8), 0xdeadbeefu).isValid());

        // Valid allocation, move semantics, and pixel readback.
        ShmBuffer buf = mgr.createShmBuffer(QSize(4, 2), WL_SHM_FORMAT_ARGB8888);
        QVERIFY(buf.isValid());
        QCOMPARE(buf.size(), QSize(4, 2));
        QCOMPARE(buf.stride(), 16);
        QCOMPARE(buf.byteSize(), std::size_t(32));
        QCOMPARE(buf.shmFormat(), uint32_t(WL_SHM_FORMAT_ARGB8888));

        auto* pixels = reinterpret_cast<uint32_t*>(buf.data());
        pixels[0] = 0xff112233u;
        ShmBuffer moved = std::move(buf);
        QVERIFY(!buf.isValid());
        QVERIFY(moved.isValid());

        const QImage copy = moved.copyToImage();
        moved.reset();
        QVERIFY(!moved.isValid());
        QCOMPARE(copy.size(), QSize(4, 2));
        QCOMPARE(copy.pixel(0, 0), qRgba(0x11, 0x22, 0x33, 0xff));
    }

    void oddWidthShmBufferStrideAlignedAndImageViewDetachesOnWrite()
    {
        FakeCaptureCompositor comp;
        ExtImageCopyCaptureManager mgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());
        QVERIFY(mgr.hasShm());

        // Odd-width 2-bpp RGB565: 5 * 2 = 10 -> aligned up to 12 bytes.
        ShmBuffer buf16 = mgr.createShmBuffer(QSize(5, 3), WL_SHM_FORMAT_RGB565);
        QVERIFY(buf16.isValid());
        QCOMPARE(buf16.stride(), 12);
        QCOMPARE(buf16.byteSize(), std::size_t(36));

        // Odd-width 3-bpp BGR888: 5 * 3 = 15 -> aligned up to 16 bytes.
        ShmBuffer buf24 = mgr.createShmBuffer(QSize(5, 2), WL_SHM_FORMAT_BGR888);
        QVERIFY(buf24.isValid());
        QCOMPARE(buf24.stride(), 16);
        QCOMPARE(buf24.byteSize(), std::size_t(32));

        // Read-only imageView() shares backing store on read and detaches on write.
        ShmBuffer buf32 = mgr.createShmBuffer(QSize(2, 2), WL_SHM_FORMAT_ARGB8888);
        QVERIFY(buf32.isValid());
        auto* rawPixels = reinterpret_cast<uint32_t*>(buf32.data());
        rawPixels[0] = 0xff224466u;

        QImage view = buf32.imageView();
        QCOMPARE(view.constBits(), buf32.data());
        QCOMPARE(view.pixel(0, 0), qRgba(0x22, 0x44, 0x66, 0xff));

        view.setPixelColor(0, 0, QColor(0xee, 0xdd, 0xcc, 0xff));
        QVERIFY(view.constBits() != buf32.data());
        QCOMPARE(rawPixels[0], 0xff224466u);
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void captureSourceCreationLifecycleAndGlobalChurn()
    {
        FakeCaptureCompositor comp;
        comp.advertiseAllGlobals();

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        auto srcMgr = std::make_unique<ExtImageCaptureSourceManager>(comp.clientDisplay, nullptr);
        QSignalSpy outSpy(srcMgr.get(), &ExtImageCaptureSourceManager::outputSourceSupportedChanged);
        QSignalSpy topSpy(srcMgr.get(), &ExtImageCaptureSourceManager::toplevelSourceSupportedChanged);
        QSignalSpy availSpy(srcMgr.get(), &ExtImageCaptureSourceManager::availabilityChanged);

        // Bind wl_output directly on the test connection.
        OutputFinder finder;
        wl_registry* reg = wl_display_get_registry(comp.clientDisplay);
        static constexpr struct wl_registry_listener kRegListener = {
            .global = &OutputFinder::onGlobal,
            .global_remove = &OutputFinder::onGlobalRemove,
        };
        wl_registry_add_listener(reg, &kRegListener, &finder);

        QVERIFY(comp.pump());
        QVERIFY(srcMgr->isOutputSourceSupported());
        QVERIFY(srcMgr->isToplevelSourceSupported());
        QCOMPARE(outSpy.count(), 1);
        QCOMPARE(topSpy.count(), 1);
        QVERIFY(availSpy.count() >= 1);
        QVERIFY(finder.output != nullptr);

        wl_resource* hRes = comp.sendToplevel("id-cap-1", "Window", "org.example.Window");
        QVERIFY(hRes != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);
        ExtForeignToplevelHandle* tlHandle = toplevelList.toplevels().first();
        QVERIFY(tlHandle != nullptr);

        // Create both output and toplevel capture sources.
        ExtImageCaptureSource outSrc = srcMgr->createOutputSource(finder.output);
        ExtImageCaptureSource topSrc = srcMgr->createToplevelSource(tlHandle);
        QVERIFY(outSrc.isValid());
        QVERIFY(topSrc.isValid());
        QVERIFY(comp.pump());
        QCOMPARE(comp.sourcesCreated, 2);
        QCOMPARE(comp.sources.size(), std::size_t(2));
        QVERIFY(comp.sources[0]->isOutput);
        QVERIFY(!comp.sources[1]->isOutput);
        QCOMPARE(comp.sources[1]->targetRes, hRes);

        // Withdrawing and re-advertising globals updates signals cleanly.
        comp.withdrawAllOutputSourceGlobals();
        QVERIFY(comp.pump());
        QVERIFY(!srcMgr->isOutputSourceSupported());
        QVERIFY(srcMgr->isToplevelSourceSupported());
        QVERIFY(!srcMgr->createOutputSource(finder.output).isValid());

        comp.advertiseOutputSourceGlobal();
        QVERIFY(comp.pump());
        QVERIFY(srcMgr->isOutputSourceSupported());

        // Source outlives manager per protocol spec and still destroys cleanly.
        srcMgr.reset();
        QVERIFY(comp.pump());
        QVERIFY(outSrc.isValid());
        QVERIFY(topSrc.isValid());
        QCOMPARE(comp.sourcesDestroyed, 0);

        outSrc.reset();
        topSrc.reset();
        QVERIFY(comp.pump());
        QCOMPARE(comp.sourcesDestroyed, 2);

        wl_output_release(finder.output);
        wl_registry_destroy(reg);
        QVERIFY(comp.pump());
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void replacementGlobalHandoverForSourceAndCaptureManagers()
    {
        FakeCaptureCompositor comp;
        wl_global* out1 = comp.advertiseOutputSourceGlobal();
        wl_global* out2 = comp.advertiseOutputSourceGlobal();
        wl_global* top1 = comp.advertiseToplevelSourceGlobal();
        wl_global* top2 = comp.advertiseToplevelSourceGlobal();
        wl_global* cap1 = comp.advertiseCaptureManagerGlobal();
        wl_global* cap2 = comp.advertiseCaptureManagerGlobal();

        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgr(comp.clientDisplay, nullptr);
        QSignalSpy outSpy(&srcMgr, &ExtImageCaptureSourceManager::outputSourceSupportedChanged);
        QSignalSpy topSpy(&srcMgr, &ExtImageCaptureSourceManager::toplevelSourceSupportedChanged);
        QSignalSpy capSpy(&capMgr, &ExtImageCopyCaptureManager::availableChanged);
        QVERIFY(comp.pump());

        QVERIFY(srcMgr.isOutputSourceSupported());
        QVERIFY(srcMgr.isToplevelSourceSupported());
        QVERIFY(capMgr.isAvailable());
        QCOMPARE(comp.outputManagersBound, 1);
        QCOMPARE(comp.toplevelManagersBound, 1);
        QCOMPARE(comp.captureManagersBound, 1);

        // Removing the first global of each interface seamlessly binds the queued replacement.
        comp.withdrawOutputSourceGlobal(out1);
        comp.withdrawToplevelSourceGlobal(top1);
        comp.withdrawCaptureManagerGlobal(cap1);
        QVERIFY(comp.pump());

        QVERIFY(srcMgr.isOutputSourceSupported());
        QVERIFY(srcMgr.isToplevelSourceSupported());
        QVERIFY(capMgr.isAvailable());
        QCOMPARE(comp.outputManagersBound, 2);
        QCOMPARE(comp.toplevelManagersBound, 2);
        QCOMPARE(comp.captureManagersBound, 2);
        QCOMPARE(outSpy.count(), 1);
        QCOMPARE(topSpy.count(), 1);
        QCOMPARE(capSpy.count(), 1);

        // Removing the second global drops availability.
        comp.withdrawOutputSourceGlobal(out2);
        comp.withdrawToplevelSourceGlobal(top2);
        comp.withdrawCaptureManagerGlobal(cap2);
        QVERIFY(comp.pump());

        QVERIFY(!srcMgr.isOutputSourceSupported());
        QVERIFY(!srcMgr.isToplevelSourceSupported());
        QVERIFY(!capMgr.isAvailable());
        QCOMPARE(outSpy.count(), 2);
        QCOMPARE(topSpy.count(), 2);
        QCOMPARE(capSpy.count(), 2);
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void sessionConstraintNegotiationShmAndDmabuf()
    {
        FakeCaptureCompositor comp;
        comp.advertiseAllGlobals();

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());
        QVERIFY(capMgr.isAvailable());

        QVERIFY(comp.sendToplevel("id-1", "Canvas", "org.example.Canvas") != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr.createSession(src, ExtImageCopyCaptureManager::Option::PaintCursors);
        QVERIFY(session != nullptr);
        QVERIFY(!session->isConstraintsReady());
        QVERIFY(!session->isStopped());
        QSignalSpy readySpy(session.get(), &ExtImageCopyCaptureSession::constraintsReadyChanged);
        QSignalSpy changedSpy(session.get(), &ExtImageCopyCaptureSession::constraintsChanged);
        QVERIFY(comp.pump());

        QCOMPARE(comp.sessionsCreated, 1);
        QCOMPARE(comp.sessions.size(), std::size_t(1));
        QCOMPARE(comp.sessions[0]->options, uint32_t(EXT_IMAGE_COPY_CAPTURE_MANAGER_V1_OPTIONS_PAINT_CURSORS));

        // Send initial constraints with SHM + DMA-BUF device + DMA-BUF formats (including duplicate fourcc merge).
        const dev_t expectedDev = makedev(226, 128);
        comp.sendSessionConstraints(comp.sessions[0].get(), 640, 480,
                                    {WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_ARGB8888, WL_SHM_FORMAT_XRGB8888},
                                    expectedDev,
                                    {
                                        {kDrmFormatArgb8888, {kDrmModLinear}},
                                        {kDrmFormatArgb8888, {kDrmModLinear, kDrmModInvalid}},
                                        {kDrmFormatXrgb8888, {}},
                                    });
        QVERIFY(comp.pump());

        QVERIFY(session->isConstraintsReady());
        QCOMPARE(readySpy.count(), 1);
        QCOMPARE(readySpy.at(0).at(0).toBool(), true);
        QCOMPARE(changedSpy.count(), 1);
        QCOMPARE(session->bufferSize(), QSize(640, 480));
        QCOMPARE(session->shmFormats(), QList<uint32_t>({WL_SHM_FORMAT_XRGB8888, WL_SHM_FORMAT_ARGB8888}));
        QCOMPARE(session->dmabufDevice(), std::optional<dev_t>(expectedDev));

        const auto dmabuf = session->dmabufFormats();
        QCOMPARE(dmabuf.size(), 2);
        QCOMPARE(dmabuf.value(kDrmFormatArgb8888), QList<uint64_t>({kDrmModLinear, kDrmModInvalid}));
        QVERIFY(dmabuf.contains(kDrmFormatXrgb8888));
        QVERIFY(dmabuf.value(kDrmFormatXrgb8888).isEmpty());

        // Malformed dmabuf_device / dmabuf_format arrays are ignored safely, and a
        // new constraint batch replaces the previous batch atomically on done.
        {
            wl_array badDev;
            wl_array_init(&badDev);
            uint8_t oneByte = 0x42;
            std::memcpy(wl_array_add(&badDev, 1), &oneByte, 1);
            ext_image_copy_capture_session_v1_send_dmabuf_device(comp.sessions[0]->resource, &badDev);
            wl_array_release(&badDev);

            wl_array badMod;
            wl_array_init(&badMod);
            uint32_t halfMod = 7;
            std::memcpy(wl_array_add(&badMod, sizeof(uint32_t)), &halfMod, sizeof(uint32_t));
            ext_image_copy_capture_session_v1_send_dmabuf_format(comp.sessions[0]->resource, kDrmFormatArgb8888,
                                                                 &badMod);
            wl_array_release(&badMod);
        }
        comp.sendSessionConstraints(comp.sessions[0].get(), 320, 240, {WL_SHM_FORMAT_ARGB8888});
        QVERIFY(comp.pump());

        // Already ready, so constraintsReadyChanged does not fire again.
        QCOMPARE(readySpy.count(), 1);
        QCOMPARE(changedSpy.count(), 2);
        QCOMPARE(session->bufferSize(), QSize(320, 240));
        QCOMPARE(session->shmFormats(), QList<uint32_t>({WL_SHM_FORMAT_ARGB8888}));
        QVERIFY(!session->dmabufDevice().has_value());
        QVERIFY(session->dmabufFormats().isEmpty());
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void malformedSessionAndFrameEventsIgnoredSafely()
    {
        FakeCaptureCompositor comp;
        comp.advertiseAllGlobals();

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        QVERIFY(comp.sendToplevel("id-bad", "BadEvents", "org.example.Bad") != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr.createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(comp.sessions.size(), std::size_t(1));

        // Overflowing buffer_size is ignored, while valid size in the same batch is kept.
        ext_image_copy_capture_session_v1_send_buffer_size(comp.sessions[0]->resource, 16, 16);
        ext_image_copy_capture_session_v1_send_buffer_size(
            comp.sessions[0]->resource, static_cast<uint32_t>(std::numeric_limits<int>::max()) + 1u, 16);
        ext_image_copy_capture_session_v1_send_shm_format(comp.sessions[0]->resource, WL_SHM_FORMAT_ARGB8888);
        ext_image_copy_capture_session_v1_send_done(comp.sessions[0]->resource);
        QVERIFY(comp.pump());
        QCOMPARE(session->bufferSize(), QSize(16, 16));

        ShmBuffer buf = session->createShmBuffer();
        QVERIFY(buf.isValid());
        auto frame1 = session->createFrame();
        QVERIFY(frame1 != nullptr);
        QVERIFY(frame1->attachBuffer(buf));
        QVERIFY(frame1->capture());
        QVERIFY(comp.pump());
        QCOMPARE(comp.frames.size(), std::size_t(1));

        // Send invalid transform, tv_nsec >= 1e9, negative/overflowing damage, then ready.
        ext_image_copy_capture_frame_v1_send_transform(comp.frames[0]->resource, 99u);
        ext_image_copy_capture_frame_v1_send_presentation_time(comp.frames[0]->resource, 0u, 10u, 1'000'000'000u);
        ext_image_copy_capture_frame_v1_send_damage(comp.frames[0]->resource, -1, 0, 4, 4);
        ext_image_copy_capture_frame_v1_send_damage(comp.frames[0]->resource, 0, -2, 4, 4);
        ext_image_copy_capture_frame_v1_send_damage(comp.frames[0]->resource, 0, 0, 0, 4);
        ext_image_copy_capture_frame_v1_send_damage(comp.frames[0]->resource, std::numeric_limits<int>::max() - 2, 0,
                                                    10, 4);
        ext_image_copy_capture_frame_v1_send_damage(comp.frames[0]->resource, 0, std::numeric_limits<int>::max() - 2, 4,
                                                    10);
        ext_image_copy_capture_frame_v1_send_damage(comp.frames[0]->resource, 1, 2, 3, 4);
        ext_image_copy_capture_frame_v1_send_ready(comp.frames[0]->resource);
        QVERIFY(comp.pump());

        QVERIFY(frame1->isReady());
        QCOMPARE(frame1->transform(), ExtImageCopyCaptureFrame::BufferTransform::Normal);
        QVERIFY(!frame1->presentationTime().has_value());
        QCOMPARE(frame1->damageRects(), QList<QRect>({QRect(1, 2, 3, 4)}));

        // Unknown failure reason maps cleanly to FailureReason::Unknown.
        auto frame2 = session->createFrame();
        QVERIFY(frame2 != nullptr);
        QVERIFY(frame2->attachBuffer(buf));
        QVERIFY(frame2->capture());
        QVERIFY(comp.pump());
        QCOMPARE(comp.frames.size(), std::size_t(2));

        comp.failFrame(comp.frames[1].get(), 42u);
        QVERIFY(comp.pump());
        QCOMPARE(
            frame2->failureReason(),
            std::optional<ExtImageCopyCaptureFrame::FailureReason>(ExtImageCopyCaptureFrame::FailureReason::Unknown));
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void fullShmCaptureReadbackAndImmediateNextFrameInReadySlot()
    {
        FakeCaptureCompositor comp;
        comp.advertiseAllGlobals();

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        QVERIFY(comp.sendToplevel("id-shm", "Preview", "org.example.Preview") != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr.createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(comp.sessions.size(), std::size_t(1));

        comp.sendSessionConstraints(comp.sessions[0].get(), 8, 6, {WL_SHM_FORMAT_ARGB8888, WL_SHM_FORMAT_XRGB8888});
        QVERIFY(comp.pump());

        ShmBuffer buf = session->createShmBuffer();
        QVERIFY(buf.isValid());
        QCOMPARE(buf.size(), QSize(8, 6));
        QCOMPARE(buf.shmFormat(), uint32_t(WL_SHM_FORMAT_ARGB8888));

        auto frame1 = session->createFrame();
        QVERIFY(frame1 != nullptr);
        QVERIFY(session->hasActiveFrame());

        // Protocol error guards: capture without buffer, invalid damage, duplicate frame.
        QVERIFY(!frame1->capture());
        QVERIFY(!frame1->damageBuffer(QRect(-1, 0, 4, 4)));
        QVERIFY(!frame1->damageBuffer(QRect(0, 0, 0, 4)));
        QVERIFY(!frame1->damageBuffer(QRect(0, 0, 4, -2)));
        QCOMPARE(session->createFrame().get(), nullptr);

        // Attach SHM buffer, damage full buffer, capture.
        QVERIFY(frame1->attachBuffer(buf));
        QVERIFY(frame1->damageBuffer(QRect(0, 0, 8, 6)));
        QVERIFY(frame1->capture());
        QVERIFY(frame1->isCaptured());

        // Post-capture mutations rejected cleanly.
        QVERIFY(!frame1->attachBuffer(buf));
        QVERIFY(!frame1->damageBuffer(QRect(0, 0, 4, 4)));
        QVERIFY(!frame1->capture());

        QVERIFY(comp.pump());
        QCOMPARE(comp.captureRequests, 1);
        QCOMPARE(comp.frames.size(), std::size_t(1));
        QCOMPARE(comp.frames[0]->clientDamage, QList<QRect>({QRect(0, 0, 8, 6)}));

        // Inside ready() slot, immediately create frame2 (proves frame1 proxy was destroyed before signal).
        std::unique_ptr<ExtImageCopyCaptureFrame> frame2;
        bool readyFired = false;
        bool activeInReadySlot = true;
        connect(frame1.get(), &ExtImageCopyCaptureFrame::ready, frame1.get(), [&] {
            readyFired = true;
            activeInReadySlot = session->hasActiveFrame();
            frame2 = session->createFrame();
        });

        // Use a >32-bit seconds timestamp to exercise tv_sec_hi + tv_sec_lo reconstruction.
        const uint64_t expectedSec = (uint64_t{3} << 32) | 0x12345678u;
        const uint32_t expectedNsec = 987654321u;
        const QList<QRect> serverDamage = {QRect(0, 0, 4, 3), QRect(4, 3, 4, 3)};
        comp.fillShmBufferAndReady(comp.frames[0].get(), 0xffaa5522u, WL_OUTPUT_TRANSFORM_90, serverDamage, expectedSec,
                                   expectedNsec);
        QVERIFY(comp.pump());

        QVERIFY(readyFired);
        QVERIFY(!activeInReadySlot);
        QVERIFY(frame1->isFinished());
        QVERIFY(frame1->isReady());
        QVERIFY(!frame1->failureReason().has_value());
        QCOMPARE(frame1->transform(), ExtImageCopyCaptureFrame::BufferTransform::Rotated90);
        QCOMPARE(frame1->damageRects(), serverDamage);
        QCOMPARE(frame1->presentationTime(),
                 std::optional<ExtImageCopyCaptureFrame::PresentationTime>({expectedSec, expectedNsec}));

        const QImage img = buf.copyToImage();
        QCOMPARE(img.size(), QSize(8, 6));
        QCOMPARE(img.pixel(0, 0), qRgba(0xaa, 0x55, 0x22, 0xff));
        QCOMPARE(img.pixel(7, 5), qRgba(0xaa, 0x55, 0x22, 0xff));

        // Verify frame2 was created on the wire cleanly with zero duplicate_frame error.
        QVERIFY(frame2 != nullptr);
        QVERIFY(session->hasActiveFrame());
        QVERIFY(frame2->attachBuffer(buf.rawBuffer())); // Also tests raw wl_buffer* overload.
        QVERIFY(frame2->capture());
        QVERIFY(comp.pump());
        QCOMPARE(comp.framesCreated, 2);
        QCOMPARE(comp.framesDestroyed, 1);
        QCOMPARE(comp.captureRequests, 2);
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void bufferConstraintsFailureRenegotiationAndRetry()
    {
        FakeCaptureCompositor comp;
        comp.advertiseAllGlobals();

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        QVERIFY(comp.sendToplevel("id-resize", "Resizable", "org.example.Resize") != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr.createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(comp.sessions.size(), std::size_t(1));

        comp.sendSessionConstraints(comp.sessions[0].get(), 4, 4, {WL_SHM_FORMAT_ARGB8888});
        QVERIFY(comp.pump());

        ShmBuffer buf = session->createShmBuffer();
        QVERIFY(buf.isValid());
        auto frame1 = session->createFrame();
        QVERIFY(frame1 != nullptr);
        QVERIFY(frame1->attachBuffer(buf));
        QVERIFY(frame1->damageBuffer(0, 0, 4, 4));
        QVERIFY(frame1->capture());
        QVERIFY(comp.pump());
        QCOMPARE(comp.frames.size(), std::size_t(1));

        QSignalSpy failSpy(frame1.get(), &ExtImageCopyCaptureFrame::failed);

        // Server resizes constraints and fails frame1 with BUFFER_CONSTRAINTS.
        comp.sendSessionConstraints(comp.sessions[0].get(), 10, 6, {WL_SHM_FORMAT_ARGB8888});
        comp.failFrame(comp.frames[0].get(), EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS);
        QVERIFY(comp.pump());

        QCOMPARE(failSpy.count(), 1);
        QCOMPARE(failSpy.at(0).at(0).value<ExtImageCopyCaptureFrame::FailureReason>(),
                 ExtImageCopyCaptureFrame::FailureReason::BufferConstraints);
        QCOMPARE(frame1->failureReason(),
                 std::optional<ExtImageCopyCaptureFrame::FailureReason>(
                     ExtImageCopyCaptureFrame::FailureReason::BufferConstraints));
        QVERIFY(frame1->isFinished());
        QVERIFY(!frame1->isReady());
        QCOMPARE(session->bufferSize(), QSize(10, 6));

        // Re-allocate SHM buffer to new constraints and retry.
        buf = session->createShmBuffer();
        QVERIFY(buf.isValid());
        QCOMPARE(buf.size(), QSize(10, 6));

        auto frame2 = session->createFrame();
        QVERIFY(frame2 != nullptr);
        QVERIFY(frame2->attachBuffer(buf));
        QVERIFY(frame2->damageBuffer(0, 0, 10, 6));
        QVERIFY(frame2->capture());
        QVERIFY(comp.pump());
        QCOMPARE(comp.frames.size(), std::size_t(2));

        QSignalSpy readySpy(frame2.get(), &ExtImageCopyCaptureFrame::ready);
        comp.fillShmBufferAndReady(comp.frames[1].get(), 0xff102030u, WL_OUTPUT_TRANSFORM_NORMAL, {QRect(0, 0, 10, 6)},
                                   42, 0);
        QVERIFY(comp.pump());

        QCOMPARE(readySpy.count(), 1);
        QCOMPARE(buf.copyToImage().pixel(9, 5), qRgba(0x10, 0x20, 0x30, 0xff));
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void sessionStoppedFailsInFlightFrameAndPreventsNewFrames()
    {
        FakeCaptureCompositor comp;
        comp.advertiseAllGlobals();

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgr(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        QVERIFY(comp.sendToplevel("id-stop", "Stopping", "org.example.Stop") != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr.createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(comp.sessions.size(), std::size_t(1));

        comp.sendSessionConstraints(comp.sessions[0].get(), 4, 4, {WL_SHM_FORMAT_ARGB8888});
        QVERIFY(comp.pump());

        ShmBuffer buf = session->createShmBuffer();
        QVERIFY(buf.isValid());
        auto frame = session->createFrame();
        QVERIFY(frame != nullptr);
        QVERIFY(frame->attachBuffer(buf));
        QVERIFY(frame->capture());
        QVERIFY(comp.pump());
        QCOMPARE(comp.frames.size(), std::size_t(1));

        QSignalSpy failSpy(frame.get(), &ExtImageCopyCaptureFrame::failed);
        QSignalSpy stoppedSpy(session.get(), &ExtImageCopyCaptureSession::stopped);
        QSignalSpy stoppedChangedSpy(session.get(), &ExtImageCopyCaptureSession::stoppedChanged);

        // Compositor fails in-flight frame with STOPPED and stops the session.
        comp.failFrame(comp.frames[0].get(), EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED);
        comp.stopSession(comp.sessions[0].get());
        QVERIFY(comp.pump());

        QCOMPARE(failSpy.count(), 1);
        QCOMPARE(
            frame->failureReason(),
            std::optional<ExtImageCopyCaptureFrame::FailureReason>(ExtImageCopyCaptureFrame::FailureReason::Stopped));
        QCOMPARE(stoppedSpy.count(), 1);
        QCOMPARE(stoppedChangedSpy.count(), 1);
        QVERIFY(session->isStopped());
        QCOMPARE(session->createFrame().get(), nullptr);
        QCOMPARE(comp.framesDestroyed, 1);
        QCOMPARE(comp.sessionsDestroyed, 1);
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void teardownOrderInFlightCancelAndOutlivingManager()
    {
        FakeCaptureCompositor comp;
        comp.advertiseAllGlobals();

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgr(comp.clientDisplay, nullptr);
        auto capMgr = std::make_unique<ExtImageCopyCaptureManager>(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        QVERIFY(comp.sendToplevel("id-life", "Lifecycle", "org.example.Life") != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr.createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr->createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(comp.sessions.size(), std::size_t(1));

        // Manager destroyed while session is alive: session & createShmBuffer still work!
        capMgr.reset();
        QVERIFY(comp.pump());

        comp.sendSessionConstraints(comp.sessions[0].get(), 4, 4, {WL_SHM_FORMAT_ARGB8888});
        QVERIFY(comp.pump());
        ShmBuffer buf = session->createShmBuffer();
        QVERIFY(buf.isValid());

        // Cancel an in-flight frame by destroying it, then immediately create another.
        auto canceledFrame = session->createFrame();
        QVERIFY(canceledFrame != nullptr);
        QVERIFY(canceledFrame->attachBuffer(buf));
        QVERIFY(canceledFrame->capture());
        QVERIFY(comp.pump());
        canceledFrame.reset();
        QVERIFY(!session->hasActiveFrame());
        QVERIFY(comp.pump());
        QCOMPARE(comp.framesDestroyed, 1);

        // Destroy session while frame2 is in-flight: frame2 still receives ready() cleanly!
        auto frame2 = session->createFrame();
        QVERIFY(frame2 != nullptr);
        QVERIFY(frame2->attachBuffer(buf));
        QVERIFY(frame2->capture());
        QVERIFY(comp.pump());
        QCOMPARE(comp.frames.size(), std::size_t(2));

        session.reset();
        QVERIFY(comp.pump());
        QCOMPARE(comp.sessionsDestroyed, 1);

        QSignalSpy readySpy(frame2.get(), &ExtImageCopyCaptureFrame::ready);
        comp.fillShmBufferAndReady(comp.frames[1].get(), 0xff445566u, WL_OUTPUT_TRANSFORM_NORMAL, {QRect(0, 0, 4, 4)},
                                   10, 5);
        QVERIFY(comp.pump());
        QCOMPARE(readySpy.count(), 1);
        QCOMPARE(comp.framesDestroyed, 2);
        QCOMPARE(buf.copyToImage().pixel(0, 0), qRgba(0x44, 0x55, 0x66, 0xff));
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }

    void crossDisplaySourceShmBufferAndToplevelHandleRejectedCleanly()
    {
        FakeCaptureCompositor compA;
        FakeCaptureCompositor compB;
        compA.advertiseAllGlobals();
        compB.advertiseAllGlobals();

        ExtForeignToplevelList listA(compA.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgrA(compA.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgrA(compA.clientDisplay, nullptr);

        ExtForeignToplevelList listB(compB.clientDisplay, nullptr);
        ExtImageCaptureSourceManager srcMgrB(compB.clientDisplay, nullptr);
        ExtImageCopyCaptureManager capMgrB(compB.clientDisplay, nullptr);
        QVERIFY(compA.pump());
        QVERIFY(compB.pump());

        QVERIFY(compA.sendToplevel("id-a", "A", "org.example.A") != nullptr);
        QVERIFY(compB.sendToplevel("id-b", "B", "org.example.B") != nullptr);
        QVERIFY(compA.pump());
        QVERIFY(compB.pump());
        QCOMPARE(listA.toplevels().size(), 1);
        QCOMPARE(listB.toplevels().size(), 1);

        // Cross-display ExtForeignToplevelHandle* rejected in createToplevelSource().
        ExtImageCaptureSource crossToplevelSrc = srcMgrB.createToplevelSource(listA.toplevels().first());
        QVERIFY(!crossToplevelSrc.isValid());

        // Cross-display ExtImageCaptureSource rejected in createSession().
        ExtImageCaptureSource srcFromA = srcMgrA.createToplevelSource(listA.toplevels().first());
        QVERIFY(srcFromA.isValid());
        auto sessionOnB = capMgrB.createSession(srcFromA);
        QCOMPARE(sessionOnB.get(), nullptr);

        // Cross-display ShmBuffer rejected in attachBuffer().
        ExtImageCaptureSource srcFromB = srcMgrB.createToplevelSource(listB.toplevels().first());
        QVERIFY(srcFromB.isValid());
        auto validSessionB = capMgrB.createSession(srcFromB);
        QVERIFY(validSessionB != nullptr);
        QVERIFY(compB.pump());
        QCOMPARE(compB.sessions.size(), std::size_t(1));
        compB.sendSessionConstraints(compB.sessions[0].get(), 4, 4, {WL_SHM_FORMAT_ARGB8888});
        QVERIFY(compB.pump());

        ShmBuffer bufFromA = capMgrA.createShmBuffer(QSize(4, 4), WL_SHM_FORMAT_ARGB8888);
        QVERIFY(bufFromA.isValid());
        auto frameOnB = validSessionB->createFrame();
        QVERIFY(frameOnB != nullptr);
        QVERIFY(!frameOnB->attachBuffer(bufFromA));
        QVERIFY(!frameOnB->capture());

        QVERIFY(compA.pump());
        QVERIFY(compB.pump());
        QCOMPARE(compB.captureRequests, 0);
        QCOMPARE(wl_display_get_error(compA.clientDisplay), 0);
        QCOMPARE(wl_display_get_error(compB.clientDisplay), 0);
    }

    void reentrantDestructionFromFrameSessionAndManagerSignalsIsSafe()
    {
        FakeCaptureCompositor comp;
        comp.advertiseAllGlobals();

        ExtForeignToplevelList toplevelList(comp.clientDisplay, nullptr);
        auto srcMgr = std::make_unique<ExtImageCaptureSourceManager>(comp.clientDisplay, nullptr);
        auto capMgr = std::make_unique<ExtImageCopyCaptureManager>(comp.clientDisplay, nullptr);
        QVERIFY(comp.pump());

        QVERIFY(comp.sendToplevel("id-reent", "Reentrant", "org.example.Reent") != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(toplevelList.toplevels().size(), 1);

        ExtImageCaptureSource src = srcMgr->createToplevelSource(toplevelList.toplevels().first());
        auto session = capMgr->createSession(src);
        QVERIFY(session != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(comp.sessions.size(), std::size_t(1));
        comp.sendSessionConstraints(comp.sessions[0].get(), 4, 4, {WL_SHM_FORMAT_ARGB8888});
        QVERIFY(comp.pump());

        ShmBuffer buf = session->createShmBuffer();
        auto frame = session->createFrame();
        QVERIFY(frame != nullptr);
        QVERIFY(frame->attachBuffer(buf));
        QVERIFY(frame->capture());
        QVERIFY(comp.pump());
        QCOMPARE(comp.frames.size(), std::size_t(1));

        bool destroyedBoth = false;
        connect(frame.get(), &ExtImageCopyCaptureFrame::failed, frame.get(),
                [&](ExtImageCopyCaptureFrame::FailureReason) {
                    destroyedBoth = true;
                    frame.reset();
                    session.reset();
                });

        comp.failFrame(comp.frames[0].get(), EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_UNKNOWN);
        QVERIFY(comp.pump());

        QVERIFY(destroyedBoth);
        QCOMPARE(frame.get(), nullptr);
        QCOMPARE(session.get(), nullptr);
        QCOMPARE(comp.framesDestroyed, 1);
        QCOMPARE(comp.sessionsDestroyed, 1);

        // Re-entrant destruction of session inside stoppedChanged().
        auto session2 = capMgr->createSession(src);
        QVERIFY(session2 != nullptr);
        QVERIFY(comp.pump());
        QCOMPARE(comp.sessions.size(), std::size_t(2));
        bool destroyedSessionInStopped = false;
        connect(session2.get(), &ExtImageCopyCaptureSession::stoppedChanged, session2.get(), [&] {
            destroyedSessionInStopped = true;
            session2.reset();
        });
        comp.stopSession(comp.sessions[1].get());
        QVERIFY(comp.pump());
        QVERIFY(destroyedSessionInStopped);
        QCOMPARE(session2.get(), nullptr);

        // Re-entrant destruction of source and capture managers inside availability signals.
        bool destroyedSrcMgr = false;
        connect(srcMgr.get(), &ExtImageCaptureSourceManager::outputSourceSupportedChanged, srcMgr.get(), [&](bool) {
            destroyedSrcMgr = true;
            srcMgr.reset();
        });
        bool destroyedCapMgr = false;
        connect(capMgr.get(), &ExtImageCopyCaptureManager::availableChanged, capMgr.get(), [&](bool) {
            destroyedCapMgr = true;
            capMgr.reset();
        });
        comp.withdrawAllOutputSourceGlobals();
        comp.withdrawAllCaptureManagerGlobals();
        QVERIFY(comp.pump());
        QVERIFY(destroyedSrcMgr);
        QVERIFY(destroyedCapMgr);
        QCOMPARE(wl_display_get_error(comp.clientDisplay), 0);
    }
};

QTEST_MAIN(TestExtImageCopyCapture)
#include "test_extimagecopycapture.moc"
