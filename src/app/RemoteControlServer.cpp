#include <iostream>
#include <cydaw/base/Socket.h>
#include <cydaw/base/EventLoop.h>
#include <cydaw/base/Thread.h>
#include <cydaw/base/File.h>
#include "RemoteControlServer.h"



#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <memory>
#include <random>
#include <string_view>
#include <thread>
#include <utility>

#if defined(_WIN32)
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
 #include <sddl.h>
 #if defined(_MSC_VER)
  #pragma comment(lib, "advapi32.lib")
 #endif
#else
 #include <fcntl.h>
 #include <sys/stat.h>
 #include <unistd.h>
#endif

namespace cydaw::app {

namespace {
cydaw::base::Text failure(const cydaw::base::Text& message)
{
    auto* object = new cydaw::base::Object();
    object->setProperty("ok", false);
    object->setProperty("error", message);
    return cydaw::base::JSON::toString(cydaw::base::Value(object), true);
}

// 256 bits of the system's random source, in hexadecimal.
cydaw::base::Text randomToken()
{
    std::random_device source;
    std::string text;
    for (auto word = 0; word < 8; ++word) {
        const auto bits = static_cast<std::uint32_t>(source());
        for (auto shift = 28; shift >= 0; shift -= 4)
            text += "0123456789abcdef"[(bits >> shift) & 15u];
    }
    return cydaw::base::Text(text.c_str());
}

// As long whatever the first differing character is.
bool sameToken(const std::string& given, const std::string& expected)
{
    auto difference = given.size() ^ expected.size();
    for (std::size_t i = 0; i < given.size(); ++i)
        difference |= static_cast<std::size_t>(static_cast<unsigned char>(given[i])
                                               ^ static_cast<unsigned char>(expected[i % expected.size()]));
    return difference == 0;
}

#if defined(_WIN32)
// The rights of a file only this user (and the system) may open, whatever its
// folder grants: a portable copy may live in a folder everyone reads.
struct PrivateSecurity {
    PSECURITY_DESCRIPTOR descriptor {};
    SECURITY_ATTRIBUTES attributes {};

    PrivateSecurity()
    {
        HANDLE token {};
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
            return;
        DWORD size {};
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<std::byte> user(size);
        LPWSTR sid {};
        if (size > 0 && GetTokenInformation(token, TokenUser, user.data(), size, &size)
            && ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(user.data())->User.Sid, &sid)) {
            const auto rules = L"D:P(A;;FA;;;" + std::wstring(sid) + L")(A;;FA;;;SY)";
            LocalFree(sid);
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(rules.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
                attributes = { sizeof(attributes), descriptor, FALSE };
        }
        CloseHandle(token);
    }
    ~PrivateSecurity()
    {
        if (descriptor != nullptr)
            LocalFree(descriptor);
    }
    PrivateSecurity(const PrivateSecurity&) = delete;
    PrivateSecurity& operator=(const PrivateSecurity&) = delete;
};
#endif

// Written under a name of its own, already private, then put in place: the
// token is at no moment in a file others may read.
bool writePrivateFile(const cydaw::base::File& file, const std::string& text)
{
    if (file.getParentDirectory().createDirectory().failed())
        return false;
    const auto staged = file.getSiblingFile(file.getFileName() + "." + randomToken().substring(0, 12));
#if defined(_WIN32)
    PrivateSecurity security;
    if (security.descriptor == nullptr)
        return false;
    const auto stagedName = staged.getFullPathName().toWideString();
    const auto handle = CreateFileW(stagedName.c_str(), GENERIC_WRITE, 0, &security.attributes, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return false;
    DWORD written {};
    const auto complete = WriteFile(handle, text.data(), static_cast<DWORD>(text.size()), &written, nullptr)
                          && written == text.size();
    CloseHandle(handle);
    if (complete && MoveFileExW(stagedName.c_str(), file.getFullPathName().toWideString().c_str(), MOVEFILE_REPLACE_EXISTING))
        return true;
#else
    const auto stagedName = staged.getFullPathName().toStdString();
    const auto handle = ::open(stagedName.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (handle < 0)
        return false;
    const auto complete = ::write(handle, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    ::close(handle);
    if (complete && ::rename(stagedName.c_str(), file.getFullPathName().toStdString().c_str()) == 0)
        return true;
#endif
    (void) staged.deleteFile();
    return false;
}

constexpr auto tokenVariable = "CYDAW_CONTROL_TOKEN";
} // namespace

cydaw::base::File RemoteControlServer::tokenFile(const int port)
{
    return cydaw::base::File::getSpecialLocation(cydaw::base::File::userApplicationDataDirectory)
        .getChildFile("CyDAW")
        .getChildFile("control-" + cydaw::base::Text(port) + ".token");
}

RemoteControlServer::Access RemoteControlServer::sessionAccess(const int port, const bool automated)
{
    // Told apart from a variable that is there and empty: that one asks for a
    // port without a token.
    const cydaw::base::Text absent("(none)");
    const auto given = cydaw::base::SystemStats::getEnvironmentVariable(tokenVariable, absent);
    if (given != absent)
        return { given.trim(), {} };
    if (automated)
        return {};
    return { randomToken(), tokenFile(port) };
}

RemoteControlServer::RemoteControlServer(const int port, Handler handler, cydaw::base::Text token)
    : RemoteControlServer(port, std::move(handler), Access { std::move(token), {} }, Limits {})
{
}

RemoteControlServer::RemoteControlServer(const int port, Handler handler, Access access)
    : RemoteControlServer(port, std::move(handler), std::move(access), Limits {})
{
}

RemoteControlServer::RemoteControlServer(const int port, Handler handler, Access access, const Limits limits)
    : cydaw::base::Thread("CyDAW remote control"),
      port_(port),
      handler_(std::move(handler)),
      access_(std::move(access)),
      limits_(limits)
{
    if (port_ <= 0)
        return;
    listening_ = listener_.createListener(port_, "127.0.0.1");
    // Once the port is ours: another CyDAW on it keeps its own token.
    auto published = true;
    if (listening_ && access_.file != cydaw::base::File {})
        published = writePrivateFile(access_.file, access_.token.toStdString() + "\n");
    if (listening_)
        startThread();
    std::clog << (
        listening_ ? "remote control: listening on 127.0.0.1:"
                         + cydaw::base::Text(port_)
                         + (access_.token.isEmpty() ? " (no token asked for)" : "")
                   : "remote control: port " + cydaw::base::Text(port_)
                         + " is not available") << "\n";
    if (!published)
        std::clog << "remote control: the session's token could not be written to "
                         + access_.file.getFullPathName() << "\n";
}

RemoteControlServer::~RemoteControlServer()
{
    signalThreadShouldExit();
    // While the port is still ours: a CyDAW taking it next writes its own.
    if (listening_ && access_.file != cydaw::base::File {}
        && access_.file.loadFileAsString().trim() == access_.token)
        (void) access_.file.deleteFile();
    listener_.close();
    stopThread(3'000);
    // An answer being given goes out first (the one to "quit", on a busy
    // computer); a client that no longer reads is not waited for.
    for (auto waited = 0; waited < 1'000
                          && std::ranges::any_of(clients_, [](const auto& client) { return !client->finished.load(); });
         waited += 10)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    for (const auto& client : clients_)
        client->socket->interrupt();
    for (const auto& client : clients_)
        if (client->thread.joinable())
            client->thread.join();
}

void RemoteControlServer::forgetFinished()
{
    std::erase_if(clients_, [](const auto& client) {
        if (!client->finished.load())
            return false;
        client->thread.join();
        return true;
    });
}

void RemoteControlServer::run()
{
    while (!threadShouldExit()) {
        std::unique_ptr<cydaw::base::StreamingSocket> socket(
            listener_.waitForNextConnection());
        if (socket == nullptr) {
            if (threadShouldExit())
                break;
            wait(50);
            continue;
        }
        forgetFinished();
        // A client that no longer reads does not keep its thread for ever.
        socket->setWriteTimeout(10'000);
        if (clients_.size() >= limits_.clients) {
            const auto refusal = failure("too many clients on the control port") + "\n";
            (void) socket->write(refusal.toRawUTF8(), static_cast<int>(refusal.getNumBytesAsUTF8()));
            socket->closeAfterAnswer(250);
            continue;
        }
        auto client = std::make_unique<Client>();
        client->socket = std::move(socket);
        client->thread = std::thread([this, served = client.get()] {
            serve(*served->socket);
            served->socket->close();
            served->finished.store(true);
        });
        clients_.push_back(std::move(client));
    }
}

void RemoteControlServer::serve(cydaw::base::StreamingSocket& client)
{
    using Clock = std::chrono::steady_clock;
    const auto send = [&client](const cydaw::base::Text& reply) {
        const auto line = reply + "\n";
        const auto length = static_cast<int>(line.getNumBytesAsUTF8());
        return client.write(line.toRawUTF8(), length) == length;
    };
    std::string buffer;
    std::vector<char> chunk(64 * 1024);
    // Where the search for the end of the line goes on from.
    std::size_t searched = 0;
    // A connection starts with a JSON object. One that starts otherwise (a web
    // page's request: "POST / HTTP/1.1"…) is closed before anything it carries
    // is read, so a page in a browser cannot drive CyDAW through its body.
    auto first = true;
    auto heard = Clock::now();
    while (!threadShouldExit() && client.isConnected()) {
        const auto ready = client.waitUntilReady(true, 200);
        if (ready < 0)
            break;
        if (ready == 0) {
            const auto allowed = std::chrono::milliseconds(first ? limits_.firstRequestMs : limits_.idleMs);
            if (Clock::now() - heard > allowed)
                break;
            continue;
        }
        const auto count = client.read(chunk.data(), static_cast<int>(chunk.size()), false);
        if (count <= 0)
            break;
        heard = Clock::now();
        buffer.append(chunk.data(), static_cast<std::size_t>(count));
        if (first) {
            const auto start = buffer.find_first_not_of(" \t\r\n");
            if (start != std::string::npos && buffer[start] != '{')
                return;
        }
        for (;;) {
            const auto newline = buffer.find('\n', searched);
            if (newline == std::string::npos) {
                searched = buffer.size();
                break;
            }
            const auto line = cydaw::base::Text::fromUTF8(buffer.data(), static_cast<int>(newline)).trim();
            buffer.erase(0, newline + 1);
            searched = 0;
            if (line.isEmpty())
                continue;
            if (std::exchange(first, false) && !line.startsWithChar('{'))
                return;
            if (!send(respond(line)))
                return;
            heard = Clock::now();
        }
        if (buffer.size() > limits_.lineBytes) {
            (void) send(failure("the request is longer than "
                                + cydaw::base::Text(static_cast<int>(limits_.lineBytes / (1024u * 1024u)))
                                + " MiB: give a file's path rather than its content"));
            client.closeAfterAnswer(1'000);
            return;
        }
    }
}

cydaw::base::Text RemoteControlServer::respond(const cydaw::base::Text& line) const
{
    const auto request = cydaw::base::JSON::parse(line);
    if (request.getDynamicObject() == nullptr)
        return failure("the request is not a JSON object");
    if (!handler_)
        return failure("no handler");
    if (access_.token.isNotEmpty()
        && !sameToken(request.getProperty("token", cydaw::base::Value()).toString().toStdString(), access_.token.toStdString()))
        return failure(access_.file == cydaw::base::File {}
                           ? cydaw::base::Text("the request carries no valid token (CYDAW_CONTROL_TOKEN)")
                           : "the request carries no valid token: this session's is in " + access_.file.getFullPathName());
    // Answered on the message thread; the socket thread waits, and gives
    // up rather than hang on a modal dialog.
    struct Pending {
        cydaw::base::Value response;
        cydaw::base::WaitableEvent done;
        // Given up on (too late, or CyDAW closing): not run when its turn
        // comes, so a client trying again does not have it done twice.
        enum State { queued, running, abandoned };
        std::atomic<State> state { queued };
    };
    auto pending = std::make_shared<Pending>();
    cydaw::base::EventLoop::post([pending, request, handler = handler_] {
        auto expected = Pending::queued;
        if (!pending->state.compare_exchange_strong(expected, Pending::running))
            return;
        pending->response = handler(request);
        pending->done.signal();
    });
    // Waited for in slices: a CyDAW closing does not wait for it.
    auto answered = false;
    for (auto waited = 0; waited < 30'000 && !answered && !threadShouldExit(); waited += 100)
        answered = pending->done.wait(100);
    // (Answered just as CyDAW closes.)
    answered = answered || pending->done.wait(0);
    if (!answered) {
        auto expected = Pending::queued;
        // A legacy synchronous export may legitimately take minutes. Keep
        // the queue timeout, but never declare a started export abandoned.
        if (!pending->state.compare_exchange_strong(expected, Pending::abandoned)
            && request["cmd"].toString() == "render_arrangement")
            while (!answered && !threadShouldExit())
                answered = pending->done.wait(100);
    }
    if (!answered) {
        return failure(threadShouldExit() ? "the application is closing" : "the application did not answer within 30 s");
    }
    if (auto* object = pending->response.getDynamicObject();
        object != nullptr && request.hasProperty("id"))
        object->setProperty("id", request["id"]);
    const auto encoded = cydaw::base::JSON::toString(pending->response, true);
    if (encoded.isNotEmpty()) return encoded;
    cydaw::base::MemoryOutputStream diagnostic;
    const auto result = cydaw::base::JSON::writeToStream(diagnostic, pending->response, true);
    return failure("The response could not be encoded: " + result.getErrorMessage());
}

} // namespace cydaw::app
