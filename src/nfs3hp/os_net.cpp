#include "os_net.h"

#include <SDL3/SDL.h>
#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>
#include <vector>

namespace nfs3hp
{
namespace os
{
namespace net
{

namespace
{

using nfs::Socket;

constexpr nfs::u16 kInetWord = 2;
constexpr nfs::u16 kIpxWord = 6;

Error failWith(Error error)
{
    Socket::setLastError(error);
    return error;
}

/* The numbers' range: past the threads' (0x40000001 on), below the files' (0x60000001 on, os_files.cpp). */
constexpr Handle kFirstNumber = 0x50000001;

/* What follows is never destroyed: the process may end (System.exit) with a game's thread still
 * waiting on a socket.  A call holds its socket while it runs: a close meanwhile lets the number
 * go, and the host's socket goes with the last call that holds it. */
std::mutex& s_heldLock = *new std::mutex;
std::unordered_map<Handle, std::shared_ptr<Socket>>& s_held = *new std::unordered_map<Handle, std::shared_ptr<Socket>>;
Handle s_next = kFirstNumber;
std::atomic<int> s_inUse{0};  // the sockets held and the names being looked up (mayWait)

Handle hold(Socket* socket)
{
    const std::lock_guard<std::mutex> guard(s_heldLock);
    const Handle number = s_next++;
    s_held.emplace(number, std::shared_ptr<Socket>(socket));
    ++s_inUse;
    return number;
}

/* The socket `handle` holds, or nullptr (notSocket) when it holds none. */
std::shared_ptr<Socket> find(Handle handle)
{
    {
        const std::lock_guard<std::mutex> guard(s_heldLock);
        const auto found = s_held.find(handle);
        if (found != s_held.end())
            return found->second;
    }
    Socket::setLastError(Error::notSocket);
    return nullptr;
}

/* The socket `handle` holds, its number let go, and closed: every wait on it ends within its
 * slice.  nullptr when it holds none. */
std::shared_ptr<Socket> closeNumber(Handle handle)
{
    std::shared_ptr<Socket> socket;
    {
        const std::lock_guard<std::mutex> guard(s_heldLock);
        const auto found = s_held.find(handle);
        if (found == s_held.end())
            return nullptr;
        socket = std::move(found->second);
        s_held.erase(found);
        --s_inUse;
    }
    socket->close();
    return socket;
}

/* A call in progress on a socket: close returns only once there is none. */
class Use
{
public:
    explicit Use(Socket* socket) : m_socket(socket) { if (m_socket) ++m_socket->users; }
    ~Use() { if (m_socket) --m_socket->users; }
    Use(const Use&) = delete;
    Use& operator=(const Use&) = delete;
private:
    Socket* m_socket;
};

/* The context let go while the calling thread waits on the network, so the
 * game's other threads run meanwhile. */
class Unlocked
{
public:
    Unlocked(App* app)
        :   m_app(app)
    {
        m_app->unlockContext();
    }
    ~Unlocked()
    {
        m_app->lockContext();
    }
    Unlocked(const Unlocked&) = delete;
    Unlocked& operator=(const Unlocked&) = delete;
private:
    App* m_app;
};

/* Waits for any of `events` on a socket: the events it has, or 0 once the
 * socket is closed under the wait.  A thread asked to stop meanwhile goes no
 * further (nfs::Stopped). */
int wait(App* app, Socket* socket, int events)
{
    Unlocked unlocked(app);
    for (;;)
    {
        if (socket->closed())
        {
            failWith(Error::interrupted);
            return 0;
        }
        int have = 0;
        if (Socket::poll(&socket, &events, &have, 1, 50) < 0)
            return 0;
        if (have)
            return have;
        nfs::stopIfAsked();
    }
}

/* A call on a socket the game left waiting: tried, and if it would block,
 * tried again each time the socket is ready, until it is done or fails. */
template <typename Call>
int blocking(App* app, Socket* socket, int event, Call call)
{
    for (;;)
    {
        const int result = call();
        if (result >= 0 || socket->nonBlocking || Socket::lastError() != Error::wouldBlock)
            return result;
        if (!wait(app, socket, event))
            return -1;
    }
}

/* A call's count as a Result: -1 and why, when it failed. */
Result resultOf(int value)
{
    return value < 0 ? Result::failed(Socket::lastError()) : Result{value, Error::none};
}

Error errorOf(int value)
{
    return value < 0 ? Socket::lastError() : Error::none;
}

/* The family a socket's addresses have, and fails for any other. */
bool fitting(Socket* socket, const Endpoint& endpoint)
{
    if (endpoint.family == (socket->ipx ? Family::ipx : Family::inet))
        return true;
    failWith(Error::familyNotSupported);
    return false;
}

Family familyOf(nfs::u16 word)
{
    return word == kInetWord ? Family::inet : word == kIpxWord ? Family::ipx : Family::other;
}

const char* dotted(std::uint32_t ip, char (&text)[16])
{
    SDL_snprintf(text, sizeof(text), "%u.%u.%u.%u", ip & 0xff, (ip >> 8) & 0xff, (ip >> 16) & 0xff, ip >> 24);
    return text;
}

/* What the sockets moved since the last line of it (saySums), and how evenly the other machines' input
 * packets came: a race takes 32 a second from each, and draws nothing new while one is late. */
struct Sums
{
    unsigned packetsIn = 0, bytesIn = 0, packetsOut = 0, bytesOut = 0;
    unsigned failed = 0;
    Error lastFailure = Error::none;
    unsigned gaps = 0, longGaps = 0;  // between two input packets of one machine; those over kLongGapNs
    Uint64 longestGap = 0;
    // Datagrams, from the network bringing one to the game taking it; those over kLongHeldNs.  A long gap
    // with nothing held here is the network's, not the game's.
    unsigned held = 0, longHeld = 0;
    Uint64 longestHeld = 0;
    unsigned askedAgain = 0, askedOfUs = 0;  // lost on the way here, and on the way from here
};
constexpr Uint64 kLongGapNs = 45 * SDL_NS_PER_MS;
constexpr Uint64 kLongHeldNs = 20 * SDL_NS_PER_MS;

/* When a machine's last input packet came: a TCP connection has one machine at its other end, an IPX socket
 * several, told apart by their addresses.  `at` 0 for none. */
struct InputFrom
{
    Handle socket = 0;
    std::uint32_t ip = 0;
    Uint64 at = 0;
};

std::atomic<bool> s_summing{false};  // debug mode only (startSums)
std::mutex s_sumsLock;               // the two below; held for a few words at a time
Sums s_sums;
InputFrom s_inputs[8];

/* The kind of the game's packet in `data` as it came, its first byte (netsession's packetCall): after the two
 * bytes of its length on a TCP connection; on IPX in a datagram of the session's data (0xea, "dat"), after the
 * six bytes its frame begins with.  -1 for what is none of the game's. */
int packetKind(const Socket* socket, const std::uint8_t* data, int size)
{
    if (!socket->ipx)
        return size > 2 ? data[2] : -1;
    static constexpr std::uint8_t kFrame[] = {0xea, 'd', 'a', 't', 0xfe};
    return size > 10 && std::memcmp(data, kFrame, sizeof(kFrame)) == 0 && data[5] != 0 ? data[10] : -1;
}

/* An input packet from `ip` on `handle` noted. */
void noteInput(Handle handle, std::uint32_t ip)
{
    InputFrom* entry = nullptr;
    for (InputFrom& one : s_inputs)
    {
        if (one.at != 0 && one.socket == handle && one.ip == ip)
        {
            entry = &one;
            break;
        }
        if (one.at == 0 && !entry)
            entry = &one;
    }
    if (!entry)
        return;
    const Uint64 now = SDL_GetTicksNS();
    if (entry->at != 0)
    {
        const Uint64 gap = now - entry->at;
        ++s_sums.gaps;
        if (gap > kLongGapNs)
            ++s_sums.longGaps;
        if (gap > s_sums.longestGap)
            s_sums.longestGap = gap;
    }
    *entry = InputFrom{handle, ip, now};
}

/* A datagram that lay here for `ns` before the game took it noted; below 0, the system does not say. */
void noteHeld(std::int64_t ns)
{
    if (ns < 0 || !s_summing.load(std::memory_order_relaxed))
        return;
    const std::lock_guard<std::mutex> guard(s_sumsLock);
    ++s_sums.held;
    if (Uint64(ns) > kLongHeldNs)
        ++s_sums.longHeld;
    if (Uint64(ns) > s_sums.longestHeld)
        s_sums.longestHeld = Uint64(ns);
}

/* A call past the traced ones: `result` the bytes it moved, or below 0 when it failed. */
void sumData(const Socket* socket, bool in, Handle handle, const void* bytes, int result, std::uint32_t ip)
{
    constexpr int kInputPacket = 6;
    const Error error = result < 0 ? Socket::lastError() : Error::none;
    const std::lock_guard<std::mutex> guard(s_sumsLock);
    if (result < 0)
    {
        ++s_sums.failed;
        s_sums.lastFailure = error;
        return;
    }
    (in ? s_sums.packetsIn : s_sums.packetsOut) += 1;
    (in ? s_sums.bytesIn : s_sums.bytesOut) += unsigned(result);
    if (in && packetKind(socket, static_cast<const std::uint8_t*>(bytes), result) == kInputPacket)
        noteInput(handle, socket->ipx ? ip : 0);
}

/* The first calls of each socket that moved data, into the log: how much was
 * asked, how much went, from or to where, and the first bytes of it -- enough
 * to see how far two machines got with each other.  16 of them, or 400 with
 * NFS_NET_TRACE (extra net_trace): an IPX join takes a few dozen before it
 * settles.  The ones after them are summed (sumData).  A call that would only
 * have blocked is left out, and of the sums a look that worked at what stays on
 * the socket too: one that failed is how a TCP connection's end shows. */
unsigned tracedCalls()
{
    static const unsigned count = []() {
        const char* value = SDL_getenv("NFS_NET_TRACE");
        return value && *value && *value != '0' ? 400u : 16u;
    }();
    return count;
}

void traceData(Socket* socket, const char* what, Handle handle, const void* bytes, int asked, int result,
               std::uint32_t ip = 0, std::uint16_t port = 0)
{
    if (result < 0 && Socket::lastError() == Error::wouldBlock)
        return;
    if (socket->traced >= tracedCalls())
    {
        if (s_summing.load(std::memory_order_relaxed) && (result < 0 || std::strcmp(what, "peek") != 0))
            sumData(socket, std::strncmp(what, "recv", 4) == 0, handle, bytes, result, ip);
        return;
    }
    ++socket->traced;
    char text[16];
    if (result < 0)
    {
        SDL_Log("[NET] %s 0x%x %d: error %d", what, unsigned(handle), asked, int(Socket::lastError()));
        return;
    }
    const std::uint8_t* data = static_cast<const std::uint8_t*>(bytes);
    char where[32] = "";
    if (ip)
        SDL_snprintf(where, sizeof(where), " %s:%u", dotted(ip, text), unsigned(port));
    char shownBytes[3 * 32 + 1] = "";
    const int shown = result < 32 ? result : 32;
    for (int i = 0; i < shown; ++i)
        SDL_snprintf(shownBytes + 3 * i, 4, "%02x ", unsigned(data[i]));
    SDL_Log("[NET] %s 0x%x %d: %d%s %s", what, unsigned(handle), asked, result, where, shownBytes);
}

/* An address's first word, its family's, little-endian as the game's memory has it. */
nfs::u16 firstWord(const nfs::u8* data)
{
    return nfs::u16(data[0] | data[1] << 8);
}

void putFirstWord(nfs::u8* data, nfs::u16 word)
{
    data[0] = nfs::u8(word);
    data[1] = nfs::u8(word >> 8);
}

}  // namespace

Error lastError()
{
    return Socket::lastError();
}

/* ---- Addresses ---- */

Endpoint inetAt(const nfs::u8* data)
{
    Endpoint endpoint;
    endpoint.family = familyOf(firstWord(data));
    endpoint.port = std::uint16_t((data[2] << 8) | data[3]);
    std::memcpy(&endpoint.ip, data + 4, 4);
    return endpoint;
}

Endpoint ipxAt(const nfs::u8* data)
{
    Endpoint endpoint;
    endpoint.family = familyOf(firstWord(data));
    endpoint.everyone = true;
    for (int i = 6; i < 12; ++i)
        endpoint.everyone = endpoint.everyone && data[i] == 0xff;
    std::memcpy(&endpoint.ip, data + 6, 4);
    endpoint.port = std::uint16_t((data[12] << 8) | data[13]);
    return endpoint;
}

Endpoint inetAt(App* app, nfs::u32 at)
{
    return inetAt(&app->getMemory<nfs::u8>(at));
}

Endpoint ipxAt(App* app, nfs::u32 at)
{
    return ipxAt(&app->getMemory<nfs::u8>(at));
}

void putInet(nfs::u8* data, const Endpoint& endpoint)
{
    std::memset(data, 0, kInetBytes);
    putFirstWord(data, kInetWord);
    data[2] = std::uint8_t(endpoint.port >> 8);
    data[3] = std::uint8_t(endpoint.port);
    std::memcpy(data + 4, &endpoint.ip, 4);
}

void putIpx(nfs::u8* data, const Endpoint& endpoint)
{
    std::memset(data, 0, kIpxBytes);
    putFirstWord(data, kIpxWord);
    std::memcpy(data + 6, &endpoint.ip, 4);
    data[12] = std::uint8_t(endpoint.port >> 8);
    data[13] = std::uint8_t(endpoint.port);
}

void putInet(App* app, nfs::u32 at, const Endpoint& endpoint)
{
    putInet(&app->getMemory<nfs::u8>(at), endpoint);
}

void putIpx(App* app, nfs::u32 at, const Endpoint& endpoint)
{
    putIpx(&app->getMemory<nfs::u8>(at), endpoint);
}

std::uint32_t localAddress()
{
    return Socket::localAddress();
}

Network addressToShow(std::uint32_t& address)
{
    return Socket::addressToShow(&address);
}

void setWifiNetwork(std::uint64_t handle)
{
    Socket::setWifiNetwork(handle);
}

std::optional<std::uint32_t> resolve(App* app, const char* name)
{
    /* A dotted address, and this machine's name, without letting the other threads run. */
    const std::uint32_t dotted = Socket::parseAddress(name);
    if (dotted != 0xffffffffu)
        return dotted;
    if (name && SDL_strcasecmp(name, kHostName) == 0)
        return Socket::localAddress();
    std::uint32_t address = 0;
    bool found = false;
    {
        Unlocked unlocked(app);
        ++s_inUse;
        found = Socket::resolve(name, &address);
        --s_inUse;
    }
    if (!found)
    {
        Socket::setLastError(Error::hostNotFound);
        return std::nullopt;
    }
    return address;
}

std::string addressText(std::uint32_t ip)
{
    char text[16];
    return dotted(ip, text);
}

/* ---- Sockets ---- */

std::optional<Handle> open(App* app, Kind kind)
{
    NFS2_USE(app);
    Socket* socket = Socket::open(kind == Kind::tcp ? Socket::Stream : Socket::Datagram);
    if (!socket)
        return std::nullopt;
    if (kind == Kind::ipx)
    {
        socket->ipx = true;
        socket->setBroadcast(true);
        if (s_summing.load(std::memory_order_relaxed))
            socket->stampArrivals();
    }
    return hold(socket);
}

Error close(App* app, Handle handle)
{
    const std::shared_ptr<Socket> socket = closeNumber(handle);
    if (!socket)
        return failWith(Error::notSocket);
    SDL_Log("[NET] closing 0x%x%s", unsigned(handle), socket->users.load() > 0 ? ", a thread still waits on it" : "");
    if (socket->users.load() > 0)
    {
        /* A thread still waits on it -- the IPX receive thread, whose socket
         * the game closes to stop it: it wakes within a wait's slice. */
        Unlocked unlocked(app);
        const Uint64 start = SDL_GetTicks();
        bool said = false;
        while (socket->users.load() > 0)
        {
            SDL_Delay(1);
            if (!said && SDL_GetTicks() - start > 2000)
            {
                SDL_Log("[NET] closing 0x%x: still waited on after two seconds", unsigned(handle));
                said = true;
            }
        }
    }
    return Error::none;
}

Error bind(App* app, Handle handle, const Endpoint& own)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Error::notSocket;
    if (!fitting(socket, own))
        return Error::familyNotSupported;
    char text[16];
    if (socket->ipx)
    {
        const int result = socket->bind(0, own.port);
        std::uint16_t port = own.port;
        socket->localName(nullptr, &port);
        SDL_Log("[NET] IPX socket 0x%04x on UDP %u at %s: %s", unsigned(own.port), unsigned(port),
                dotted(Socket::localAddress(), text), result < 0 ? "failed" : "bound");
        return errorOf(result);
    }
    const int result = socket->bind(own.ip, own.port);
    if (result < 0)
        SDL_Log("[NET] bind %s:%u failed: %d", dotted(own.ip, text), unsigned(own.port), int(Socket::lastError()));
    return errorOf(result);
}

std::optional<Endpoint> localName(App* app, Handle handle)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return std::nullopt;
    std::uint32_t ip = 0;
    std::uint16_t port = 0;
    if (socket->localName(&ip, &port) < 0)
        return std::nullopt;
    if (socket->ipx)
        return Endpoint::ipx(Socket::localAddress(), port);
    return Endpoint::inet(ip, port);
}

Error listen(App* app, Handle handle, int backlog)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Error::notSocket;
    std::uint16_t port = 0;
    socket->localName(nullptr, &port);
    const int result = socket->listen(backlog);
    char text[16];
    SDL_Log("[NET] hosting on TCP %u at %s: %s", unsigned(port), dotted(Socket::localAddress(), text),
            result < 0 ? "failed" : "listening");
    return errorOf(result);
}

std::optional<Accepted> accept(App* app, Handle handle)
{
    const std::shared_ptr<Socket> held = find(handle);
    Socket* listening = held.get();
    if (!listening)
        return std::nullopt;
    Use use(listening);
    Socket* accepted = nullptr;
    std::uint32_t ip = 0;
    std::uint16_t port = 0;
    const int result = blocking(app, listening, Socket::Readable, [&]() {
        accepted = listening->accept(&ip, &port);
        return accepted ? 0 : -1;
    });
    if (result < 0 || !accepted)
        return std::nullopt;
    char text[16];
    SDL_Log("[NET] %s:%u joined", dotted(ip, text), unsigned(port));
    return Accepted{hold(accepted), Endpoint::inet(ip, port)};
}

Error connect(App* app, Handle handle, const Endpoint& to)
{
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Error::notSocket;
    if (socket->ipx)
        return failWith(Error::operationNotSupported);
    Use use(socket);
    if (!fitting(socket, to))
        return Error::familyNotSupported;
    char text[16];
    SDL_Log("[NET] connecting to %s:%u", dotted(to.ip, text), unsigned(to.port));
    const int result = socket->connect(to.ip, to.port);
    if (result >= 0 || socket->nonBlocking || Socket::lastError() != Error::wouldBlock)
        return errorOf(result);
    /* A connection on a socket that waits: until it is made or refused. */
    const int outcome = wait(app, socket, Socket::Writable | Socket::Failed);
    if (!outcome)
        return Socket::lastError();
    if (outcome & Socket::Failed)
        return failWith(socket->connectError());
    return Error::none;
}

Error shutdown(App* app, Handle handle)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Error::notSocket;
    return errorOf(socket->shutdown());
}

Result send(App* app, Handle handle, const void* data, nfs::u32 size)
{
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Result::failed(Error::notSocket);
    Use use(socket);
    const int sent = blocking(app, socket, Socket::Writable, [&]() {
        return socket->send(data, int(size));
    });
    traceData(socket, "send", handle, data, int(size), sent);
    return resultOf(sent);
}

Result receive(App* app, Handle handle, void* data, nfs::u32 size, bool peek)
{
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Result::failed(Error::notSocket);
    Use use(socket);
    const int got = blocking(app, socket, Socket::Readable, [&]() {
        return socket->recv(data, int(size), peek);
    });
    traceData(socket, peek ? "peek" : "recv", handle, data, int(size), got);
    return resultOf(got);
}

Result sendTo(App* app, Handle handle, const void* data, nfs::u32 size, const Endpoint& to)
{
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Result::failed(Error::notSocket);
    Use use(socket);
    if (!fitting(socket, to))
        return Result::failed(Error::familyNotSupported);
    if (socket->ipx && to.everyone)
    {
        /* Every machine of every network this one is on. */
        int sent = -1;
        for (std::uint32_t ip : Socket::broadcastAddresses())
        {
            sent = socket->sendTo(data, int(size), ip, to.port);
            traceData(socket, "broadcast", handle, data, int(size), sent, ip, to.port);
        }
        return resultOf(sent);
    }
    const int sent = blocking(app, socket, Socket::Writable, [&]() {
        return socket->sendTo(data, int(size), to.ip, to.port);
    });
    traceData(socket, "sendto", handle, data, int(size), sent, to.ip, to.port);
    return resultOf(sent);
}

Result receiveFrom(App* app, Handle handle, void* data, nfs::u32 size, Endpoint& from)
{
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Result::failed(Error::notSocket);
    Use use(socket);
    std::uint32_t ip = 0;
    std::uint16_t port = 0;
    std::int64_t heldNs = -1;
    const int got = blocking(app, socket, Socket::Readable, [&]() {
        return socket->recvFrom(data, int(size), &ip, &port, &heldNs);
    });
    if (got >= 0)
        noteHeld(heldNs);
    traceData(socket, "recvfrom", handle, data, int(size), got, ip, port);
    if (got >= 0)
        from = socket->ipx ? Endpoint::ipx(ip, port) : Endpoint::inet(ip, port);
    return resultOf(got);
}

Error setWaits(App* app, Handle handle, bool waits)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Error::notSocket;
    socket->nonBlocking = !waits;
    return Error::none;
}

Result waiting(App* app, Handle handle)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Result::failed(Error::notSocket);
    return resultOf(socket->pending());
}

Error setBroadcast(App* app, Handle handle, bool on)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Error::notSocket;
    return errorOf(socket->setBroadcast(on));
}

Error setNoDelay(App* app, Handle handle, bool on)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Error::notSocket;
    return errorOf(socket->setNoDelay(on));
}

Error setLiveness(App* app, Handle handle)
{
    NFS2_USE(app);
    const std::shared_ptr<Socket> held = find(handle);
    Socket* socket = held.get();
    if (!socket)
        return Error::notSocket;
    const Error error = errorOf(socket->setLiveness());
    if (error != Error::none)
        SDL_Log("[NET] keep-alive on 0x%x not set: error %d", unsigned(handle), int(error));
    return error;
}

bool contains(const SocketSet& set, Handle socket)
{
    const unsigned count = set.count < kSetSize ? set.count : kSetSize;
    for (unsigned i = 0; i < count; ++i)
    {
        if (set.sockets[i] == socket)
            return true;
    }
    return false;
}

Result select(App* app, SocketSet* reading, SocketSet* writing, SocketSet* failing,
              std::optional<nfs::u32> milliseconds)
{
    std::vector<std::shared_ptr<Socket>> held;
    std::vector<Socket*> sockets;
    std::vector<Handle> handles;
    std::vector<int> want;
    auto collect = [&](const SocketSet* set, int event) {
        if (!set)
            return true;
        const unsigned listed = set->count < kSetSize ? set->count : kSetSize;
        for (unsigned i = 0; i < listed; ++i)
        {
            const Handle handle = set->sockets[i];
            size_t at = 0;
            while (at < handles.size() && handles[at] != handle)
                ++at;
            if (at == handles.size())
            {
                std::shared_ptr<Socket> socket = find(handle);
                if (!socket)
                {
                    static unsigned s_reported = 0;
                    if (++s_reported <= 8)
                        SDL_Log("[NET] select: 0x%x is no socket", unsigned(handle));
                    return false;
                }
                sockets.push_back(socket.get());
                held.push_back(std::move(socket));
                handles.push_back(handle);
                want.push_back(0);
            }
            want[at] |= event;
        }
        return true;
    };
    if (!collect(reading, Socket::Readable) || !collect(writing, Socket::Writable)
        || !collect(failing, Socket::Failed))
        return Result::failed(Error::notSocket);

    const int listed = int(sockets.size());
    std::vector<int> have(sockets.size(), 0);
    /* Into the log each time a thread asks select about a different set of
     * sockets than it last did: what it waits for on each, R, W or E. */
    {
        thread_local std::string t_lastAsked;
        std::string asked;
        for (int i = 0; i < listed; ++i)
        {
            char one[32];
            SDL_snprintf(one, sizeof(one), " 0x%x:%s%s%s", unsigned(handles[size_t(i)]),
                         (want[size_t(i)] & Socket::Readable) ? "R" : "", (want[size_t(i)] & Socket::Writable) ? "W" : "",
                         (want[size_t(i)] & Socket::Failed) ? "E" : "");
            asked += one;
        }
        if (asked != t_lastAsked)
        {
            static unsigned s_logged = 0;
            if (++s_logged <= 60)
                SDL_Log("[NET] select on%s", asked.c_str());
            t_lastAsked = asked;
        }
    }
    for (Socket* socket : sockets)
        ++socket->users;
    int ready = 0;
    if (!milliseconds || *milliseconds > 0)
    {
        /* Waited out with the arena lock let go, a little at a time, so a
         * socket closed meanwhile is let go of soon. */
        const Uint64 start = SDL_GetTicks();
        const Uint64 limit = milliseconds ? Uint64(*milliseconds) : ~Uint64(0);
        Unlocked unlocked(app);
        for (;;)
        {
            const Uint64 spent = SDL_GetTicks() - start;
            const Uint64 left = spent < limit ? limit - spent : 0;
            ready = Socket::poll(sockets.data(), want.data(), have.data(), listed, int(left < 20 ? left : 20));
            if (ready != 0 || left == 0)
                break;
            bool closed = false;
            for (Socket* socket : sockets)
                closed = closed || socket->closed();
            if (closed)
                break;
        }
    }
    else
    {
        ready = Socket::poll(sockets.data(), want.data(), have.data(), listed, 0);
    }
    for (Socket* socket : sockets)
        --socket->users;
    if (ready < 0)
        return Result::failed(Socket::lastError());
    if (ready > 0)
    {
        static unsigned s_logged = 0;
        if (++s_logged <= 40)
        {
            std::string got;
            for (int i = 0; i < listed; ++i)
            {
                if (!have[size_t(i)])
                    continue;
                char one[32];
                SDL_snprintf(one, sizeof(one), " 0x%x:%s%s%s", unsigned(handles[size_t(i)]),
                             (have[size_t(i)] & Socket::Readable) ? "R" : "", (have[size_t(i)] & Socket::Writable) ? "W" : "",
                             (have[size_t(i)] & Socket::Failed) ? "E" : "");
                got += one;
            }
            SDL_Log("[NET] select ready%s", got.c_str());
        }
    }

    int total = 0;
    auto keep = [&](SocketSet* set, int event) {
        if (!set)
            return;
        const unsigned inSet = set->count < kSetSize ? set->count : kSetSize;
        unsigned kept = 0;
        for (unsigned i = 0; i < inSet; ++i)
        {
            const Handle handle = set->sockets[i];
            for (size_t at = 0; at < handles.size(); ++at)
            {
                if (handles[at] == handle && (have[at] & event))
                {
                    set->sockets[kept++] = handle;
                    break;
                }
            }
        }
        set->count = kept;
        total += int(kept);
    };
    keep(reading, Socket::Readable);
    keep(writing, Socket::Writable);
    keep(failing, Socket::Failed);
    return Result{total, Error::none};
}

/* ---- Debug mode's log ---- */

void startSums()
{
    s_summing.store(true, std::memory_order_relaxed);
}

void sumAskedAgain(bool byThisMachine)
{
    if (!s_summing.load(std::memory_order_relaxed))
        return;
    const std::lock_guard<std::mutex> guard(s_sumsLock);
    ++(byThisMachine ? s_sums.askedAgain : s_sums.askedOfUs);
}

void saySums(bool racing)
{
    static Uint64 s_from = 0;
    static bool s_quiet = true;  // the last five seconds had nothing: said once, then no more
    const Uint64 now = SDL_GetTicksNS();
    if (s_from == 0)
        s_from = now;
    const bool due = now - s_from >= 5 * SDL_NS_PER_SECOND;
    if (racing && !due)
        return;
    Sums sums;
    {
        const std::unique_lock<std::mutex> lock(s_sumsLock, std::try_to_lock);
        if (!lock)
            return;
        for (InputFrom& one : s_inputs)
        {
            // Between two races the inputs stop, and so do those of a machine that has left.
            const Uint64 open = one.at != 0 && now > one.at ? now - one.at : 0;
            if (!racing || open > 10 * SDL_NS_PER_SECOND)
                one = InputFrom{};
            else if (open > s_sums.longestGap)
                s_sums.longestGap = open;  // a gap still open: a machine gone silent shows at once
        }
        if (!due)
            return;
        sums = s_sums;
        s_sums = Sums{};
    }
    const double seconds = double(now - s_from) / 1e9;
    s_from = now;
    const bool quiet = sums.packetsIn == 0 && sums.packetsOut == 0 && sums.failed == 0;
    const bool say = !quiet || !s_quiet;
    s_quiet = quiet;
    if (!say)
        return;
    char failed[64] = "";
    if (sums.failed != 0)
        SDL_snprintf(failed, sizeof(failed), ", %u failed (the last: error %d)", sums.failed, int(sums.lastFailure));
    char inputs[128] = "";
    if (sums.longestGap != 0)
        SDL_snprintf(inputs, sizeof(inputs), "; input packets: longest gap %.0f ms, %u of %u over 45 ms (%.1f%%)",
                     double(sums.longestGap) / 1e6, sums.longGaps, sums.gaps,
                     sums.gaps != 0 ? 100.0 * double(sums.longGaps) / double(sums.gaps) : 0.0);
    char held[128] = "";
    if (sums.held != 0)
        SDL_snprintf(held, sizeof(held), "; here before the game took them: at most %.1f ms, %u of %u over 20 ms",
                     double(sums.longestHeld) / 1e6, sums.longHeld, sums.held);
    char again[96] = "";
    if (sums.askedAgain != 0 || sums.askedOfUs != 0)
        SDL_snprintf(again, sizeof(again), "; lost and asked for again: %u by this machine, %u of it",
                     sums.askedAgain, sums.askedOfUs);
    SDL_Log("[NET] %.1f s: in %u packets (%u B), out %u (%u B)%s%s%s%s", seconds, sums.packetsIn, sums.bytesIn,
            sums.packetsOut, sums.bytesOut, failed, inputs, held, again);
}

bool mayWait()
{
    return s_inUse.load(std::memory_order_relaxed) > 0;
}

}  // namespace net

/* ---- The serial port ---- */

namespace serial
{

std::optional<LineSettings> settings(App* app, Handle port)
{
    NFS2_USE(app);
    NFS2_USE(port);
    NFS2_ASSERT(false);
    return std::nullopt;
}

bool setSettings(App* app, Handle port, const LineSettings& line)
{
    NFS2_USE(app);
    NFS2_USE(port);
    NFS2_USE(line);
    NFS2_ASSERT(false);
    return false;
}

bool setReadTimeout(App* app, Handle port, nfs::u32 milliseconds)
{
    NFS2_USE(app);
    NFS2_USE(port);
    NFS2_USE(milliseconds);
    NFS2_ASSERT(false);
    return false;
}

bool drop(App* app, Handle port, bool input, bool output)
{
    NFS2_USE(app);
    NFS2_USE(port);
    NFS2_USE(input);
    NFS2_USE(output);
    NFS2_ASSERT(false);
    return false;
}

std::optional<nfs::u32> finished(App* app, Handle port, bool input)
{
    NFS2_USE(app);
    NFS2_USE(port);
    NFS2_USE(input);
    NFS2_ASSERT(false);
    return std::nullopt;
}

}  // namespace serial
}  // namespace os
}  // namespace nfs3hp
