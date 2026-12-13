# TWClone V3 Beta 1 RC1 release notes

**Release:** `v3.0.0-beta.1-rc1`  
**Status:** Candidate for human acceptance testing; not deployed to the public
server.  
**Source commit and artifact checksums:** `RC1-BUILD-MANIFEST.json` in the
candidate artifact bundle.

## Included

- V3 multiplayer gameplay and the approved 67-requirement parity baseline.
- Transactional, persistent planetary claiming and combat/recovery workflows.
- Explicit Atomic Detonator placement and confirmation, persisted fuse,
  disarm/destruction settlement, landed-ship recovery, Earth/Federation
  protections, and asset destruction.
- Python terminal and Godot graphical client source packages for Linux x86_64.
- TLS-required game-protocol support, release migrations, and the 2,500-sector
  beta configuration with 200 turns per day.

## Supported client packages

- Python terminal client: Linux x86_64, Python 3.9 or newer.
- Godot graphical project: Linux x86_64, Godot 4.5.2.
- Native Windows and macOS exports are not configured or tested.

The Godot package is a project archive, not a standalone executable. Verify
package hashes against `clients/release.json` and `SHA256SUMS`.

## Known limitations

- Conventional weapons do not target or kill planetary colonists.
- Atomic Detonators carried aboard ships do not accidentally detonate.
- These two mechanics are deliberately deferred beyond Beta 1.
- The RC has not received human UAT and must not replace the existing public
  beta server before acceptance.

## Verification

The candidate manifest records exact server, Python, Godot, TLS, engine,
`tests.v2`, migration-rehearsal and security-workflow evidence. The human UAT
checklist is intentionally not marked passed.
