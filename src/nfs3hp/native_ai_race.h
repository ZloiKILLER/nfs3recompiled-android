#ifndef NFS3HP_NATIVE_AI_RACE_H
#define NFS3HP_NATIVE_AI_RACE_H

#include "native_arena.h"

#include <cstdint>
#include <cstring>
#include <optional>

/* native_ai_race.cpp's typed functions that other files call as C++, and how the
 * game's code calls each.  Each may call the game's other functions as C++.
 * The ...Done ones give true: their cores answer more than what the game's code leaves (the
 * file's own types, kept there). */
namespace nfs3hp
{
namespace airace
{

// The game's 0x401240: whether car's input bit 0 was let go (or key 8 of its input is up).
bool wasReleased(nfs::App* app, nfs::u32 car);
// The game's 0x4013b0: the gap in nodes from car to the nearest cop, 10000 at most.
std::int32_t nearestCopGapOf(nfs::App* app, nfs::u32 car);
// The game's 0x401500: whether car's pursuit has it pulled over.
bool isPulledOver(nfs::App* app, nfs::u32 car);
// The same as 1 or 0.
nfs::u32 pulledOverOf(nfs::App* app, nfs::u32 car);
// The game's 0x401650: racer stops for cop `index` (its pursuit pulled over, a free cop joining).
void stopForCopDone(nfs::App* app, nfs::u32 racer, nfs::u32 index);
// The game's 0x4018b0: cop joins the pursuit of car (by `kind`; kind 0 keeps its speeding against `speed`).
void joinPursuitOf(nfs::App* app, nfs::u32 kind, nfs::u32 cop, nfs::u32 car, float speed);
// The game's 0x401a80: cop gives up its pursuit (its radio's word, off the list, the getaway counted).
void giveUpPursuitOf(nfs::App* app, nfs::u32 cop);
// The game's 0x401e40: cop at a car pulled over: the nearest of several stops by it, the others drop off.
void copStopsByDone(nfs::App* app, nfs::u32 cop);
// The game's 0x401fb0: whether cop is done with a stop (its ticket given at the stop's end).
bool stopOverOf(nfs::App* app, nfs::u32 cop);
// The game's 0x4029c0: cop placed at the race's start.
void placeCopAtStartOf(nfs::App* app, nfs::u32 cop);
// The game's 0x402c70: 1, whatever it is asked.
nfs::u32 alwaysOneOf(nfs::App* app);
// The game's 0x4032e0: a cop's driver, each tick, by its step.
bool copDriverDone(nfs::App* app, nfs::u32 cop);
// The game's 0x4012c0: the race's cops numbered and ordered, the stopping speed set; the count.
nfs::u32 numberCops(nfs::App* app);
// The game's 0x401320: the cops' radio on.
void radioOnOf(nfs::App* app);
// The game's 0x403970: the race's pursuits cleared, each racer given its own, the cops spread.
void initPursuitsOf(nfs::App* app);
// The game's 0x404c50: the catch-up speed by the players' and the opponents' counts.
void setCatchUpSpeed(nfs::App* app);
// The game's 0x404610: car's class's rule.
nfs::u32 classRuleOf(nfs::App* app, nfs::u32 car);
// The game's 0x404690: a racer's ramming rules by its class's kind.
void setRammingRulesOf(nfs::App* app, nfs::u32 racer);
// The game's 0x404840: racer's rivalry, each tick (its wait, its rival, its lane by it, the chase's sound).
void rivalTickDone(nfs::App* app, nfs::u32 racer);
// The game's 0x404a00: car touched by another (a cop hit by a racer, a racer's ram, the hit's time).
void carContactDone(nfs::App* app, nfs::u32 car);
// The game's 0x404b90: whether racer was slowed for its class.
bool slowForClassOf(nfs::App* app, nfs::u32 car);
// The game's 0x404c80: the leader among the players' cars, and how many other racers have more laps.
void findLeaderOf(nfs::App* app, nfs::u32 car);

// The game's 0x4015b0: the car pulled over when a cop on it is near.
void carStoppedIfCopNear(nfs::App* app, nfs::u32 car);
// The game's 0x4047f0: the value of the class of the model.
nfs::u32 classValueOf(nfs::App* app, nfs::u32 model);
// The game's 0x404810: the class's other value (the table at 0x552280) of the model.
nfs::u32 classValueTooOf(nfs::App* app, nfs::u32 model);
}  // namespace airace

namespace arena
{

}  // namespace arena
}  // namespace nfs3hp

#endif
