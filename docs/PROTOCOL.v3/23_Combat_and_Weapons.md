# 23. Combat & Weapons

Canonical product decisions: [`../V3_GAMEPLAY_SPEC.md`](../V3_GAMEPLAY_SPEC.md).

## 1. Combat Commands

### `combat.attack.ship`
Attack another ship.
**Args**: `{ "target_ship_id": 123, "weapon": "laser_mk1" }`

### `combat.attack_planet`
Attack a planet in the current sector.
**Args**: `{ "planet_id": 123 }`. Legacy `enslave_colonists` values are ignored
for compatibility and have no gameplay effect.
**Response**: `combat.attack_planet` returns `planet_id`,
`attacker_remaining_fighters`, `defender_remaining_fighters`,
`defenses_defeated`, `captured: false`, and `ownership_changed: false`.
Combat only settles defense damage and fighter losses. Winning combat does not
transfer ownership or alter population, assets, production or configuration.
The attacker must land and then issue `planet.claim` explicitly.
Successful attacks are recorded as `player.attack_planet.v1` with `planet_id`,
`result`, `ship_loss`, and `planet_loss`. `player.capture_planet.v1` is no
longer emitted. The combat event and fighter
losses settle atomically. Planet ownership is changed only by the separate
landed `planet.claim` transaction described in Protocol 24.

### `combat.attack.port`
Attack a port.
**Events**: Emits `player.port_strike.v1`.

### `combat.fire_photon`
Fire one photon missile into an adjacent sector at a specific ship.
**Args**: `{ "sector_id": 679, "target_ship_id": 123 }`.
Both fields are required. The target must be a live ship in the adjacent
sector; the firing ship must be a Missile Frigate or Imperial Starship with
ammunition. The approved TWClone V3 direct-impact and sector-suppression
semantics are:

1. A shielded target consumes one photon and receives sector suppression, but
   no direct combat disablement.
2. An unshielded target's combat systems are disabled until the configured
   shot expiry.
3. While disabled, a ship cannot initiate attacks or fire weapons through any
   combat entry point. Navigation, retreat and non-combat operations remain
   available.
4. Repeated hits set disablement expiry to `max(existing_expiry, new_expiry)`;
   they never shorten the existing effect.
5. Ammunition, direct impact, sector suppression and the idempotency receipt
   commit or roll back together.
6. Disablement survives reconnect and server restart. An expired effect ceases
   to apply by timestamp comparison; it does not depend on cleanup.

A successful shot independently suppresses sector defenses and the applicable
citadel reactions for the configured duration. Planetary shields retain their
existing refusal behavior. Invalid targets, insufficient ammunition and
non-adjacent sectors have no partial effects.

The photon debit, direct ship effect, sector effect and request receipt settle
in one database transaction. `request_id` makes retries return the original
result without consuming ammunition or applying another effect. Invalid ship,
sector, adjacency, eligibility or ammunition requests have no partial effects.
The server returns `combat.photon_fired_v1` with `target_ship_id`,
`direct_impact_applied`, `target_disabled_until`, `expires_at`,
`duration_seconds`, `ammo_remaining` and `idempotent_retry`.

Photon disablement is enforced by the server at every current attack or weapon
entry point: `combat.attack` (ship-to-ship), `combat.attack_planet`,
`combat.attack.port` (StarPort), and `combat.fire_photon`. The shared NPC
`npc_combat_attack_ship` entry point also refuses a photon-disabled attacking
ship. `combat.deploy_fighters`, `combat.deploy_mines` and `combat.lay_mines`
deploy or recall defenses; they do not initiate attacks and remain available.
The rule does not block navigation, retreat, status or other non-combat
operations. The persisted expiry survives reconnects and server restarts; it
is active only while later than current server time and therefore needs no
cleanup job.

### `combat.deploy_mines`
Deploy `amount` Armid mines or Limpets. `mine_type` accepts `"armid"` or
`"limpet"` (integer aliases 1 and 4 are retained); omitted mine type defaults
to Armid for older clients. The legacy `offense` field remains accepted but
does not select a mine type; fighter offensive settings do not apply to mines.

## 1.1 Historical Photon and Toll-Fighter Mechanics

The original TradeWars 2002 Player's Manual (1990–2000) establishes these
historical references:

- Photon missiles may be used by Missile Frigates and Imperial StarShips.
- Ship and planetary shields protect against photon impact. The manual
  describes disabling citadel Combat Control, Quasar Cannon and Interdictor
  systems after shields are defeated. The direct ship combat-disablement
  expiry and request/response semantics above are approved TWClone V3 rules;
  they are not claimed as verified historical TradeWars behavior.
- A photon neutralizes sector mines and fighters for a short-lived effect.
  The consulted manual does not establish a numeric duration or the V3
  configuration key/default. Do not invent either value.
- Toll fighters stop non-hostile passers and request a payment; the deployed
  toll-fighter quantity determines the requested amount. They fight back if
  attacked. The manual does not state a numeric conversion formula or define
  a JSON accept/refuse/payment interaction.

Source: [TradeWars 2002 Player's Manual (1990–2000)](https://electraphysics.com/documents/tradewarsmanual.pdf),
fighter modes at pp. 8–9 (PDF lines 385–411), photon description at p. 34
(PDF lines 338–339). These historical facts do not fill the missing V3
wire-level and configurable-value contracts. Until those are specified,
Toll collection remains governed by its separately documented V3 interaction
contract.

## 2. Asset Deployment Rules (FedSpace & MSL)

### Published FedSpace (Sectors 1–10)
- **Fighters**: Cannot be deployed (soft deny; assets not lost)
- **Mines** (Armid & Limpet): Cannot be deployed (soft deny; assets not lost)
- **Beacons**: Cannot be set (soft deny; no beacon placed)
- **Error Code**: Deployment commands return status `refused` with error code 1454
- **Message**: "Cannot deploy [asset type] in protected FedSpace."

### Aggression in FedSpace
- **Hard Enforcement**: Any overt aggression initiated in FedSpace (sectors 1–10) triggers immediate Captain Z intervention
- **Enforcement**: Attacker's ship is instantly destroyed and attacker is podded
- **No Mitigation**: Intervention occurs regardless of target type; action does not proceed
- **Effect**: Attack attempt returns status `refused` with error code 402 and message "Captain Z intervenes"

### Ship destruction and respawn

An attack on Earth (planet identity 1, wherever located) is refused after the
attacker's active hull is settled through the universal destruction path. The
attacker is assigned an escape pod. This enforcement does not seize unrelated
ships, credits, bank balances, planets or corporate assets; ordinary losses
for the destroyed hull still apply. If destruction settlement fails, the
server returns a database error and does not claim enforcement succeeded.

Every player ship destruction results in escape-pod respawn. This does not
depend on pod equipment. The destroyed ship's cargo and equipment are lost;
bank credits, planets and corporate assets survive. No basic replacement ship
is issued, and the player has exactly one valid active pod ship after
settlement. All destruction sources use the same idempotent loss/respawn
settlement. The current C repository transaction writes the destroyed hull,
loss state, pod ownership/active-ship assignment, podded status and one
per-hull destruction event atomically. Eligible insurance pays configured
player-held ship-policy payouts, capped in aggregate at the shiptype base cost,
to the player's bank ledger in the same transaction. If insurer reserves are
short, `INSURANCE_GUARANTEE` records the explicit system-issued shortfall. It covers neither cargo
nor installed equipment, does not directly replace the ship, and cannot pay
twice for one destruction. Policies are applied in policy-ID order if several
cover a hull. Insurer insolvency does not delay a qualifying payout. Selling an
insured ship ends that ship's policy without refund.

### Atomic Detonator destruction

Planet destruction is an explicitly confirmed, separate operation after legal
landing: `planet.detonate`. It is not an effect of winning `combat.attack_planet`
or of landing, and it does not depend on planet ownership. The detonation,
disarm, asset-removal and landed-ship recovery contract is defined in Protocol
24. Every ship destroyed by the explosion uses the COMBAT-01 settlement above.
Conventional-weapons colonist attacks and accidental detonation of carried
devices are deferred beyond Beta 1.

### Planet defenses and ownership

`combat.attack_planet` only resolves planetary defenses and combat losses.
Winning combat does not capture or transfer ownership and never converts or
reassigns population. The explicit `planet.claim` operation is available only
after a legal landing. It transfers the existing planet and every surviving
asset, population allocation and operational setting atomically; see Protocol
24. Landing alone also never changes ownership. Earth (planet identity 1) is
unclaimable wherever it is located. Sector 1 by itself does not make another
planet unclaimable; Federation enforcement remains a separate rule.

### Major Space Lanes (MSL Sectors > 10)
- **Deployment**: Fighters, mines, and beacons may be deployed normally
- **Federation Patrols**: Periodic cleanup removes all deployed assets from MSL sectors >10
- **Cleanup Timing**: Runs as part of the regular cron cycle
- **Effect**: Assets are destroyed (not returned to ship); players receive notification "MSL Sweep: Assets Destroyed"

## 3. Events

### `combat.hit` (v1)
Broadcast to relevant parties when damage is dealt.
```json
{
  "type": "combat.hit",
  "data": {
    "v": 1,
    "attacker_id": 12,
    "defender_id": 99,
    "weapon": "laser_mk2",
    "damage": 42,
    "defender_hp_after": 58,
    "sector_id": 278
  }
}
```

### `combat.ship_damage.v1`
Engine event for ship damage.

## 4. Enums

*   **Weapons**: `laser_mk1`, `laser_mk2`, `plasma_cannon`, `railgun`.
*   **Status**: `flee`, `destroyed`.
