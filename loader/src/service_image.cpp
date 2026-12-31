// Core service "cubays.exp.image" v1 (sdk/include/cubays/service_image.h): the function table. The pictures and their
// worker thread are in service_image_store.cpp, the reader in service_image_logic.cpp, drawing in canvas.cpp. No Cubase
// internals: it needs no symbol map.
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <cubays/service_image.h>
#include "canvas.h"
#include "log.h"
#include "runtime.h"
#include "service_abi_logic.h"
#include "service_image_internal.h"
#include "service_image_store.h"
#include "service_image_wic.h"
#include "service_logic.h"

namespace cucu {
bool liveHostId(const CuHost* self, std::string& idOut);   // api.cpp
} // namespace cucu

namespace cucu::service {

namespace {

constexpr DWORD kStopWaitMs = 3000;    // at Cubase's exit, for a load that is running

image::Store* g_store = nullptr;       // from the first request to shutdown

void log(bool warn, const std::string& line)
{
    logWrite(warn ? Level::Warn : Level::Info, "loader", "%s", line.c_str());
}

// The picture behind `im` for the mod behind `self`; on nullptr `rc` says why.
const image::Item* find(const CuHost* self, CuImage im, int& rc)
{
    rc = CU_IMAGE_THREAD;
    if (!onUiThread()) return nullptr;
    rc = CU_IMAGE_STALE;
    std::string id;
    if (!g_store || !liveHostId(self, id)) return nullptr;
    const image::Item* item = g_store->find(id, im);
    if (item) rc = CU_IMAGE_OK;
    return item;
}

int notReady(int state) { return state == CU_IMAGE_STATE_LOADING ? CU_IMAGE_LOADING : CU_IMAGE_FAILED; }

int svcLoad(const CuHost* self, const char* utf8Path, uint32_t shownW, uint32_t shownH, CuImage* out)
{
    if (out) *out = 0;
    if (!onUiThread()) return CU_IMAGE_THREAD;
    if (!out || !utf8Path) return CU_IMAGE_BAD_ARG;
    std::string id;
    if (!liveHostId(self, id)) return CU_IMAGE_STALE;
    if (!g_store) return CU_IMAGE_FAILED;
    uint64_t im = 0;
    const int rc = g_store->load(id, utf8Path, shownW, shownH, im);
    *out = im;
    return rc;
}

int svcInfo(const CuHost* self, CuImage im, CuImageInfo* out)
{
    int rc = 0;
    const image::Item* item = find(self, im, rc);
    if (!item) return rc;
    if (!abi::sizeOk(out, sizeof(CuImageInfo))) return CU_IMAGE_BAD_ARG;
    CuImageInfo full{};
    full.state = item->state.load(std::memory_order_acquire);
    if (full.state == CU_IMAGE_STATE_READY) {
        full.width = item->pic.w;
        full.height = item->pic.h;
        full.frameCount = (uint32_t)item->pic.frames.size();
        full.plays = item->pic.plays;
        full.visibleX = item->pic.visible.x0;
        full.visibleY = item->pic.visible.y0;
        full.visibleW = item->pic.visible.w();
        full.visibleH = item->pic.visible.h();
    } else if (full.state == CU_IMAGE_STATE_FAILED) {
        full.error = item->why.code;
        abi::copyUtf8Z(full.reason, sizeof full.reason, item->why.reason);
    }
    abi::copyOut(out, full);
    return CU_IMAGE_OK;
}

int svcFrameMs(const CuHost* self, CuImage im, uint32_t frame)
{
    int rc = 0;
    const image::Item* item = find(self, im, rc);
    if (!item) return rc;
    const int state = item->state.load(std::memory_order_acquire);
    if (state != CU_IMAGE_STATE_READY) return notReady(state);
    return frame < item->pic.frames.size() ? (int)item->pic.frames[frame].ms : CU_IMAGE_BAD_ARG;
}

int svcDraw(const CuHost* self, CuCanvas canvas, CuImage im, uint32_t frame, CuRect dst, float opacity)
{
    int rc = 0;
    const image::Item* item = find(self, im, rc);
    if (!item) return rc;
    Canvas* c = reinterpret_cast<Canvas*>(canvas);
    if (!Canvas::isAlive(c)) return CU_IMAGE_STALE;
    if (!c->painting() || !std::isfinite(dst.x) || !std::isfinite(dst.y) || !std::isfinite(dst.w) || !std::isfinite(dst.h) ||
        !std::isfinite(opacity)) return CU_IMAGE_BAD_ARG;
    const int state = item->state.load(std::memory_order_acquire);
    if (state != CU_IMAGE_STATE_READY) return notReady(state);
    const image::Picture& p = item->pic;
    if (frame >= p.frames.size()) return CU_IMAGE_BAD_ARG;
    if (dst.w <= 0 || dst.h <= 0 || opacity <= 0) return CU_IMAGE_OK;
    const float sx = dst.w / p.w, sy = dst.h / p.h;
    const CuRect part = { dst.x + p.kept.x0 * sx, dst.y + p.kept.y0 * sy, p.kept.w() * sx, p.kept.h() * sy };
    CanvasImage ci;
    ci.id = im;
    ci.frame = frame;
    ci.level = image::pickLevel(p.pw, p.ph, part.w * c->scale(), part.h * c->scale(), c->maxImageSide());
    const image::LevelView v = image::levelView(p, frame, ci.level);
    ci.px = v.px;
    ci.w = v.w;
    ci.h = v.h;
    ci.srcW = v.srcW;
    ci.srcH = v.srcH;
    return c->image(ci, part, (std::min)(opacity, 1.f)) ? CU_IMAGE_OK : CU_IMAGE_NOT_DRAWN;
}

int svcRelease(const CuHost* self, CuImage im)
{
    int rc = 0;
    const image::Item* item = find(self, im, rc);
    if (!item) return rc;
    g_store->release(std::string(item->owner), im);
    Canvas::dropImage(im);
    imageGone(im);
    return CU_IMAGE_OK;
}

const CuImageApi kTable = {
    CU_IMAGE_API_VERSION, (uint32_t)sizeof(CuImageApi), 0, 0,
    svcLoad,
    svcInfo,
    svcFrameMs,
    svcDraw,
    svcRelease,
};

const void* initImage(std::string&)
{
    image::Store::Env env;
    env.webp = image::webpFrames;
    env.jpeg = image::jpegRows;
    env.log = log;
    g_store = new image::Store(env);
    return &kTable;
}

void modGone(const std::string& modId, bool)
{
    if (!g_store) return;
    const auto ids = g_store->dropOwner(modId);
    for (uint64_t id : ids) {
        Canvas::dropImage(id);
        imageGone(id);
    }
    if (!ids.empty()) CU_LOGI("[%s] %zu image%s released", modId.c_str(), ids.size(), ids.size() == 1 ? "" : "s");
}

void stopImages()
{
    if (!g_store) return;
    for (uint64_t id : g_store->dropAll()) Canvas::dropImage(id);
    image::Store* s = g_store;
    g_store = nullptr;                 // every function refuses from here on
    if (s->stop(kStopWaitMs)) delete s;
    else CU_LOGW("image: a load did not end within %lu ms; its thread is left to itself", kStopWaitMs);
}

} // namespace

const image::Item* imageOf(const std::string& owner, uint64_t id) { return g_store ? g_store->find(owner, id) : nullptr; }

extern const Desc kImageService = {
    CU_SVC_IMAGE_NAME, CU_IMAGE_API_VERSION, false, initImage, modGone, nullptr, stopImages, nullptr,
};

} // namespace cucu::service
