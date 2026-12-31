#pragma once

// 受控发行源：本机 loopback HTTP 服务。真实 socket、真实 HTTP 响应，
// 索引与完整包都真的从网络上取回，不在内存里伪造"已下载"。
// 供资源服务隔离测试与生产接线测试共用，避免第二套网络实现。

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

namespace leonidaradio::test_support {

struct ReleaseBody {
    std::string bytes;
};

class LocalReleaseServer {
public:
    LocalReleaseServer() {
        WSADATA winsock = {};
        if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) {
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
        if (bind(listener_, reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == SOCKET_ERROR ||
            listen(listener_, 8) == SOCKET_ERROR) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return;
        }
        int address_length = sizeof(address);
        if (getsockname(listener_, reinterpret_cast<sockaddr*>(&address),
                        &address_length) != 0) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
            return;
        }
        port_ = ntohs(address.sin_port);
        const SOCKET listener = listener_;
        worker_ = std::thread([this, listener] { serve_loop(listener); });
    }

    ~LocalReleaseServer() {
        stop_.store(true, std::memory_order_release);
        // 客户端被取消后可能留下一个不再发送数据的连接：析构时只做
        // shutdown 唤醒阻塞调用，SOCKET 句柄始终由工作线程唯一关闭。
        {
            std::lock_guard<std::mutex> guard(mutex_);
            if (client_ != INVALID_SOCKET) {
                shutdown(client_, SD_BOTH);
            }
        }
        if (worker_.joinable()) {
            worker_.join();
        }
        // listener 同样等工作线程停止使用后再关闭，避免与 accept/select 并发。
        if (listener_ != INVALID_SOCKET) {
            closesocket(listener_);
            listener_ = INVALID_SOCKET;
        }
        if (winsock_ready_) {
            WSACleanup();
        }
    }

    LocalReleaseServer(const LocalReleaseServer&) = delete;
    LocalReleaseServer& operator=(const LocalReleaseServer&) = delete;

    [[nodiscard]] int port() const noexcept { return port_; }

    void publish(const std::string& path, ReleaseBody body) {
        std::lock_guard<std::mutex> guard(mutex_);
        bodies_[path] = std::move(body);
    }

    void fail_first(const std::string& path, int count) {
        std::lock_guard<std::mutex> guard(mutex_);
        failures_[path] = count;
    }

    void set_chunk_delay(std::chrono::milliseconds delay) {
        std::lock_guard<std::mutex> guard(mutex_);
        chunk_delay_ = delay;
    }

    // 受控中断：下一个该路径的请求只发出正文的前 limit 字节就断开连接，
    // 响应仍声明完整长度。客户端据此看到真实的中途中断，而不是被拒。
    void interrupt_next_request(const std::string& path, std::size_t limit) {
        std::lock_guard<std::mutex> guard(mutex_);
        interruptions_[path] = limit;
    }

    [[nodiscard]] int request_count(const std::string& path) const {
        std::lock_guard<std::mutex> guard(mutex_);
        const auto located = requests_.find(path);
        return located == requests_.end() ? 0 : located->second;
    }

private:
    void serve_loop(SOCKET listener) {
        while (!stop_.load(std::memory_order_acquire)) {
            fd_set readable;
            FD_ZERO(&readable);
            FD_SET(listener, &readable);
            timeval timeout = {};
            timeout.tv_usec = 50 * 1000;
            const int ready =
                select(0, &readable, nullptr, nullptr, &timeout);
            if (ready == SOCKET_ERROR) {
                return;
            }
            if (ready == 0) {
                continue;
            }
            SOCKET client = accept(listener, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                return;
            }
            {
                std::lock_guard<std::mutex> guard(mutex_);
                client_ = client;
            }
            if (stop_.load(std::memory_order_acquire)) {
                close_client(client);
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
            std::string path;
            if (header_end != std::string::npos) {
                std::istringstream lines(request.substr(0, header_end));
                std::string method;
                std::getline(lines, method, ' ');
                std::getline(lines, path, ' ');
            }
            ReleaseBody body;
            bool known = false;
            int status = 200;
            std::size_t interruption = 0;
            {
                std::lock_guard<std::mutex> guard(mutex_);
                requests_[path] += 1;
                const auto located = bodies_.find(path);
                if (located != bodies_.end()) {
                    body = located->second;
                    known = true;
                }
                const auto failing = failures_.find(path);
                if (failing != failures_.end() && failing->second > 0) {
                    --failing->second;
                    status = 503;
                }
                const auto interrupted = interruptions_.find(path);
                if (interrupted != interruptions_.end()) {
                    interruption = interrupted->second;
                    interruptions_.erase(interrupted);
                }
            }
            if (status != 200 || !known) {
                const std::string header =
                    "HTTP/1.1 " + std::to_string(status) + " " +
                    (status == 503 ? "Service Unavailable" : "Not Found") +
                    "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
                send_all(client, header);
                close_client(client);
                continue;
            }
            const std::string header =
                "HTTP/1.1 200 OK\r\nContent-Length: " +
                std::to_string(body.bytes.size()) +
                "\r\nConnection: close\r\n\r\n";
            send_all(client, header);
            constexpr std::size_t kChunkSize = 512;
            std::size_t sent_bytes = 0;
            for (std::size_t offset = 0; offset < body.bytes.size();
                 offset += kChunkSize) {
                // 客户端取消后不再需要把剩余内容发完：停止标志必须能打断发送。
                if (stop_.load(std::memory_order_acquire)) {
                    break;
                }
                const std::chrono::milliseconds delay = [&]() {
                    std::lock_guard<std::mutex> guard(mutex_);
                    return chunk_delay_;
                }();
                if (delay.count() > 0) {
                    std::this_thread::sleep_for(delay);
                }
                if (interruption > 0 &&
                    sent_bytes + kChunkSize > interruption) {
                    // 中途中断：只发到中断点就断开，响应仍声明完整长度。
                    const std::size_t remaining = interruption - sent_bytes;
                    send_all(client, body.bytes.substr(offset, remaining));
                    break;
                }
                send_all(client, body.bytes.substr(offset, kChunkSize));
                sent_bytes += kChunkSize;
            }
            close_client(client);
        }
    }

    void close_client(SOCKET client) {
        std::lock_guard<std::mutex> guard(mutex_);
        if (client_ == client) {
            client_ = INVALID_SOCKET;
        }
        closesocket(client);
    }

    static void send_all(SOCKET client, const std::string& bytes) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
            const int sent = send(client, bytes.data() + offset,
                                  static_cast<int>(bytes.size() - offset), 0);
            if (sent <= 0) {
                return;
            }
            offset += static_cast<std::size_t>(sent);
        }
    }

    std::map<std::string, ReleaseBody> bodies_;
    std::map<std::string, int> failures_;
    std::map<std::string, int> requests_;
    std::map<std::string, std::size_t> interruptions_;
    mutable std::mutex mutex_;
    std::chrono::milliseconds chunk_delay_{30};
    SOCKET listener_ = INVALID_SOCKET;
    SOCKET client_ = INVALID_SOCKET;
    int port_ = 0;
    bool winsock_ready_ = false;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

}  // namespace leonidaradio::test_support
