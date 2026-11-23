#ifndef NFS3HP_NET_IDS_H
#define NFS3HP_NET_IDS_H

#include <cstdint>

/* What the network's records hold in place of the original's function tables and callbacks.  Each is a
 * small number stored as the dword the original keeps an address in; 0 is "none" (a record not set up, a
 * call not wanted).  What a number stands for is chosen by the C++ that reads it (netsession, netlibrary, netlinks, ea_net,
 * ealibrary): no table is read from the game's data. */
namespace nfs3hp
{
namespace netid
{

/* A NET object's kind (its +4 the kind's functions, its +8 the transport's -- one pairing of the two, so
 * one number for both).  What initService walks and getServices lists, in the order the kinds are added. */
enum class Kind : std::uint32_t
{
    None = 0,
    Ipx = 1,  // the IPX gathering over the host's sockets
    Tcp = 2,  // TCP's gathering
};

/* The kind's transport record the game keeps in its data: the name's word, then the GUID (16 bytes).
 * The two are data; the functions the record held are the kind's. */
constexpr std::uint32_t recordOf(Kind kind)
{
    return kind == Kind::Ipx ? 0x566e24u : kind == Kind::Tcp ? 0x566ee4u : 0u;
}
constexpr std::uint32_t guidOf(Kind kind)
{
    return recordOf(kind) + 4;
}

/* A connection's layer (its +4, what its open, send, turn and close are): the unreliable packet layer's,
 * the reliable one's, TCP's own. */
enum class Layer : std::uint32_t
{
    None = 0,
    Unreliable = 1,
    Reliable = 2,
    Tcp = 3,
};
/* Whether a layer has a turn to take (a connection polled for): all but TCP's. */
constexpr bool layerTurns(Layer layer)
{
    return layer == Layer::Unreliable || layer == Layer::Reliable;
}

/* What a layer runs over (the layer's stream): a gathering's games, the modem, a serial port.  The numbers
 * its table held besides its functions: the largest frame, the least frame, whether it is reliable. */
enum class Stream : std::uint32_t
{
    None = 0,
    Game = 1,
    Modem = 2,
    Serial = 3,
};
struct StreamLimits
{
    std::uint16_t largestFrame;
    std::uint8_t leastFrame;
    std::uint8_t reliable;
};
constexpr StreamLimits limitsOf(Stream stream)
{
    return stream == Stream::Game ? StreamLimits{0x102, 0xb0, 1} : StreamLimits{0, 0, 0};
}

/* A game's notice that something came (the stream's open is handed it): the unreliable layer's or the
 * reliable one's. */
enum class Notify : std::uint32_t
{
    None = 0,
    Unreliable = 1,
    Reliable = 2,
};

/* A function a connection record keeps at +0x14 (turn), +0x18 (loss), +0x1c, +0x20 (receive): what the
 * game's endpoints set, and the record's default for what it was not given. */
enum class Handler : std::uint32_t
{
    None = 0,
    Nothing = 1,
    TimedOut = 2,
    Lost = 3,
    Receive = 4,
};

/* A function of the low timer's table. */
enum class LowTimer : std::uint32_t
{
    None = 0,
    GatherPulse = 1,
    PollServices = 2,
};

/* A queue's priority (its +0x10): what its elements are ordered by.  None is a queue not made. */
enum class QueuePriority : std::uint32_t
{
    None = 0,
    Default = 1,    // the element itself
    SortKey = 2,    // the file requests' sort key
    PacketKey = 3,  // the reliable layer's packet order
};

}  // namespace netid
}  // namespace nfs3hp

#endif
