#include <algorithm>
#include <cmath>
#include <optional>
#include <unordered_map>

#define WLR_USE_UNSTABLE

#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/layout/target/Target.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/protocols/XDGShell.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/output/Monitor.hpp>

inline HANDLE PHANDLE = nullptr;

namespace {

    struct SWindowWatch {
        PHLWINDOWREF        window;
        CHyprSignalListener geometryChanged;
        CHyprSignalListener commit;
        CHyprSignalListener destroy;
        Vector2D            lastCommittedSize;
        std::optional<bool> lastUnconstrained;
    };

    std::unordered_map<Desktop::View::CWindow*, SWindowWatch> g_watches;
    CHyprSignalListener                                       g_openListener;
    CHyprSignalListener                                       g_floatingListener;
    CHyprSignalListener                                       g_updateStateListener;
    CHyprSignalListener                                       g_closeListener;

    bool isPseudoTiled(const PHLWINDOW& window) {
        const auto TARGET = window ? window->layoutTarget() : nullptr;
        return TARGET && !window->isFloating() && TARGET->isPseudo();
    }

    SP<CXDGToplevelResource> getXdgToplevel(const PHLWINDOW& window) {
        if (!Desktop::View::valid(window))
            return nullptr;

        if (window->backend().type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND)
            return nullptr;

        const auto SURFACE = window->backend().surface();
        if (!SURFACE || !SURFACE->m_role)
            return nullptr;

        if (SURFACE->m_role->role() != SURFACE_ROLE_XDG_SHELL)
            return nullptr;

        const auto XDG_ROLE = static_cast<CXDGSurfaceRole*>(SURFACE->m_role.get());
        if (!XDG_ROLE)
            return nullptr;

        const auto XDG_SURFACE = XDG_ROLE->m_xdgSurface.lock();
        if (!XDG_SURFACE)
            return nullptr;

        return XDG_SURFACE->m_toplevel.lock();
    }

    void syncToplevelStates(const PHLWINDOW& window, bool force = false) {
        const auto TOPLEVEL = getXdgToplevel(window);
        if (!TOPLEVEL)
            return;

        const bool IS_FS         = Fullscreen::controller()->isFullscreen(window);
        const bool IS_PSEUDO     = isPseudoTiled(window);
        const bool UNCONSTRAINED = (window->isFloating() || IS_PSEUDO) && !IS_FS;

        if (const auto IT = g_watches.find(window.get()); IT != g_watches.end()) {
            if (!force && IT->second.lastUnconstrained.has_value() && *IT->second.lastUnconstrained == UNCONSTRAINED)
                return;
            IT->second.lastUnconstrained = UNCONSTRAINED;
        }

        auto& states = TOPLEVEL->m_pendingApply.states;

        if (UNCONSTRAINED) {
            std::erase(states, XDG_TOPLEVEL_STATE_MAXIMIZED);
            std::erase(states, XDG_TOPLEVEL_STATE_TILED_LEFT);
            std::erase(states, XDG_TOPLEVEL_STATE_TILED_RIGHT);
            std::erase(states, XDG_TOPLEVEL_STATE_TILED_TOP);
            std::erase(states, XDG_TOPLEVEL_STATE_TILED_BOTTOM);
            // Tell floating / pseudotiled Wayland clients they are unconstrained so they
            // can programmatically resize themselves (e.g. SDL3 / QEMU mode switches).
            TOPLEVEL->setSize({0, 0});
        } else {
            auto ensureState = [&](xdgToplevelState s) {
                if (std::ranges::find(states, s) == states.end())
                    states.push_back(s);
            };
            ensureState(XDG_TOPLEVEL_STATE_TILED_LEFT);
            ensureState(XDG_TOPLEVEL_STATE_TILED_RIGHT);
            ensureState(XDG_TOPLEVEL_STATE_TILED_TOP);
            ensureState(XDG_TOPLEVEL_STATE_TILED_BOTTOM);
            ensureState(XDG_TOPLEVEL_STATE_MAXIMIZED);
            TOPLEVEL->setSize(TOPLEVEL->m_pendingApply.size);
        }
    }

    void maybeResizeFromClient(const PHLWINDOW& WINDOW, const Vector2D& clientSize) {
        if (!Desktop::View::validMapped(WINDOW) || WINDOW->isHidden())
            return;

        if (WINDOW->backend().type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND)
            return;

        if (Fullscreen::controller()->isFullscreen(WINDOW))
            return;

        const auto TARGET = WINDOW->layoutTarget();
        if (!TARGET)
            return;

        const bool IS_FLOATING = WINDOW->isFloating();
        const bool IS_PSEUDO   = !IS_FLOATING && TARGET->isPseudo();
        if (!IS_FLOATING && !IS_PSEUDO)
            return;

        if (g_layoutManager && g_layoutManager->dragController() && g_layoutManager->dragController()->target() == TARGET)
            return;

        if (clientSize.x <= 1.0 || clientSize.y <= 1.0)
            return;

        const Vector2D NEW_SIZE = {std::floor(clientSize.x), std::floor(clientSize.y)};
        const Vector2D GOAL     = WINDOW->sizeAnimation()->goal();

        if (std::abs(GOAL.x - NEW_SIZE.x) <= 2.0 && std::abs(GOAL.y - NEW_SIZE.y) <= 2.0)
            return;

        // Avoid fighting an in-flight compositor-initiated configure (e.g. resizeactive).
        const Vector2D REPORTED = WINDOW->backend().reportedSize();
        if (REPORTED.x > 1.0 && REPORTED.y > 1.0) {
            if (std::abs(REPORTED.x - GOAL.x) > 2.0 || std::abs(REPORTED.y - GOAL.y) > 2.0)
                return;
        }

        if (IS_FLOATING) {
            const Vector2D OLD_POS = WINDOW->positionAnimation()->goal();
            Vector2D       newPos  = OLD_POS + (GOAL - NEW_SIZE) / 2.0;

            if (const auto PMONITOR = WINDOW->m_monitor.lock()) {
                const CBox     WORK_AREA = PMONITOR->logicalBoxMinusReserved();
                const Vector2D AREA_MIN  = WORK_AREA.pos();
                const Vector2D AREA_MAX  = WORK_AREA.pos() + WORK_AREA.size();

                if (NEW_SIZE.x <= WORK_AREA.w)
                    newPos.x = std::clamp(newPos.x, AREA_MIN.x, AREA_MAX.x - NEW_SIZE.x);
                if (NEW_SIZE.y <= WORK_AREA.h)
                    newPos.y = std::clamp(newPos.y, AREA_MIN.y, AREA_MAX.y - NEW_SIZE.y);
            }

            newPos = newPos.floor();
            g_layoutManager->setTargetGeom(CBox{newPos, NEW_SIZE}, TARGET);
        } else {
            const auto RESERVED = WINDOW->getFullWindowReservedArea();
            Vector2D   extra    = RESERVED.topLeft + RESERVED.bottomRight;
            if (extra.x <= 0.0 && extra.y <= 0.0) {
                const double B = std::max(0, WINDOW->presentation().borderSize());
                extra          = {B * 2.0, B * 2.0};
            }
            Vector2D pseudoSize = NEW_SIZE + extra;

            if (const auto PMONITOR = WINDOW->m_monitor.lock()) {
                const Vector2D WORK_SIZE = PMONITOR->logicalBoxMinusReserved().size();
                if (WORK_SIZE.x > 1.0 && WORK_SIZE.y > 1.0) {
                    pseudoSize.x = std::min(pseudoSize.x, WORK_SIZE.x);
                    pseudoSize.y = std::min(pseudoSize.y, WORK_SIZE.y);
                }
            }

            const Vector2D TILE_SIZE = TARGET->position().size();
            if (TILE_SIZE.x > 1.0 && TILE_SIZE.y > 1.0) {
                const Vector2D DELTA{
                    std::max(0.0, pseudoSize.x - TILE_SIZE.x),
                    std::max(0.0, pseudoSize.y - TILE_SIZE.y),
                };
                if (DELTA.x > 1.0 || DELTA.y > 1.0)
                    g_layoutManager->resizeTarget(DELTA, TARGET);
            }

            TARGET->setPseudoSize(pseudoSize);

            if (const auto TOPLEVEL = getXdgToplevel(WINDOW))
                TOPLEVEL->setSize({0, 0});
        }
    }

    void unwatchWindow(Desktop::View::CWindow* raw) {
        g_watches.erase(raw);
    }

    void watchWindow(const PHLWINDOW& window) {
        if (!Desktop::View::valid(window))
            return;

        if (window->backend().type() != Desktop::View::eBackendType::WINDOW_BACKEND_WAYLAND)
            return;

        auto* raw = window.get();
        if (!g_watches.contains(raw)) {
            PHLWINDOWREF weak = window;
            SWindowWatch watch;
            watch.window          = weak;
            watch.geometryChanged = window->backend().m_events.geometryChanged.listen([weak](const CBox& box) {
                if (const auto W = weak.lock())
                    maybeResizeFromClient(W, box.size());
            });
            watch.commit          = window->backend().m_events.commit.listen([weak, raw](bool initial) {
                if (initial)
                    return;
                const auto W = weak.lock();
                if (!W)
                    return;
                const auto IT = g_watches.find(raw);
                if (IT == g_watches.end())
                    return;

                Vector2D sz = W->backend().geometry().box.size();
                if (sz.x <= 1.0 || sz.y <= 1.0) {
                    if (const auto SURF = W->backend().surface())
                        sz = SURF->m_current.size;
                }
                if (sz == IT->second.lastCommittedSize)
                    return;
                IT->second.lastCommittedSize = sz;
                maybeResizeFromClient(W, sz);
            });
            watch.destroy         = window->backend().m_events.destroy.listen([raw]() {
                unwatchWindow(raw);
            });

            g_watches.emplace(raw, std::move(watch));
        }

        syncToplevelStates(window, true);

        if (isPseudoTiled(window)) {
            Vector2D sz = window->backend().geometry().box.size();
            if (sz.x <= 1.0 || sz.y <= 1.0) {
                if (const auto SURF = window->backend().surface())
                    sz = SURF->m_current.size;
            }
            if (sz.x > 1.0 && sz.y > 1.0) {
                if (const auto IT = g_watches.find(raw); IT != g_watches.end())
                    IT->second.lastCommittedSize = sz;
                maybeResizeFromClient(window, sz);
            }
        }
    }

} // namespace

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    const std::string HASH        = __hyprland_api_get_hash();
    const std::string CLIENT_HASH = __hyprland_api_get_client_hash();

    if (HASH != CLIENT_HASH) {
        HyprlandAPI::addNotification(PHANDLE, "[wayland-autoresize] Version mismatch (headers != running Hyprland)", CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
        throw std::runtime_error("[wayland-autoresize] Version mismatch");
    }

    g_openListener = Event::bus()->m_events.window.open.listen([](PHLWINDOW window) {
        watchWindow(window);
    });

    g_floatingListener = Event::bus()->m_events.window.floating.listen([](PHLWINDOW window) {
        syncToplevelStates(window);
    });

    g_updateStateListener = Event::bus()->m_events.window.updateState.listen([](PHLWINDOW window, const Desktop::View::SWindowStateUpdate&) {
        syncToplevelStates(window);
    });

    g_closeListener = Event::bus()->m_events.window.close.listen([](PHLWINDOW window) {
        if (window)
            unwatchWindow(window.get());
    });

    if (Desktop::windowState()) {
        for (const auto& w : Desktop::windowState()->windows()) {
            if (Desktop::View::validMapped(w))
                watchWindow(w);
        }
    }

    return {"wayland-autoresize", "Auto-resize floating and pseudotiled Wayland windows on client geometry changes", "pbaekgaard", "1.2"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_openListener.reset();
    g_floatingListener.reset();
    g_updateStateListener.reset();
    g_closeListener.reset();
    g_watches.clear();
}
