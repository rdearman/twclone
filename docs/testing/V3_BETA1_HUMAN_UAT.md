# TWClone V3 Beta 1 Human UAT

This checklist is for author acceptance of a versioned Beta 1 release candidate.
It is not automated test evidence and must not be marked passed until a human
has performed the action with the packaged client.

## Test record

- Release version: `v3.0.0-beta.1-rc1`
- Source commit, server image digest, and package SHA-256 values: copy from the
  candidate's `RC1-BUILD-MANIFEST.json` before testing.
- Test date / tester:
- Disposable test environment / universe:
- Python runtime and operating system:
- Godot version and operating system:

The RC is not deployed. Run the candidate server image in an isolated,
disposable environment and use dedicated test accounts. Do not connect
state-changing or destructive UAT actions to the existing public beta universe
or another player's assets. Never record account passwords or authentication
tokens in this checklist. Record a defect as a GitHub issue and attach only
sanitized diagnostics.

## Package and connection checks

| Check | Expected result | Python | Godot | Evidence / issue |
|---|---|---:|---:|---|
| Verify package SHA-256 against the manifest | Exact match; package source commit equals the candidate commit | ☐ | ☐ | |
| Install or launch the supported Linux x86-64 package | Client starts without missing files or assets | ☐ | ☐ | |
| Configure the isolated RC UAT server hostname and port with verified TLS | The candidate's test CA and hostname validate; plaintext is not used | ☐ | ☐ | |
| Register a new ordinary-player account | Registration succeeds; configured starting ship, credits and turns are shown | ☐ | ☐ | |
| Log out and log in again | Same player and persisted ship/location are restored | ☐ | ☐ | |
| Planetary destruction | On an eligible landed planet in the disposable RC universe, explicitly confirm Atomic Detonator placement; verify the fuse, launch before expiry in one run, and verify populated-planet disarm/destruction outcomes | ☐ | ☐ | |

Only advertise the platforms listed by the release manifest. A Godot project
archive requires the documented Godot runtime; it is not a standalone binary.

Known Beta 1 planetary-combat limitations: conventional weapons cannot target
colonists, and Atomic Detonators carried aboard ships do not accidentally
trigger. These are deferred beyond Beta 1. Planetary destruction is available
only through the explicit, confirmed Atomic Detonator action after landing.

## Player gameplay journey

Run each row through both clients. Use fresh disposable accounts and a prepared
test world where necessary. Verify the result shown by the client against the
server's authoritative response or persisted state; do not infer success from
the button or animation alone.

| Check | Player action | Expected result | Python | Godot | Evidence / issue |
|---|---|---|---:|---:|---|
| HUD and status | Open player, ship, sector and turn status | Values agree with authenticated server state | ☐ | ☐ | |
| Navigation | Scan a sector, warp through a legal link, then reconnect | Destination and turn debit persist; refreshed sector and ship state agree | ☐ | ☐ | |
| Trading | Buy a commodity at a port that sells it, travel to a port that buys it, sell | Cargo, credits and both port inventories change by the server-quoted quantities | ☐ | ☐ | |
| Banking | Deposit, inspect and withdraw a small amount | Player bank and credit balances reconcile without duplicate settlement | ☐ | ☐ | |
| Equipment | Purchase affordable equipment and inspect ship status | Correct equipment is installed once; balances and capacity update | ☐ | ☐ | |
| Shipyard | Inspect catalog and perform one affordable ship operation | Server-confirmed ship and ownership state refreshes correctly | ☐ | ☐ | |
| Planet access | Land on a test planet where landing is permitted, inspect it, launch | Landing is explicit; launch restores sector state; landing alone changes no ownership | ☐ | ☐ | |
| Planet claim | On a test planet, explicitly claim personally and, if eligible, for a corporation | Existing planet and assets remain; ownership and access follow the server receipt | ☐ | ☐ | |
| Population / production | Transfer population, configure production, advance scheduler through the approved test clock | Population allocations and production remainders persist and reconcile | ☐ | ☐ | |
| Corporation | Create or join a test corporation, invite another test account, accept and perform an allowed operation | Membership, permissions and asset accounting are server-confirmed | ☐ | ☐ | |
| Combat | Use a consenting test target in an unprotected sector; exercise a refusal in protected space | Damage, turn/resource debit and destruction recovery follow the server contract; protected action is refused | ☐ | ☐ | |
| Photon | On eligible test ships, fire at an adjacent target and verify expiry/reconnect behavior | Targeting, ammunition, suppression and any direct effect match Protocol 23 | ☐ | ☐ | |
| Feedback | Preview and submit a sanitized test suggestion/bug report; inspect status | Preview is the exact public content; report ID/status is shown; secrets are absent | ☐ | ☐ | |

## Restart and recovery

1. Perform a successful state-changing action in each client and record the
   authoritative result.
2. Restart only the disposable RC game service; leave its database intact.
3. Reconnect with both clients and confirm the same account, ship, location,
   balances, planet/corporation state and feedback report status.
4. If a client loses a response during a test mutation, check the authoritative
   receipt before retrying. Do not repeat a non-idempotent action blindly.
5. Record service logs and account/player IDs, but redact credentials, tokens,
   email addresses, IP addresses and private filesystem paths before sharing.

## Planetary destruction acceptance

The automated release acceptance covers detonation placement, confirmation,
turn and device accounting, fuse persistence, populated-planet disarming,
unpopulated-planet destruction, destruction of surviving landed ships through
COMBAT-01 recovery, launched-ship escape, asset destruction, construction
cancellation, alignment penalty, Earth/Federation protection, retry safety,
concurrent settlement and rollback. Human UAT should confirm that each client
clearly presents the irreversible action and its confirmation before placement.
Use only a disposable RC planet; never place a device in the shared public-beta
universe.

## Sign-off

- Python UAT: PASS / FAIL / NOT RUN
- Godot UAT: PASS / FAIL / NOT RUN
- Open blocking issues:
- Human tester decision:
- Date:
