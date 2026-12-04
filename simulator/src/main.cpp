#include "pc_host/host_controller.hpp"
#include "pc_storage_host.hpp"
#include "platform_cli.hpp"
#include "platform_pc.hpp"
#include "scope_model.hpp"
#include "scope_view.hpp"
#include "ui_theme.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv)
{
    using namespace freescope;

    LaunchOptions options;
    if(!parseLaunchOptions(argc, argv, options)) {
        return 0;
    }

    const bool softwareRenderer = !options.capturePath.empty() || options.benchFrames != 0;
    if(!platform::initialize(softwareRenderer)) {
        return 1;
    }
    const bool fit = options.windowScale == WindowScale::Automatic ||
                     (options.windowScale == WindowScale::Default && !softwareRenderer);
    ui::scale.factor = options.scale > 0.0 ? options.scale :
        (fit ? platform::fitWindowScale(ui::kScreenW, ui::kScreenH) : 1.0);

    lv_init();
    ui::initFonts();
    auto* display = platform::createDisplay(ui::px(ui::kScreenW), ui::px(ui::kScreenH));
    if(display == nullptr) {
        return 1;
    }
    auto* group = lv_group_create();
    lv_group_set_default(group);
    if(group == nullptr || !platform::attachInput(display, group)) {
        std::cerr << "Unable to attach desktop input.\n";
        return 1;
    }

    ScopeModel model;
    ScopeView view(model, group);
    view.build();

    pc_host::HostController host(options.transport);
    /* Ensure HostController shuts down cleanly (joining USB3 export/unplug threads & flushing files)
       even when LVGL's SDL driver invokes exit(0) directly on SDL_QUIT. */
    static pc_host::HostController* g_exitHost = nullptr;
    static ScopeModel* g_exitModel = nullptr;
    g_exitHost = &host;
    g_exitModel = &model;
    std::atexit([]() {
        if(g_exitHost != nullptr && g_exitModel != nullptr) {
            pc_host::HostController* h = g_exitHost;
            ScopeModel* m = g_exitModel;
            g_exitHost = nullptr;
            g_exitModel = nullptr;
            h->shutdown(*m);
        }
    });
    struct ExitHostGuard {
        ~ExitHostGuard() {
            if(g_exitHost != nullptr && g_exitModel != nullptr) {
                g_exitHost->shutdown(*g_exitModel);
                g_exitHost = nullptr;
                g_exitModel = nullptr;
            }
        }
    } exitHostGuard;
    struct UiHostBinding {
        pc_host::HostController* host;
        ScopeModel* model;
        ScopeView* view;
    } binding{&host, &model, &view};

    view.setHostActionHandler(
        [](HostUiEvent event, const char* arg, void* ctx) {
            auto* b = static_cast<UiHostBinding*>(ctx);
            switch(event) {
                case HostUiEvent::ToggleLiveMode:
                    b->host->toggleLiveMode(*b->model, *b->view);
                    break;
                case HostUiEvent::ToggleRecord:
                    b->host->toggleRecording(*b->view);
                    break;
                case HostUiEvent::SelectModeSim:
                    b->host->setMode(pc_host::DeviceMode::Sim, *b->model, *b->view);
                    break;
                case HostUiEvent::SelectModeMock:
                    b->host->setMode(pc_host::DeviceMode::Mock, *b->model, *b->view);
                    break;
                case HostUiEvent::SelectModeTcp:
                    b->host->setMode(pc_host::DeviceMode::Tcp, *b->model, *b->view);
                    break;
                case HostUiEvent::SelectModeUsb3:
                    b->host->setMode(pc_host::DeviceMode::Usb3, *b->model, *b->view);
                    break;
                case HostUiEvent::Reconnect:
                    b->host->reconnect(*b->model, *b->view);
                    break;
                case HostUiEvent::SetHostIp:
                    if(arg != nullptr) b->host->setHostIp(arg, *b->model, *b->view);
                    break;
                case HostUiEvent::SetUsb3Target:
                    if(arg != nullptr) b->host->setUsb3Target(arg, *b->model, *b->view);
                    break;
                case HostUiEvent::Usb3Export10M:
                    b->host->startUsb3DeepExport(*b->view);
                    break;
                case HostUiEvent::Usb3SimulateUnplug:
                    b->host->simulateUsb3HotUnplug(*b->view);
                    break;
            }
        },
        &binding);

    struct StorageUiBinding {
        lv_display_t* display;
        ScopeModel* model;
        ScopeView* view;
        std::vector<std::string> fullPaths;
    } storageBinding{display, &model, &view, {}};

    const auto refreshStorageUi = [](StorageUiBinding* sb, const char* statusText) {
        auto& stHost = platform::storageHost();
        sb->fullPaths.clear();
        if(!stHost.isOpen()) {
            sb->model->setStorageSnapshot(nullptr, 0U, false, "Flash unmounted");
            return;
        }
        storage::VfsDirEntry raw[ScopeModel::kStorageFileListCapacity]{};
        std::size_t count = 0U;
        std::uint32_t nextCur = 0U;
        bool eof = true;
        (void)stHost.service().listUnified("", 0U, raw, ScopeModel::kStorageFileListCapacity,
                                           count, nextCur, eof);
        ScopeModel::StorageFileItem items[ScopeModel::kStorageFileListCapacity]{};
        for(std::size_t i = 0; i < count; ++i) {
            sb->fullPaths.emplace_back(raw[i].name);
            items[i].path = raw[i].name;
            items[i].size = static_cast<std::uint32_t>(raw[i].size);
            items[i].isDir = raw[i].isDir;
            items[i].pathTruncated = (std::strlen(raw[i].name) > items[i].path.capacity());
        }
        sb->model->setStorageSnapshot(items, count, stHost.service().isSdOnline(),
                                      statusText != nullptr ? statusText : "Ready");
        sb->view->refresh();
    };

    model.setStorageActionHandler(
        [](ScopeModel::StorageUiAction action, const char* arg, void* ctx) {
            auto* sb = static_cast<StorageUiBinding*>(ctx);
            auto& stHost = platform::storageHost();
            if(!stHost.isOpen()) {
                sb->model->showInfoToast("Storage unavailable");
                return;
            }
            const auto syncPolicy = [&]() {
                storage::SavePolicy p = storage::SavePolicy::AutoPreferSd;
                if(sb->model->storageSavePolicy() == ScopeModel::StorageSavePolicy::InternalOnly) {
                    p = storage::SavePolicy::InternalOnly;
                } else if(sb->model->storageSavePolicy() == ScopeModel::StorageSavePolicy::SdOnly) {
                    p = storage::SavePolicy::SdOnly;
                }
                stHost.service().setSavePolicy(p);
            };
            const auto refresh = [&](const char* status) {
                storage::VfsDirEntry raw[ScopeModel::kStorageFileListCapacity]{};
                std::size_t count = 0U;
                std::uint32_t nextCur = 0U;
                bool eof = true;
                (void)stHost.service().listUnified("", 0U, raw, ScopeModel::kStorageFileListCapacity,
                                                   count, nextCur, eof);
                sb->fullPaths.clear();
                ScopeModel::StorageFileItem items[ScopeModel::kStorageFileListCapacity]{};
                for(std::size_t i = 0; i < count; ++i) {
                    sb->fullPaths.emplace_back(raw[i].name);
                    items[i].path = raw[i].name;
                    items[i].size = static_cast<std::uint32_t>(raw[i].size);
                    items[i].isDir = raw[i].isDir;
                    items[i].pathTruncated = (std::strlen(raw[i].name) > items[i].path.capacity());
                }
                sb->model->setStorageSnapshot(items, count, stHost.service().isSdOnline(), status);
            };
            const auto selectedFullPath = [&]() -> const char* {
                const std::size_t idx = sb->model->storageSelectedIndex();
                if(idx < sb->fullPaths.size()) return sb->fullPaths[idx].c_str();
                return nullptr;
            };
            syncPolicy();
            switch(action) {
                case ScopeModel::StorageUiAction::SavePng: {
                    std::uint32_t w = 0U, h = 0U;
                    std::vector<std::uint16_t> px;
                    std::string savedPath;
                    if(platform::captureDisplayRgb565(sb->display, w, h, px) &&
                       stHost.saveScreenshotRgb565(w, h, px.data(), arg, &savedPath) == storage::VfsStatus::Ok) {
                        std::string msg = "Saved " + savedPath;
                        sb->model->showInfoToast(msg);
                        refresh(savedPath.c_str());
                    } else {
                        sb->model->showInfoToast("Save PNG failed");
                        refresh("Save PNG failed");
                    }
                    break;
                }
                case ScopeModel::StorageUiAction::SavePdf: {
                    std::uint32_t w = 0U, h = 0U;
                    std::vector<std::uint16_t> px;
                    storage::PdfReportSpec spec;
                    spec.titleUtf8 = "Freescope \xE7\xA4\xBA\xE6\xB3\xA2\xE5\x99\xA8\xE6\x8A\xA5\xE5\x91\x8A";
                    spec.subtitleUtf8 = "PC Simulator Storage Report";
                    spec.timestampUtf8 = "2026-12-03";
                    spec.summaryUtf8 = "VFS + Streaming PNG + Embedded TTF Subset";
                    std::string savedPath;
                    if(platform::captureDisplayRgb565(sb->display, w, h, px) &&
                       stHost.saveReportPdfRgb565(w, h, px.data(), spec, arg, &savedPath) == storage::VfsStatus::Ok) {
                        std::string msg = "Saved " + savedPath;
                        sb->model->showInfoToast(msg);
                        refresh(savedPath.c_str());
                    } else {
                        sb->model->showInfoToast("Save PDF failed");
                        refresh("Save PDF failed");
                    }
                    break;
                }
                case ScopeModel::StorageUiAction::RefreshList:
                case ScopeModel::StorageUiAction::PolicyChanged:
                    refresh("Ready");
                    break;
                case ScopeModel::StorageUiAction::DeleteSelected: {
                    const char* targetPath = selectedFullPath();
                    if(targetPath != nullptr && stHost.service().remove(targetPath) == storage::VfsStatus::Ok) {
                        sb->model->showInfoToast("File deleted");
                        refresh("Deleted");
                    } else {
                        sb->model->showInfoToast("Delete failed");
                        refresh("Delete failed");
                    }
                    break;
                }
                case ScopeModel::StorageUiAction::CopySelected: {
                    const char* targetPath = selectedFullPath();
                    if(targetPath != nullptr) {
                        const char* slash = std::strrchr(targetPath, '/');
                        const char* base = slash != nullptr ? slash + 1 : targetPath;
                        const bool fromSd = std::strncmp(targetPath, "sd:", 3U) == 0 || std::strncmp(targetPath, "/sd", 3U) == 0;
                        std::string dst = (fromSd ? "int:/" : "sd:/Freescope/");
                        dst += base;
                        std::vector<std::uint8_t> scratch(2U * 1024U * 1024U);
                        char finalDst[256]{};
                        if(stHost.service().copyFile(targetPath, dst.c_str(), scratch.data(), scratch.size(),
                                                     true, finalDst, sizeof(finalDst)) == storage::VfsStatus::Ok) {
                            std::string msg = std::string("Copied -> ") + finalDst;
                            sb->model->showInfoToast(msg);
                            refresh(finalDst);
                        } else {
                            sb->model->showInfoToast("Copy failed");
                            refresh("Copy failed");
                        }
                    }
                    break;
                }
            }
            sb->view->refresh();
        },
        &storageBinding);
    refreshStorageUi(&storageBinding, "Ready");

    applyLaunchActions(model, view, options);
    host.attach(model, view);

    if(options.benchFrames != 0) {
        host.shutdown(model);
        runBenchmark(model, view, display, options.benchFrames);
        return 0;
    }
    if(!options.capturePath.empty()) {
        const int targetFrames = options.waitFrames > 0 ? options.waitFrames : (host.isLiveMode() ? 5 : 0);
        if(host.isLiveMode() && targetFrames > 0) {
            const double deadline = platform::monotonicSeconds() + 5.0;
            double prev = platform::monotonicSeconds();
            while(platform::monotonicSeconds() < deadline &&
                  host.ingestedFrameCount() < static_cast<std::uint64_t>(targetFrames)) {
                const double now = platform::monotonicSeconds();
                host.tick(model, view, std::min(now - prev, 0.1));
                prev = now;
                view.refresh();
                lv_timer_handler();
                platform::sleepMs(10);
            }
            /* One extra tick to refresh badge telemetry before capture. */
            host.tick(model, view, 0.25);
        }
        view.refresh();
        lv_refr_now(display);
        for(const auto& click : options.clicks) {
            platform::injectClick(display, click.first, click.second);
            host.tick(model, view, 0.05);
        }
        view.refresh();
        lv_refr_now(display);
        const bool saved = platform::screenshot(display, options.capturePath.c_str());
        host.shutdown(model);
        return saved ? 0 : 1;
    }

    double previous = platform::monotonicSeconds();
    while(true) {
        const double now = platform::monotonicSeconds();
        host.tick(model, view, std::min(now - previous, 0.1));
        previous = now;
        const int steps = platform::takeEncoderSteps();
        if(steps != 0) {
            if(model.menuOpen()) {
                view.knobTurn(steps);
            }
            else if(platform::takeEncoderShiftHeld()) {
                model.stepChannelScale(-steps);
                view.refresh();
            }
            else {
                int wx = 0, wy = 0;
                platform::getLastWheelPointer(wx, wy);
                (void)view.selectPaneAtScreenPoint(wx, wy);
                model.stepTimebasePublic(-steps);
                view.refresh();
            }
        }
        lv_timer_handler();
        platform::sleepMs(5);
    }
}
