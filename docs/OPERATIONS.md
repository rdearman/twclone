# Operations

This is the operational entry point for local administration, security and the deployed V3 beta. The live beta is isolated from the LAN AI playtest and from Impara application infrastructure.

## V3 beta deployment (Netcup, 2026-11-22)

The deployed profile is [`docker/bigbang.beta.json`](../docker/bigbang.beta.json)
and the isolated PostgreSQL/runtime stack is [`compose.beta.yaml`](../compose.beta.yaml).
The profile preserves the development `bin/bigbang.json`; it sets an exact
2,500-sector universe, 200 turns per day, a deterministic seed, density 4,
port ratio 40, and planet ratio 30%. The clean-install rehearsal produced
2,500 sectors, 750 initial planets, 1,019 ports, 101 NPCs, one Stardock and
Terra in sector 1. Seeded player rows were only the two internal SysOp actors;
known development player accounts (including `newguy`, `ai_qa_bot`, `ai_player`
and `BOT01`–`BOT10`) were absent. The two internal actors' seed passwords were
replaced with random Argon2id hashes during bootstrap. The runtime role had no
superuser, create-role or create-database flags.

The deployed universe uses `planet_ratio=30`, which generated 750 starting
planets; `max_total_planets=3000`, `max_planets_per_sector=6`, and
`genesis_block_at_cap=1` govern later growth and Genesis availability. These
are configuration choices, not a claim that the economy has been quantitatively
balanced. `startingcredits=5000` is explicit. No prices, production rates,
interest or NPC rewards were tuned. The development file's `turnsperday=999999`
was not copied.

New accounts receive the configured 200 turns at registration. Existing
accounts retain their current balance until the next scheduled daily reset;
the reset reads the persisted `config.turnsperday` and sets the daily amount
for all players. The BigBang JSON is initialization-only: editing it does not
change an already initialized database. A later policy change must update the
persisted config through a reviewed migration or authorized SysOp operation;
only then will the next daily reset apply the new amount. The public server
protocol contains no turn-grant command; the AI
playtest grant utility is an isolated administrative tool and is not included
in this runtime image.

### Live deployment and management

The live Netcup service currently runs source commit
`06aa8f18afee3c7e04a62c2a6fa3f3224b7bad78`; its image is
`sha256:a46cc1690fa97b722f0bf646b5a4fad5d7307eb066f9b7b8bf727fa268ab2bbb`.
This is the existing public beta, not the Beta 1 release candidate prepared
below. A read-only check on 2026-12-12 found `twclone-beta.service` active, the
game and database containers healthy, and no host listener on PostgreSQL
port 5432. No production service or data was changed during RC preparation.
The website is [twclone.impara.co.uk](https://twclone.impara.co.uk); the game
endpoint is `game.twclone.impara.co.uk:12483` and requires verified TLS. The
website is static Nginx content and the game protocol is a separate direct
DNS-only TCP/TLS listener.

Only Linux x86_64 packages are currently published: the Python client requires
Python 3.9+, and the Godot project package requires Godot 4.5.2. The release
manifest at `/downloads/release.json` contains package sizes and SHA-256 hashes.
The deployed hashes are Python
`b79114b504fdfb04c69f58abbde0f88a6bbe19647d93ead055d6b9257be9328b` and Godot
`c37023888c196b0733547058706274bb60fb333e1e36a10fe5a1408278f6ca05`.

The host is `twclone` (62.83.125.84). Application source and Compose release
are under `/opt/twclone-beta/current`; protected configuration is under
`/etc/twclone-beta`. PostgreSQL is private to the Compose network and has no
published host port. The game process runs as UID/GID 10001 in its container;
the TLS private key is not world-readable. The host firewall allows only SSH,
HTTP/HTTPS and game TCP/12483.

```sh
ssh twclone
systemctl status twclone-beta.service
systemctl restart twclone-beta.service
systemctl stop twclone-beta.service
systemctl start twclone-beta.service
journalctl -u twclone-beta.service -f
docker compose -p twclone-beta -f /opt/twclone-beta/current/compose.beta.yaml --env-file /etc/twclone-beta/.env.beta ps
docker compose -p twclone-beta -f /opt/twclone-beta/current/compose.beta.yaml --env-file /etc/twclone-beta/.env.beta logs -f game
systemctl start twclone-beta-backup.service
```

The service is `Type=oneshot` with `RemainAfterExit=yes`; an `active (exited)`
systemd state is expected. Its start helper checks PostgreSQL and starts only
the game container. It never runs migrations or BigBang during routine restart.
The game and website Certbot lineages use the Nginx-served webroot challenge;
their deploy hooks restart the game or reload Nginx after successful renewal.
Renewal staging checks succeeded for the configured TWClone certificates.

### Initial provisioning commands (reference only)

These commands describe the original clean install. **Do not rerun the
initializer or migration against the live database.**

Prepare `/etc/twclone-beta` on the deployment host and provision independent
database secrets. The game certificate is
`game.twclone.impara.co.uk`; it must be copied from Certbot's live lineage to
`game.crt` (root:root 0644) and `game.key` (root:10001 0640). The Compose
runtime is UID/GID 10001 and can read the key through its group without making
it world-readable. Keep the source key root-only and the containing secret
directory root-owned mode 0700. The environment file itself should be mode
0600. Never copy development credentials or place secret values in it.

```sh
groupadd --system --gid 10002 twclone-secret-reader
install -d -o root -g root -m 0700 /etc/twclone-beta/secrets
umask 077
openssl rand -hex 32 > /etc/twclone-beta/secrets/postgres-admin.password
openssl rand -hex 32 > /etc/twclone-beta/secrets/runtime-db.password
printf 'db:5432:postgres:twclone_admin:%s\n' "$(cat /etc/twclone-beta/secrets/postgres-admin.password)" > /etc/twclone-beta/secrets/migrator.pgpass
printf 'db:5432:twclone:twclone_admin:%s\n' "$(cat /etc/twclone-beta/secrets/postgres-admin.password)" >> /etc/twclone-beta/secrets/migrator.pgpass
printf 'db:5432:twclone:twclone_runtime:%s\n' "$(cat /etc/twclone-beta/secrets/runtime-db.password)" > /etc/twclone-beta/secrets/runtime.pgpass
chown root:10001 /etc/twclone-beta/secrets/postgres-admin.password /etc/twclone-beta/secrets/migrator.pgpass /etc/twclone-beta/secrets/runtime.pgpass
chown root:10002 /etc/twclone-beta/secrets/runtime-db.password
chmod 0640 /etc/twclone-beta/secrets/*
install -o root -g root -m 0644 /etc/letsencrypt/live/game.twclone.impara.co.uk/fullchain.pem /etc/twclone-beta/secrets/game.crt
install -o root -g 10001 -m 0640 /etc/letsencrypt/live/game.twclone.impara.co.uk/privkey.pem /etc/twclone-beta/secrets/game.key
```

Set the six `*_FILE` variables from `.env.beta.example` to those files and the
CA-issued certificate/key, then protect the environment file. Review the
rendered Compose configuration without publishing its values. For an approved
host, stage the source at a versioned path, build and record the image digest,
and then use:

```sh
docker compose -p twclone-beta -f compose.beta.yaml --env-file /etc/twclone-beta/.env.beta up -d --build
docker compose -p twclone-beta -f compose.beta.yaml --env-file /etc/twclone-beta/.env.beta ps
docker compose -p twclone-beta -f compose.beta.yaml --env-file /etc/twclone-beta/.env.beta logs --tail=100 game
docker compose -p twclone-beta -f compose.beta.yaml --env-file /etc/twclone-beta/.env.beta restart game
docker compose -p twclone-beta -f compose.beta.yaml --env-file /etc/twclone-beta/.env.beta stop
```

The game listener is intended for direct DNS-only TCP/TLS on port 12483.
Only the website hostname is HTTP-proxied by Cloudflare. Do not put the raw
game socket behind Cloudflare's normal HTTP proxy or route it through Nginx.
The C server loads its certificate during startup and does not reload TLS on
SIGHUP. The installed `deploy/certbot/twclone-beta-game-deploy.sh` Certbot hook
atomically copies renewed material with the key mode above and restarts
`twclone-beta.service`. The website hook reloads Nginx. Both named TWClone
certificates use the Nginx webroot challenge so renewal does not contend for
port 80.

The migration is a one-shot dependency of `up`; do not run it manually and
then call `up` against the same nonempty database. BigBang intentionally refuses
to initialize an already populated database. The Compose project publishes
game TCP only on loopback by default. For the dedicated beta host, set
`TWCLONE_BETA_HOST_ADDRESS=0.0.0.0`, retain the DNS-only
`game.twclone.impara.co.uk` record, and restrict the public port to the game
protocol in the host firewall. PostgreSQL remains private and has no host
port. Godot defaults to the public hostname, port 12483 and verified TLS; the
Python client supports verified TLS with `--tls` and optional `--ca-cert`.
The website's HTTP proxy does not carry the raw game protocol.

`deploy/systemd/twclone-beta.service` uses
`deploy/systemd/twclone-beta-start.sh` to start and health-check PostgreSQL,
then start only the game container. It deliberately never invokes the one-time
BigBang migration during routine restart. Compose applies container restart
policies. Compose rotates local-driver logs at 20 MiB per file (five
files for database/game and three for migration). The game health check
completes a TLS handshake, while PostgreSQL has a separate `pg_isready`
check; neither is an authenticated gameplay health check. Monitor both
container health states, logs, database readiness and a separate
ordinary-player smoke action.

### Backup, restore and rollback

Install `deploy/backup/twclone-beta-backup.sh` as
`/usr/local/sbin/twclone-beta-backup`, and enable
`deploy/systemd/twclone-beta-backup.timer`. The timer runs daily at 03:30 UTC
with up to ten minutes of jitter. Backups are custom-format dumps stored
root-only under `/var/backups/twclone-beta`, retained for 14 days, checksummed,
and verified with `pg_restore --list` before being accepted. Copy verified
backups to an approved off-host location as an additional recovery measure;
the local schedule alone does not protect against loss of the Netcup host.

For a manual backup, the service may be run with:

```sh
systemctl start twclone-beta-backup.service
journalctl -u twclone-beta-backup.service --since today
sha256sum -c /var/backups/twclone-beta/twclone-beta-*.dump.sha256
```

Restore only during an approved maintenance window after stopping the game and
taking a second backup of the current database. Restore into a fresh database
first, validate counts and login/gameplay, then switch the reviewed database
target; never overwrite the only recovery copy. Reapply
`docker/grant-runtime-privileges.sql` after a restore if role grants are not
present, restart the game, and verify ordinary login and persisted state. For
an application rollback, stop the game, retain the database, restore the exact
previous image digest, start it, and run the smoke journey. Do not roll back
schema migrations with an older binary unless that migration has a tested
down/restore path. `compose down` preserves the named volume; never use
`down -v` for an operational deployment.

### Beta 1 RC verification (2026-12-13)

| Gate | Result | Evidence / blocker |
|---|---|---|
| Existing public beta database snapshot | PASS (prior deployment evidence) | The deployed database was verified with 2,500 sectors, `turnsperday=200`, no sessions and no listed development accounts; 103 player rows were 101 NPCs and two internal actors. The Beta 1 RC did not modify it. |
| Existing runtime database isolation | PASS (prior deployment evidence) | PostgreSQL has no published port; `twclone_runtime` is neither superuser nor permitted to create roles/databases. The current read-only check found no host listener on port 5432. |
| Server full regression | PASS (current source) | Final 2,500-sector disposable PostgreSQL run: 3,158 passed, 0 failed; 178 suites executed and four TLS cases delegated to the dedicated listener. The TLS suite passed 4/4. All 179 suites and 3,162 cases were accounted for: 3,162 passed, 0 failed, 0 skipped. |
| Upgrade migration on populated database | PASS (disposable) | BigBang created a 2,500-sector populated database with migrations through 195; migration 196 was applied twice. Sectors, planets, population/resources, production remainders, players/credits, banks, turns, ships, ports and construction records were unchanged. The new detonation table/defaults and scheduler were present. Evidence: [`beta1_populated_migration_196.json`](../tests.v2/manual_acceptance/beta1_populated_migration_196.json). |
| C engine gameplay unit regressions | PASS (current source) | `tests.v2/run_engine_regressions.sh` compiled and ran all four strict-warning C test programs successfully. |
| Approved V3 gameplay requirements | PASS (current source) | The 67-parent ledger reports 67 VERIFIED. COMBAT-02 Atomic Detonator placement and settlement passed 123 expanded PostgreSQL cases across restart, rollback, concurrency, recovery and protection boundaries. Conventional-weapons colonist targeting and accidental detonation of devices carried aboard ships are documented post-Beta-1 limitations. |
| Python client suite | PASS (current source) | 844 passed, including the explicit Atomic Detonator confirmation workflow and safe handling of uncertain placement outcomes. |
| `tests.v2` Python suite | PASS (current source) | 299 passed, 2 skipped, 227 subtests passed with a disposable PostgreSQL DSN enabled. The remaining skips are the separate Ferengi live-server fixture (covered by the disposable server regression) and optional MySQL password-migration integration (the beta backend is PostgreSQL). |
| Godot client suite | PASS (Godot 4.5.2) | 115 scripts: 107 passed, 0 failed, 8 live-server-only scripts skipped by the client-only harness. Atomic Detonator confirmation/eligibility passed its focused 8-check workflow test. |
| Security scanning workflow | PASS (source CI, not deployment) | GitHub Actions run [49054311333](https://github.com/rdearman/twclone/actions/runs/49054311333) on `cd703183` passed secret scanning, Semgrep, all three Python dependency audits, image build and Trivy's HIGH/CRITICAL gate. Runtime code in the final candidate is unchanged from this scanned commit; the following release commit only updates this evidence ledger. SEC-012 (#547) remains open for a broader audit; it does not currently identify a specific unresolved HIGH/CRITICAL finding. |
| Human Beta 1 acceptance | NOT RUN | The [Python and Godot UAT checklist](testing/V3_BETA1_HUMAN_UAT.md) is prepared. No human acceptance is claimed. |
| Clean beta BigBang install | PASS (disposable) | The beta template initialized exactly 2,500 reachable sectors; fresh registration and server handshake passed, and the new player received exactly 200 turns (7/7 executed cases). |
| 200-turn daily reset | PASS (RC source, disposable) | The actual registered scheduler advanced one simulated day; an ordinary player's persisted 17 turns reset to 200 and the authenticated session observed 200 (10/10 executed cases). |
| Python/Godot live journeys | NOT RE-RUN against RC | The live client journeys below refer to the previously deployed source. RC-specific human UAT remains pending; do not treat the existing beta journey as RC acceptance. |
| Public TLS and website origin HTTPS | PASS | Game hostname chain and hostname validation return `Verify return code: 0 (ok)` on TCP/12483; origin HTTPS returns 200; public Cloudflare website and both package URLs return 200. |
| Client artifact integrity | PASS | Public download hashes match the release manifest and deployed files. Only Linux x86_64 packages are advertised. |
| Live server compatibility baseline | PASS (read-only) | Netcup remains on the earlier deployed commit/image above. The Beta 1 RC was not deployed; use the local packages and human UAT checklist for author testing. |
| Backup and restore | PASS | Daily backup timer is active; custom-format dump checksum and `pg_restore --list` passed; dump restored into a disposable verification database and validated, then that temporary database was removed. No off-host copy is configured. |
| Renewal | PASS | Both TWClone certificate renewal configurations use the Nginx webroot; per-certificate staging reconfiguration checks succeeded. The game renewal hook restarts the game; the website hook reloads Nginx. |
| Public beta status | DEPLOYED | Website and game server are live at the endpoints above. See the scoped gameplay and off-host-backup limitations in this table. |

## Release boundary

This section covers the dedicated Netcup beta only. It does not authorize changes to
Impara application infrastructure, Cloudflare zone-wide TLS settings, or the LAN
AI playtest. The game and static website use separate listeners and services.

- [Public beta security baseline](SECURITY_PUBLIC_BETA.md)
- [V3 deployment hardening plan](V3_DEPLOYMENT_HARDENING_PLAN.md)
- [Release-candidate audit](testing/V3_RELEASE_CANDIDATE_AUDIT_20261115.md)
- [SysOp menu contract](SYSOP_MENU.md)
- [Password hashing and authentication](PASSWORD_HASHING.md)
- [Database backend preparation and validation](V3_MYSQL_BACKEND.md)
- [Player feedback system and queue operations](V3_PLAYER_FEEDBACK_SYSTEM.md)
- [Feedback protocol](PROTOCOL.v3/31_Player_Feedback.md)

Do not infer deployment readiness from passing local gameplay suites. The current gameplay release evidence is in [V3 parity](V3_PARITY.md).
