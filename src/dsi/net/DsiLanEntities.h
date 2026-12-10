#pragma once

// "Open to LAN": entities the HOST owns (mobs and dropped items) mirrored on the
// guests, so a drop thrown by one player can be picked up by another and a
// group fighting at night sees the same mobs.
//
// The host's world is the authority. For each guest it follows the mobs and
// items near that guest and sends their spawn, movement, hurt/death and
// removal; the guest builds look-alikes that do not think for themselves
// (EntityLiving::isMultiplayerEntity). What a guest does to them goes back to
// the host: a hit (MAttack), picking an item up (MPickup), an item it dropped
// (MDrop). While a guest takes its entities from the host its own natural
// spawning is off.
//
// Mirrors only exist while the guest is near the host (the host's world has the
// entities only around itself); a guest far away plays its own world as before.

#include <cstdint>
#include <vector>

class Minecraft;
class EntityOtherPlayerMP;

namespace dsilan
{
struct Reader;
}

namespace DsiLanEntities
{
// ---- host: called every game tick for each active guest.
// guestOk: its position is known and it is in this world's dimension.
// gx, gz: its position in blocks. nearHost: close enough for mirroring.
// room: its output queue is not backed up (moves are optional).
void hostTick(Minecraft *mc, int peer, bool guestOk, double gx, double gz, bool nearHost, bool room,
    std::vector<std::uint8_t> &out, int tick);
void hostForget(int peer);
// A message from that guest. `body` is the host-side body standing for it (may be null).
void hostHandle(Minecraft *mc, int peer, std::uint8_t type, dsilan::Reader &r, EntityOtherPlayerMP *body, double gx,
    double gz);

// ---- guest
void guestHandle(Minecraft *mc, std::uint8_t type, dsilan::Reader &r);
void guestTick(Minecraft *mc);
void guestReset(); // the session or the world ended: forget every mirror
bool guestSyncOn();
// Messages the guest wants to send to the host (hits, pickups, drops).
void guestTakeOutbox(std::vector<std::uint8_t> &dst);
} // namespace DsiLanEntities
