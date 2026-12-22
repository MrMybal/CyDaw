#include <cydaw/base/Socket.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/File.h>
#pragma once



#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace cydaw::app {

// The local control port an agent talks to (see tools/mcp): one JSON
// object per line in, one per line out, every request answered on the
// message thread. Listens on the loopback address only. Several clients are
// served at once: one that stays silent holds nobody up, and is let go of
// after a while.
class RemoteControlServer final : private cydaw::base::Thread {
public:
    using Handler = std::function<cydaw::base::Value(const cydaw::base::Value&)>;

    // What a request must carry to be answered, and where the programs of
    // this user find it.
    struct Access {
        // Empty: every program of this computer is answered.
        cydaw::base::Text token;
        // Written once the port is ours, readable by this user only, removed
        // when the server stops. None when the token is not of our making.
        cydaw::base::File file;
    };
    // The session's access: CYDAW_CONTROL_TOKEN when it is set (empty but
    // there: no token asked for), nothing for an automated session, else a
    // random token of this session's own in tokenFile(port).
    [[nodiscard]] static Access sessionAccess(int port, bool automated);
    // <settings>/CyDAW/control-<port>.token: tools/mcp reads it there.
    [[nodiscard]] static cydaw::base::File tokenFile(int port);

    // One request's length, and how long a client may say nothing.
    struct Limits {
        std::size_t lineBytes { 64u * 1024u * 1024u };
        int idleMs { 5 * 60 * 1000 };
        // Before its first request.
        int firstRequestMs { 30 * 1000 };
        std::size_t clients { 32 };
    };

    // With a token, a request must carry {"token": …} to be answered.
    RemoteControlServer(int port, Handler handler, Access access);
    RemoteControlServer(int port, Handler handler, Access access, Limits limits);
    RemoteControlServer(int port, Handler handler, cydaw::base::Text token = {});
    ~RemoteControlServer() override;

    [[nodiscard]] bool isListening() const noexcept { return listening_; }
    [[nodiscard]] int port() const noexcept { return port_; }

private:
    struct Client {
        std::unique_ptr<cydaw::base::StreamingSocket> socket;
        std::thread thread;
        std::atomic<bool> finished {};
    };

    void run() override;
    void serve(cydaw::base::StreamingSocket& client);
    void forgetFinished();
    // The reply to one line: the handler's answer, or why there is none.
    [[nodiscard]] cydaw::base::Text respond(const cydaw::base::Text& line) const;

    int port_ {};
    Handler handler_;
    Access access_;
    Limits limits_;
    cydaw::base::StreamingSocket listener_;
    // Touched by the accepting thread, then by the destructor once it ended.
    std::vector<std::unique_ptr<Client>> clients_;
    bool listening_ {};
};

} // namespace cydaw::app
