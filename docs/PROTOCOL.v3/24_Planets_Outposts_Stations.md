# 24. Planets, Outposts, & Stations

Canonical product decisions: [`../V3_GAMEPLAY_SPEC.md`](../V3_GAMEPLAY_SPEC.md); Exchange accounting: [`../V3_GALACTIC_EXCHANGE_CONTRACT.md`](../V3_GALACTIC_EXCHANGE_CONTRACT.md).

## 1. Planet Interaction

### `planet.land`
Land on a planet (if within range).
**Args**: `{ "planet_id": 123 }`
**Success response**: `type: "planet.land.success"`; `data` contains
`{ "message": "Landed successfully.", "planet_id": 123 }`. The client must
match the returned planet ID to the requested ID and then confirm the active
ship's `onplanet` field through the authoritative player/ship/sector refresh
before exposing planet actions. In `ship.status`, `onplanet` is an integer
boolean (`0` in space, `1` landed); the matching planet identity is
`player.info.data.player.last_planet_id`. Clients must also confirm that the
refreshed ship ID matches `player.info.data.player.ship_id`. A stale last
planet ID while `onplanet` is `0` does not authorize surface actions.

The owner and authorized members of its owning corporation land without
hostile-fire checks. Other players may land on any planet when current landing
rules allow it and its hostile defenses no longer prevent access. Landing on
an unowned or enemy-owned undefended planet is allowed. When defenses engage,
the server settles Quasar/fighter effects and refuses that landing attempt;
after defenses have been overcome, the player may land on a subsequent attempt.
Quasar damage consumes ship shields before hull and destroys the ship if hull
reaches zero. Defense events and losses are persisted transactionally. A
surviving attacker remains in the sector; a destroyed ship has no active
assignment. Landing never changes planet ownership. Earth is the protected
planet identity `planet_id: 1`, wherever it is located; ordinary/neutral access
follows existing Earth landing rules and evil-aligned players remain refused.
Sector 1 alone does not make another planet unclaimable.
For Terra, `planet.colonists.set` accepts only `action: "pickup"`, and the
ship must be landed on Terra. Drop-off, stock transfer, fighter transfer,
worker assignment, citadel changes, renaming, market operations, and ownership
operations are refused server-side. `planet.info` and
`planet.colonists.get` remain read-only disclosures; launching remains available
so a ship can leave after collecting colonists. Earth cannot be claimed.

### `planet.claim`
Explicitly claim the planet on which the authenticated player's active ship is
currently landed. Landing and combat never change ownership. This command
changes only the existing planet's owner fields; it does not create or replace
a planet. Every surviving asset and all state remain attached to that same
planet and become controlled by its new owner:

- the complete planetary treasury, including credits;
- all commodity inventories and stored resources;
- all surviving colonists, population type and allocations;
- production facilities, upgrades, citadel and infrastructure;
- surviving fighters, shields and other defensive assets; and
- production settings, queues, remainders and operational state.

Assets destroyed or consumed during combat remain destroyed or consumed. No
asset is reset, deleted, redistributed, refunded or returned to the former
owner. The former owner loses privileges derived solely from planet ownership;
the new owner receives the normal player/corporation permissions.

**Args**: `{ "planet_id": 123, "owner_type": "player" }` or
`{ "planet_id": 123, "owner_type": "corporation" }`. A corporation claim
requires the claimant to be a current eligible member. The server derives the
owner ID from the authenticated player or their current corporation; clients
cannot name another player or corporation.

**Requirements**: The active ship must have `onplanet = 1`, the player's
persisted `lastplanet` must match `planet_id`, and ship/planet sectors must
match. Earth (`planet_id: 1`) is permanently unclaimable regardless of sector.
Sector 1 is not inherently protected; a non-Earth planet there follows the same
claim rules as elsewhere. Claims are transactionally serialized. A repeated
claim by the same owner is idempotent; stale concurrent requests cannot
overwrite a newer owner.

**Response**: `type: "planet.claimed_v1"`; `data` includes
`planet_id`, `owner_id`, `owner_type`, `previous_owner_id`,
`previous_owner_type`, `assets_preserved: true`, and `already_owner`.
The ownership update and `planet.claimed.v1` event commit atomically. If the
transaction fails, neither ownership nor the claim event changes.
The legacy `citadels.owner_id` personal-owner display field is synchronized in
that same transaction: it records the claimant for personal ownership and is
cleared for corporation ownership because its foreign key cannot represent a
corporation. Citadel level, treasury, defenses, upgrades and construction state
are preserved.

`planet.transfer_ownership` is retained as a compatibility alias only for a
landed claim to the authenticated player or that player's own corporation.
Arbitrary gifting or assignment to another player/corporation is rejected.

### `planet.detonate`
Place one Atomic Detonator on the planet where the authenticated player's
active ship is legally landed. This is separate from landing, combat, and
claiming. The player must explicitly confirm the action.

**Args**: `{ "planet_id": 123, "confirm": true }`

The server accepts unowned, personal, enemy-owned, and corporation-owned
planets without requiring ownership. Earth is indestructible. FedSpace is
sectors 1–10: an attempted detonation there invokes the existing Captain Z
aggression enforcement and COMBAT-01 ship recovery without placing a device or
consuming a turn. MSL membership outside sectors 1–10 does not by itself
prohibit placement; MSL asset cleanup remains a separate scheduler rule.
Placement consumes one detonator and one turn atomically. The default fuse is 60 seconds; SysOps may
configure `planet.detonation_fuse_seconds` (1–86400),
`planet.detonation_disarm_percent` (0–100; default 25), and
`planet.detonation_alignment_penalty` (0–1000000; default 50).

The response is `type: "planet.detonation.placed_v1"` with `detonation_id`,
`planet_id`, `status: "pending"`, `detonates_at`, `fuse_seconds`,
`detonators_remaining`, and `idempotent_retry`. Retrying the same request ID
for the same planet returns the original receipt without consuming another
turn or detonator; reusing it for another planet is refused.

At expiry, a populated planet has the configured probability of disarming the
device. A disarm consumes the device but leaves the planet intact. An
unpopulated planet cannot disarm it. If disarm fails, the planet and all
remaining population, resources, equipment, defences, citadel, facilities and
other assets are destroyed; active construction is cancelled without refund.
Every player ship still landed when it explodes is destroyed and settled using
the ordinary COMBAT-01 escape-pod recovery rules. A player can launch before
expiry to escape. Successful destruction applies the configured alignment
penalty to the initiator. Pending devices persist across restarts and settle
exactly once. Placement, turn, detonator, event and idempotency receipt are
atomic; explosion, ship recovery, asset removal, alignment change, event and
terminal status are atomic.

Conventional-weapons colonist killing and accidental triggering of detonators
carried aboard ships are deferred beyond Beta 1 and are not implemented.

### `planet.launch`
Launch from a planet.
**Success response**: `type: "planet.launch.success"`; `data` contains
`{ "message": "Launched successfully.", "sector_id": 12, "hazards": [] }`.
`sector_id` is the server-confirmed destination. The client closes the planet
surface on this typed success receipt and refreshes authoritative player,
active-ship and sector state before enabling further actions. Entry hazards may
be included in `data.hazards`; a ship destroyed during entry returns an error
with terminal hazard data instead of this success response.

### `planet.info`
Get detailed information about a planet after landing or when authorized as its
player/corporation owner. Earth (planet identity 1, regardless of sector) is a
public exception and may be inspected by any authenticated player. Remote and unowned unlanded
planet details are otherwise refused.
**Args**: `{ "planet_id": 123 }`
**Response** (existing planet fields are retained):
```json
{
  "planet_id": 123,
  "name": "Terra II",
  "sector_id": 10,
  "class": "M",
  "goods": [
    {"commodity": "ORE", "quantity": 500, "max_capacity": 5000},
    {"commodity": "ORG", "quantity": 300, "max_capacity": 4000}
  ],
  "owner_id": 42,
  "owner_type": "player",
  "fighters": 50,
  "citadel": {
    "level": 2,
    "construction_status": "upgrading",
    "target_level": 3,
    "construction_start_time": 1793214000,
    "expected_completion_time": 1793217600,
    "planetary_shields": 500,
    "military_reaction_level": 1,
    "qCannonSector": 50,
    "qCannonAtmosphere": 40,
    "treasury_balance": 25000
  }
}
```

`fighters` is the planet's stored fighter count. `citadel.level`,
`construction_status`, `planetary_shields`, and `military_reaction_level` are
included when a citadel row exists and its defensive state can be read. The
upgrade target and Unix epoch start/completion timestamps are included when
the construction-state repository query is available. When a citadel row is
present, `qCannonSector` and `qCannonAtmosphere` expose its Quantum Cannon
settings; NULL values are reported as `0`. An absent citadel row is distinct
from a failed settings query.
`treasury_balance` is included only for the planet owner or a member of its
owning corporation; landing on the planet alone does not grant treasury access.
Terra's public-information exception does not grant treasury or ownership
authority.

Errors: `401` when unauthenticated, `400` for a missing or invalid
`planet_id`, `403` (`ERR_NOT_FOUND`) when the planet does not exist, `402`
(`ERR_PERMISSION_DENIED`) when the caller is neither landed nor an authorized
owner/member, and a database error when authorized treasury data cannot be
read.

### `planet.fighters.transfer`

Transfer fighters between the caller's active ship and a planet they control.
The ship must be landed on the specified planet. `direction` is
`ship_to_planet` or `planet_to_ship`; `quantity` must be a positive integer.

```json
{"command":"planet.fighters.transfer","data":{"planet_id":123,"direction":"ship_to_planet","quantity":25}}
```

Success response type: `planet.fighters.transferred_v1`.

```json
{"planet_id":123,"direction":"ship_to_planet","quantity":25,"planet_fighters":75,"ship_fighters":25}
```

The server rejects unauthenticated callers (`401`), invalid arguments (`400`),
unknown planets (`403` / `ERR_NOT_FOUND`), callers who do not own/control the
planet (`402` / `ERR_PERMISSION_DENIED`), and ships not landed on the planet
(`402`). The transactional repository must
recheck those conditions, available fighter quantity, and ship fighter
capacity while locking both authoritative rows. Any rejected transfer must
leave both fighter counts unchanged. A repository or transaction failure
returns an error; the server never synthesizes a successful transfer.

#### Repository integration contract

The server uses these existing citadel/planet functions:

```c
int repo_citadel_get_construction_state(
    db_t *db, int32_t planet_id, int32_t *level_out,
    char *status_out, size_t status_out_size, int32_t *target_level_out,
    int64_t *started_at_epoch_out, int64_t *completion_epoch_out);

int db_planets_get_citadel_defenses_ex(
    db_t *db, int planet_id, bool *has_active_defenses_out,
    int *level_out, int *shields_out, int *reaction_out);

int db_planets_consume_citadel_shields(
    db_t *db, int planet_id, int expected_shields,
    int amount, int *remaining_out);

int repo_planets_transfer_fighters(
    db_t *db, int player_id, int ship_id, int planet_id,
    const char *direction, int quantity,
    int *planet_fighters_after_out, int *ship_fighters_after_out);

/* Legacy atmospheric defense lookup; its no-cannon result currently shares
 * the failure result, so a distinct result is needed for level-3+ citadels
 * with no atmosphere cannon configured. */
int db_combat_get_planet_atmosphere_quasar(
    db_t *db, int planet_id, int *owner_id, char *owner_type_out,
    int *base_strength_out, int *reaction_out);
```

The construction read returns `0` on a row, `ERR_DB_NOT_FOUND` when there is
no citadel row, and a database error for failed reads. The defense read
distinguishes a failed read from an empty defense row. Shield consumption uses
a compare-and-decrement update and returns `ERR_DB_BUSY` when its snapshot is
stale. The fighter-transfer function is atomic, verifies player/ship/planet
ownership and landing, rejects insufficient source fighters or ship capacity,
and returns authoritative post-transfer quantities only after commit. It does
not charge turns.

### `planet.view`
Read-only planetary overview (`planet.view_v1`). `planet.info` remains the
detailed management response. The overview follows existing planet visibility
and landing access rules and is built from an explicit public-field allowlist;
it does not expose owner IDs or management/scheduling internals. Treasury is
included only for the owner or an authorized corporation member. Public
overview and authorized financial fields are distinct in the response schema.
**Availability**: After successful `planet.land`
**Response**:
```json
{
  "planet_id": 123,
  "name": "Terra II",
  "class": "M",
  "colonists": 5000,
  "population_type": "COLONIST",
  "production": {
    "ore": 100,
    "equipment": 50,
    "fighters": 10
  },
  "storage": {
    "ore": 5000,
    "equipment": 2000,
    "fighters": 50
  },
  "citadel": {
    "level": 3,
    "status": "operational",
    "defenses": {
      "qCannonSector": 50,
      "qCannonAtmosphere": 40,
      "militaryReactionLevel": 1
    }
  },
  "treasury": 100000
}
```

### Approved population and labour policy

`combat.attack_planet` resolves planetary defenses only. A winning attack may
remove the remaining planetary fighters and settle combat losses, but does not
change ownership, population type, colonist allocations or any other planet
state. After a permitted landing, the player must explicitly use
`planet.claim`. A claim preserves all surviving population and allocations;
combat does not enslave or liberate colonists. See POP-02 and POP-07 in the
canonical decision register.


A planet has exactly one population type: `COLONIST`, `SLAVE`, or
`UNPOPULATED`; mixed colonist/slave populations are prohibited. Existing
population counts and worker allocations are preserved. Slave labour produces
exactly half the otherwise-computed output, rounded down with integer
arithmetic after the existing authoritative production calculation. There is
no additional permanent morale multiplier. During a persisted unrest
stoppage, slave production output is zero; colonist production continues under
existing rules.

Slave morale is permanently low and cannot be improved by treatment or
management. Daily unrest is deterministic, persisted and cannot change
ownership. The approved V3 daily policy evaluates every 24 game-hours, stops
slave production for one production cycle, and loses 1% of the current slave
population per qualifying daily event. The percentage is converted to integer
population units by floor; assignment losses use deterministic largest-
remainder allocation and conserve the exact integer loss. Empty populations
do not create loss events. This daily event is distinct from production-cycle
unrest: cycle disruption skips only that cycle and causes no population loss.
The daily policy uses the existing persisted POP-05 scheduler; it does not add
a second scheduler. Its SysOp settings default to the approved values
(`planet.slave_unrest_interval_days=1`,
`planet.slave_unrest_stoppage_cycles=1`,
`planet.slave_unrest_population_loss_percent=1`). See
`29_SysOp_Commands.md` and `V3_GAMEPLAY_SPEC.md`.

Evil-aligned players may purchase slaves through the existing port rules.
Planet claiming never changes population type or allocation. An authorized owner or
corporation manager may explicitly emancipate the entire slave population;
partial emancipation is unsupported and the conversion preserves counts and
production allocations. Emancipation is atomic and costs no turns or credits.

Slave purchases use the existing illegal-commodity/black-market path only
where a port is configured to sell them and remain subject to normal access,
alignment, stock, credit and cargo-capacity checks. Colonists cannot be added
to a slave planet, nor slaves to a colonist planet, without a complete
conversion/removal operation. Slave acquisition must use a safe, authoritative
transport path; it must not create population directly on a remote planet.

`planet.harvest` transfers accumulated ore, organics and equipment production
to the player's currently landed ship, without generating resources or
consuming turns. Planet stock decreases by exactly what the ship receives;
ship capacity is authoritative and the complete transfer is atomic. Harvest
authorization remains subject to existing ownership/corporation permissions;
do not grant unrestricted withdrawal. If the existing withdrawal permission
path does not resolve an actor, that permission question remains a blocker.
When capacity is insufficient, transfer only what fits and leave the remainder
in planetary inventory.

The request is `{ "planet_id": 123 }`. Harvest attempts ORE, then ORG, then
EQUIPMENT (stored as `EQU`) using remaining aggregate cargo holds. The response
type is `planet.harvest_v1` and includes `planet_id`, `ship_id`,
`ore_harvested`, `organics_harvested`, `equipment_harvested`,
`holds_remaining`, and `turns_charged` (always zero). An authorized player must
have the active ship landed on this planet. A partial result leaves all
untransferred stock in planetary inventory.

An evil-aligned owner may deliver `SLV` cargo with `planet.deposit` only while
the active ship is landed on the destination. The delivery consumes ship cargo
and adds the same quantity to the planet's unassigned population, setting its
population type to `SLAVE`. It is rejected for non-evil players and for planets
with a `COLONIST` population; mixed populations are prohibited. Alignment,
landing, ownership and population type are revalidated under the transfer
transaction. Other planet commodity transfer rules are unchanged.

`planet.view` is a read-only allow-listed overview; `planet.info` remains the
detailed management response. The overview includes population type/count,
stored goods, morale status, current per-cycle gross production, consumption
and net production for configured ORE/ORG/EQU lines, and public citadel
level/status. Production uses the same worker/base-rate formula as the
authoritative production scheduler; for slave populations the approved 50%
integer-floor multiplier is applied once, and a persisted unrest stoppage
reports zero slave gross output. Treasury is included only for the owner or an
authorized corporation member.

`planet.emancipate` converts the entire slave population to colonists for the
planet owner or corporation Leader/Officer. It preserves count and allocations,
has no turn or credit charge, and clears slave-only unrest state atomically.

`combat.attack_planet` never claims a planet or changes population. Ownership
changes only through `planet.claim` after successful landing.

### `planet.deposit` / `planet.withdraw`
Transfer cargo/colonists between ship and planet.
**Events**: Emits `player.planet_transfer.v1`.

Planet commodity balances are read and written through `entity_stock`. A commodity is transferable only when the planet has a matching `planet_goods` row; that row's `max_capacity` is the storage limit. `planet.info.goods` reports the server-confirmed quantity and configured capacity. Colonists remain a population field and are not stored as a commodity balance.

### `planet.colonists.get` / `planet.colonists.set`
Read the number of unassigned planet colonists and the ship's available holds, then move colonists between the landed player's active ship and the planet. Both pickup and drop-off require that ship to be landed on the requested planet. The ship-cargo update and planet population update commit atomically; failures preserve both sides. A drop-off adds colonists to the unassigned pool; it does not automatically start production. Terra permits pickup only.

Universe setup seeds Terra (planet 1) in sector 1 with unassigned colonists. There is no separate colonist purchase command; to collect the starting population, land on Terra and use the pickup transfer. The daily `terra_replenish` task restores Terra's commodity stock, not its colonist population.

### `planet.colonists.allocate`
Set the target number of colonists working in each production job on the planet where the player's active ship is landed. `population` is the total colony population across unassigned colonists and worker pools. A drop-off increases population; assigning workers moves colonists between pools without changing it.

```json
{
  "planet_id": 123,
  "ore": 100,
  "organics": 50,
  "equipment": 25
}
```

Workers above planet-class capacity or beyond the available colony population are rejected. The difference from the previous assignments is returned to or taken from the unassigned pool. Every 10-minute planet growth tick grows a non-empty colony toward its class population cap and adds new colonists to the unassigned pool. For ORE/ORG/EQU, class rows in `planet_production.workers_per_unit` specify the number of assigned workers required for one unit per tick. Integer labor remainders persist per planet and commodity. Built-in class defaults are the noncanonical, versioned twclone V3 values in `V3_GAMEPLAY_SPEC.md`; custom classes may configure their own rate. The approved slave multiplier is applied after normal output is calculated. Fighter production remains a separate citadel-gated contract. The client should show assignments and estimated output separately from confirmed stock.

### `planet.genesis_create`
Create a new planet using a Genesis Torpedo. Requires a Genesis Torpedo on the player's ship.
**Args**:
```json
{
  "sector_id": 123,
  "name": "New Earth",
  "owner_entity_type": "player"
}
```
**Response**: `planet.genesis_created_v1` with planet details.

### `planet.resource_growth.v1` (Engine)
Engine command handling production and growth.

## 2. Scanning & Info

Planets appear in `sector.info` and `sector.scan` results.

## 3. Mines & Defenses

### `sector.cleanse_mines_fighters.v1` (Engine)
Logic for clearing defenses.

### `player.mine.v1` (Event)
Event when a player lays mines (or collects).

## 5. Citadels

### `citadel.build` / `citadel.upgrade`
Start or upgrade a citadel on a landed planet.
**Lifecycle**: 
- Initiation: Reserves resources and sets `construction_status` to "upgrading".
- Construction: Progress is tracked via `construction_status`, `construction_start_time` and `construction_end_time` (Unix epoch).
- Completion: A background cron process finalizes the upgrade once the current time exceeds `construction_end_time`. At this point, the citadel level is incremented and the status returns to "idle".

**View Status**: The current level and construction status are visible in `planet.view`.

## 6. Planet Market Integration

`planet.trade.port` is the separate direct local PTA workflow. It transfers
planetary ORE/ORG/EQU to a same-sector port configured to buy the commodity,
using current port pricing, capacity and access rules. It requires the caller's
existing planet trading authority and consumes zero turns; it is not a
Galactic Exchange order. See the full receipt and transaction contract in
[`22_Trade_and_Port_Commands.md`](22_Trade_and_Port_Commands.md#planettradeport).

StarPort construction with class selection, capacity upgrades and destruction
are approved V3 parity scope. Construction selects the class of a new port;
existing ports cannot be freely reclassified. A sector may contain no more
than one port. Explicit player/corporation port ownership and owner-specific
fees or access policy remain V4 scope.

### `planet.market.sell`
Sell surplus commodities from a player-owned planet to the global market. The planet must have sufficient inventory. Proceeds are credited to the player's account.

**Request:**
```json
{
  "command": "planet.market.sell",
  "data": {
    "planet_id": 123,
    "commodity": "ORE",
    "quantity": 1000
  }
}
```

**Response:**
```json
{
  "type": "planet.market.sell",
  "data": {
    "planet_id": 123,
    "commodity": "ORE",
    "quantity_sold": 1000,
    "total_credits_received": 50000
  }
}
```

### `planet.market.buy_order`
Place an unreserved, best-effort buy order for a commodity on behalf of a player-owned planet. Placement does not debit or reserve credits, nor reserve planet storage. The player need not have enough current credits or free storage for the entire order when placing it. The commodity and order parameters must be valid, and `quantity_total` must not exceed the configured total storage capacity for that commodity on the planet.

**Request:**
```json
{
  "command": "planet.market.buy_order",
  "data": {
    "planet_id": 123,
    "commodity": "EQU",
    "quantity_total": 500,
    "max_price": 150
  }
}
```

**Response:**
```json
{
  "type": "planet.market.buy_order",
  "data": {
    "order_id": 4567,
    "planet_id": 123,
    "commodity": "EQU",
    "quantity_total": 500,
    "filled_quantity": 0,
    "remaining_quantity": 500,
    "max_price": 150,
    "status": "open",
    "expires_at": 1794230400
  }
}
```

`max_price` is the buyer's per-unit limit. The market matcher may fill the
order only at an eligible execution price no greater than this limit. Open
orders do not escrow funds or reserve capacity. Each match must revalidate the
buyer's then-current available credits and the destination planet's then-current
free capacity inside the settlement transaction, along with seller stock and
both orders' remaining quantities. The fill quantity is bounded by every one
of those limits; a smaller executable quantity is a valid partial fill.

After a partial fill, the order remains open with updated `filled_quantity`
and `remaining_quantity` while it remains executable and has not expired. If a
matching attempt cannot fill even one unit because the buyer cannot afford one
unit at the execution price or the planet has no free capacity, the matcher
cancels the unfilled remainder and records the cancellation reason. It must not
leave an order open that cannot execute under the resources available at that
match. All inventory, credit, order-fill and cancellation changes are
transactional; a failed settlement must not report or persist a partial state.
Cancellation reasons are `insufficient_credits`, `no_capacity`,
`player_requested`, and `expired`.

The order expiry is configured by the integer server setting
`planet_market.buy_order_expiry_seconds`. If unset or invalid, the default is
`86400` seconds (24 hours); valid configured values are `60` through `604800`
seconds (7 days). `expires_at` is the UTC Unix timestamp calculated when the
order is created. Matching must ignore expired orders, and the market
maintenance process marks their unfilled remainder `expired` without moving
credits or inventory. Expiry is evaluated from the persisted timestamp, so it
remains correct across server restarts.

### `planet.market.buy_order.cancel`
Cancel an open planet buy order explicitly. Only the player who placed the
order may cancel it, and the player must still be authorized to control the
destination planet. Cancellation affects only the unfilled remainder; already
settled fills are not reversed. No funds or capacity are released because the
order reserves neither.

**Request:**
```json
{
  "command": "planet.market.buy_order.cancel",
  "data": { "order_id": 4567 }
}
```

**Response:**
```json
{
  "type": "planet.market.buy_order.cancel",
  "data": {
    "order_id": 4567,
    "status": "cancelled",
    "filled_quantity": 125,
    "remaining_quantity": 375,
    "cancellation_reason": "player_requested"
  }
}
```

Only an `open` order can transition to `cancelled` through this command. A
filled, expired, or already-cancelled order is not changed and returns the
standard protocol error for an invalid state transition. Missing orders,
unauthorized players, and players who no longer control the planet return the
standard not-found or permission error without changing order state. The
cancel transition and its audit state must be persisted atomically.
