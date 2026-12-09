-- SEC-001: Invalidate every session token issued before the secure-token fix.
-- Pre-fix session tokens were derived from the libc rand() PRNG seeded with
-- time(NULL) and are considered forgeable. Deleting all rows forces every
-- player (including SysOp) to authenticate again and receive a token from the
-- cryptographically secure generator. Player accounts, passwords and gameplay
-- state are preserved; only the session table is cleared.
DELETE FROM sessions;
