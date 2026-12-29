// #15 组合纵切：真实设置窗口 → 真实资源服务 → 受控发行源。
//
// 这条路径不伪造“已下载”：发行索引与完整包都真的从本机 loopback HTTP
// 服务取回，资源服务真的校验、安装、关联并启用语言包，设置窗口真的
// 用点击驱动整条链路。fake port 的 UI 用例只证明交互契约，不证明这条
// 正常生产组合。

#include "runtime/language_resource_service.hpp"

#include "leonidaradio/resources/language_pack_manager.hpp"
#include "leonidaradio/resources/windows_path.hpp"
#include "leonidaradio/settings/detail/runtime_control.hpp"
#include "leonidaradio/settings/resource_service_port.hpp"
#include "leonidaradio/settings/settings.hpp"

#include <miniz.h>

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace leonidaradio::settings;
using leonidaradio::resources::ExpectedIdentity;
using leonidaradio::runtime::LanguageResourceService;
using leonidaradio::runtime::LanguageResourceServiceOptions;

int failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        ++failures;
        std::fprintf(stderr, "CHECK failed at %d: %s\n", line, expression);
    }
}

#define CHECK(expression) check((expression), #expression, __LINE__)

fs::path source_root() {
    const char* root = std::getenv("LEONIDARADIO_ONLINE_SELECTION_SOURCE_DIR");
    return fs::path(root != nullptr ? root : ".");
}

// 受控产物根：显式环境变量优先，其次编译期注入的每构建默认根；未经 CMake
// 构建时回退到源码树下的 .tmp 目录，不落回固定系统根。空环境变量视为未设置；
// 结果规范成绝对路径，清理只发生在该根之下的固定子目录。
fs::path output_root() {
    const char* configured =
        std::getenv("LEONIDARADIO_ONLINE_SELECTION_OUTPUT_DIR");
    fs::path root;
    if (configured != nullptr && configured[0] != '\0') {
        root = fs::path(configured);
    } else {
#ifdef LEONIDARADIO_ONLINE_SELECTION_OUTPUT_DIR
        root = fs::path(LEONIDARADIO_ONLINE_SELECTION_OUTPUT_DIR);
#else
        root = source_root() / ".tmp" / "online-selection-output";
#endif
    }
    if (!root.is_absolute()) {
        root = fs::absolute(root);
    }
    return root.lexically_normal();
}

fs::path font_path() {
    return source_root() / "demos" / "hud" / "Maple.ttf";
}

// 夹具清理一律走扩展长度路径。资源服务安装后会在伴随目录下留下
// resources/languages/snapshots/<sha256>/es-419/*.sqlite 这样的深层路径，
// 长度轻易超过 MAX_PATH；普通路径的 fs::remove_all 会在深目录上报
// "directory not empty" 并把整棵残留留在产物根里，下一轮夹具因此读到
// 上一轮已安装的语言包。清理失败必须当成夹具失败暴露出来，不能忽略。
void remove_fixture_tree(const fs::path& path) {
    const fs::path target = leonidaradio::resources::extended_path(path);
    std::error_code error;
    fs::remove_all(target, error);
    CHECK(!error);
    if (error) {
        std::fprintf(
            stderr,
            "fixture cleanup failed: %s (%d) at %ls\n",
            error.message().c_str(),
            error.value(),
            path.wstring().c_str());
    }
    std::error_code exists_error;
    const bool still_there = fs::exists(target, exists_error);
    CHECK(!exists_error);
    CHECK(!still_there);
}

void remove_fixture_file(const fs::path& path) {
    const fs::path target = leonidaradio::resources::extended_path(path);
    std::error_code error;
    fs::remove(target, error);
    CHECK(!error);
    if (error) {
        std::fprintf(
            stderr,
            "fixture file cleanup failed: %s (%d) at %ls\n",
            error.message().c_str(),
            error.value(),
            path.wstring().c_str());
    }
}

void pump_messages(std::uint32_t milliseconds = 0) {
    const ULONGLONG start = GetTickCount64();
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (milliseconds == 0) {
            break;
        }
        Sleep(2);
    } while (GetTickCount64() - start < milliseconds);
}

template <typename Predicate>
bool wait_until(std::uint32_t timeout_ms, Predicate&& predicate) {
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    for (;;) {
        pump_messages();
        if (predicate()) {
            return true;
        }
        if (GetTickCount64() >= deadline) {
            return false;
        }
        Sleep(4);
    }
}

BOOL CALLBACK find_first_own_settings_window(HWND window, LPARAM context) {
    DWORD process_id = 0;
    GetWindowThreadProcessId(window, &process_id);
    if (process_id != GetCurrentProcessId()) {
        return TRUE;
    }
    wchar_t class_name[128]{};
    if (GetClassNameW(window, class_name, 128) == 0 ||
        std::wcscmp(
            class_name,
            leonidaradio::settings::detail::kWindowClass) != 0) {
        return TRUE;
    }
    *reinterpret_cast<HWND*>(context) = window;
    return FALSE;
}

HWND own_settings_window() {
    HWND window = nullptr;
    (void)EnumWindows(
        &find_first_own_settings_window,
        reinterpret_cast<LPARAM>(&window));
    return window;
}

bool send_mouse_message(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    DWORD_PTR result = 0;
    SetLastError(ERROR_SUCCESS);
    const LRESULT sent = SendMessageTimeoutW(
        window, message, wparam, lparam, SMTO_ABORTIFHUNG, 5000, &result);
    CHECK(sent != 0);
    return sent != 0;
}

bool click_point(HWND window, LONG x, LONG y) {
    const bool down = send_mouse_message(
        window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    const bool up = send_mouse_message(
        window, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
    return down && up;
}

bool click_rect(HWND window, const RECT& rect) {
    return click_point(
        window,
        (rect.left + rect.right) / 2,
        (rect.top + rect.bottom) / 2);
}

template <typename Predicate>
bool wait_for_settings_window(
    SettingsController& controller,
    HWND window,
    SettingsPage page,
    std::uint32_t timeout_ms,
    Predicate&& predicate,
    bool open_request_pending = false) {
    constexpr ULONGLONG kOpenRequestRetryIntervalMs = 250;
    bool opening = open_request_pending;
    ULONGLONG open_requested_at = GetTickCount64();
    return wait_until(timeout_ms, [&]() {
        const auto state = controller.diagnostics();
        const bool visible = window != nullptr && IsWindowVisible(window) != FALSE;
        if (!state.open) {
            const ULONGLONG now = GetTickCount64();
            if (opening && now - open_requested_at >= kOpenRequestRetryIntervalMs) {
                opening = false;
            }
            if (!opening) {
                opening = controller.set_open(true);
                open_requested_at = now;
            }
            return false;
        }
        opening = false;
        if (!visible) {
            return false;
        }
        if (state.page != page) {
            (void)controller.select_page(page);
            return false;
        }
        return predicate();
    });
}

void open_settings_window(SettingsController& controller) {
    CHECK(controller.set_open(true));
    CHECK(wait_for_settings_window(
        controller,
        own_settings_window(),
        SettingsPage::appearance,
        2500,
        [&]() {
            return controller.diagnostics().open &&
                !controller.diagnostics().status_text.empty();
        },
        true));
}

// 受控发行源：本机 loopback HTTP 服务。真实 socket、真实 HTTP 响应，
// 索引与完整包都真的从网络上取回。
class LocalReleaseServer {
public:
    LocalReleaseServer() {
        WSADATA data = {};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            return;
        }
        winsock_ready_ = true;
        listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listener_ == INVALID_SOCKET) {
            return;
        }
        sockaddr_in address = {};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        const bool bound =
            bind(
                listener_,
                reinterpret_cast<sockaddr*>(&address),
                sizeof(address)) != SOCKET_ERROR;
        const bool listening = bound && listen(listener_, 8) != SOCKET_ERROR;
        if (!listening) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return;
        }
        int address_length = sizeof(address);
        if (getsockname(
                listener_,
                reinterpret_cast<sockaddr*>(&address),
                &address_length) != 0) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return;
        }
        port_ = ntohs(address.sin_port);
        worker_ = std::thread([this] { serve_loop(); });
    }

    ~LocalReleaseServer() {
        stop_.store(true, std::memory_order_release);
        if (listener_ != INVALID_SOCKET) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        if (winsock_ready_) {
            WSACleanup();
        }
    }

    LocalReleaseServer(const LocalReleaseServer&) = delete;
    LocalReleaseServer& operator=(const LocalReleaseServer&) = delete;

    [[nodiscard]] int port() const noexcept { return port_; }

    void publish(const std::string& path, std::string body) {
        std::lock_guard<std::mutex> guard(mutex_);
        bodies_[path] = std::move(body);
    }

    [[nodiscard]] int request_count(const std::string& path) const {
        std::lock_guard<std::mutex> guard(mutex_);
        const auto located = requests_.find(path);
        return located == requests_.end() ? 0 : located->second;
    }

private:
    void serve_loop() {
        while (!stop_.load(std::memory_order_acquire)) {
            SOCKET client = accept(listener_, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                return;
            }
            std::string request;
            char buffer[4096];
            while (request.find("\r\n\r\n") == std::string::npos) {
                const int received = recv(client, buffer, sizeof(buffer), 0);
                if (received <= 0) {
                    break;
                }
                request.append(buffer, static_cast<std::size_t>(received));
            }
            const std::size_t header_end = request.find("\r\n\r\n");
            if (header_end == std::string::npos) {
                closesocket(client);
                continue;
            }
            const std::string head = request.substr(0, header_end);
            std::string path;
            const std::size_t first = head.find(' ');
            const std::size_t second =
                first == std::string::npos
                ? std::string::npos
                : head.find(' ', first + 1);
            if (second != std::string::npos) {
                path = head.substr(first + 1, second - first - 1);
            }
            std::string body;
            int status = 200;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                ++requests_[path];
                const auto located = bodies_.find(path);
                if (located != bodies_.end()) {
                    body = located->second;
                } else {
                    status = 404;
                }
            }
            const std::string reason =
                status == 200 ? "OK" : "Not Found";
            std::ostringstream header;
            header << "HTTP/1.1 " << status << " " << reason << "\r\n"
                   << "Content-Type: application/octet-stream\r\n"
                   << "Content-Length: " << body.size() << "\r\n"
                   << "Connection: close\r\n\r\n";
            const std::string response = header.str() + body;
            std::size_t sent = 0;
            while (sent < response.size()) {
                const int written = send(
                    client,
                    response.data() + sent,
                    static_cast<int>(response.size() - sent),
                    0);
                if (written <= 0) {
                    break;
                }
                sent += static_cast<std::size_t>(written);
            }
            shutdown(client, SD_BOTH);
            closesocket(client);
        }
    }

    SOCKET listener_ = INVALID_SOCKET;
    int port_ = 0;
    bool winsock_ready_ = false;
    std::atomic<bool> stop_{false};
    std::thread worker_;
    mutable std::mutex mutex_;
    std::map<std::string, std::string> bodies_;
    std::map<std::string, int> requests_;
};

std::string read_file(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(
        std::istreambuf_iterator<char>(input),
        std::istreambuf_iterator<char>());
}

void write_file(const fs::path& path, const std::string& content) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(content.data(), static_cast<std::streamsize>(content.size()));
    CHECK(output.good());
}

std::string sha256_file_hex(const fs::path& path) {
    HANDLE file = CreateFileW(
        path.wstring().c_str(),
        GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return {};
    }
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok =
        BCryptOpenAlgorithmProvider(
            &algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0;
    if (ok) {
        ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    }
    std::vector<unsigned char> buffer(65536);
    DWORD read_bytes = 0;
    while (ok &&
           ReadFile(
               file,
               buffer.data(),
               static_cast<DWORD>(buffer.size()),
               &read_bytes,
               nullptr) != 0 &&
           read_bytes > 0) {
        ok = BCryptHashData(hash, buffer.data(), read_bytes, 0) == 0;
    }
    unsigned char digest[32]{};
    if (ok) {
        ok = BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
    }
    if (hash != nullptr) {
        BCryptDestroyHash(hash);
    }
    if (algorithm != nullptr) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    CloseHandle(file);
    if (!ok) {
        return {};
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(sizeof(digest) * 2);
    for (const unsigned char byte : digest) {
        hex.push_back(kHex[byte >> 4]);
        hex.push_back(kHex[byte & 0x0f]);
    }
    return hex;
}

// 受控完整包：把夹具目录打成 ZIP，成员前缀与真实发行包一致。
fs::path make_zip_from_directory(
    const fs::path& pack_root,
    const std::string& locale,
    const fs::path& zip_path) {
    fs::create_directories(zip_path.parent_path());
    remove_fixture_file(zip_path);
    HANDLE file = CreateFileW(
        zip_path.wstring().c_str(),
        GENERIC_WRITE | GENERIC_READ,
        FILE_SHARE_READ,
        nullptr,
        CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    CHECK(file != INVALID_HANDLE_VALUE);
    const auto write_callback =
        [](void* opaque, mz_uint64 offset, const void* buffer, size_t length)
        -> size_t {
            HANDLE handle = *static_cast<HANDLE*>(opaque);
            LARGE_INTEGER position{};
            position.QuadPart = static_cast<LONGLONG>(offset);
            if (SetFilePointerEx(handle, position, nullptr, FILE_BEGIN) == 0) {
                return 0;
            }
            DWORD written = 0;
            if (WriteFile(
                    handle,
                    buffer,
                    static_cast<DWORD>(length),
                    &written,
                    nullptr) == 0) {
                return 0;
            }
            return written;
        };
    mz_zip_archive archive{};
    archive.m_pWrite = write_callback;
    archive.m_pIO_opaque = &file;
    if (file == INVALID_HANDLE_VALUE ||
        !mz_zip_writer_init_v2(&archive, 0, 0)) {
        CloseHandle(file);
        return {};
    }
    for (const auto& entry : fs::directory_iterator(pack_root)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        const std::string member_name =
            (fs::path(locale) / entry.path().filename()).generic_string();
        const std::string bytes = read_file(entry.path());
        const int ok = mz_zip_writer_add_mem(
            &archive,
            member_name.c_str(),
            bytes.data(),
            bytes.size(),
            static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION));
        CHECK(ok != 0);
    }
    mz_zip_writer_finalize_archive(&archive);
    mz_zip_writer_end(&archive);
    CloseHandle(file);
    return zip_path;
}

// 受控语言包夹具：复用仓库内的官方演示身份库与 pack.json 形状。
fs::path fixture_directory(const std::string& name) {
    const fs::path directory = output_root() / name;
    remove_fixture_tree(directory);
    const fs::path fixtures =
        source_root() / "native" / "resources" / "tests" / "fixtures";
    fs::create_directories(directory);
    const fs::path radio =
        fixtures / "official_demo_native_identity.sqlite";
    const fs::path music =
        fixtures / "official_demo_music_identity.sqlite";
    CHECK(fs::copy_file(
        radio,
        directory / "radio.sqlite",
        fs::copy_options::overwrite_existing));
    CHECK(fs::copy_file(
        music,
        directory / "music.sqlite",
        fs::copy_options::overwrite_existing));
    write_file(
        directory / "pack.json",
        "{\"schema_version\":1,\"locale\":\"es-419\","
        "\"native_name\":\"Espanol\",\"pack_tier\":\"approved\","
        "\"subtitle_revision\":\"1.4.2\","
        "\"updated_at\":\"2026-12-29T00:00:00Z\"}\n");
    return directory;
}

std::map<std::string, ExpectedIdentity> fixture_expected() {
    return {
        {"radio", ExpectedIdentity{"radio", "demo-audio-rev-v1"}},
        {"music", ExpectedIdentity{"music", "demo-audio-rev-v1"}},
    };
}

struct ControlledRelease {
    fs::path companion;
    fs::path zip_path;
    std::string repository = "leonidaradio/controlled-release";
    std::string release_tag = "v9.9.9";
    std::string index_path;
    std::string bundle_path;
    std::string bundle_prefix;
    std::string index_url;
    std::string index_text;
};

// 受控发行源索引：仓库、标签与完整包地址都指向同一个 loopback 来源，
// 完整包的字节数与 SHA-256 由测试自己产出的 ZIP 决定。
ControlledRelease make_controlled_release(
    const std::string& name,
    const std::string& base) {
    ControlledRelease release;
    release.companion = output_root() / name / "LeonidaRadio";
    remove_fixture_tree(output_root() / name);
    const fs::path external = fixture_directory(name + "-external");
    release.zip_path = make_zip_from_directory(
        external, "es-419", output_root() / name / "pack.es-419.zip");
    const std::uint64_t bytes =
        static_cast<std::uint64_t>(fs::file_size(release.zip_path));
    const std::string sha = sha256_file_hex(release.zip_path);
    release.index_path = "/" + release.release_tag + "/index.json";
    release.bundle_path = "/" + release.release_tag + "/pack.es-419.zip";
    release.bundle_prefix = base + "/" + release.release_tag + "/";
    release.index_url = base + release.index_path;
    std::ostringstream json;
    json << "{\n  \"schema_version\": 1,\n"
         << "  \"generated_at\": \"2026-12-29T00:00:00Z\",\n"
         << "  \"repository\": \"" << release.repository << "\",\n"
         << "  \"release_tag\": \"" << release.release_tag << "\",\n"
         << "  \"packs\": [\n";
    const char* resources[] = {"radio", "music"};
    for (std::size_t index = 0; index < 2; ++index) {
        json << "    {\n      \"locale\": \"es-419\",\n"
             << "      \"native_name\": \"Espanol\",\n"
             << "      \"resource_id\": \"" << resources[index] << "\",\n"
             << "      \"audio_revision\": \"demo-audio-rev-v1\",\n"
             << "      \"subtitle_revision\": \"1.4.2\",\n"
             << "      \"tier\": \"approved\",\n"
             << "      \"bundle_zip\": {\n"
             << "        \"filename\": \"pack.es-419.zip\",\n"
             << "        \"url\": \"" << release.bundle_prefix
             << "pack.es-419.zip\",\n"
             << "        \"sha256\": \"" << sha << "\",\n"
             << "        \"bytes\": " << bytes << "\n"
             << "      },\n"
             << "      \"sqlite\": null,\n      \"srt_zip\": null,\n"
             << "      \"resource_revision\": 1\n    }"
             << (index == 0 ? ",\n" : "\n");
    }
    json << "  ]\n}\n";
    release.index_text = json.str();
    return release;
}

// 组合纵切一：干净安装 → 引导里取回发行目录 → 看见并改选完整语言包
// → 真实下载、校验、安装、关联并启用。
void test_guidance_selects_and_downloads_release_pack() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::string base =
        "http://127.0.0.1:" + std::to_string(server.port());
    ControlledRelease release = make_controlled_release("online-selection", base);
    server.publish(release.index_path, release.index_text);
    server.publish(release.bundle_path, read_file(release.zip_path));

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    // 系统语言没有对应发行语言包：首选为空。
    options.preferred_locale.clear();
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;
    LanguageResourceService service(options);

    SettingsOptions ui_options;
    ui_options.config_path =
        output_root() / "online-selection" / "settings.json";
    ui_options.font_path = font_path();
    ui_options.register_hotkey = false;
    ui_options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    ui_options.resource_port = service.create_port(GetModuleHandleW(nullptr));

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(ui_options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(5000, [&]() { return controller->diagnostics().running; }));
    const HWND window = own_settings_window();
    CHECK(window != nullptr);
    open_settings_window(*controller);
    CHECK(controller->select_page(SettingsPage::resources));

    // 干净安装：没有任何可用语言包，缺库引导出现。
    CHECK(wait_for_settings_window(
        *controller,
        window,
        SettingsPage::resources,
        8000,
        [&]() {
            const auto diag = controller->diagnostics();
            return diag.resource_guidance_visible &&
                diag.resource_guidance_active;
        }));
    {
        const auto diag = controller->diagnostics();
        CHECK(diag.resources.preferred_locale.empty());
        CHECK(diag.resources.packs.empty());
        CHECK(diag.resources.release_packs.empty());
    }

    // 点击在线入口：真实取回发行索引。
    CHECK(click_rect(
        window, controller->diagnostics().resource_action_rects[0]));
    CHECK(wait_until(15000, [&]() {
        return controller->diagnostics().resources.release_packs.size() == 1;
    }));
    CHECK(server.request_count(release.index_path) >= 1);
    {
        const auto diag = controller->diagnostics();
        CHECK(diag.resources.release_packs.size() == 1);
        if (diag.resources.release_packs.size() == 1) {
            CHECK(diag.resources.release_packs[0].locale == "es-419");
        }
        // 引导卡片仍在，但列表区域已经交给发行包行。
        CHECK(diag.resource_guidance_visible);
    }
    // 列表内容在重绘帧里写出：等这一帧真的画出一行发行包。
    CHECK(wait_until(5000, [&]() {
        return controller->diagnostics().resource_list_rows_drawn == 1;
    }));

    // 选中发行包行并下载：真实 HTTP 下载、校验、安装、关联并启用。
    {
        const auto diag = controller->diagnostics();
        const RECT row{
            diag.resource_list_rect.left,
            diag.resource_list_rect.top,
            diag.resource_list_rect.right,
            diag.resource_list_rect.top + 58};
        CHECK(click_rect(window, row));
        pump_messages(20);
    }
    CHECK(click_rect(
        window, controller->diagnostics().resource_action_rects[0]));
    CHECK(wait_until(30000, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resources.selected_locale.has_value() &&
            *diag.resources.selected_locale == "es-419";
    }));
    CHECK(server.request_count(release.bundle_path) >= 1);
    {
        const auto diag = controller->diagnostics();
        CHECK(diag.resources.selected_locale.has_value());
        CHECK(diag.resources.packs.size() == 1);
        if (diag.resources.packs.size() == 1) {
            CHECK(diag.resources.packs[0].selected);
        }
        CHECK(diag.resources.task.failed_count == 0);
        CHECK(diag.resources.download.failure_reason.empty());
        // 语言包已启用，缺库引导退场。
        CHECK(!diag.resource_guidance_visible);
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(5000));
    pump_messages(60);
    service.request_stop();
}

// 组合纵切二：在线请求被真实服务立即拒绝时，设置侧必须结算为失败。
void test_rejected_online_request_is_counted_as_failure() {
    LocalReleaseServer server;
    CHECK(server.port() > 0);
    const std::string base =
        "http://127.0.0.1:" + std::to_string(server.port());
    ControlledRelease release = make_controlled_release("online-rejected", base);
    server.publish(release.index_path, release.index_text);

    LanguageResourceServiceOptions options;
    options.companion_directory = release.companion;
    options.expected_by_resource = fixture_expected();
    // 首选为空且请求也没有指定语言：服务会立即拒绝这次下载。
    options.preferred_locale.clear();
    options.release_source.index_url = release.index_url;
    options.release_source.repository = release.repository;
    options.release_source.release_tag = release.release_tag;
    options.release_source.bundle_url_prefix = release.bundle_prefix;
    LanguageResourceService service(options);

    SettingsOptions ui_options;
    ui_options.config_path =
        output_root() / "online-rejected" / "settings.json";
    ui_options.font_path = font_path();
    ui_options.register_hotkey = false;
    ui_options.hud_port.apply =
        [](const SettingsState&, leonidaradio::hud::HudScene&) { return true; };
    ui_options.resource_port = service.create_port(GetModuleHandleW(nullptr));

    std::unique_ptr<SettingsController> controller;
    CHECK(SettingsController::start(ui_options, controller));
    if (!controller) {
        return;
    }
    CHECK(wait_until(5000, [&]() { return controller->diagnostics().running; }));
    CHECK(controller->request_resource(
        {ResourceRequestKind::download_release, L"", ""}));
    CHECK(wait_until(5000, [&]() {
        const auto diag = controller->diagnostics();
        return diag.resources.task.completed_count >= 1 &&
            !diag.resources.task.running;
    }));
    {
        const auto diag = controller->diagnostics();
        // 立即拒绝不是成功：失败数增加且失败原因留在任务状态里。
        CHECK(diag.resources.task.completed_count == 1);
        CHECK(diag.resources.task.failed_count == 1);
        CHECK(diag.resources.task.last_error ==
              L"未确定首选语言，无法选择下载包。");
        CHECK(diag.resource_guidance_status ==
              L"未确定首选语言，无法选择下载包。");
        CHECK(diag.resource_guidance_status_error);
        // 服务本身仍然健康：availability 不该因为一次被拒的请求降级。
        CHECK(diag.resources.availability == ResourceServiceAvailability::ready);
    }

    controller->request_stop();
    CHECK(controller->wait_until_exited(5000));
    pump_messages(60);
    service.request_stop();
}

}  // namespace

int main(int argc, char** argv) {
    const std::string scenario = argc > 1 ? argv[1] : "guidance-selection";
    std::fprintf(stderr, "RUN online-selection-wiring scenario=%s\n",
                 scenario.c_str());
    if (scenario == "guidance-selection") {
        test_guidance_selects_and_downloads_release_pack();
    } else if (scenario == "rejected-request") {
        test_rejected_online_request_is_counted_as_failure();
    } else {
        std::fprintf(stderr, "unknown scenario %s\n", scenario.c_str());
        return 2;
    }
    if (failures != 0) {
        std::fprintf(stderr, "%d online selection checks failed\n", failures);
        return 1;
    }
    std::puts("Online selection wiring tests passed.");
    return 0;
}
