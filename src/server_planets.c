/* src/server_planets.c */
#include <time.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <jansson.h>
#include <stdbool.h>
#include <limits.h>
#include <math.h>
#include <inttypes.h>
#include <time.h>

/* local includes */
#include "server_planets.h"
#include "server_rules.h"
#include "common.h"
#include "server_log.h"
#include "db/repo/repo_database.h"
#include "db/repo/repo_planets.h"
#include "db/repo/repo_cron.h"
#include "db/repo/repo_clusters.h"
#include "db/repo/repo_commodities.h"
#include "db/repo/repo_ships.h"
#include "db/repo/repo_citadel.h"
#include "db/repo/repo_corporation.h"
#include "db/repo/repo_ports.h"
#include "db/repo/repo_bank.h"
#include "db/repo/repo_universe.h"
#include "game_db.h"
#include "errors.h"
#include "server_cmds.h"
#include "server_corporation.h"
#include "server_ports.h"
#include "server_clusters.h"
#include "repo_market.h"
#include "server_players.h"
#include "server_ships.h"
#include "repo_cmd.h"
#include "server_config.h"
#include "server_combat.h"
#include "server_ports.h"
#include "db/db_api.h"
#include "db/sql_driver.h"

static int
planet_record_taxable_trade (db_t *db, int planet_id, const char *commodity,
                             int quantity, int unit_price, const char *kind,
                             json_t *root)
{
  if (!db || db_backend (db) != DB_BACKEND_POSTGRES || planet_id <= 0
      || !commodity || quantity <= 0 || unit_price < 0 || !kind)
    return db && db_backend (db) != DB_BACKEND_POSTGRES ? 0 : -1;

  const char *request_id = json_string_value (json_object_get (root, "id"));
  char fallback[37] = {0};
  if (!request_id)
    {
      if (h_generate_hex_uuid (fallback, sizeof fallback) != 0)
        return -1;
      request_id = fallback;
    }
  char key[256];
  snprintf (key, sizeof key, "planet-trade:%s:%d:%s", kind, planet_id,
            request_id);
  const char *sql =
    "INSERT INTO planet_economic_activity (planet_id,activity_type,commodity_code,quantity,unit_value,taxable_value,idempotency_key) "
    "VALUES ({1},'market_trade',{2},{3},{4},{3}::bigint*{4},{5}) ON CONFLICT (idempotency_key) DO NOTHING;";
  db_error_t err;
  db_error_clear (&err);
  if (!db_exec (db, sql,
                (db_bind_t[]){db_bind_i64 (planet_id),db_bind_text ((char *)commodity),
                              db_bind_i64 (quantity),db_bind_i64 (unit_price),
                              db_bind_text (key)}, 5, &err))
    return err.code ? err.code : -1;
  return 0;
}

#ifndef GENESIS_ENABLED
#define GENESIS_ENABLED 1
#endif
#ifndef GENESIS_BLOCK_AT_CAP
#define GENESIS_BLOCK_AT_CAP 1
#endif
#ifndef GENESIS_NAVHAZ_DELTA
#define GENESIS_NAVHAZ_DELTA 5
#endif

/* Common helper: authentication check */
static inline int
require_auth (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id > 0)
    {
      return 1;
    }
  send_response_refused_steal (ctx, root, ERR_SECTOR_NOT_FOUND,
			       "Not authenticated", NULL);
  return 0;
}

int
cmd_combat_attack_planet (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    {
      return 0;
    }

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
			   "Database unavailable");
      return 0;
    }

  json_t *data = json_object_get (root, "data");
  if (!data)
    {
      send_response_error (ctx, root, ERR_MISSING_FIELD, "Missing data");
      return 0;
    }

  json_t *j_pid = json_object_get (data, "planet_id");
  if (!j_pid || !json_is_integer (j_pid))
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "Missing planet_id");
      return 0;
    }
  int planet_id = (int) json_integer_value (j_pid);

  /* Get active ship */
  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (ship_id <= 0)
    {
      send_response_error (ctx, root, ERR_SHIP_NOT_FOUND, "No active ship");
      return 0;
    }

  db_res_t *photon_state_res = NULL;
  db_error_t photon_state_err = {0};
  if (!db_query (db,
       "SELECT COALESCE(combat_disabled_until,0) FROM ships WHERE ship_id={1}",
       (db_bind_t[]){db_bind_i32 (ship_id)}, 1, &photon_state_res,
       &photon_state_err)
      || !db_res_step (photon_state_res, &photon_state_err))
    {
      if (photon_state_res) db_res_finalize (photon_state_res);
      send_response_error (ctx, root, ERR_DB_QUERY_FAILED,
                           "Could not verify photon combat state");
      return 0;
    }
  int64_t early_photon_disabled_until = db_res_col_i64 (photon_state_res, 0,
                                                          &photon_state_err);
  db_res_finalize (photon_state_res);
  if (photon_state_err.code)
    {
      send_response_error (ctx, root, ERR_DB_QUERY_FAILED,
                           "Could not verify photon combat state");
      return 0;
    }
  if (early_photon_disabled_until > (int64_t) time (NULL))
    {
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
          "Photon-disabled combat systems cannot initiate attacks or fire weapons", NULL);
      return 0;
    }

  /* Get current sector */
  int current_sector = ctx->sector_id;

  if (current_sector <= 0)
    {
      db_planets_get_ship_sector (db, ship_id, &current_sector);
    }

  /* FedSpace enforcement: hard-punish aggression in sectors 1–10 */
  if (current_sector >= 1 && current_sector <= 10)
    {
      int enforcement_rc =
        fedspace_enforce_no_aggression_hard (ctx, ship_id, ctx->player_id,
                                              "combat.attack_planet");
      if (enforcement_rc == 1)
        {
          send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                       "Captain Z intervenes: aggression in FedSpace is forbidden.",
                                       NULL);
          return 0;
        }
      if (enforcement_rc < 0)
        {
          send_response_error (ctx, root, -enforcement_rc,
                               "Captain Z enforcement failed; no changes were committed.");
          return 0;
        }
    }

  /* Get planet info */
  int p_sector, p_owner_id, p_fighters;
  if (db_planets_get_attack_info
      (db, planet_id, &p_sector, &p_owner_id, &p_fighters) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found");
      return 0;
    }
  (void) p_owner_id;

  /* Check sector match */
  if (p_sector != current_sector)
    {
      send_response_error (ctx, root, REF_NOT_IN_SECTOR,
			   "Planet not in current sector");
      return 0;
    }

  /* Only registered Federation assets are enforceable.  The generic
   * incident repository deliberately makes this a no-op for ordinary
   * planets, and Captain Z has already returned for sectors 1-10. */
  if (current_sector > 10)
    {
      char incident_key[128];
      snprintf (incident_key, sizeof incident_key,
                "iss:attack:planet:%d:%d:%lld", ctx->player_id, planet_id,
                (long long) time (NULL) / 60);
      (void) repo_npc_security_incident_claim
        (db, incident_key, ctx->player_id, "planet", planet_id,
         current_sector, (int64_t) time (NULL) + 86400);
    }

  /* Terra protection destroys the active hull through the common loss
   * transaction. Approved destruction policy preserves the player's pod,
   * bank balance, planets, corporate assets and unrelated ships. */
  if (planet_id == 1)
    {
      if (destroy_ship_and_handle_side_effects (ctx, ctx->player_id) != 0)
        {
          send_response_error (ctx, root, ERR_DB,
                               "Could not settle ship destruction");
          return 0;
        }

      json_t *evt = json_object ();
      json_object_set_new (evt, "planet_id", json_integer (planet_id));
      /* Retain the existing event field for consumers; the sanction is the
       * ordinary destruction consequence, not seizure of unrelated assets. */
      json_object_set_new (evt, "sanctioned", json_true ());
      json_object_set_new (evt, "ship_destroyed", json_true ());
      json_object_set_new (evt, "escape_pod_spawned", json_true ());
      db_log_engine_event ((long long) time (NULL),
			   "player.terra_attack_sanction.v1",
			   "player", ctx->player_id, current_sector, evt,
			   NULL);
      json_decref (evt);

      send_response_error (ctx, root, 403,
			   "You have attacked Terra! Federation forces destroyed your ship; you have been placed in an escape pod.");
      return 0;
    }

  /* Get attacker ship fighters */
  int s_fighters = 0;
  if (db_planets_get_ship_fighters (db, ship_id, &s_fighters) != 0)
    {
      send_response_error (ctx, root, ERR_DB, "Failed to load ship");
      return 0;
    }
  int initial_ship_fighters = s_fighters;

  if (s_fighters <= 0)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST,
			   "You have no fighters to attack with.");
      return 0;
    }

  /* Get citadel defense */
  int cit_level = 0;
  int cit_shields = 0;
  int cit_reaction = 0;
  bool has_active_citadel_defenses = false;
  if (db_planets_get_citadel_defenses_ex
      (db, planet_id, &has_active_citadel_defenses, &cit_level,
       &cit_shields, &cit_reaction) != 0)
    {
      send_response_error (ctx, root, ERR_DB,
                           "Could not load planetary defenses");
      return 0;
    }
  int photon_active = server_combat_sector_photon_active
    (db, current_sector, (int64_t) time (NULL));
  if (photon_active < 0)
    {
      send_response_error (ctx, root, ERR_DB,
                           "Could not determine photon suppression state");
      return 0;
    }
  if (photon_active)
    cit_reaction = 0; /* Photon effect disables citadel combat computers. */
  (void) has_active_citadel_defenses;

  int fighters_absorbed = 0;

  /* Citadel shields (level >= 5) */
  if (cit_level >= 5 && cit_shields > 0)
    {
      int absorbed = (s_fighters < cit_shields) ? s_fighters : cit_shields;
      s_fighters -= absorbed;
      fighters_absorbed = absorbed;
      /* Shield consumption is deferred until the combat transaction below. */
    }

  /* CCC military reaction (level >= 2) */
  int effective_p_fighters = p_fighters;
  if (cit_level >= 2 && cit_reaction > 0)
    {
      int pct = 100;
      if (cit_reaction == 1)
	pct = 125;
      else if (cit_reaction >= 2)
	pct = 150;
      effective_p_fighters =
	(int) floor ((double) p_fighters * (double) pct / 100.0);
    }

  /* Combat only resolves planetary defenses. Ownership is transferred only
   * by the explicit, landed-only planet.claim command. */
  bool defenses_defeated = (s_fighters > effective_p_fighters);
  int ship_loss = 0;
  int planet_loss = 0;
  if (defenses_defeated)
    {
      ship_loss = effective_p_fighters;
      planet_loss = p_fighters;
    }
  else
    {
      ship_loss = s_fighters;
      planet_loss = s_fighters;
    }

  ship_loss += fighters_absorbed;

  /* Update database in transaction */
  db_error_t err;
  if (!db_tx_begin (db, DB_TX_DEFAULT, &err))
    {
      send_response_error (ctx, root, ERR_DB, "Transaction failed");
      return 0;
    }

  db_res_t *combat_lock_res = NULL;
  int64_t combat_disabled_until = 0;
  if (!db_query (db,
       "SELECT COALESCE(combat_disabled_until,0) FROM ships WHERE ship_id={1} AND COALESCE(destroyed,FALSE)=FALSE FOR UPDATE",
       (db_bind_t[]){db_bind_i32 (ship_id)}, 1, &combat_lock_res, &err)
      || !db_res_step (combat_lock_res, &err))
    {
      if (combat_lock_res) db_res_finalize (combat_lock_res);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB_QUERY_FAILED,
                           "Could not verify photon combat state");
      return 0;
    }
  combat_disabled_until = db_res_col_i64 (combat_lock_res, 0, &err);
  db_res_finalize (combat_lock_res);
  if (err.code)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB_QUERY_FAILED,
                           "Could not verify photon combat state");
      return 0;
    }
  if (combat_disabled_until > (int64_t) time (NULL))
    {
      db_tx_rollback (db, NULL);
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
          "Photon-disabled combat systems cannot initiate attacks or fire weapons", NULL);
      return 0;
    }

  int shields_remaining = cit_shields;
  if (fighters_absorbed > 0
      && db_planets_consume_citadel_shields (db, planet_id, cit_shields,
                                              fighters_absorbed,
                                              &shields_remaining) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not settle citadel shield losses");
      return 0;
    }
  (void) shields_remaining;

  /* Update attacker ship fighters */
  if (db_planets_update_ship_fighters (db, ship_id, ship_loss) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not settle attacking ship fighters");
      return 0;
    }

  /* Fighter losses are settled without changing planet ownership, population,
   * treasury, inventory, facilities, production or surviving defenses. */
  if (db_planets_lose_fighters (db, planet_id, planet_loss) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not settle planetary fighter losses");
      return 0;
    }

  json_t *atk_evt = json_object ();
  if (!atk_evt)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_NOMEM,
                           "Could not build planet combat event");
      return 0;
    }
  json_object_set_new (atk_evt, "planet_id", json_integer (planet_id));
  json_object_set_new (atk_evt, "result",
                       json_string (defenses_defeated ? "win" : "loss"));
  json_object_set_new (atk_evt, "ship_loss", json_integer (ship_loss));
  json_object_set_new (atk_evt, "planet_loss", json_integer (planet_loss));
  int attack_event_rc = db_log_engine_event ((long long) time (NULL),
                                             "player.attack_planet.v1",
                                             "player", ctx->player_id,
                                             current_sector, atk_evt, db);
  json_decref (atk_evt);
  if (attack_event_rc != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not persist planet combat event");
      return 0;
    }

  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Combat settlement failed; no changes were committed");
      return 0;
    }

  /* Send response */
  json_t *resp = json_object ();
  json_object_set_new (resp, "planet_id", json_integer (planet_id));
  json_object_set_new (resp, "attacker_remaining_fighters",
		       json_integer (initial_ship_fighters - ship_loss));
  json_object_set_new (resp, "defender_remaining_fighters",
		       json_integer (p_fighters - planet_loss));
  json_object_set_new (resp, "captured", json_false ());
  json_object_set_new (resp, "ownership_changed", json_false ());
  json_object_set_new (resp, "defenses_defeated",
                       json_boolean (defenses_defeated));

  send_response_ok_take (ctx, root, "combat.attack_planet", &resp);
  return 0;
}


// Helper to check if a commodity is illegal
static bool
h_is_illegal_commodity (db_t *db, const char *commodity_code)
{
  bool illegal = false;
  db_planets_is_commodity_illegal (db, commodity_code, &illegal);
  return illegal;
}


/**
 * @brief Logic helper to determine if a planet is NPC-controlled.
 */
bool
planet_is_npc (const planet_t *p)
{
  if (!p)
    {
      return false;
    }
  // If owner_id is 0, it's unowned or system-owned (NPC behavior)
  if (p->owner_id == 0)
    {
      return true;
    }
  // If owner_type is explicitly "npc" (if that becomes a thing), or not "player"/"corporation"
  if (p->owner_type)
    {
      if (strcasecmp (p->owner_type, "player") == 0)
	{
	  return false;
	}
      if (strcasecmp (p->owner_type, "corporation") == 0)
	{
	  return false;
	}
      if (strcasecmp (p->owner_type, "corp") == 0)
	{
	  return false;
	}
      // Any other type is considered NPC (e.g. "npc", "system", "alien")
      return true;
    }
  return true;
}


int
h_planet_check_trade_legality (db_t *db,
			       int pid,
			       int player_id, const char *code, bool buy)
{
  (void) buy;
  if (!h_is_illegal_commodity (db, code))
    {
      return 1;			// Legal
    }

  // 1. Get Sector ID
  int sector_id = 0;
  if (db_planets_get_sector (db, pid, &sector_id) != 0)
    {
      return 0;
    }

  if (sector_id <= 0)
    {
      return 0;			// Illegal or error
    }

  int player_xp = db_get_player_xp (db, player_id);
  int minimum_illegal_xp = db_get_config_int (db, "illegal_min_experience", 400);
  if (player_xp < minimum_illegal_xp)
    {
      return 0;
    }

  // 2. Check Cluster Alignment
  int cluster_band = 0;


  h_get_cluster_alignment_band (db, sector_id, &cluster_band);

  int cluster_good = 0;


  db_alignment_band_for_value (db,
			       cluster_band,
			       NULL,
			       NULL, NULL, &cluster_good, NULL, NULL, NULL);

  if (cluster_good)
    {
      return 0;			// Good clusters ban illegal trade
    }

  // 3. Check Player Alignment
  int p_align = 0;


  db_player_get_alignment (db, player_id, &p_align);

  // 3. Check alignment band: good players are blocked; neutral and evil may
  // proceed subject to the neutral setting below.
  int p_good = 0;
  int p_evil = 0;


  db_alignment_band_for_value (db,
			       p_align,
		       NULL, NULL, NULL, &p_good, &p_evil, NULL, NULL);

  if (p_good)
    {
      return 0;
    }

  // 4. Check Neutral Config

  if (!p_evil && !db_get_config_bool (db, "illegal_allowed_neutral", true))
    {
      return 0;
    }

  return 1;			// Legal
}


int
h_get_planet_owner_info (db_t *db, int pid, planet_t *p)
{
  if (!p)
    {
      return ERR_DB_MISUSE;
    }
  return db_planets_get_owner_info (db, pid, &p->owner_id, &p->owner_type);
}


static void
h_free_planet_t (planet_t *p)
{
  if (p->owner_type)
    {
      free (p->owner_type);
    }
}

/* Earth is protected by its planet identity. Its sector may vary. */
static bool
h_is_terra (int planet_id, int planet_sector)
{
  (void) planet_sector;
  return planet_id == 1;
}

bool
h_planet_is_terra (db_t *db, int planet_id)
{
  int planet_sector = 0;
  int owner_id = 0;
  char *owner_type = NULL;
  bool terra = db && planet_id > 0
    && db_planets_get_land_info (db, planet_id, &planet_sector, &owner_id,
                                 &owner_type) == 0
    && h_is_terra (planet_id, planet_sector);
  free (owner_type);
  return terra;
}

static int
h_refuse_terra_mutation (db_t *db, client_ctx_t *ctx, json_t *root,
                         int planet_id)
{
  if (!h_planet_is_terra (db, planet_id))
    return 0;
  send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                       "Terra is a Federation colonist source; this action is not permitted.");
  return 1;
}


int
cmd_planet_view (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || ctx->player_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_AUTHENTICATED,
                           "Not authenticated");
      return 0;
    }
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB, "Database connection failed");
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  json_t *planet_value = json_is_object (data)
    ? json_object_get (data, "planet_id") : NULL;
  if (!json_is_integer (planet_value) || json_integer_value (planet_value) <= 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Missing or invalid planet_id");
      return 0;
    }
  int pid = (int) json_integer_value (planet_value);
  int sector = 0, owner_id = 0;
  char *owner_type = NULL;
  if (db_planets_get_land_info (db, pid, &sector, &owner_id, &owner_type) != 0)
    {
      free (owner_type);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found");
      return 0;
    }

  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  int landed_planet = 0;
  bool landed = ship_id > 0
    && repo_citadel_get_onplanet (db, ship_id, &landed_planet) == 0
    && landed_planet == pid;
  bool owner_or_corp = false;
  if (owner_type && strcmp (owner_type, "player") == 0)
    owner_or_corp = owner_id == ctx->player_id;
  else if (owner_type
           && (strcmp (owner_type, "corp") == 0
               || strcmp (owner_type, "corporation") == 0)
           && owner_id > 0)
    {
      char role[64] = {0};
      owner_or_corp = repo_corp_check_member_role
        (db, owner_id, ctx->player_id, role, sizeof role) == 0;
    }
  bool visible = landed || h_is_terra (pid, sector) || owner_or_corp;
  free (owner_type);
  if (!visible)
    {
      send_response_error (ctx, root, ERR_FORBIDDEN_IN_SECTOR,
                           "Planet overview requires landing or ownership authorization");
      return 0;
    }

  json_t *details = NULL;
  if (db_planet_get_details_json (db, pid, &details) != 0 || !details)
    {
      json_decref (details);
      send_response_error (ctx, root, ERR_DB,
                           "Could not retrieve planetary overview");
      return 0;
    }
  json_t *overview = json_object ();
  if (!overview)
    {
      json_decref (details);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Could not allocate planetary overview");
      return 0;
    }

  /* Construct an allow-listed overview rather than copying p.* from the
   * management query. This keeps ownership IDs and operational fields private. */
  const char *public_fields[] = {
    "name", "class", "population", "population_type", "goods"
  };
  json_object_set_new (overview, "planet_id", json_integer (pid));
  for (size_t i = 0; i < sizeof public_fields / sizeof public_fields[0]; ++i)
    {
      json_t *value = json_object_get (details, public_fields[i]);
      if (value)
        json_object_set (overview, public_fields[i], value);
    }
  json_t *population_type = json_object_get (details, "population_type");
  if (json_is_string (population_type)
      && strcmp (json_string_value (population_type), "SLAVE") == 0)
    json_object_set_new (overview, "morale_status", json_string ("LOW"));

  int32_t level = 0, target_level = 0;
  char construction_status[32] = {0};
  int64_t started = 0, completes = 0;
  int citadel_rc = repo_citadel_get_construction_state
    (db, pid, &level, construction_status, sizeof construction_status,
     &target_level, &started, &completes);
  if (citadel_rc == 0)
    {
      json_t *citadel = json_object ();
      if (!citadel)
        {
          json_decref (overview);
          json_decref (details);
          send_response_error (ctx, root, ERR_SERVER_ERROR,
                               "Could not allocate citadel overview");
          return 0;
        }
      json_object_set_new (citadel, "level", json_integer (level));
      json_object_set_new (citadel, "status",
                           json_string (construction_status));
      json_object_set_new (overview, "citadel", citadel);
    }
  else if (citadel_rc != ERR_DB_NOT_FOUND)
    {
      json_decref (overview);
      json_decref (details);
      send_response_error (ctx, root, ERR_DB,
                           "Could not retrieve citadel overview");
      return 0;
    }
  if (owner_or_corp)
    {
      long long treasury = 0;
      if (db_planets_get_treasury (db, pid, &treasury) != 0)
        {
          json_decref (overview);
          json_decref (details);
          send_response_error (ctx, root, ERR_DB,
                               "Could not retrieve planet treasury");
          return 0;
        }
      json_object_set_new (overview, "treasury", json_integer (treasury));
    }
  json_t *production = NULL;
  if (db_cron_planet_get_production_overview_json (db, pid, &production) != 0
      || !production)
    {
      json_decref (overview);
      json_decref (details);
      json_decref (production);
      send_response_error (ctx, root, ERR_DB,
                           "Could not retrieve planetary production overview");
      return 0;
    }
  json_object_set_new (overview, "production", production);
  json_decref (details);
  send_response_ok_take (ctx, root, "planet.view_v1", &overview);
  return 0;
}

int
cmd_planet_info (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  json_t *planet_value = json_is_object (data)
    ? json_object_get (data, "planet_id") : NULL;
  if (ctx->player_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_AUTHENTICATED,
                           "Not authenticated");
      return 0;
    }
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB, "Database connection failed");
      return 0;
    }
  if (!json_is_integer (planet_value) || json_integer_value (planet_value) <= 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Missing or invalid planet_id");
      return 0;
    }
  int pid = (int) json_integer_value (planet_value);

  int planet_sector = 0;
  int owner_id = 0;
  char *owner_type = NULL;
  if (db_planets_get_land_info (db, pid, &planet_sector, &owner_id,
                                &owner_type) != 0)
    {
      free (owner_type);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found");
      return 0;
    }

  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  int landed_planet = 0;
  bool landed = ship_id > 0
    && repo_citadel_get_onplanet (db, ship_id, &landed_planet) == 0
    && landed_planet == pid;
  /* Terra's public information is readable without landing or ownership.
   * This does not authorize treasury access and does not make it claimable. */
  bool authorized = landed || h_is_terra (pid, planet_sector);
  bool treasury_authorized = false;
  if (!authorized && owner_type && strcmp (owner_type, "player") == 0
      && owner_id == ctx->player_id)
    authorized = treasury_authorized = true;
  else if (owner_type && strcmp (owner_type, "player") == 0
           && owner_id == ctx->player_id)
    treasury_authorized = true;
  if (!authorized && owner_type
      && (strcmp (owner_type, "corp") == 0
          || strcmp (owner_type, "corporation") == 0)
      && owner_id > 0)
    {
      char role[64] = {0};
      authorized = repo_corp_check_member_role (db, owner_id, ctx->player_id,
                                                 role, sizeof role) == 0;
      treasury_authorized = authorized;
    }
  else if (owner_type
           && (strcmp (owner_type, "corp") == 0
               || strcmp (owner_type, "corporation") == 0)
           && owner_id > 0)
    {
      char role[64] = {0};
      treasury_authorized = repo_corp_check_member_role
        (db, owner_id, ctx->player_id, role, sizeof role) == 0;
    }
  free (owner_type);
  if (!authorized)
    {
      send_response_error (ctx, root, ERR_FORBIDDEN_IN_SECTOR,
                           "Planet details require landing or ownership authorization");
      return 0;
    }

  json_t *info = NULL;
  if (db_planet_get_details_json (db, pid, &info) == 0)
    {
      /* The repository row normally contains this identity, but the client
       * correlates every landed-surface refresh strictly by planet_id. Set it
       * explicitly so schema/column naming differences cannot disable the
       * launch and colonist controls after a successful landing. */
      json_object_set_new (info, "planet_id", json_integer (pid));
      json_t *population_type = json_object_get (info, "population_type");
      if (json_is_string (population_type)
          && strcmp (json_string_value (population_type), "SLAVE") == 0)
        json_object_set_new (info, "morale_status", json_string ("LOW"));
      if (!treasury_authorized)
        {
          /* Scheduling controls are management data, not public overview
           * fields; never leak these through a landed non-owner's details. */
          json_object_del (info, "slave_unrest_stopped");
          json_object_del (info, "slave_unrest_next_at");
          json_object_del (info, "slave_unrest_stoppage_until");
          json_object_del (info, "slave_unrest_last_event_at");
        }
      /* Existing detail JSON includes the planetary fighter count.  Add the
       * current citadel lifecycle and its already-supported defensive state. */
      json_t *citadel = json_object ();
      if (!citadel)
        {
          json_decref (info);
          send_response_error (ctx, root, ERR_SERVER_ERROR,
                               "Could not allocate planet details.");
          return 0;
        }
      bool citadel_exists = false;
      int32_t citadel_level = 0;
      char construction_status[32] = {0};
      int32_t target_level = 0;
      int64_t construction_start = 0, completion_time = 0;
      int construction_rc = repo_citadel_get_construction_state
        (db, pid, &citadel_level, construction_status,
         sizeof construction_status, &target_level, &construction_start,
         &completion_time);
      if (construction_rc == 0)
        {
          citadel_exists = true;
          json_object_set_new (citadel, "level", json_integer (citadel_level));
          json_object_set_new (citadel, "construction_status",
                               json_string (construction_status));
          json_object_set_new (citadel, "target_level",
                               json_integer (target_level));
          json_object_set_new (citadel, "construction_start_time",
                               json_integer (construction_start));
          json_object_set_new (citadel, "expected_completion_time",
                               json_integer (completion_time));
        }
      else if (construction_rc != ERR_DB_NOT_FOUND)
        {
          json_decref (citadel);
          json_decref (info);
          send_response_error (ctx, root, ERR_DB,
                               "Could not retrieve citadel construction state.");
          return 0;
        }
      int defense_level = 0, shields = 0, reaction = 0;
      bool has_defenses = false;
      int defense_rc = db_planets_get_citadel_defenses_ex
        (db, pid, &has_defenses, &defense_level, &shields, &reaction);
      if (defense_rc != 0)
        {
          json_decref (citadel);
          json_decref (info);
          send_response_error (ctx, root, ERR_DB,
                               "Could not retrieve citadel defensive state.");
          return 0;
        }
      if (citadel_exists)
        {
          json_object_set_new (citadel, "level", json_integer (defense_level));
          json_object_set_new (citadel, "planetary_shields",
                               json_integer (shields));
          json_object_set_new (citadel, "military_reaction_level",
                               json_integer (reaction));
          int32_t qcannon_sector = 0, qcannon_atmosphere = 0;
          int qcannon_rc = repo_citadel_get_qcannon_state
            (db, pid, &qcannon_sector, &qcannon_atmosphere);
          if (qcannon_rc != 0 && qcannon_rc != ERR_DB_NOT_FOUND)
            {
              json_decref (citadel);
              json_decref (info);
              send_response_error (ctx, root, ERR_DB,
                                   "Could not retrieve Quantum Cannon settings.");
              return 0;
            }
          if (qcannon_rc == 0)
            {
              json_object_set_new (citadel, "qCannonSector",
                                   json_integer (qcannon_sector));
              json_object_set_new (citadel, "qCannonAtmosphere",
                                   json_integer (qcannon_atmosphere));
            }
        }
      if (treasury_authorized && citadel_exists)
        {
          long long treasury = 0;
          if (db_planets_get_treasury (db, pid, &treasury) != 0)
            {
              json_decref (citadel);
              json_decref (info);
              send_response_error (ctx, root, ERR_DB,
                                   "Could not retrieve citadel treasury.");
              return 0;
            }
          json_object_set_new (citadel, "treasury_balance",
                               json_integer (treasury));
        }
      if (json_object_size (citadel) > 0)
        json_object_set_new (info, "citadel", citadel);
      else
        json_decref (citadel);
      send_response_ok_take (ctx, root, "planet.info", &info);
    }
  else
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Failed");
    }
  return 0;
}

int
cmd_planet_fighters_transfer (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx, root, ERR_NOT_AUTHENTICATED,
                                   "Not authenticated", NULL);
      return 0;
    }
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB, "Database unavailable.");
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  if (!json_is_object (data))
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Expected a planet fighter transfer data object.");
      return 0;
    }
  int planet_id = 0, quantity = 0;
  const char *direction = json_string_value
    (json_object_get (data, "direction"));
  if (!json_get_int_flexible (data, "planet_id", &planet_id)
      || planet_id <= 0 || !json_get_int_flexible (data, "quantity", &quantity)
      || quantity <= 0 || !direction
      || (strcmp (direction, "ship_to_planet") != 0
          && strcmp (direction, "planet_to_ship") != 0))
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "planet_id, positive quantity, and a supported direction are required.");
      return 0;
    }
  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    return 0;

  planet_t planet = {0};
  if (h_get_planet_owner_info (db, planet_id, &planet) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }
  bool owns_planet = planet.owner_type
    && strcmp (planet.owner_type, "player") == 0
    && planet.owner_id == ctx->player_id;
  if (!owns_planet && planet.owner_type
      && (strcmp (planet.owner_type, "corp") == 0
          || strcmp (planet.owner_type, "corporation") == 0))
    {
      char role[64] = {0};
      owns_planet = repo_corp_check_member_role
        (db, planet.owner_id, ctx->player_id, role, sizeof role) == 0;
    }
  h_free_planet_t (&planet);
  if (!owns_planet)
    {
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "You do not control this planet.", NULL);
      return 0;
    }

  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  int landed_planet = 0;
  if (ship_id <= 0
      || repo_citadel_get_onplanet (db, ship_id, &landed_planet) != 0
      || landed_planet != planet_id)
    {
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "Your active ship must be landed on this planet.",
                                   NULL);
      return 0;
    }

  /* The repository transaction revalidates ownership, landing, available
   * fighters, and ship capacity while holding the authoritative rows. */
  int planet_after = 0, ship_after = 0;
  int rc = repo_planets_transfer_fighters
    (db, ctx->player_id, ship_id, planet_id, direction, quantity,
     &planet_after, &ship_after);
  if (rc != 0)
    {
      send_response_error (ctx, root, rc,
                           "Fighter transfer rejected; no state was changed.");
      return 0;
    }
  json_t *response = json_object ();
  json_object_set_new (response, "planet_id", json_integer (planet_id));
  json_object_set_new (response, "direction", json_string (direction));
  json_object_set_new (response, "quantity", json_integer (quantity));
  json_object_set_new (response, "planet_fighters", json_integer (planet_after));
  json_object_set_new (response, "ship_fighters", json_integer (ship_after));
  send_response_ok_take (ctx, root, "planet.fighters.transferred_v1", &response);
  return 0;
}


int
cmd_planet_rename (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  int planet_id = 0;


  if (!json_get_int_flexible (data, "planet_id", &planet_id)
      || planet_id <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_ARG,
			   "Missing or invalid 'planet_id'.");
      return 0;
    }
  if (h_refuse_terra_mutation (game_db_get_handle (), ctx, root, planet_id))
    return 0;

  /* The command schema and protocol contract expose the planet name as
     `name`; keep the handler aligned with that authoritative contract. */
  const char *new_name = json_get_string_or_null (data, "name");


  if (!new_name || strlen (new_name) < 3 || strlen (new_name) > 32)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_ARG,
			   "Name must be between 3 and 32 characters.");
      return 0;
    }

  db_t *db = game_db_get_handle ();
  planet_t p = { 0 };


  if (h_get_planet_owner_info (db, planet_id, &p) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }

  bool allowed = false;


  if (p.owner_type && strcmp (p.owner_type,
			      "player") == 0 && p.owner_id == ctx->player_id)
    {
      allowed = true;
    }
  else if (p.owner_type && (strcmp (p.owner_type,
				    "corp") == 0 || strcmp (p.owner_type,
							    "corporation") ==
			    0))
    {
      if (ctx->corp_id > 0 && ctx->corp_id == p.owner_id)
	{
	  allowed = true;
	}
    }
  h_free_planet_t (&p);

  if (!allowed)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_NOT_PLANET_OWNER,
				   "You do not own this planet.", NULL);
      return 0;
    }

  if (db_planets_rename (db, planet_id, new_name) != 0)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Update failed.");
      return 0;
    }

  send_response_ok_take (ctx, root, "planet.rename.success", NULL);
  return 0;
}


/* Resolve the existing planet-fighter/citadel combat rules for an unauthorized
 * landing attempt.  This uses the same strength comparison and citadel gates
 * as combat.attack_planet; it never changes planet ownership or grants access.
 */
static int
load_landing_citadel_defenses (db_t *db, int planet_id, int *level,
                               int *q_sector, int *q_atmosphere,
                               int *shields, int *reaction)
{
  if (!db || planet_id <= 0 || !level || !q_sector || !q_atmosphere
      || !shields || !reaction)
    return -1;
  *level = *q_sector = *q_atmosphere = *shields = *reaction = 0;
  /* Establish whether the citadel row exists separately from its active
   * defenses. A missing row is a legitimate unarmed planet; all other
   * repository failures must fail closed. */
  char status[32] = { 0 };
  int32_t target_level = 0;
  int64_t started_at = 0, completes_at = 0;
  int rc = repo_citadel_get_construction_state
    (db, planet_id, level, status, sizeof status, &target_level,
     &started_at, &completes_at);
  if (rc == ERR_DB_NOT_FOUND)
    {
      *level = 0;
      return 0;
    }
  if (rc != 0)
    return rc;
  bool has_defenses = false;
  if (db_planets_get_citadel_defenses_ex (db, planet_id, &has_defenses,
                                          level, shields, reaction) != 0)
    return -1;
  (void) has_defenses;
  *q_sector = 0;
  *q_atmosphere = 0;
  return 0;
}

static int
resolve_landing_fighter_defense (db_t *db, client_ctx_t *ctx, int planet_id,
                                 json_t **outcome)
{
  int sector = 0, owner = 0, planet_fighters = 0;
  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  int ship_fighters = 0;
  int citadel_level = 0, citadel_shields = 0, reaction = 0;
  if (ship_id <= 0
      || db_planets_get_attack_info (db, planet_id, &sector, &owner,
                                     &planet_fighters) != 0
      || db_planets_get_ship_fighters (db, ship_id, &ship_fighters) != 0)
    {
      LOGE ("planet landing defense: failed to load planet/ship state (planet=%d ship=%d)",
            planet_id, ship_id);
      return -1;
    }
  (void) sector;
  (void) owner;
  int q_sector = 0, q_atmosphere = 0;
  if (load_landing_citadel_defenses (db, planet_id, &citadel_level,
                                     &q_sector, &q_atmosphere,
                                     &citadel_shields, &reaction) != 0)
    {
      LOGE ("planet landing defense: failed to load citadel state (planet=%d)",
            planet_id);
      return -1;
    }

  bool shield_grid_active = citadel_level >= 5 && citadel_shields > 0;
  if (planet_fighters <= 0 && !shield_grid_active)
    return 0;

  int fighters_after_shields = ship_fighters;
  int shield_absorbed = 0;
  int shields_after = citadel_shields;
  if (citadel_level >= 5 && citadel_shields > 0)
    {
      shield_absorbed = (fighters_after_shields < citadel_shields)
        ? fighters_after_shields : citadel_shields;
      fighters_after_shields -= shield_absorbed;
      shields_after -= shield_absorbed;
    }

  int effective_defenders = planet_fighters;
  if (citadel_level >= 2 && reaction > 0)
    {
      const int percent = reaction == 1 ? 125 : 150;
      effective_defenders = (int) floor ((double) planet_fighters
                                           * (double) percent / 100.0);
    }
  bool attacker_overran = fighters_after_shields > effective_defenders;
  int ship_loss = attacker_overran
    ? effective_defenders + shield_absorbed : ship_fighters;
  int planet_loss = attacker_overran ? planet_fighters : fighters_after_shields;
  if (ship_loss > ship_fighters)
    ship_loss = ship_fighters;
  if (planet_loss > planet_fighters)
    planet_loss = planet_fighters;

  db_error_t err;
  db_error_clear (&err);
  if (!db_tx_begin (db, DB_TX_DEFAULT, &err))
    {
      LOGE ("planet landing defense: transaction begin failed (planet=%d code=%d message=%s)",
            planet_id, err.code, err.message);
      return -1;
    }
  int update_rc = 0;
  const char *failed_stage = NULL;
  if (ship_loss > 0
      && (update_rc = db_planets_update_ship_fighters
          (db, ship_id, ship_loss)) != 0)
    failed_stage = "ship fighters";
  else if (planet_loss > 0
           && (update_rc = db_planets_lose_fighters
               (db, planet_id, planet_loss)) != 0)
    failed_stage = "planet fighters";
  else if (shield_absorbed > 0
           && (update_rc = db_planets_consume_citadel_shields
               (db, planet_id, citadel_shields, shield_absorbed,
                &shields_after)) != 0)
    failed_stage = "citadel shields";
  if (failed_stage)
    {
      LOGE ("planet landing defense: %s update failed (planet=%d ship=%d code=%d)",
            failed_stage, planet_id, ship_id, update_rc);
      db_tx_rollback (db, NULL);
      return -1;
    }

  json_t *event = json_pack ("{s:i,s:i,s:i,s:i,s:i,s:i,s:b}",
                             "planet_id", planet_id,
                             "attacker_player_id", ctx->player_id,
                             "attacker_ship_id", ship_id,
                             "attacker_fighters_lost", ship_loss,
                             "planet_fighters_lost", planet_loss,
                             "citadel_shields_absorbed", shield_absorbed,
                             "attacker_overran", attacker_overran);
  if (event)
    {
      json_object_set_new (event, "attacker_fighters_remaining",
                           json_integer (ship_fighters - ship_loss));
      json_object_set_new (event, "planet_fighters_remaining",
                           json_integer (planet_fighters - planet_loss));
      json_object_set_new (event, "citadel_shields_remaining",
                           json_integer (shields_after));
      json_object_set_new (event, "result",
                           json_string (attacker_overran ? "overrun" : "repelled"));
    }
  if (!event
      || db_log_engine_event ((long long) time (NULL),
                              "combat.planet_landing_defense.v1",
                              "player", ctx->player_id, ctx->sector_id,
                              event, db) != 0)
    {
      LOGE ("planet landing defense: combat event insert failed (planet=%d player=%d)",
            planet_id, ctx->player_id);
      json_decref (event);
      db_tx_rollback (db, NULL);
      return -1;
    }
  if (!db_tx_commit (db, &err))
    {
      LOGE ("planet landing defense: transaction commit failed (planet=%d code=%d message=%s)",
            planet_id, err.code, err.message);
      json_decref (event);
      db_tx_rollback (db, NULL);
      return -1;
    }
  if (outcome)
    *outcome = event;
  else
    json_decref (event);
  return 1;
}

int
cmd_planet_detonate (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root)) return 0;
  db_t *db = game_db_get_handle ();
  json_t *data = json_object_get (root, "data");
  json_t *j_planet = json_object_get (data, "planet_id");
  json_t *j_confirm = json_object_get (data, "confirm");
  const char *request_id = json_string_value (json_object_get (root, "id"));
  if (!db || !json_is_integer (j_planet) || json_integer_value (j_planet) <= 0
      || !json_is_true (j_confirm) || !request_id || !*request_id
      || strlen (request_id) > 128)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
          "planet_id, confirm=true and a request id are required.");
      return 0;
    }
  int planet_id = (int) json_integer_value (j_planet);
  db_error_t err = {0};
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_DB, "Could not begin detonation placement.");
      return 0;
    }
  char sql[1024]; db_res_t *res = NULL;
  /* Serializing on the player's row makes same-key retries deterministic. */
  if (!db_query (db, "SELECT player_id FROM players WHERE player_id={1} FOR UPDATE",
      (db_bind_t[]){db_bind_i32 (ctx->player_id)}, 1, &res, &err)
      || !db_res_step (res, &err))
    {
      if (res) db_res_finalize (res);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB, "Could not lock player state.");
      return 0;
    }
  db_res_finalize (res); res = NULL;
  const char *prior_sql = "SELECT detonation_id,planet_id,placed_at,detonates_at,detonators_remaining FROM planet_detonations WHERE actor_player_id={1} AND request_id={2} FOR UPDATE";
  if (sql_build (db, prior_sql, sql, sizeof sql) != 0
      || !db_query (db, sql, (db_bind_t[]){db_bind_i32 (ctx->player_id),
                   db_bind_text ((char *)request_id)}, 2, &res, &err))
    {
      if (res) db_res_finalize (res);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB, "Could not check detonation retry.");
      return 0;
    }
  if (db_res_step (res, &err))
    {
      int64_t prior_id = db_res_col_i64 (res, 0, &err);
      int prior_planet = db_res_col_i32 (res, 1, &err);
      int64_t placed_at = db_res_col_i64 (res, 2, &err);
      int64_t due = db_res_col_i64 (res, 3, &err);
      int remaining = db_res_col_i32 (res, 4, &err);
      db_res_finalize (res); res = NULL;
      db_tx_rollback (db, NULL);
      if (err.code || prior_planet != planet_id)
        send_response_error (ctx, root, ERR_INVALID_ARG,
                             "Request id was already used for another planet.");
      else
        {
          json_t *response = json_pack ("{s:I,s:i,s:s,s:I,s:i,s:i,s:b}",
              "detonation_id", (json_int_t)prior_id, "planet_id", prior_planet,
              "status", "pending", "detonates_at", (json_int_t)due,
              "fuse_seconds", (int)(due - placed_at),
              "detonators_remaining", remaining,
              "idempotent_retry", 1);
          send_response_ok_take (ctx, root, "planet.detonation.placed_v1",
                                 &response);
        }
      return 0;
    }
  db_res_finalize (res); res = NULL;
  if (err.code) {
    db_tx_rollback (db, NULL);
    send_response_error (ctx, root, ERR_DB, "Could not check detonation retry.");
    return 0;
  }

  const char *state_sql =
    "SELECT COALESCE(p.lastplanet,0),s.onplanet,COALESCE(s.detonators,0),"
    "COALESCE(s.sector_id,0) FROM players p JOIN ships s ON s.ship_id=p.ship_id "
    "WHERE p.player_id={1} AND s.destroyed=FALSE FOR UPDATE OF p,s";
  if (sql_build (db, state_sql, sql, sizeof sql) != 0
      || !db_query (db, sql, (db_bind_t[]){db_bind_i32 (ctx->player_id)}, 1,
                    &res, &err) || !db_res_step (res, &err))
    {
      if (res) db_res_finalize (res);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SHIP_NOT_FOUND,
                           "An active ship is required to place an Atomic Detonator.");
      return 0;
    }
  int landed_planet = db_res_col_i32 (res, 0, &err);
  bool onplanet = db_res_col_bool (res, 1, &err);
  int detonators = db_res_col_i32 (res, 2, &err);
  int ship_sector = db_res_col_i32 (res, 3, &err);
  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  db_res_finalize (res); res = NULL;
  if (err.code || ship_id <= 0 || !onplanet || landed_planet != planet_id
      || detonators <= 0)
    {
      db_tx_rollback (db, NULL);
      send_response_refused (ctx, root, ERR_PERMISSION_DENIED,
          detonators <= 0 ? "Your active ship has no Atomic Detonators."
                          : "You must be landed on this planet with an Atomic Detonator.", NULL);
      return 0;
    }
  const char *planet_state_sql =
    "SELECT p.sector_id,(p.sector_id BETWEEN 1 AND 10) FROM planets p "
    "WHERE p.planet_id={1} FOR UPDATE OF p";
  if (sql_build (db, planet_state_sql, sql, sizeof sql) != 0
      || !db_query (db, sql, (db_bind_t[]){db_bind_i32 (planet_id)}, 1,
                    &res, &err) || !db_res_step (res, &err))
    {
      if (res) db_res_finalize (res);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }
  int planet_sector = db_res_col_i32 (res, 0, &err);
  bool federation_protected = db_res_col_bool (res, 1, &err);
  db_res_finalize (res); res = NULL;
  if (err.code || planet_sector != ship_sector)
    {
      db_tx_rollback (db, NULL);
      send_response_refused (ctx, root, ERR_PERMISSION_DENIED,
          "You must be landed in the planet's current sector to place an Atomic Detonator.", NULL);
      return 0;
    }
  if (h_planet_is_terra (db, planet_id))
    {
      db_tx_rollback (db, NULL);
      send_response_refused (ctx, root, ERR_PERMISSION_DENIED,
          "Earth is indestructible; an Atomic Detonator cannot be placed there.", NULL);
      return 0;
    }
  if (federation_protected)
    {
      db_tx_rollback (db, NULL);
      int prior_sector = ctx->sector_id;
      ctx->sector_id = planet_sector;
      int enforcement_rc = fedspace_enforce_no_aggression_hard (ctx, ship_id,
          ctx->player_id, "planet.detonate");
      ctx->sector_id = prior_sector;
      if (enforcement_rc == 1)
        send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
            "Captain Z intervenes: aggression in FedSpace is forbidden.", NULL);
      else if (enforcement_rc < 0)
        send_response_error (ctx, root, -enforcement_rc,
            "Captain Z enforcement failed; no Atomic Detonator was placed.");
      else
        send_response_refused (ctx, root, ERR_PERMISSION_DENIED,
            "Atomic Detonators cannot be placed in Federation-protected space.", NULL);
      return 0;
    }
  int64_t now_s = (int64_t) time (NULL);
  int fuse = g_cfg.planet_detonation_fuse_seconds;
  int disarm_percent = g_cfg.planet_detonation_disarm_percent;
  int alignment_penalty = g_cfg.planet_detonation_alignment_penalty;
  if (fuse < 1 || fuse > 86400 || disarm_percent < 0 || disarm_percent > 100
      || alignment_penalty < 0 || now_s > INT64_MAX - fuse)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Atomic Detonator configuration is invalid.");
      return 0;
    }
  TurnConsumeResult turn = h_consume_player_turn (db, ctx, 1);
  if (turn != TURN_CONSUME_SUCCESS) {
      db_tx_rollback (db, NULL);
      return handle_turn_consumption_error (ctx, turn, "planet.detonate", root, NULL);
    }
  int64_t rows = 0;
  const char *consume_sql = "UPDATE ships SET detonators=detonators-1 WHERE ship_id={1} AND onplanet=TRUE AND destroyed=FALSE AND detonators>0";
  if (sql_build (db, consume_sql, sql, sizeof sql) != 0
      || !db_exec_rows_affected (db, sql, (db_bind_t[]){db_bind_i32 (ship_id)},
                                  1, &rows, &err) || rows != 1) {
      db_tx_rollback (db, NULL);
      send_response_refused (ctx, root, ERR_PERMISSION_DENIED,
                             "The Atomic Detonator is no longer available.", NULL);
      return 0;
    }
  int roll = get_random_int (0, 99);
  int64_t detonation_id = 0;
  const char *insert_sql =
    "INSERT INTO planet_detonations(request_id,actor_player_id,planet_id,"
    "placement_ship_id,sector_id,placed_at,detonates_at,detonators_remaining,disarm_roll,"
    "disarm_percent,alignment_penalty,status) VALUES({1},{2},{3},{4},{5},{6},"
    "{7},{8},{9},{10},{11},'pending')";
  if (sql_build (db, insert_sql, sql, sizeof sql) != 0
      || !db_exec_insert_id (db, sql,
          (db_bind_t[]){db_bind_text ((char *)request_id),db_bind_i32 (ctx->player_id),
            db_bind_i32 (planet_id),db_bind_i32 (ship_id),db_bind_i32 (planet_sector),
            db_bind_i64 (now_s),db_bind_i64 (now_s + fuse),
            db_bind_i32 (detonators - 1), db_bind_i32 (roll),
            db_bind_i32 (disarm_percent),db_bind_i32 (alignment_penalty)},
          11, "detonation_id", &detonation_id, &err) || detonation_id <= 0) {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Detonator placement was not saved.");
      return 0;
    }
  json_t *event = json_pack ("{s:I,s:i,s:i,s:I}", "detonation_id",
      (json_int_t)detonation_id, "planet_id", planet_id,
      "actor_player_id", ctx->player_id, "detonates_at", (json_int_t)(now_s+fuse));
  char *event_json = event ? json_dumps (event, JSON_COMPACT) : NULL;
  json_decref (event);
  char idem[96]; snprintf (idem, sizeof idem, "planet-detonation-placed:%lld",
                           (long long)detonation_id);
  const char *event_sql = "INSERT INTO engine_events(ts,type,actor_player_id,sector_id,payload,idem_key) VALUES({1},'planet.detonation.placed.v1',{2},{3},{4},{5})";
  if (!event_json || sql_build (db, event_sql, sql, sizeof sql) != 0
      || !db_exec (db, sql, (db_bind_t[]){db_bind_timestamp_text (now_s),
          db_bind_i32 (ctx->player_id), db_bind_i32 (planet_sector),
          db_bind_text (event_json ? event_json : "{}"),db_bind_text (idem)}, 5, &err)) {
      free (event_json); db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Detonator placement event could not be recorded.");
      return 0;
    }
  free (event_json);
  if (!db_tx_commit (db, &err)) {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Detonator placement could not be committed.");
      return 0;
    }
  json_t *response = json_pack ("{s:I,s:i,s:s,s:I,s:i,s:i,s:b}",
      "detonation_id", (json_int_t)detonation_id, "planet_id", planet_id,
      "status", "pending", "detonates_at", (json_int_t)(now_s+fuse),
      "fuse_seconds", fuse, "detonators_remaining", detonators-1,
      "idempotent_retry", 0);
  send_response_ok_take (ctx, root, "planet.detonation.placed_v1", &response);
  return 0;
}

int
cmd_planet_land (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id == 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_NOT_AUTHENTICATED, "Authentication required.");
      return 0;
    }
  db_t *db = game_db_get_handle ();


  if (!db)
    {
      return -1;
    }

  json_t *data = json_object_get (root, "data");


  if (!data)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST,
			   "Missing data payload.");
      return 0;
    }

  /* Landing mutates the active ship's on-planet state.  Fail closed before
   * any defense resolution or turn decision when the player has no active
   * ship; player_land() otherwise has no row to update and could still
   * return success. */
  if (h_get_active_ship_id (db, ctx->player_id) <= 0)
    {
      send_response_error (ctx, root, ERR_SHIP_NOT_FOUND,
                           "No active ship found.");
      return 0;
    }
  int planet_id = 0;


  /* Treat malformed payloads exactly like a missing/invalid identifier.  Do
   * not let a failed unpack leave the default zero to flow into authoritative
   * lookups or any later turn-consuming path. */
  if (json_unpack (data, "{s:i}", "planet_id", &planet_id) != 0
      || planet_id <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_MISSING_FIELD,
			   "Missing or invalid 'planet_id'.");
      return 0;
    }

  // Check if player is in the same sector as the planet
  int player_sector = 0;


  /* Landing authorization is based on the authoritative persisted sector.
   * A failed lookup must not be treated as sector 0 (or as a valid match),
   * otherwise a transient database error could reach the turn transaction. */
  if (db_player_get_sector (db, ctx->player_id, &player_sector) != 0)
    {
      send_response_error (ctx, root, ERR_DB,
                           "Could not determine your current sector.");
      return 0;
    }

  int planet_sector = 0;
  int owner_id = 0;
  char *owner_type = NULL;


  if (db_planets_get_land_info
      (db, planet_id, &planet_sector, &owner_id, &owner_type) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }

  if (player_sector != planet_sector)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_ARG,
			   "You are not in the same sector as the planet.");
      if (owner_type)
	{
	  free (owner_type);
	}
      return 0;
    }

  bool can_land = false;


  /* Terra is public Federation territory. This is a landing exception only:
   * the landing write records the ship location and does not change ownership. */
  if (h_is_terra (planet_id, planet_sector))
    {
      can_land = true;
    }
  else if (owner_type && strcmp (owner_type, "player") == 0)
    {
      if (owner_id == ctx->player_id)
	{
	  can_land = true;
	}
    }
  else if (owner_type && (strcmp (owner_type,
				  "corp") == 0 || strcmp (owner_type,
							  "corporation") ==
			  0))
    {
      char role[64] = {0};
      can_land = owner_id > 0
        && repo_corp_check_member_role (db, owner_id, ctx->player_id,
                                        role, sizeof role) == 0;
    }

  /* Jurisdiction and Terra alignment are authoritative refusals.  Resolve
   * them before any hostile landing defense so a banned or Earth-refused
   * request cannot consume defensive assets or emit a combat event. */
  {
    int cluster_id = 0;
    int rc = repo_clusters_get_cluster_for_sector(db, planet_sector, &cluster_id);
    if (rc != 0)
      {
        free (owner_type);
        send_response_error (ctx, root, ERR_DB,
                             "Could not determine jurisdiction for landing.");
        return 0;
      }
    if (cluster_id > 0)
      {
        int is_banned = 0;
        if (repo_clusters_get_player_banned(db, cluster_id, ctx->player_id,
                                            &is_banned) != 0)
          {
            free (owner_type);
            send_response_error (ctx, root, ERR_DB,
                                 "Could not determine landing permissions.");
            return 0;
          }
        if (is_banned)
          {
            free (owner_type);
            send_response_error (ctx, root, ERR_BANNED_FROM_JURISDICTION,
                                "You are banned from this jurisdiction and cannot land.");
            return 0;
          }
      }
  }

  int alignment = 0;
  if (db_player_get_alignment (db, ctx->player_id, &alignment) != 0)
    {
      free (owner_type);
      send_response_error (ctx, root, ERR_DB,
                           "Could not determine alignment for landing.");
      return 0;
    }
  /* Terra is publicly inspectable and landable for ordinary/neutral players,
   * but classic TradeWars still refuses landing to evil players. */
  if (alignment < 0 && h_is_terra (planet_id, planet_sector))
    {
      free (owner_type);
      send_response_refused_steal (ctx, root, REASON_EVIL_ALIGN,
                                   "Earth refuses landing to criminals.",
                                   NULL);
      return 0;
    }

  /* An unauthorized landing attempt is hostile. Resolve an existing
   * atmosphere Quasar defense before refusing access; friendly owners and
   * corporation members are exempt through the common hostility check. */
  int defense_rc = 0;
  json_t *defense_results = json_array ();
  if (!defense_results)
    {
      free (owner_type);
      send_response_error (ctx, root, ERR_MEMORY,
                           "Could not prepare planetary defense response.");
      return 0;
    }
  /* A hostile owner does not by itself forbid landing. Resolve defenses first;
   * if none prevent access, an explicit later claim can change ownership. */
  if (!can_land && !h_is_terra (planet_id, planet_sector))
    {
      json_t *quasar = NULL;
      defense_rc = h_trigger_atmosphere_quasar_report (db, ctx, planet_id,
                                                       &quasar);
      if (quasar)
        json_array_append_new (defense_results, quasar);
      if (defense_rc >= 0 && defense_rc != 2)
        {
          json_t *fighters = NULL;
          int fighter_rc = resolve_landing_fighter_defense
            (db, ctx, planet_id, &fighters);
          if (fighter_rc < 0)
            defense_rc = -1;
          else if (fighter_rc > 0)
            {
              if (fighters)
                json_array_append_new (defense_results, fighters);
              if (defense_rc == 0)
                defense_rc = 1;
            }
        }
    }
  if (!can_land && defense_rc == 0)
    can_land = true;
  if (defense_rc < 0)
    {
      free (owner_type);
      json_decref (defense_results);
      send_response_error (ctx, root, ERR_DB,
                           "Planetary defense could not resolve; landing refused.");
      return 0;
    }
  if (!can_land)
    {
      free (owner_type);
      json_t *error_data = NULL;
      if (defense_rc == 2)
        {
          error_data = json_pack ("{s:i,s:O,s:b,s:b}", "planet_id", planet_id,
                                  "combat", defense_results,
                                  "landing_allowed", false,
                                  "ship_remains_in_sector", false);
          send_response_error_data (ctx, root, ERR_PERMISSION_DENIED,
                                    "Planetary Quasar defenses destroyed your ship; landing refused.",
                                    error_data);
        }
      else if (defense_rc == 1)
        {
          error_data = json_pack ("{s:i,s:O,s:b,s:b}", "planet_id", planet_id,
                                  "combat", defense_results,
                                  "landing_allowed", false,
                                  "ship_remains_in_sector", true);
          send_response_error_data (ctx, root, ERR_PERMISSION_DENIED,
                                    "Planetary defenses engaged your ship; landing refused.",
                                    error_data);
        }
      else
        {
          error_data = json_pack ("{s:i,s:O,s:b,s:b}", "planet_id", planet_id,
                                  "combat", defense_results,
                                  "landing_allowed", false,
                                  "ship_remains_in_sector", true);
          send_response_error_data (ctx, root, ERR_PERMISSION_DENIED,
                                    "You do not have permission to land on this planet.",
                                    error_data);
        }
      if (error_data)
        json_decref (error_data);
      json_decref (defense_results);
      return 0;
    }
  json_decref (defense_results);
  free (owner_type);

  db_error_t txerr = {0};
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &txerr))
    {
      send_response_error (ctx, root, ERR_DB,
                           "Unable to begin landing transaction.");
      return 0;
    }

  /* All refusal checks precede this point. Consume the turn and persist the
   * landing in one transaction so a database failure cannot leave either
   * state half-applied. */
  /* Re-read the mutable landing predicates after taking the transaction
   * lock.  The checks above are needed for early refusal and defense
   * presentation, but cannot authorize a turn-consuming write after a
   * concurrent ownership transfer or player movement. */
  int tx_player_sector = 0;
  int tx_planet_sector = 0;
  int tx_owner_id = 0;
  int tx_ship_id = 0;
  char *tx_owner_type = NULL;
  if (db_player_get_sector (db, ctx->player_id, &tx_player_sector) != 0
      || db_planets_get_land_info (db, planet_id, &tx_planet_sector,
                                   &tx_owner_id, &tx_owner_type) != 0
      || (tx_ship_id = h_get_active_ship_id (db, ctx->player_id)) <= 0)
    {
      free (tx_owner_type);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root,
                           tx_ship_id <= 0 ? ERR_SHIP_NOT_FOUND : ERR_DB,
                           tx_ship_id <= 0 ? "No active ship found."
                                           : "Could not revalidate landing state.");
      return 0;
    }
  bool tx_can_land = h_is_terra (planet_id, tx_planet_sector)
    || (tx_owner_type && strcmp (tx_owner_type, "player") == 0
        && tx_owner_id == ctx->player_id);
  if (!tx_can_land && tx_owner_type
      && (strcmp (tx_owner_type, "corp") == 0
          || strcmp (tx_owner_type, "corporation") == 0))
    {
      char role[64] = {0};
      tx_can_land = repo_corp_check_member_role
        (db, tx_owner_id, ctx->player_id, role, sizeof role) == 0;
    }
  /* A non-owner may land only after the hostile defenses which blocked the
   * preflight are gone. Recheck under the transaction lock to prevent a
   * concurrent defense refill from authorizing a stale landing. */
  if (!tx_can_land && !h_is_terra (planet_id, tx_planet_sector))
    {
      int current_owner = 0, current_fighters = 0;
      int current_sector = 0;
      int current_shields = 0, current_reaction = 0, current_level = 0;
      bool active_citadel = false;
      (void) current_owner;
      if (db_planets_get_attack_info (db, planet_id, &current_sector,
                                      &current_owner, &current_fighters) != 0
          || db_planets_get_citadel_defenses_ex (db, planet_id,
                    &active_citadel, &current_level, &current_shields,
                    &current_reaction) != 0)
        {
          free (tx_owner_type);
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_DB,
                               "Could not revalidate planetary defenses.");
          return 0;
        }
      /* Match the actual entry-defense predicates: fighters block entry;
       * citadel shields block entry only when the level-5 grid is active.
       * A low-level citadel's stored shield/reaction values do not by
       * themselves prevent landing when no fighters remain. */
      tx_can_land = current_sector == tx_player_sector
        && current_fighters <= 0
        && !(current_level >= 5 && current_shields > 0);
      (void) active_citadel;
      (void) current_reaction;
    }
  free (tx_owner_type);
  if (tx_player_sector != tx_planet_sector || !tx_can_land)
    {
      db_tx_rollback (db, NULL);
      send_response_error_data
        (ctx, root, ERR_PERMISSION_DENIED,
         "Landing authorization or location changed; landing refused.",
         json_pack ("{s:i,s:b}", "planet_id", planet_id,
                    "landing_allowed", false));
      return 0;
    }

  /* Revalidate policy gates under the same transaction as the turn and
   * landing write.  The preflight checks provide a fast refusal, but a ban
   * or alignment can change between preflight and the locked write. */
  int tx_cluster_id = 0;
  int tx_is_banned = 0;
  int tx_alignment = 0;
  if (repo_clusters_get_cluster_for_sector (db, tx_planet_sector,
                                             &tx_cluster_id) != 0
      || (tx_cluster_id > 0
          && repo_clusters_get_player_banned (db, tx_cluster_id,
                                              ctx->player_id,
                                              &tx_is_banned) != 0)
      || db_player_get_alignment (db, ctx->player_id, &tx_alignment) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not revalidate landing permissions.");
      return 0;
    }
  if (tx_is_banned
      || (tx_alignment < 0 && h_is_terra (planet_id, tx_planet_sector)))
    {
      db_tx_rollback (db, NULL);
      send_response_error_data
        (ctx, root,
         tx_is_banned ? ERR_BANNED_FROM_JURISDICTION : REASON_EVIL_ALIGN,
         tx_is_banned
           ? "You are banned from this jurisdiction and cannot land."
           : "Earth refuses landing to criminals.",
         json_pack ("{s:i,s:b}", "planet_id", planet_id,
                    "landing_allowed", false));
      return 0;
    }

  TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);
  if (tc != TURN_CONSUME_SUCCESS)
    {
      db_tx_rollback (db, NULL);
      return handle_turn_consumption_error (ctx, tc, "planet.land", root,
                                            NULL);
    }

  if (db_player_land_on_planet (db, ctx->player_id, planet_id) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR, "Failed to land on planet.");
      return 0;
    }
  /* Keep the durable event journal in the same transaction as the turn and
   * landing state.  A successful response must never be observable without
   * its corresponding replay/acceptance event, and an event-write failure
   * must leave the landing state untouched. */
  json_t *landing_event = json_pack ("{s:i,s:i}",
                                     "player_id", ctx->player_id,
                                     "planet_id", planet_id);
  if (!landing_event
      || db_log_engine_event ((long long) time (NULL), "planet.land.v1",
                              "player", ctx->player_id, tx_planet_sector,
                              landing_event, db) != 0)
    {
      json_decref (landing_event);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Landing event could not be recorded.");
      return 0;
    }
  json_decref (landing_event);
  if (!db_tx_commit (db, &txerr))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Landing transaction could not be committed.");
      return 0;
    }

  // Update context
  ctx->sector_id = 0;		// Not in a sector anymore
  json_t *response_data = json_object ();


  json_object_set_new (response_data, "message",
		       json_string ("Landed successfully."));
  json_object_set_new (response_data, "planet_id", json_integer (planet_id));
  send_response_ok_take (ctx, root, "planet.land.success", &response_data);
  return 0;
}


int
cmd_planet_launch (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id == 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_NOT_AUTHENTICATED, "Authentication required.");
      return 0;
    }
  db_t *db = game_db_get_handle ();


  if (!db)
    {
      return -1;
    }

  /* Launch relocation and sector-entry hazards form one gameplay outcome. */
  db_error_t txerr;
  db_error_clear (&txerr);
  if (!db_tx_begin (db, DB_TX_DEFAULT, &txerr))
    {
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not begin launch transaction");
      return 0;
    }
  int previous_sector = ctx->sector_id;

  int sector_id = 0;


  if (db_player_launch_from_planet (db, ctx->player_id, &sector_id) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR,
			   "Failed to launch from planet. Are you on a planet?");
      return 0;
    }

  // Update context
  ctx->sector_id = sector_id;

  /* Canon #471: Sector assets engage on entry */
  json_t *hazard_report = NULL;
  int hazard_rc = server_combat_apply_entry_hazards_report
    (db, ctx, sector_id, &hazard_report);
  if (hazard_rc < 0)
    {
      if (hazard_report)
        json_decref (hazard_report);
      db_tx_rollback (db, NULL);
      ctx->sector_id = previous_sector;
      send_response_error (ctx, root, ERR_DB,
                           "Launch could not resolve sector defenses; no launch was committed.");
      return 0;
    }
  if (hazard_rc == 1)
    {
      if (!db_tx_commit (db, &txerr))
        {
          if (hazard_report)
            json_decref (hazard_report);
          db_tx_rollback (db, NULL);
          ctx->sector_id = previous_sector;
          send_response_error (ctx, root, ERR_DB_TX,
                               "Launch aftermath could not be committed.");
          return 0;
        }
      json_t *data = json_object ();
      json_object_set_new (data, "sector_id", json_integer (sector_id));
      json_object_set_new (data, "ship_destroyed", json_true ());
      json_object_set_new (data, "hazards",
                           hazard_report ? hazard_report : json_array ());
      send_response_error_data (ctx, root, ERR_PERMISSION_DENIED,
                                "Ship destroyed by sector hazards on launch.",
                                data);
      json_decref (data);
      return 0;
    }

  if (!db_tx_commit (db, &txerr))
    {
      if (hazard_report)
        json_decref (hazard_report);
      db_tx_rollback (db, NULL);
      ctx->sector_id = previous_sector;
      send_response_error (ctx, root, ERR_DB_TX,
                           "Launch and entry hazards could not be committed.");
      return 0;
    }

  json_t *response_data = json_object ();


  json_object_set_new (response_data, "message",
		       json_string ("Launched successfully."));
  json_object_set_new (response_data, "sector_id", json_integer (sector_id));
  if (hazard_report && json_array_size (hazard_report) > 0)
    json_object_set_new (response_data, "message",
                         json_string ("Launched into environmental hazards; your ship was damaged."));
  json_object_set_new (response_data, "hazards",
                       hazard_report ? hazard_report : json_array ());
  send_response_ok_take (ctx, root, "planet.launch.success", &response_data);
  return 0;
}


static int
h_planet_claim (client_ctx_t *ctx, json_t *root, int planet_id,
                const char *requested_owner_type, bool legacy_response)
{
  if (!ctx || ctx->player_id <= 0 || planet_id <= 0
      || !requested_owner_type)
    return -1;
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
                           "Database unavailable");
      return 0;
    }
  if (planet_id == 1)
    {
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "Earth is protected and cannot be claimed.",
                                   NULL);
      return 0;
    }

  const bool claim_for_corporation =
    strcmp (requested_owner_type, "corporation") == 0
    || strcmp (requested_owner_type, "corp") == 0;
  if (!claim_for_corporation && strcmp (requested_owner_type, "player") != 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "owner_type must be 'player' or 'corporation'.");
      return 0;
    }

  db_error_t err = {0};
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_DB,
                           "Could not begin planet claim transaction.");
      return 0;
    }

  /* Lock the existing planet and the claimant's persisted active ship/player
   * row.  This verifies the exact landing in the same transaction as owner
   * replacement and the journal event. */
  const char *lock_query =
    "SELECT p.sector_id, COALESCE(p.owner_id,0), COALESCE(p.owner_type,''), "
    "pl.ship_id, COALESCE(pl.lastplanet,0), s.sector_id, "
    "COALESCE(s.onplanet,FALSE) "
    "FROM planets p JOIN players pl ON pl.player_id={2} "
    "JOIN ships s ON s.ship_id=pl.ship_id "
    "WHERE p.planet_id={1} FOR UPDATE OF p,pl,s;";
  db_res_t *res = NULL;
  if (!db_query (db, lock_query,
                 (db_bind_t[]){db_bind_i32 (planet_id),
                               db_bind_i32 (ctx->player_id)},
                 2, &res, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB_QUERY_FAILED,
                           "Could not verify landed planet state.");
      return 0;
    }
  if (!db_res_step (res, &err))
    {
      db_res_finalize (res);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_NOT_FOUND,
                           "Planet or active ship was not found.");
      return 0;
    }
  int sector_id = db_res_col_i32 (res, 0, &err);
  int previous_owner_id = db_res_col_i32 (res, 1, &err);
  const char *old_owner_text = db_res_col_text (res, 2, &err);
  char previous_owner_type[32] = {0};
  if (old_owner_text)
    snprintf (previous_owner_type, sizeof previous_owner_type, "%s",
              old_owner_text);
  int active_ship_id = db_res_col_i32 (res, 3, &err);
  int landed_planet_id = db_res_col_i32 (res, 4, &err);
  int ship_sector = db_res_col_i32 (res, 5, &err);
  bool onplanet = db_res_col_bool (res, 6, &err);
  db_res_finalize (res);
  if (err.code)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB_QUERY_FAILED,
                           "Could not read landed planet state.");
      return 0;
    }
  if (landed_planet_id != planet_id || !onplanet
      || ship_sector != sector_id || active_ship_id <= 0)
    {
      db_tx_rollback (db, NULL);
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "You must be landed on this planet before claiming it.",
                                   NULL);
      return 0;
    }

  int new_owner_id = ctx->player_id;
  const char *new_owner_type = "player";
  if (claim_for_corporation)
    {
      int corp_id = repo_corp_get_player_corp_id (db, ctx->player_id);
      char role[64] = {0};
      if (corp_id <= 0
          || repo_corp_lock_member_role (db, corp_id, ctx->player_id,
                                         role, sizeof role) != 0)
        {
          db_tx_rollback (db, NULL);
          send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                       "You are not an eligible member of a corporation.",
                                       NULL);
          return 0;
        }
      new_owner_id = corp_id;
      /* `corp` is the established persisted owner_type used by citadel and
       * several legacy ownership readers. */
      new_owner_type = "corp";
    }

  bool already_owner = previous_owner_id == new_owner_id
    && ((claim_for_corporation
         && (strcmp (previous_owner_type, "corp") == 0
             || strcmp (previous_owner_type, "corporation") == 0))
        || (!claim_for_corporation
            && strcmp (previous_owner_type, "player") == 0));
  if (!already_owner)
    {
      /* Deliberately update only the ownership columns. Planet treasury,
       * stock, population/allocation, facilities, citadel, defenses, and
       * production state remain on this same planet row and related records. */
      int64_t rows = 0;
      const char *update =
        "UPDATE planets SET owner_id={1},owner_type={2} WHERE planet_id={3};";
      if (!db_exec_rows_affected (db, update,
            (db_bind_t[]){db_bind_i32 (new_owner_id),
                          db_bind_text ((char *)new_owner_type),
                          db_bind_i32 (planet_id)}, 3, &rows, &err)
          || rows != 1)
        {
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_DB_BUSY,
                               "Planet ownership changed; the claim was not committed.");
          return 0;
        }
      json_t *event = json_pack (
        "{s:i,s:i,s:s,s:i,s:s,s:b}", "planet_id", planet_id,
        "previous_owner_id", previous_owner_id,
        "previous_owner_type", previous_owner_type,
        "new_owner_id", new_owner_id, "new_owner_type", new_owner_type,
        "assets_preserved", 1);
      if (!event || db_log_engine_event ((long long) time (NULL),
              "planet.claimed.v1", "player", ctx->player_id, sector_id,
              event, db) != 0)
        {
          json_decref (event);
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_DB,
                               "Could not persist planet claim; no ownership changed.");
          return 0;
        }
      json_decref (event);
    }
  /* citadels.owner_id is legacy personal-owner display metadata (it has a
   * players FK and cannot represent a corporation). Keep it aligned even for
   * an idempotent retry: record personal ownership, or clear it for a
   * corporation so the former personal owner's name/authority is not left on
   * the citadel. Level, treasury, defenses and construction state are
   * untouched. */
  const char *citadel_owner_update =
    "UPDATE citadels SET owner_id={1} WHERE planet_id={2};";
  db_bind_t citadel_owner_binds[] = {
    claim_for_corporation ? db_bind_null () : db_bind_i32 (new_owner_id),
    db_bind_i32 (planet_id)
  };
  if (!db_exec (db, citadel_owner_update, citadel_owner_binds, 2, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not transfer citadel owner metadata; no claim was committed.");
      return 0;
    }
  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Planet claim failed; no ownership was committed.");
      return 0;
    }

  json_t *response = json_pack (
    "{s:i,s:i,s:s,s:i,s:s,s:b,s:b}", "planet_id", planet_id,
    "owner_id", new_owner_id, "owner_type", new_owner_type,
    "previous_owner_id", previous_owner_id,
    "previous_owner_type", previous_owner_type,
    "assets_preserved", 1, "already_owner", already_owner);
  send_response_ok_take (ctx, root,
      legacy_response ? "planet.transfer_ownership.success"
                      : "planet.claimed_v1", &response);
  return 0;
}

int
cmd_planet_claim (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;
  json_t *data = json_object_get (root, "data");
  int planet_id = 0;
  const char *owner_type = data
    ? json_string_value (json_object_get (data, "owner_type")) : NULL;
  if (!data || !json_get_int_flexible (data, "planet_id", &planet_id)
      || planet_id <= 0 || !owner_type)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "planet_id and owner_type are required.");
      return 0;
    }
  return h_planet_claim (ctx, root, planet_id, owner_type, false);
}

int
cmd_planet_transfer_ownership (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;
  json_t *data = json_object_get (root, "data");
  int planet_id = 0, target_id = 0;
  const char *target_type = data
    ? json_string_value (json_object_get (data, "target_type")) : NULL;
  if (!data || !json_get_int_flexible (data, "planet_id", &planet_id)
      || planet_id <= 0 || !json_get_int_flexible (data, "target_id", &target_id)
      || target_id <= 0 || !target_type)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "planet_id, target_id and target_type are required.");
      return 0;
    }
  if (strcmp (target_type, "player") == 0 && target_id == ctx->player_id)
    return h_planet_claim (ctx, root, planet_id, "player", true);
  if ((strcmp (target_type, "corp") == 0
       || strcmp (target_type, "corporation") == 0)
      && target_id == repo_corp_get_player_corp_id (game_db_get_handle (),
                                                    ctx->player_id))
    return h_planet_claim (ctx, root, planet_id, "corporation", true);
  send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
      "Ownership can only be claimed for yourself or your own corporation while landed.",
      NULL);
  return 0;
}

int
cmd_planet_harvest (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
                           "Database unavailable");
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  json_t *planet_value = json_is_object (data)
    ? json_object_get (data, "planet_id") : NULL;
  if (!json_is_integer (planet_value) || json_integer_value (planet_value) <= 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Missing or invalid planet_id");
      return 0;
    }
  int planet_id = (int) json_integer_value (planet_value);
  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    return 0;
  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (ship_id <= 0)
    {
      send_response_error (ctx, root, ERR_NO_ACTIVE_SHIP,
                           "No active ship is available to harvest into");
      return 0;
    }
  int64_t harvested[3] = {0, 0, 0};
  int64_t holds_remaining = 0;
  int rc = repo_planets_harvest (db, ctx->player_id, ship_id, planet_id,
                                  harvested, &holds_remaining);
  if (rc != 0)
    {
      int code = rc == ERR_PERMISSION_DENIED ? ERR_PERMISSION_DENIED
        : rc == ERR_DB_NOT_FOUND || rc == ERR_SHIP_NOT_FOUND
          ? ERR_NOT_FOUND : rc == ERR_DB_CONSTRAINT ? ERR_INVALID_ARG : ERR_DB;
      send_response_error (ctx, root, code,
                           rc == ERR_PERMISSION_DENIED
                           ? "Harvest requires an authorized owner or corporation manager landed on the planet"
                           : "Planetary harvest could not be completed");
      return 0;
    }
  json_t *response = json_object ();
  if (!response)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Could not allocate harvest response");
      return 0;
    }
  json_object_set_new (response, "planet_id", json_integer (planet_id));
  json_object_set_new (response, "ship_id", json_integer (ship_id));
  json_object_set_new (response, "ore_harvested", json_integer (harvested[0]));
  json_object_set_new (response, "organics_harvested", json_integer (harvested[1]));
  json_object_set_new (response, "equipment_harvested", json_integer (harvested[2]));
  json_object_set_new (response, "holds_remaining", json_integer (holds_remaining));
  json_object_set_new (response, "turns_charged", json_integer (0));
  send_response_ok_take (ctx, root, "planet.harvest_v1", &response);
  return 0;
}

int
cmd_planet_emancipate (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
                           "Database unavailable");
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  json_t *planet_value = json_is_object (data)
    ? json_object_get (data, "planet_id") : NULL;
  if (!json_is_integer (planet_value) || json_integer_value (planet_value) <= 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Missing or invalid planet_id");
      return 0;
    }
  int planet_id = (int) json_integer_value (planet_value);
  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    return 0;
  int64_t population = 0;
  int rc = repo_planets_emancipate (db, planet_id, ctx->player_id,
                                     &population);
  if (rc != 0)
    {
      int code = rc == ERR_PERMISSION_DENIED ? ERR_PERMISSION_DENIED
        : rc == ERR_DB_NOT_FOUND ? ERR_NOT_FOUND
        : rc == ERR_DB_CONSTRAINT ? ERR_INVALID_ARG : ERR_DB;
      send_response_error (ctx, root, code,
                           rc == ERR_DB_CONSTRAINT
                           ? "Planet has no enslaved population"
                           : "Could not emancipate planetary population");
      return 0;
    }
  json_t *response = json_object ();
  if (!response)
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Could not allocate emancipation response");
      return 0;
    }
  json_object_set_new (response, "planet_id", json_integer (planet_id));
  json_object_set_new (response, "population_type", json_string ("COLONIST"));
  json_object_set_new (response, "population", json_integer (population));
  json_object_set_new (response, "turns_charged", json_integer (0));
  json_object_set_new (response, "credits_charged", json_integer (0));
  send_response_ok_take (ctx, root, "planet.emancipated_v1", &response);
  return 0;
}


int
cmd_planet_deposit (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }

  json_t *data = json_object_get (root, "data");


  if (!data)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST,
			   "Missing data payload.");
      return 0;
    }

  int planet_id = 0;
  int quantity = 0;
  const char *commodity = json_string_value (json_object_get (data, "commodity"));

  if (!json_get_int_flexible (data, "quantity", &quantity) || quantity <= 0)
    {
      // Fallback to legacy 'amount'
      if (!json_get_int_flexible (data, "amount", &quantity) || quantity <= 0)
        {
           send_response_error (ctx, root, ERR_INVALID_ARG, "Invalid or missing quantity/amount.");
           return 0;
        }
    }

  if (!json_get_int_flexible (data, "planet_id", &planet_id) || planet_id <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_ARG, "Invalid planet_id.");
      return 0;
    }
  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    return 0;

  planet_t p = { 0 };


  if (h_get_planet_owner_info (db, planet_id, &p) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }

  bool allowed = false;


  if (p.owner_type && strcmp (p.owner_type,
			      "player") == 0 && p.owner_id == ctx->player_id)
    {
      allowed = true;
    }
  else if (p.owner_type && (strcmp (p.owner_type,
				    "corp") == 0 || strcmp (p.owner_type,
							    "corporation") ==
			    0))
    {
      if (ctx->corp_id > 0 && ctx->corp_id == p.owner_id)
	{
	  allowed = true;
	}
    }
  h_free_planet_t (&p);

  if (!allowed)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "You do not control this planet.", NULL);
      return 0;
    }

  /* Handle Treasury (CREDITS) */
  if (!commodity || strcasecmp (commodity, "CREDITS") == 0)
    {
      int citadel_level = 0;
      db_planets_get_citadel_level (db, planet_id, &citadel_level);

      if (citadel_level < 1)
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_TURN_COST_EXCEEDS,
				       "No citadel or insufficient level for treasury.",
				       NULL);
	  return 0;
	}

      db_error_t err;
      if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
	{
	  send_response_error (ctx, root, ERR_SERVER_ERROR, "Database busy.");
	  return 0;
	}

      long long new_player_balance = 0;


      if (h_deduct_player_petty_cash_unlocked (db,
					       ctx->player_id,
					       quantity, &new_player_balance) != 0)
	{
	  db_tx_rollback (db, NULL);
	  send_response_refused_steal (ctx,
				       root,
				       REF_NO_WARP_LINK,
				       "Insufficient credits.", NULL);
	  return 0;
	}

      if (db_planets_add_treasury (db, planet_id, quantity) != 0)
	{
	  db_tx_rollback (db, NULL);
	  send_response_error (ctx,
			       root, ERR_SERVER_ERROR, "Database update failed.");
	  return 0;
	}

      if (!db_tx_commit (db, &err))
	{
	  db_tx_rollback (db, NULL);
	  send_response_error (ctx,
			       root,
			       ERR_SERVER_ERROR, "Transaction commit failed.");
	  return 0;
	}

      long long new_treasury = 0;
      db_planets_get_treasury (db, planet_id, &new_treasury);

      json_t *resp = json_object ();


      json_object_set_new (resp, "planet_id", json_integer (planet_id));
      json_object_set_new (resp, "planet_treasury_balance",
			   json_integer (new_treasury));
      json_object_set_new (resp, "player_credits",
			   json_integer (new_player_balance));

      send_response_ok_take (ctx, root, "planet.deposit", &resp);
      return 0;
    }

  /* Handle Commodities */
  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (ship_id <= 0)
    {
       send_response_error (ctx, root, ERR_NO_ACTIVE_SHIP, "No active ship found.");
       return 0;
    }

  if (commodity && (strcasecmp (commodity, "SLV") == 0
                    || strcasecmp (commodity, "SLAVES") == 0))
    {
      int64_t population = 0;
      int slave_rc = repo_planets_deposit_slaves (db, ctx->player_id,
                                                   ship_id, planet_id,
                                                   quantity, &population);
      if (slave_rc != 0)
        {
          int code = slave_rc == ERR_PERMISSION_DENIED
            ? ERR_PERMISSION_DENIED
            : slave_rc == ERR_DB_CONSTRAINT ? ERR_INVALID_ARG
            : slave_rc == ERR_DB_NOT_FOUND ? ERR_NOT_FOUND : slave_rc;
          const char *message = slave_rc == ERR_DB_CONSTRAINT
            ? "A colonist population must be removed or converted before slaves can be added"
            : slave_rc == ERR_PERMISSION_DENIED
              ? "Slave delivery requires evil alignment, ownership permission, and the active ship landed here"
              : "Could not transfer slave cargo to the planet";
          send_response_error (ctx, root, code, message);
          return 0;
        }
      json_t *slave_response = json_object ();
      if (!slave_response)
        {
          send_response_error (ctx, root, ERR_SERVER_ERROR,
                               "Could not allocate population response");
          return 0;
        }
      json_object_set_new (slave_response, "planet_id", json_integer (planet_id));
      json_object_set_new (slave_response, "commodity", json_string ("SLV"));
      json_object_set_new (slave_response, "quantity", json_integer (quantity));
      json_object_set_new (slave_response, "population_type",
                           json_string ("SLAVE"));
      json_object_set_new (slave_response, "population", json_integer (population));
      send_response_ok_take (ctx, root, "planet.deposit", &slave_response);
      return 0;
    }

  db_error_t err;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Database busy.");
      return 0;
    }

  int alignment = 0;
  db_player_get_alignment (db, ctx->player_id, &alignment);

  /* Phase 2: Verify commodity is in planet_goods (DB-driven whitelist) */
  char **allowed_codes = NULL;
  int allowed_count = 0;
  int cm_rc = repo_commodities_list_planet_transferable(db, planet_id, alignment, &allowed_codes, &allowed_count);
  if (cm_rc != 0) {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Could not query planet commodities.");
      return 0;
  }

  /* Check if requested commodity is in the allowed list */
  bool commodity_allowed = false;
  for (int i = 0; i < allowed_count; i++) {
      if (strcasecmp(commodity, allowed_codes[i]) == 0) {
          commodity_allowed = true;
          break;
      }
  }

  /* Cleanup allocated memory */
  for (int i = 0; i < allowed_count; i++) {
      free(allowed_codes[i]);
  }
  free(allowed_codes);

  if (!commodity_allowed) {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_INVALID_ARG, "Commodity not accepted by this planet.");
      return 0;
  }

  const char *target_commodity = commodity;
  if (strcasecmp(target_commodity, "ORGANICS") == 0) target_commodity = "ORG";
  if (strcasecmp(target_commodity, "EQUIPMENT") == 0) target_commodity = "EQU";
  if (strcasecmp(target_commodity, "COLONISTS") != 0) {
      int current = 0, capacity = 0;
      if (db_planets_get_market_move_info(db, planet_id, target_commodity,
                                          &current, &capacity) != 0) {
          db_tx_rollback(db, NULL);
          send_response_error(ctx, root, ERR_INVALID_ARG, "Commodity is not configured for this planet.");
          return 0;
      }
      if (quantity > capacity - current) {
          db_tx_rollback(db, NULL);
          send_response_error(ctx, root, ERR_INVALID_ARG, "Planet storage capacity would be exceeded.");
          return 0;
      }
  }

  /* Deduct from ship */
  int rc = h_update_ship_cargo (db, ship_id, commodity, -quantity, NULL);
  if (rc != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, rc, "Insufficient cargo on ship.");
      return 0;
    }

  /* Add to planet */
  int prc = 0;
  if (strcasecmp (target_commodity, "COLONISTS") == 0)
    {
      prc = db_planets_add_colonists_unassigned (db, planet_id, quantity);
    }
  else
    {
      prc = h_update_entity_stock(db, ENTITY_TYPE_PLANET, planet_id, target_commodity, quantity, NULL);
    }

  if (prc != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Planet update failed.");
      return 0;
    }

  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Transaction commit failed.");
      return 0;
    }

  json_t *resp = json_object ();
  json_object_set_new (resp, "planet_id", json_integer (planet_id));
  json_object_set_new (resp, "commodity", json_string (commodity));
  json_object_set_new (resp, "quantity", json_integer (quantity));
  if (strcasecmp (target_commodity, commodity) != 0)
    {
      json_object_set_new (resp, "converted_to", json_string (target_commodity));
    }

  send_response_ok_take (ctx, root, "planet.deposit", &resp);
  return 0;
}


int
cmd_planet_withdraw (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }

  json_t *data = json_object_get (root, "data");


  if (!data)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST,
			   "Missing data payload.");
      return 0;
    }

  int planet_id = 0;
  int quantity = 0;
  const char *commodity = json_string_value (json_object_get (data, "commodity"));

  if (!json_get_int_flexible (data, "quantity", &quantity) || quantity <= 0)
    {
      // Fallback to legacy 'amount'
      if (!json_get_int_flexible (data, "amount", &quantity) || quantity <= 0)
        {
          send_response_error (ctx, root, ERR_INVALID_ARG, "Invalid or missing quantity/amount.");
          return 0;
        }
    }

  if (!json_get_int_flexible (data, "planet_id", &planet_id) || planet_id <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_ARG, "Invalid planet_id.");
      return 0;
    }
  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    return 0;

  planet_t p = { 0 };


  if (h_get_planet_owner_info (db, planet_id, &p) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }

  bool allowed = false;


  if (p.owner_type && strcmp (p.owner_type,
			      "player") == 0 && p.owner_id == ctx->player_id)
    {
      allowed = true;
    }
  else if (p.owner_type && (strcmp (p.owner_type,
				    "corp") == 0 || strcmp (p.owner_type,
							    "corporation") ==
			    0))
    {
      if (ctx->corp_id > 0 && ctx->corp_id == p.owner_id)
	{
	  char role[16];


	  h_get_player_corp_role (db,
				  ctx->player_id,
				  ctx->corp_id, role, sizeof (role));
	  if (strcasecmp (role, "Leader") == 0 || strcasecmp (role,
							      "Officer") == 0)
	    {
	      allowed = true;
	    }
	}
    }
  h_free_planet_t (&p);

  if (!allowed)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "You do not control this planet or lack permissions.",
				   NULL);
      return 0;
    }

  /* Handle Treasury (CREDITS) */
  if (!commodity || strcasecmp (commodity, "CREDITS") == 0)
    {
      int citadel_level = 0;
      long long current_treasury = 0;
      db_planets_get_citadel_info (db, planet_id, &citadel_level,
				   &current_treasury);

      if (citadel_level < 1)
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_TURN_COST_EXCEEDS,
				       "No citadel or insufficient level for treasury.",
				       NULL);
	  return 0;
	}

      if (current_treasury < quantity)
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_NO_WARP_LINK,
				       "Insufficient treasury funds.", NULL);
	  return 0;
	}

      db_error_t err;
      if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
	{
	  send_response_error (ctx, root, ERR_SERVER_ERROR, "Database busy.");
	  return 0;
	}

      if (db_planets_deduct_treasury (db, planet_id, quantity) != 0)
	{
	  db_tx_rollback (db, NULL);
	  send_response_error (ctx, root, ERR_SERVER_ERROR, "Database error.");
	  return 0;
	}

      long long new_player_balance = 0;


      if (h_add_player_petty_cash_unlocked (db,
					    ctx->player_id,
					    quantity, &new_player_balance) != 0)
	{
	  db_tx_rollback (db, NULL);
	  send_response_error (ctx,
			       root,
			       ERR_SERVER_ERROR, "Failed to credit player.");
	  return 0;
	}

      if (!db_tx_commit (db, &err))
	{
	  db_tx_rollback (db, NULL);
	  send_response_error (ctx,
			       root,
			       ERR_SERVER_ERROR, "Transaction commit failed.");
	  return 0;
	}

      json_t *resp = json_object ();


      json_object_set_new (resp, "planet_id", json_integer (planet_id));
      json_object_set_new (resp, "planet_treasury_balance",
			   json_integer (current_treasury - quantity));
      json_object_set_new (resp, "player_credits",
			   json_integer (new_player_balance));

      send_response_ok_take (ctx, root, "planet.withdraw", &resp);
      return 0;
    }

  /* Handle Commodities */
  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (ship_id <= 0)
    {
       send_response_error (ctx, root, ERR_NO_ACTIVE_SHIP, "No active ship found.");
       return 0;
    }

  int alignment = 0;
  db_player_get_alignment (db, ctx->player_id, &alignment);

  const char *target_commodity = commodity;
  /* Colonist -> Slave conversion for evil players */
  if (strcasecmp (commodity, "COLONISTS") == 0 && alignment < 0)
    {
       target_commodity = "SLAVES";
    }

  /* Check planet stock */
  int64_t planet_qty = 0;
  int prc = 0;
  if (strcasecmp (commodity, "COLONISTS") == 0)
    {
      prc = db_planets_get_colonists_unassigned (db, planet_id, &planet_qty);
    }
  else
    {
       const char *stock_code = commodity;
       if (strcasecmp(stock_code, "ORGANICS") == 0) stock_code = "ORG";
       if (strcasecmp(stock_code, "EQUIPMENT") == 0) stock_code = "EQU";
       int current = 0, capacity = 0;
       prc = db_planets_get_market_move_info(db, planet_id, stock_code,
                                             &current, &capacity);
       planet_qty = current;
       target_commodity = stock_code;
    }

  if (prc != 0)
    {
       send_response_error (ctx, root, ERR_SERVER_ERROR, "Failed to check planet stock.");
       return 0;
    }

  if (planet_qty < quantity)
    {
       send_response_refused_steal (ctx, root, REF_NOT_ENOUGH_COMMODITY, "Insufficient stock on planet.", NULL);
       return 0;
    }

  db_error_t err;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Database busy.");
      return 0;
    }

  /* Deduct from planet */
  if (strcasecmp (commodity, "COLONISTS") == 0)
    {
      prc = db_planets_add_colonists_unassigned (db, planet_id, -quantity);
    }
  else
    {
      prc = h_update_entity_stock(db, ENTITY_TYPE_PLANET, planet_id, target_commodity, -quantity, NULL);
    }

  if (prc != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Planet update failed.");
      return 0;
    }

  /* Add to ship (this also checks for holds) */
  int rc = h_update_ship_cargo (db, ship_id, target_commodity, quantity, NULL);
  if (rc != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, rc, "Insufficient holds or ship update failed.");
      return 0;
    }

  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Transaction commit failed.");
      return 0;
    }

  json_t *resp = json_object ();
  json_object_set_new (resp, "planet_id", json_integer (planet_id));
  json_object_set_new (resp, "commodity", json_string (commodity));
  json_object_set_new (resp, "quantity", json_integer (quantity));
  if (strcasecmp (target_commodity, commodity) != 0)
    {
      json_object_set_new (resp, "converted_to", json_string (target_commodity));
    }

  send_response_ok_take (ctx, root, "planet.withdraw", &resp);
  return 0;
}


static int
send_error_and_return (client_ctx_t *ctx, json_t *root, int err_code,
		       const char *msg)
{
  send_response_error (ctx, root, err_code, msg);
  return 0;
}


int
cmd_planet_genesis_create (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      return ERR_DB_CLOSED;
    }

  json_t *data = json_object_get (root, "data");
  int player_id = ctx->player_id;
  int ship_id = ctx->ship_id;
  int target_sector_id;
  const char *owner_entity_type = NULL;
  const char *idempotency_key = NULL;
  int owner_id = 0;
  char planet_class_str[2] = { 0 };
  int64_t new_planet_id = -1;
  bool over_cap_flag = false;
  int navhaz_delta = 0;
  int64_t current_unix_ts = (int64_t) time (NULL);
  json_t *response_json = NULL;


  if (!data)
    {
      return send_error_and_return (ctx,
				    root,
				    ERR_BAD_REQUEST, "Missing data payload.");
    }

  if (player_id <= 0)
    {
      return send_error_and_return (ctx, root, ERR_NOT_AUTHENTICATED,
				    "Not authenticated.");
    }

  if (ship_id <= 0)
    {
      ship_id = h_get_active_ship_id (db, player_id);
      if (ship_id > 0)
	{
	  ctx->ship_id = ship_id;
	}
    }

  if (ship_id <= 0)
    {
      return send_error_and_return (ctx,
				    root,
				    ERR_NOT_AUTHENTICATED,
				    "No active ship found.");
    }
  if (!json_get_int_flexible (data, "sector_id",
			      &target_sector_id) || target_sector_id <= 0)
    {
      return send_error_and_return (ctx,
				    root,
				    ERR_INVALID_ARG,
				    "Missing or invalid 'sector_id'.");
    }

  /* FedSpace protection: sectors 1-10 are restricted */
  if (target_sector_id <= 10)
    {
      return send_error_and_return (ctx,
				    root,
				    ERR_FORBIDDEN_IN_SECTOR,
				    "Planet creation prohibited in FedSpace.");
    }

  const char *requested_name = json_get_string_or_null (data, "name");


  if (!requested_name || strlen (requested_name) == 0)
    {
      return send_error_and_return (ctx,
				    root,
				    ERR_MISSING_FIELD,
				    "Missing 'name' for the new planet.");
    }
  char *planet_name = strdup (requested_name);


  owner_entity_type = json_get_string_or_null (data, "owner_entity_type");
  if (!owner_entity_type || (strcasecmp (owner_entity_type,
					 "player") != 0 &&
			     strcasecmp (owner_entity_type,
					 "corporation") != 0))
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root,
				    ERR_INVALID_OWNER_TYPE,
				    "Invalid 'owner_entity_type'. Must be 'player' or 'corporation'.");
    }
  idempotency_key = json_get_string_or_null (data, "idempotency_key");

  if (idempotency_key)
    {
      char *prev_json = NULL;
      if (db_planets_lookup_genesis_idem (db, idempotency_key, &prev_json) ==
	  0 && prev_json)
	{
	  json_t *prev_payload = json_loads (prev_json, 0, NULL);
	  free (prev_json);

	  if (prev_payload)
	    {
	      send_response_ok_take (ctx,
				     root,
				     "planet.genesis_created_v1",
				     &prev_payload);
	      free (planet_name);
	      return 0;
	    }
	}
    }

  if (!GENESIS_ENABLED)
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root,
				    ERR_GENESIS_DISABLED,
				    "Genesis torpedo feature is currently disabled.");
    }

  bool is_msl = false;
  if (db_planets_is_msl_sector (db, target_sector_id, &is_msl) == 0 && is_msl)
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root,
				    ERR_GENESIS_MSL_PROHIBITED,
				    "Planet creation prohibited in MSL sector.");
    }

  int current_count = 0;
  db_planets_count_in_sector (db, target_sector_id, &current_count);

  int max_per_sector = db_get_config_int (db, "max_planets_per_sector", 6);


  over_cap_flag = (current_count + 1 > max_per_sector);
  if (GENESIS_BLOCK_AT_CAP && current_count >= max_per_sector)
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root,
				    ERR_GENESIS_SECTOR_FULL,
				    "Sector has reached maximum planets.");
    }

  int max_name_len = db_get_config_int (db, "max_name_length", 50);


  if (strlen (planet_name) > (size_t) max_name_len)
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root,
				    ERR_INVALID_PLANET_NAME_LENGTH,
				    "Planet name too long.");
    }

  if (strcasecmp (owner_entity_type, "corporation") == 0)
    {
      if (ctx->corp_id <= 0)
	{
	  free (planet_name);
	  return send_error_and_return (ctx,
					root,
					ERR_NO_CORPORATION,
					"Player is not in a corporation to create a corporate planet.");
	}
      owner_id = ctx->corp_id;
    }
  else
    {
      owner_id = player_id;
    }

  int torps = 0;
  db_planets_get_ship_genesis (db, ship_id, &torps);

  if (torps < 1)
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root,
				    ERR_NO_GENESIS_TORPEDO,
				    "Insufficient Genesis torpedoes on your ship.");
    }

  const char *classes[] = { "M", "K", "O", "L", "C", "H", "U" };
  int weights[7] = { 10, 10, 10, 10, 10, 10, 5 };
  int total_weight = 65;

  json_t *weights_array = NULL;
  if (db_planets_get_type_weights (db, &weights_array) == 0)
    {
      int tw = 0;
      size_t index;
      json_t *value;
      json_array_foreach (weights_array, index, value)
      {
	const char *code =
	  json_string_value (json_object_get (value, "code"));
	int w = (int) json_integer_value (json_object_get (value, "weight"));
	for (int i = 0; i < 7; i++)
	  {
	    if (strcasecmp (code, classes[i]) == 0)
	      {
		weights[i] = (w < 0) ? 0 : w;
		tw += weights[i];
		break;
	      }
	  }
      }
      json_decref (weights_array);
      if (tw > 0)
	total_weight = tw;
    }

  int rv = randomnum (0, total_weight - 1);
  int sel = 0, sum = 0;


  for (int i = 0; i < 7; i++)
    {
      sum += weights[i];
      if (rv < sum)
	{
	  sel = i;
	  break;
	}
    }
  strncpy (planet_class_str, classes[sel], 1);
  planet_class_str[1] = '\0';

  int type_id = -1;
  db_planets_get_type_id_by_code (db, planet_class_str, &type_id);

  if (type_id == -1)
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root,
				    ERR_DB_QUERY_FAILED,
				    "Failed to resolve planet type.");
    }

  if (db_planets_create
      (db, target_sector_id, planet_name, owner_id, owner_entity_type,
       planet_class_str, type_id, current_unix_ts, player_id,
       &new_planet_id) != 0)
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root, ERR_DB, "Failed to create planet.");
    }

  if (db_planets_consume_genesis (db, ship_id) != 0)
    {
      free (planet_name);
      return send_error_and_return (ctx,
				    root, ERR_DB, "Failed to consume genesis torpedo.");
    }

  navhaz_delta = GENESIS_NAVHAZ_DELTA;
  if (navhaz_delta != 0)
    {
      db_planets_update_navhaz (db, target_sector_id, navhaz_delta);
    }

  response_json = json_object ();
  json_object_set_new (response_json, "sector_id",
		       json_integer (target_sector_id));
  json_object_set_new (response_json, "planet_id",
		       json_integer ((int) new_planet_id));
  json_object_set_new (response_json, "class",
		       json_string (planet_class_str));
  json_object_set_new (response_json, "name", json_string (planet_name));
  json_object_set_new (response_json, "owner_type",
		       json_string (owner_entity_type));
  json_object_set_new (response_json, "owner_id", json_integer (owner_id));
  json_object_set_new (response_json, "over_cap",
		       json_boolean (over_cap_flag));
  json_object_set_new (response_json, "navhaz_delta",
		       json_integer (navhaz_delta));

  if (idempotency_key)
    {
      char *payload_str = json_dumps (response_json, 0);
      char *request_fingerprint = json_dumps (data, JSON_COMPACT | JSON_SORT_KEYS);
      if (!payload_str || !request_fingerprint
	  || db_planets_insert_genesis_idem (db, idempotency_key,
					     request_fingerprint, payload_str,
					     current_unix_ts) != 0)
	LOGE ("Failed to persist Genesis idempotency record for planet %" PRId64,
	      new_planet_id);
      free (payload_str);
      free (request_fingerprint);
    }

  send_response_ok_take (ctx, root, "planet.genesis_created_v1",
			 &response_json);

  json_t *ev_payload = json_object ();


  json_object_set_new (ev_payload, "planet_id",
		       json_integer ((int) new_planet_id));
  json_object_set_new (ev_payload, "class", json_string (planet_class_str));
  json_object_set_new (ev_payload, "name", json_string (planet_name));
  json_object_set_new (ev_payload, "owner_id", json_integer (player_id));
  json_object_set_new (ev_payload, "sector_id",
		       json_integer (target_sector_id));

  db_log_engine_event (current_unix_ts,
		       "planet.genesis_created",
		       "player", player_id, target_sector_id, ev_payload, db);
  json_decref (ev_payload);
  free (planet_name);
  return 0;
}


static int
h_planet_market_lock_control (db_t *db, int planet_id, int player_id)
{
  int owner_id = 0;
  char *owner_type = NULL;
  int rc = db_planets_get_owner_info_for_update (db, planet_id, &owner_id,
                                                  &owner_type);
  if (rc != 0)
    return rc;
  bool allowed = owner_type && strcmp (owner_type, "player") == 0
    && owner_id == player_id;
  if (owner_type && (strcmp (owner_type, "corp") == 0
                     || strcmp (owner_type, "corporation") == 0))
    {
      char role[64] = {0};
      rc = repo_corp_lock_member_role (db, owner_id, player_id, role,
                                       sizeof role);
      allowed = rc == 0;
    }
  free (owner_type);
  if (allowed)
    return 0;
  if (rc == ERR_DB_NOT_FOUND)
    return ERR_PERMISSION_DENIED;
  return rc != 0 ? rc : ERR_PERMISSION_DENIED;
}

int
cmd_planet_market_sell (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
			   "Database unavailable.");
      return 0;
    }

  json_t *data = json_object_get (root, "data");


  if (!data)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST,
			   "Missing data payload.");
      return 0;
    }

  int planet_id = 0;


  json_unpack (data, "{s:i}", "planet_id", &planet_id);
  const char *raw_commodity = json_string_value (json_object_get (data,
								  "commodity"));
  int quantity = 0;


  json_unpack (data, "{s:i}", "quantity", &quantity);

  if (planet_id <= 0 || !raw_commodity || quantity <= 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "Invalid parameters.");
      return 0;
    }
  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    return 0;

  planet_t p = { 0 };


  if (h_get_planet_owner_info (db, planet_id, &p) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }

  if (planet_is_npc (&p))
    {
      h_free_planet_t (&p);
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "Cannot manually trade with NPC planets.",
				   NULL);
      return 0;
    }

  bool allowed = false;


  if (p.owner_type && strcmp (p.owner_type,
			      "player") == 0 && p.owner_id == ctx->player_id)
    {
      allowed = true;
    }
  else if (p.owner_type && (strcmp (p.owner_type,
				    "corp") == 0 || strcmp (p.owner_type,
							    "corporation") ==
			    0))
    {
      char role[64] = {0};
      allowed = repo_corp_check_member_role (db, p.owner_id, ctx->player_id,
                                              role, sizeof role) == 0;
    }
  h_free_planet_t (&p);

  if (!allowed)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "You do not control this planet.", NULL);
      return 0;
    }

  const char *commodity_code = raw_commodity;


  if (!commodity_code)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_AUTOPILOT_PATH_INVALID,
				   "Invalid commodity.", NULL);
      return 0;
    }

  if (!h_planet_check_trade_legality (db,
				      planet_id,
				      ctx->player_id, commodity_code, false))
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "Illegal trade refused.", NULL);
      return 0;
    }

  int capacity_stock = 0, planet_capacity = 0;
  if (db_planets_get_market_move_info(db, planet_id, commodity_code,
                                      &capacity_stock, &planet_capacity) != 0) {
      send_response_error(ctx, root, ERR_INVALID_ARG, "Commodity is not configured for this planet.");
      return 0;
  }

  int unit_price = 0;
  if (db_planets_get_commodity_price (db, commodity_code, &unit_price) != 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR,
			   "Could not determine commodity price.");
      return 0;
    }

  if (unit_price <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR,
			   "Could not determine commodity price.");
      return 0;
    }

  long long total_credits = (long long) quantity * unit_price;
  db_error_t txerr = {0};
  if (!db_tx_begin (db, DB_TX_DEFAULT, &txerr))
    {
      send_response_error (ctx, root, ERR_DB,
                           "Could not begin planet market sale.");
      return 0;
    }
  /* Acquire the Exchange clearing lock before the planet lock, matching the
   * Exchange-order settlement lock order and serializing virtual inventory. */
  int exchange_account_id = 0;
  long long exchange_balance = 0;
  if (h_get_system_account_id_unlocked (db, "system", 70000001,
                                        &exchange_account_id) != 0
      || repo_bank_get_balance_by_account_id_for_update
           (db, exchange_account_id, &exchange_balance) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not lock the Galactic Exchange account.");
      return 0;
    }
  int control_rc = h_planet_market_lock_control (db, planet_id,
                                                  ctx->player_id);
  if (control_rc != 0)
    {
      db_tx_rollback (db, NULL);
      if (control_rc == ERR_PERMISSION_DENIED)
        send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                     "You do not control this planet.", NULL);
      else
        send_response_error (ctx, root, ERR_DB,
                             "Could not revalidate planet ownership.");
      return 0;
    }
  int stock_rc = db_ports_decrement_stock (db, ENTITY_TYPE_PLANET, planet_id,
                                           commodity_code, quantity,
                                           (int64_t) time (NULL));
  if (stock_rc != 0)
    {
      db_tx_rollback (db, NULL);
      if (stock_rc == ERR_DB_CONSTRAINT || stock_rc == ERR_DB_NOT_FOUND)
        send_response_refused_steal (ctx, root, REF_NO_WARP_LINK,
                                     "Insufficient inventory on planet.", NULL);
      else
        send_response_error (ctx, root, ERR_DB,
                             "Failed to update planet inventory.");
      return 0;
    }
  /* The Exchange is a virtual market participant. Serialize against Exchange
   * settlement through its clearing account and replenish only to the
   * explicitly configured SysOp liquidity target. */
  if (exchange_balance < total_credits)
    {
      int64_t configured_liquidity =
        g_cfg.galactic_exchange_liquidity_credits;
      if (configured_liquidity < total_credits)
        {
          db_tx_rollback (db, NULL);
          send_response_refused_steal (ctx, root, ERR_INSUFFICIENT_FUNDS,
                                       "The Galactic Exchange has insufficient configured liquidity.", NULL);
          return 0;
        }
      long long replenish = configured_liquidity - exchange_balance;
      if (replenish > 0
          && h_add_credits_unlocked (db, exchange_account_id, replenish,
                                     "SYSTEM_LIQUIDITY",
                                     "GALACTIC_EXCHANGE_LIQUIDITY", NULL) != 0)
        {
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_DB,
                               "Could not replenish Exchange liquidity.");
          return 0;
        }
    }
  char exchange_request_key[256];
  const char *request_id = json_string_value (json_object_get (root, "id"));
  char generated_request_id[37] = {0};
  if (!request_id)
    {
      if (h_generate_hex_uuid (generated_request_id, sizeof generated_request_id) != 0)
        {
          send_response_error (ctx, root, ERR_DB,
                               "Secure request ID generation failed");
          return 0;
        }
      request_id = generated_request_id;
    }
  snprintf (exchange_request_key, sizeof exchange_request_key,
            "planet-exchange-sale:%d:%s", planet_id, request_id);
  /* The unique transaction key makes a retried protocol request fail closed;
   * all preceding inventory and credit mutations roll back with it. */
  db_error_t exchange_err = {0};
  const char *exchange_sql =
    "INSERT INTO galactic_exchange_transactions "
    "(idempotency_key,planet_id,player_id,commodity_code,quantity,unit_price,credits_paid) "
    "VALUES ({1},{2},{3},{4},{5},{6},{7})";
  char exchange_sql_built[512];
  if (sql_build (db, exchange_sql, exchange_sql_built,
                 sizeof exchange_sql_built) != 0
      || !db_exec (db, exchange_sql_built,
                   (db_bind_t[]){ db_bind_text (exchange_request_key),
                     db_bind_i64 (planet_id), db_bind_i64 (ctx->player_id),
                     db_bind_text (commodity_code), db_bind_i64 (quantity),
                     db_bind_i64 (unit_price), db_bind_i64 (total_credits) },
                   7, &exchange_err))
    {
      db_tx_rollback (db, NULL);
      send_response_refused_steal (ctx, root, ERR_BAD_REQUEST,
                                   "Duplicate or invalid Exchange sale request.", NULL);
      return 0;
    }
  if (h_update_entity_stock (db, "exchange", 1, commodity_code, quantity,
                             NULL) != 0
      || h_deduct_credits_unlocked (db, exchange_account_id, total_credits,
                                    "TRADE_BUY", exchange_request_key,
                                    NULL) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not settle the Exchange purchase.");
      return 0;
    }
  long long new_balance = 0;
  if (h_add_player_petty_cash (db, ctx->player_id, total_credits,
			       &new_balance) != 0)
    {
	  db_tx_rollback (db, NULL);
	  LOGE ("cmd_planet_market_sell: Failed to credit player %d.",
		ctx->player_id);
	  send_response_error (ctx, root, ERR_DB,
			       "Failed to credit sale proceeds.");
	  return 0;
    }

  if (planet_record_taxable_trade (db, planet_id, commodity_code, quantity,
                                   unit_price, "sell", root) != 0)
    {
      db_tx_rollback (db, NULL);
      LOGE ("cmd_planet_market_sell: failed to record taxable activity for planet %d",
	    planet_id);
      send_response_error (ctx, root, ERR_DB,
			   "Failed to record planet sale.");
      return 0;
    }

  if (!db_tx_commit (db, &txerr))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
			   "Could not commit planet market sale.");
      return 0;
    }

  json_t *resp = json_object ();


  json_object_set_new (resp, "planet_id", json_integer (planet_id));
  json_object_set_new (resp, "commodity", json_string (commodity_code));
  json_object_set_new (resp, "quantity_sold", json_integer (quantity));
  json_object_set_new (resp, "total_credits_received",
		       json_integer (total_credits));

  send_response_ok_take (ctx, root, "planet.market.sell", &resp);
  return 0;
}

/* Direct Planetary Trade Agreement settlement. This is intentionally separate
 * from planet.market.sell: PTA goods transfer to a local port, not the
 * Galactic Exchange. */
int
cmd_planet_port_construct (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root)) return 0;
  db_t *db = game_db_get_handle ();
  json_t *data = root ? json_object_get (root, "data") : NULL;
  int planet_id = 0, port_class = 0;
  json_t *jid = root ? json_object_get (root, "id") : NULL;
  const char *request_id = json_string_value(json_object_get(data,"idempotency_key"));
  if(!request_id) request_id = json_is_string (jid) ? json_string_value (jid) : NULL;
  if (!db || !json_get_int_flexible (data, "planet_id", &planet_id)
      || !json_get_int_flexible (data, "port_class", &port_class)
      || planet_id <= 0 || port_class < 1 || port_class > 8
      || !request_id || !*request_id || strlen (request_id) > 128)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "planet_id, port_class (1-8), and request id are required");
      return 0;
    }
  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (ship_id <= 0)
    {
      send_response_error (ctx, root, ERR_NO_ACTIVE_SHIP,
                           "An active ship is required to construct a StarPort");
      return 0;
    }
  db_error_t err = {0};
  db_res_t *res = NULL;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not begin StarPort construction");
      return 0;
    }
  if(!db_query(db,"SELECT pg_advisory_xact_lock({1},hashtext({2}))",
      (db_bind_t[]){db_bind_i32(ctx->player_id),db_bind_text((char *)request_id)},2,&res,&err)
      || !db_res_step(res,&err)) goto port_construct_failed;
  db_res_finalize(res);res=NULL;
  if (!db_query (db,
       "SELECT construction_id,sector_id,port_class,deliveries_completed,deliveries_required,status,port_id,next_delivery_at,planet_id "
       "FROM planet_port_constructions WHERE player_id={1} AND request_id={2}",
       (db_bind_t[]){db_bind_i32 (ctx->player_id),db_bind_text (request_id)},2,&res,&err))
    goto port_construct_failed;
  if (db_res_step (res, &err))
    {
      int64_t construction_id=db_res_col_i64(res,0,&err);
      int sector=db_res_col_i32(res,1,&err);
      int stored_class=db_res_col_i32(res,2,&err);
      int completed=db_res_col_i32(res,3,&err);
      int required=db_res_col_i32(res,4,&err);
      const char *status_value=db_res_col_text(res,5,&err);
      char status[16]={0}; if(status_value) snprintf(status,sizeof status,"%s",status_value);
      int port_id=db_res_col_i32(res,6,&err);
      int64_t next_due=db_res_col_i64(res,7,&err);
      int stored_planet=db_res_col_i32(res,8,&err);
      db_res_finalize(res); res=NULL;
      if(stored_planet!=planet_id||stored_class!=port_class){db_tx_rollback(db,NULL);send_response_error(ctx,root,ERR_DUPLICATE_REQUEST,"Construction idempotency key was already used for a different planet or class");return 0;}
      if(err.code || !db_tx_commit(db,&err)) goto port_construct_failed;
      json_t *out=json_pack("{s:I,s:i,s:i,s:i,s:s,s:I,s:b}",
          "construction_id",(json_int_t)construction_id,"sector_id",sector,
          "port_class",stored_class,"deliveries_completed",completed,
          "status",status,"next_delivery_at",(json_int_t)next_due,
          "idempotent_retry",1);
      json_object_set_new(out,"deliveries_required",json_integer(required));
      json_object_set_new(out,"planet_id",json_integer(planet_id));
      if(port_id>0) json_object_set_new(out,"port_id",json_integer(port_id));
      send_response_ok_take(ctx,root,"planet.port_construction_v1",&out);
      return 0;
    }
  db_res_finalize(res); res=NULL;
  if(err.code) goto port_construct_failed;

  if (!db_query (db,
       "SELECT p.owner_id,COALESCE(p.owner_type,''),p.sector_id,s.sector_id "
       "FROM planets p JOIN ships s ON s.ship_id={1} WHERE p.planet_id={2} FOR UPDATE OF p,s",
       (db_bind_t[]){db_bind_i32(ship_id),db_bind_i32(planet_id)},2,&res,&err))
    goto port_construct_failed;
  if(!db_res_step(res,&err))
    { db_res_finalize(res); res=NULL; db_tx_rollback(db,NULL);
      send_response_error(ctx,root,ERR_NOT_FOUND,"Planet not found"); return 0; }
  int owner_id=db_res_col_i32(res,0,&err);
  const char *owner_value=db_res_col_text(res,1,&err);
  char owner_type[24]={0}; if(owner_value) snprintf(owner_type,sizeof owner_type,"%s",owner_value);
  int sector_id=db_res_col_i32(res,2,&err);
  int ship_sector=db_res_col_i32(res,3,&err);
  db_res_finalize(res); res=NULL;
  if(err.code) goto port_construct_failed;
  bool authorized = strcmp(owner_type,"player")==0 && owner_id==ctx->player_id;
  if(!authorized && (strcmp(owner_type,"corp")==0 || strcmp(owner_type,"corporation")==0)
      && owner_id==ctx->corp_id)
    {
      char role[32]={0};
      int role_rc=repo_corp_lock_member_role(db,owner_id,ctx->player_id,role,sizeof role);
      authorized=role_rc==0 && (strcasecmp(role,"Leader")==0 || strcasecmp(role,"Officer")==0);
    }
  if(!authorized || ship_sector!=sector_id || ctx->sector_id!=sector_id)
    { db_tx_rollback(db,NULL); send_response_refused_steal(ctx,root,ERR_PERMISSION_DENIED,
        "Construction requires an authorized planet and a ship in its sector",NULL); return 0; }
  if(!db_query(db,
       "SELECT 1 FROM ports WHERE sector_id={1} AND is_active=TRUE UNION ALL "
       "SELECT 1 FROM planet_port_constructions WHERE sector_id={1} AND status='building' LIMIT 1",
       (db_bind_t[]){db_bind_i32(sector_id)},1,&res,&err)) goto port_construct_failed;
  bool occupied=db_res_step(res,&err); db_res_finalize(res); res=NULL;
  if(err.code) goto port_construct_failed;
  if(occupied)
    { db_tx_rollback(db,NULL); send_response_refused_steal(ctx,root,ERR_PERMISSION_DENIED,
        "The sector already has an active port or construction",NULL); return 0; }

  const char *rule_names[5]={"build_credits","initial_materials_each","delivery_amount_each","delivery_count","delivery_interval_seconds"};
  int64_t rules[5]={0};
  for(int i=0;i<5;i++)
    {
      if(!db_query(db,"SELECT value FROM v3_port_economy_rules WHERE rule_key={1}",
                   (db_bind_t[]){db_bind_text((char *)rule_names[i])},1,&res,&err)
          || !db_res_step(res,&err)) goto port_construct_failed;
      rules[i]=db_res_col_i64(res,0,&err); db_res_finalize(res); res=NULL;
      if(err.code || rules[i]<=0) goto port_construct_failed;
    }
  if(h_deduct_player_petty_cash_unlocked(db,ctx->player_id,rules[0],NULL)!=0)
    { db_tx_rollback(db,NULL); send_response_refused_steal(ctx,root,ERR_INSUFFICIENT_FUNDS,
        "Not enough credits to fund StarPort construction",NULL); return 0; }
  const char *codes[3]={"ORE","ORG","EQU"};
  for(int i=0;i<3;i++)
    {
      int64_t rows=0;
      if(!db_exec_rows_affected(db,
           "UPDATE entity_stock SET quantity=quantity-{1},last_updated_ts=extract(epoch from now())::bigint "
           "WHERE entity_type='planet' AND entity_id={2} AND commodity_code={3} AND quantity>={1}",
           (db_bind_t[]){db_bind_i64(rules[1]),db_bind_i32(planet_id),db_bind_text((char *)codes[i])},3,&rows,&err)
          || rows!=1)
        { db_tx_rollback(db,NULL); send_response_refused_steal(ctx,root,ERR_INSUFFICIENT_FUNDS,
            "Planet lacks the initial ORE, ORG or EQU construction materials",NULL); return 0; }
    }
  int64_t next_due=(int64_t)time(NULL)+rules[4];
  if(!db_query(db,
       "INSERT INTO planet_port_constructions(request_id,player_id,planet_id,sector_id,port_class,deliveries_required,delivery_amount,delivery_interval_seconds,next_delivery_at,status) "
       "VALUES({1},{2},{3},{4},{5},{6},{7},{8},to_timestamp({9}),'building') RETURNING construction_id",
       (db_bind_t[]){db_bind_text(request_id),db_bind_i32(ctx->player_id),db_bind_i32(planet_id),
         db_bind_i32(sector_id),db_bind_i32(port_class),db_bind_i32((int)rules[3]),
         db_bind_i32((int)rules[2]),db_bind_i32((int)rules[4]),db_bind_i64(next_due)},9,&res,&err)
      || !db_res_step(res,&err)) goto port_construct_failed;
  int64_t construction_id=db_res_col_i64(res,0,&err);
  db_res_finalize(res); res=NULL;
  if(err.code) goto port_construct_failed;
  json_t *event=json_pack("{s:I,s:i,s:i,s:i,s:i}","construction_id",(json_int_t)construction_id,
      "planet_id",planet_id,"sector_id",sector_id,"port_class",port_class,"initial_credits",(json_int_t)rules[0]);
  if(!event || db_log_engine_event((long long)time(NULL),"port.construction.started.v1",
       "player",ctx->player_id,sector_id,event,db)!=0)
    { if(event)json_decref(event); goto port_construct_failed; }
  json_decref(event);
  if(!db_tx_commit(db,&err)) goto port_construct_failed;
  json_t *out=json_pack("{s:I,s:i,s:i,s:i,s:s,s:I,s:b}","construction_id",(json_int_t)construction_id,
      "sector_id",sector_id,"port_class",port_class,"deliveries_completed",0,
      "status","building","next_delivery_at",(json_int_t)next_due,"idempotent_retry",0);
  json_object_set_new(out,"deliveries_required",json_integer((int)rules[3]));
  json_object_set_new(out,"planet_id",json_integer(planet_id));
  send_response_ok_take(ctx,root,"planet.port_construction_v1",&out);
  return 0;

port_construct_failed:
  if(res) db_res_finalize(res);
  db_tx_rollback(db,&err);
  send_response_error(ctx,root,ERR_DB_TX,"StarPort construction could not be committed");
  return 0;
}

int
cmd_planet_trade_port (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  json_t *data = root ? json_object_get (root, "data") : NULL;
  int planet_id = 0, port_id = 0, planet_sector = 0, port_sector = 0;
  const char *idempotency_key = NULL;
  json_t *items = data ? json_object_get (data, "items") : NULL;
  char *request_json = NULL, *old_request = NULL, *old_response = NULL;
  json_t *response = NULL, *lines = NULL;
  long long total_value = 0, player_balance = 0;
  int port_account_id = 0;
  db_error_t txerr = {0};
  bool in_tx = false;
  int failure_code = ERR_DB;
  const char *failure_message = "Planetary port trade failed.";

  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx, root, ERR_NOT_AUTHENTICATED,
                                   "Not authenticated", NULL);
      return 0;
    }
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
                           "Database unavailable.");
      return 0;
    }
  if (!json_is_object (data)
      || !json_get_int_flexible (data, "planet_id", &planet_id)
      || !json_get_int_flexible (data, "port_id", &port_id)
      || planet_id <= 0 || port_id <= 0 || !json_is_array (items)
      || json_array_size (items) == 0 || json_array_size (items) > 3
      || !(idempotency_key = json_string_value
           (json_object_get (data, "idempotency_key")))
      || !*idempotency_key || strlen (idempotency_key) > 128)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "planet_id, port_id, items and idempotency_key are required.");
      return 0;
    }

  request_json = json_dumps (data, JSON_COMPACT | JSON_SORT_KEYS);
  if (!request_json)
    {
      send_response_error (ctx, root, ERR_NOMEM,
                           "Could not encode trade request.");
      return 0;
    }
  if (db_ports_lookup_idemp (db, idempotency_key, ctx->player_id, 0,
                             &old_request, &old_response) == 0)
    {
      json_error_t parse_error;
      json_t *prior_data = old_request
        ? json_loads (old_request, 0, &parse_error) : NULL;
      json_t *prior_response = old_response
        ? json_loads (old_response, 0, &parse_error) : NULL;
      bool same = prior_data && json_equal (prior_data, data);
      free (old_request);
      free (old_response);
      free (request_json);
      if (!same || !prior_response)
        {
          json_decref (prior_data);
          json_decref (prior_response);
          send_response_refused_steal (ctx, root, ERR_BAD_REQUEST,
                                       "Idempotency key was already used for a different trade.",
                                       NULL);
          return 0;
        }
      send_response_ok_take (ctx, root, "planet.trade.port_receipt_v1",
                             &prior_response);
      json_decref (prior_data);
      return 0;
    }

  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    {
      free (request_json);
      return 0;
    }
  if (db_planets_get_sector (db, planet_id, &planet_sector) != 0
      || db_ports_get_port_sector (db, port_id, &port_sector) != 0)
    {
      free (request_json);
      send_response_error (ctx, root, ERR_NOT_FOUND,
                           "Planet or port was not found.");
      return 0;
    }
  if (planet_sector <= 0 || planet_sector != port_sector)
    {
      free (request_json);
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "The planet and port must be in the same sector.",
                                   NULL);
      return 0;
    }
  if (!cluster_can_trade (db, planet_sector, ctx->player_id))
    {
      free (request_json);
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "Local authorities prevent trading at this port.",
                                   NULL);
      return 0;
    }

  /* Each of the three supported planetary commodities appears at most once;
   * exact requested quantities are settled all-or-nothing. */
  for (size_t i = 0; i < json_array_size (items); ++i)
    {
      json_t *item = json_array_get (items, i);
      const char *code = item && json_is_object (item)
        ? json_string_value (json_object_get (item, "commodity")) : NULL;
      json_t *quantity_value = item && json_is_object (item)
        ? json_object_get (item, "quantity") : NULL;
      if (!code || strlen (code) != 3 || !json_is_integer (quantity_value)
          || json_integer_value (quantity_value) <= 0
          || (strcmp (code, "ORE") != 0 && strcmp (code, "ORG") != 0
              && strcmp (code, "EQU") != 0))
        {
          free (request_json);
          send_response_error (ctx, root, ERR_INVALID_ARG,
                               "PTA items require ORE, ORG or EQU with positive quantity.");
          return 0;
        }
      for (size_t j = 0; j < i; ++j)
        {
          const char *previous = json_string_value
            (json_object_get (json_array_get (items, j), "commodity"));
          if (previous && strcmp (previous, code) == 0)
            {
              free (request_json);
              send_response_error (ctx, root, ERR_INVALID_ARG,
                                   "Each commodity may appear only once.");
              return 0;
            }
        }
    }

  db_error_clear (&txerr);
  if (!db_tx_begin (db, DB_TX_DEFAULT, &txerr))
    {
      free (request_json);
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not begin planetary port trade.");
      return 0;
    }
  in_tx = true;

  /* Lock order is port -> planet -> port account, matching ship/port sale
   * settlement and serializing capacity plus account checks. */
  int lock_rc = db_ports_lock_for_update (db, port_id);
  if (lock_rc != 0)
    {
      failure_message = "Could not lock the destination port.";
      goto pta_fail;
    }
  int auth_rc = h_planet_market_lock_control (db, planet_id, ctx->player_id);
  if (auth_rc != 0)
    {
      failure_code = auth_rc == ERR_PERMISSION_DENIED
        ? ERR_PERMISSION_DENIED : ERR_DB;
      failure_message = auth_rc == ERR_PERMISSION_DENIED
        ? "You do not have trading authority over this planet."
        : "Could not revalidate planetary trading authority.";
      goto pta_fail;
    }
  if (db_planets_get_sector (db, planet_id, &planet_sector) != 0
      || db_ports_get_port_sector (db, port_id, &port_sector) != 0
      || planet_sector <= 0 || planet_sector != port_sector)
    {
      failure_code = ERR_PERMISSION_DENIED;
      failure_message = "The planet and port must remain in the same sector.";
      goto pta_fail;
    }
  if (!cluster_can_trade (db, planet_sector, ctx->player_id))
    {
      failure_code = ERR_PERMISSION_DENIED;
      failure_message = "Local authorities prevent trading at this port.";
      goto pta_fail;
    }
  if (h_get_account_id_unlocked (db, "port", port_id, &port_account_id) != 0)
    {
      failure_message = "Could not resolve port settlement account.";
      goto pta_fail;
    }

  response = json_object ();
  lines = json_array ();
  if (!response || !lines)
    {
      failure_code = ERR_NOMEM;
      failure_message = "Could not allocate trade receipt.";
      goto pta_fail;
    }
  json_object_set_new (response, "planet_id", json_integer (planet_id));
  json_object_set_new (response, "port_id", json_integer (port_id));
  json_object_set_new (response, "sector_id", json_integer (planet_sector));
  json_object_set_new (response, "player_id", json_integer (ctx->player_id));
  json_object_set_new (response, "lines", lines);
  lines = NULL;

  for (size_t i = 0; i < json_array_size (items); ++i)
    {
      json_t *item = json_array_get (items, i);
      const char *code = json_string_value (json_object_get (item, "commodity"));
      int quantity = (int) json_integer_value (json_object_get (item, "quantity"));
      int planet_stock = 0, planet_capacity = 0;
      int port_stock = 0, port_capacity = 0;
      bool port_buys = false, port_sells = false;
      if (db_planets_get_market_move_info (db, planet_id, code,
                                           &planet_stock, &planet_capacity) != 0
          || planet_stock < quantity)
        {
          failure_code = REF_NOT_ENOUGH_COMMODITY;
          failure_message = "Planet does not have the requested commodity quantity.";
          goto pta_fail;
        }
      if (db_ports_get_commodity_details (db, port_id, code, &port_stock,
                                           &port_capacity, &port_buys,
                                           &port_sells) != 0 || !port_buys)
        {
          failure_code = ERR_PERMISSION_DENIED;
          failure_message = "This port is not configured to buy that commodity.";
          goto pta_fail;
        }
      if (quantity > port_capacity - port_stock)
        {
          failure_code = ERR_DB_CONSTRAINT;
          failure_message = "Port capacity is insufficient for the requested quantity.";
          goto pta_fail;
        }
      int unit_price = h_calculate_port_buy_price (db, port_id, code);
      if (unit_price <= 0 || (long long) quantity > LLONG_MAX / unit_price)
        {
          failure_message = "Could not calculate a valid port purchase price.";
          goto pta_fail;
        }
      long long line_total = (long long) quantity * unit_price;
      if (line_total > LLONG_MAX - total_value)
        {
          failure_code = ERR_INVALID_ARG;
          failure_message = "Trade total exceeds supported credit range.";
          goto pta_fail;
        }
      total_value += line_total;
      json_t *line = json_pack ("{s:s,s:i,s:i,s:I}", "commodity", code,
                                "quantity", quantity, "unit_price", unit_price,
                                "value", (json_int_t) line_total);
      if (!line || json_array_append_new
          (json_object_get (response, "lines"), line) != 0)
        {
          failure_code = ERR_NOMEM;
          failure_message = "Could not build trade receipt.";
          goto pta_fail;
        }
    }

  for (size_t i = 0; i < json_array_size (items); ++i)
    {
      json_t *item = json_array_get (items, i);
      const char *code = json_string_value (json_object_get (item, "commodity"));
      int quantity = (int) json_integer_value (json_object_get (item, "quantity"));
      int unit_price = (int) json_integer_value
        (json_object_get (json_array_get (json_object_get (response, "lines"), i),
                          "unit_price"));
      if (db_ports_log_trade_sell (db, ctx->player_id, port_id, planet_sector,
                                   code, quantity, unit_price) != 0
          || db_ports_decrement_stock (db, "planet", planet_id, code, quantity,
                                       (int64_t) time (NULL)) != 0
          || h_update_port_stock (db, port_id, code, quantity, NULL) != 0)
        {
          failure_code = ERR_DB_CONSTRAINT;
          failure_message = "Commodity inventory changed or exceeded port capacity.";
          goto pta_fail;
        }
      if (planet_record_taxable_trade (db, planet_id, code, quantity,
                                       unit_price, "pta_sell", root) != 0)
        {
          failure_message = "Could not record planetary trade activity.";
          goto pta_fail;
        }
    }
  int settlement_rc = h_deduct_credits_unlocked
    (db, port_account_id, total_value, "TRADE_SELL", idempotency_key, NULL);
  if (settlement_rc == 0)
    settlement_rc = h_add_player_petty_cash_unlocked
      (db, ctx->player_id, total_value, &player_balance);
  if (settlement_rc != 0)
    {
      failure_code = settlement_rc == ERR_INSUFFICIENT_FUNDS
        ? ERR_INSUFFICIENT_FUNDS : ERR_DB;
      failure_message = settlement_rc == ERR_INSUFFICIENT_FUNDS
        ? "Port cannot settle the requested purchase."
        : "Could not settle planetary port trade credits.";
      goto pta_fail;
    }
  json_object_set_new (response, "total_credits_received",
                       json_integer ((json_int_t) total_value));
  json_object_set_new (response, "player_credits", json_integer
                       ((json_int_t) player_balance));
  json_object_set_new (response, "turns_consumed", json_integer (0));

  char *response_json = json_dumps (response, JSON_COMPACT | JSON_SORT_KEYS);
  if (!response_json
      || db_ports_insert_idemp_sell (db, idempotency_key, ctx->player_id,
                                     planet_sector, request_json,
                                     response_json) != 0)
    {
      free (response_json);
      failure_code = ERR_BAD_REQUEST;
      failure_message = "Trade request was duplicated or could not be recorded.";
      goto pta_fail;
    }
  free (response_json);
  if (!db_tx_commit (db, &txerr))
    {
      db_tx_rollback (db, NULL);
      in_tx = false;
      free (request_json);
      json_decref (response);
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not commit planetary port trade.");
      return 0;
    }
  in_tx = false;
  free (request_json);
  send_response_ok_take (ctx, root, "planet.trade.port_receipt_v1", &response);
  return 0;

pta_fail:
  if (in_tx)
    db_tx_rollback (db, NULL);
  free (request_json);
  json_decref (lines);
  json_decref (response);
  send_response_error (ctx, root, failure_code, failure_message);
  return 0;
}


int
cmd_planet_market_buy_order (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();

  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
                           "Database unavailable.");
      return 0;
    }

  json_t *data = json_object_get (root, "data");


  if (!data)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST,
			   "Missing data payload.");
      return 0;
    }

  int planet_id = 0;


  json_unpack (data, "{s:i}", "planet_id", &planet_id);
  const char *raw_commodity = json_string_value (json_object_get (data,
								  "commodity"));
  int quantity_total = 0;


  json_unpack (data, "{s:i}", "quantity_total", &quantity_total);
  int max_price = 0;


  json_unpack (data, "{s:i}", "max_price", &max_price);

  if (planet_id <= 0 || !raw_commodity || quantity_total <= 0
      || max_price <= 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "Invalid parameters.");
      return 0;
    }
  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    return 0;

  planet_t p = { 0 };


  if (h_get_planet_owner_info (db, planet_id, &p) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }

  if (planet_is_npc (&p))
    {
      h_free_planet_t (&p);
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "Cannot manually trade with NPC planets.",
				   NULL);
      return 0;
    }

  bool allowed = false;


  if (p.owner_type && strcmp (p.owner_type,
			      "player") == 0 && p.owner_id == ctx->player_id)
    {
      allowed = true;
    }
  else if (p.owner_type && (strcmp (p.owner_type,
				    "corp") == 0 || strcmp (p.owner_type,
							    "corporation") ==
			    0))
    {
      char role[64] = {0};
      allowed = repo_corp_check_member_role (db, p.owner_id, ctx->player_id,
                                              role, sizeof role) == 0;
    }
  h_free_planet_t (&p);

  if (!allowed)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "You do not control this planet.", NULL);
      return 0;
    }

  const char *commodity_code = raw_commodity;


  if (!commodity_code)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_AUTOPILOT_PATH_INVALID,
				   "Invalid commodity.", NULL);
      return 0;
    }

  if (!h_planet_check_trade_legality (db,
				      planet_id,
				      ctx->player_id, commodity_code, true))
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "Illegal trade refused by port authority (alignment/cluster rules).",
				   NULL);
      return 0;
    }

  int capacity_stock = 0, planet_capacity = 0;
  if (db_planets_get_market_move_info (db, planet_id, commodity_code,
                                       &capacity_stock,
                                       &planet_capacity) != 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Commodity is not configured for this planet.");
      return 0;
    }
  bool illegal_commodity = h_is_illegal_commodity (db, commodity_code);
  if (illegal_commodity && capacity_stock < quantity_total)
    {
      send_response_refused_steal
	(ctx, root, REF_NO_WARP_LINK,
	 "Insufficient inventory for immediate illegal purchase.", NULL);
      return 0;
    }
  if (!illegal_commodity && quantity_total > planet_capacity)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
			   "The order exceeds total planet storage capacity.");
      return 0;
    }

  int commodity_id = 0;
  db_planets_get_commodity_id (db, commodity_code, &commodity_id);

  if (commodity_id <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR, "Commodity ID lookup failed.");
      return 0;
    }

  if (illegal_commodity)
    {
      long long player_credits = 0;


      if (h_get_player_petty_cash (db, ctx->player_id, &player_credits) != 0)
	{
	  send_response_error (ctx,
			       root,
			       ERR_SERVER_ERROR, "Credit check failed.");
	  return 0;
	}

      long long cost = (long long) quantity_total * max_price;


      if (player_credits < cost)
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_NO_WARP_LINK,
				       "Insufficient credits.", NULL);
	  return 0;
	}

      int ship_id = h_get_active_ship_id (db, ctx->player_id);
      int free_holds = 0;


      if (h_get_ship_cargo_and_holds (db,
				      ship_id,
				      NULL,
				      NULL,
				      NULL,
				      NULL,
				      NULL,
				      NULL,
				      NULL,
				      &free_holds) != 0 ||
	  free_holds < quantity_total)
	{
	  send_response_refused_steal (ctx,
				       root,
				       REF_NO_WARP_LINK,
				       "Insufficient cargo space.", NULL);
	  return 0;
	}

      db_error_t err;
      if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
	{
	  send_response_error (ctx, root, ERR_SERVER_ERROR, "Database busy.");
	  return 0;
	}

      int settlement_rc = h_planet_market_lock_control
	(db, planet_id, ctx->player_id);
      int locked_ship_id = 0;
      if (settlement_rc == 0)
	locked_ship_id = h_get_active_ship_id (db, ctx->player_id);
      if (settlement_rc == 0 && locked_ship_id <= 0)
	settlement_rc = ERR_SHIP_NOT_FOUND;
      if (settlement_rc == 0 && locked_ship_id != ship_id)
	settlement_rc = ERR_TARGET_INVALID;
      if (settlement_rc == 0)
	settlement_rc = db_ports_decrement_stock
	(db, ENTITY_TYPE_PLANET, planet_id, commodity_code, quantity_total,
	 (int64_t) time (NULL));
      if (settlement_rc == 0)
	settlement_rc = h_update_ship_cargo (db, locked_ship_id, commodity_code,
					    quantity_total, NULL);
      if (settlement_rc == 0)
	settlement_rc = h_deduct_player_petty_cash_unlocked
	  (db, ctx->player_id, cost, NULL);
      if (settlement_rc == 0)
	settlement_rc = db_planets_add_treasury_buy (db, planet_id, cost);
      if (settlement_rc != 0)
	{
	  db_tx_rollback (db, NULL);
	  if (settlement_rc == ERR_PERMISSION_DENIED)
	    send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
	                                 "You do not control this planet or active ship.",
	                                 NULL);
	  else if (settlement_rc == ERR_TARGET_INVALID
	           || settlement_rc == ERR_SHIP_NOT_FOUND)
	    send_response_refused_steal (ctx, root, ERR_TARGET_INVALID,
	                                 "Active ship changed during purchase.", NULL);
	  else if (settlement_rc == ERR_DB_CONSTRAINT)
	    send_response_refused_steal (ctx, root, REF_NO_WARP_LINK,
					 "Insufficient inventory for immediate illegal purchase.",
					 NULL);
	  else if (settlement_rc == ERR_HOLD_FULL)
	    send_response_refused_steal (ctx, root, ERR_HOLD_FULL,
					 "Insufficient cargo space.", NULL);
	  else
	    send_response_error (ctx, root, ERR_DB,
				 "Purchase settlement failed.");
	  return 0;
	}

      if (planet_record_taxable_trade (db, planet_id, commodity_code,
                                       quantity_total,
                                       (int)(cost / quantity_total), "buy",
                                       root) != 0)
	{
	  db_tx_rollback (db, NULL);
	  send_response_error (ctx, root, ERR_SERVER_ERROR,
	                       "Failed to record planetary trade activity.");
	  return 0;
	}

      if (!db_tx_commit (db, &err))
	{
	  db_tx_rollback (db, NULL);
	  send_response_error (ctx,
			       root, ERR_SERVER_ERROR, "Transaction failed.");
	  return 0;
	}

      json_t *resp = json_object ();


      json_object_set_new (resp, "status", json_string ("complete"));
      json_object_set_new (resp, "quantity", json_integer (quantity_total));
      json_object_set_new (resp, "total_cost", json_integer (cost));
      send_response_ok_take (ctx, root, "planet.market.buy.complete", &resp);
      return 0;
    }

  db_error_t txerr = {0};
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &txerr))
    {
      send_response_error (ctx, root, ERR_DB, "Database busy.");
      return 0;
  }
  int order_rc = h_planet_market_lock_control (db, planet_id, ctx->player_id);
  if (order_rc == 0)
    {
      int fresh_stock = 0, fresh_capacity = 0;
      if (db_planets_get_market_move_info (db, planet_id, commodity_code,
                                           &fresh_stock, &fresh_capacity) != 0)
        order_rc = ERR_DB_NOT_FOUND;
      else if (quantity_total > fresh_capacity)
        order_rc = ERR_DB_CONSTRAINT;
      (void) fresh_stock;
    }
  int expiry_seconds = g_cfg.planet_market_buy_order_expiry_seconds;
  if (expiry_seconds < 60 || expiry_seconds > 604800)
    expiry_seconds = 86400;
  int64_t expires_at = (int64_t) time (NULL) + expiry_seconds;
  int64_t order_id = 0;
  if (order_rc == 0)
    order_rc = db_planets_insert_buy_order
      (db, ctx->player_id, planet_id, commodity_id, quantity_total, max_price,
	       expires_at, &order_id);
  if (order_rc != 0)
    {
	  db_tx_rollback (db, NULL);
	  if (order_rc == ERR_PERMISSION_DENIED)
	    send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
	                                 "You do not control this planet.", NULL);
	  else if (order_rc == ERR_DB_CONSTRAINT)
	    send_response_refused_steal (ctx, root, REF_NO_WARP_LINK,
	                                 "The order exceeds total planet storage capacity.",
	                                 NULL);
	  else
	    send_response_error (ctx, root, ERR_SERVER_ERROR,
	                         "DB Error inserting order.");
      return 0;
    }
  if (!db_tx_commit (db, &txerr))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not commit planet buy order.");
      return 0;
    }

  json_t *resp = json_object ();


  json_object_set_new (resp, "order_id", json_integer (order_id));
  json_object_set_new (resp, "planet_id", json_integer (planet_id));
  json_object_set_new (resp, "commodity", json_string (commodity_code));
  json_object_set_new (resp, "quantity_total", json_integer (quantity_total));
  json_object_set_new (resp, "filled_quantity", json_integer (0));
  json_object_set_new (resp, "remaining_quantity", json_integer (quantity_total));
  json_object_set_new (resp, "max_price", json_integer (max_price));
  json_object_set_new (resp, "status", json_string ("open"));
  json_object_set_new (resp, "expires_at", json_integer (expires_at));

  send_response_ok_take (ctx, root, "planet.market.buy_order", &resp);
  return 0;
}

int
cmd_planet_market_buy_order_cancel (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx, root, ERR_NOT_AUTHENTICATED,
                                   "Not authenticated", NULL);
      return 0;
    }
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
                           "Database unavailable.");
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  json_t *j_order_id = data ? json_object_get (data, "order_id") : NULL;
  if (!json_is_integer (j_order_id) || json_integer_value (j_order_id) <= 0
      || json_integer_value (j_order_id) > INT_MAX)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "A positive order_id is required.");
      return 0;
    }

  int order_id = (int) json_integer_value (j_order_id);
  int creator_id = 0, planet_id = 0, total = 0, filled = 0;
  char status[16] = {0};
  int rc = db_market_lock_planet_buy_order (db, order_id, &creator_id,
                                             &planet_id, &total, &filled,
                                             status);
  if (rc != 0)
    {
      if (rc == ERR_DB_NOT_FOUND)
        send_response_error (ctx, root, ERR_NOT_FOUND, "Buy order not found.");
      else
        send_response_error (ctx, root, ERR_DB,
                             "Could not read buy order.");
      return 0;
    }
  if (creator_id != ctx->player_id)
    {
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "Only the player who placed the order may cancel it.",
                                   NULL);
      return 0;
    }
  if (strcmp (status, "open") != 0)
    {
      send_response_error (ctx, root, ERR_BAD_STATE,
                           "Only an open buy order can be cancelled.");
      return 0;
    }
  db_error_t txerr = {0};
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &txerr))
    {
      send_response_error (ctx, root, ERR_DB,
                           "Could not begin buy-order cancellation.");
      return 0;
    }
  /* Keep the global entity -> order lock order used by settlement. */
  rc = h_planet_market_lock_control (db, planet_id, ctx->player_id);
  int locked_creator = 0, locked_planet = 0, locked_total = 0;
  int locked_filled = 0;
  char locked_status[16] = {0};
  if (rc == 0)
    rc = db_market_lock_planet_buy_order (db, order_id, &locked_creator,
                                           &locked_planet, &locked_total,
                                           &locked_filled, locked_status);
  if (rc == 0 && (locked_creator != ctx->player_id
                  || locked_planet != planet_id
                  || strcmp (locked_status, "open") != 0))
    rc = ERR_BAD_STATE;
  if (rc == 0)
    rc = db_market_cancel_open_order (db, order_id, "player_requested");
  if (rc != 0)
    {
      db_tx_rollback (db, NULL);
      if (rc == ERR_PERMISSION_DENIED || rc == ERR_DB_NOT_FOUND)
        send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                     "You no longer control this planet.", NULL);
      else if (rc == ERR_BAD_STATE || rc == ERR_DB_CONSTRAINT)
        send_response_error (ctx, root, ERR_BAD_STATE,
                             "Buy order is no longer open.");
      else
        send_response_error (ctx, root, ERR_DB,
                             "Could not cancel buy order.");
      return 0;
    }
  total = locked_total;
  filled = locked_filled;
  if (!db_tx_commit (db, &txerr))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not commit buy-order cancellation.");
      return 0;
    }

  json_t *resp = json_object ();
  json_object_set_new (resp, "order_id", json_integer (order_id));
  json_object_set_new (resp, "status", json_string ("cancelled"));
  json_object_set_new (resp, "filled_quantity", json_integer (filled));
  json_object_set_new (resp, "remaining_quantity", json_integer (total - filled));
  json_object_set_new (resp, "cancellation_reason",
                       json_string ("player_requested"));
  send_response_ok_take (ctx, root, "planet.market.buy_order.cancel", &resp);
  return 0;
}


int
cmd_planet_colonists_set (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
                          "Database unavailable");
      return 0;
    }

  json_t *data = json_object_get (root, "data");
  if (!data)
    {
      send_response_error (ctx, root, ERR_MISSING_FIELD, "Missing data");
      return 0;
    }

  int planet_id = (int) json_integer_value (json_object_get (data, "planet_id"));
  int quantity = (int) json_integer_value (json_object_get (data, "quantity"));
  const char *action = json_string_value (json_object_get (data, "action"));
  
  if (planet_id <= 0 || quantity <= 0 || !action)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "Missing planet_id, quantity, or action");
      return 0;
    }

  bool pickup = strcmp (action, "pickup") == 0;
  bool dropoff = strcmp (action, "dropoff") == 0;
  if (!pickup && !dropoff)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "Unknown action");
      return 0;
    }

  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (ship_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND,
                           "Player has no active ship");
      return 0;
    }

  db_error_t err = {0};
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not begin colonist transfer.");
      return 0;
    }

  const char *landing_template =
    "SELECT p.sector_id, pl.ship_id, COALESCE(pl.lastplanet,0), "
    "s.sector_id, COALESCE(s.onplanet,FALSE) "
    "FROM planets p JOIN players pl ON pl.player_id={1} "
    "JOIN ships s ON s.ship_id=pl.ship_id "
    "WHERE p.planet_id={2} AND pl.ship_id={3}";
  char lock_clause[96], query_template[1024], sql[1024];
  if (sql_for_update_of (db, "p, pl, s", lock_clause, sizeof lock_clause) != 0
      || snprintf (query_template, sizeof query_template, "%s%s;",
                   landing_template, lock_clause)
           >= (int) sizeof query_template
      || sql_build (db, query_template, sql, sizeof sql) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
                           "Could not validate colonist transfer.");
      return 0;
    }
  db_res_t *landing = NULL;
  db_error_t query_err = {0};
  if (!db_query (db, sql,
                 (db_bind_t[]){db_bind_i32 (ctx->player_id),
                               db_bind_i32 (planet_id),
                               db_bind_i32 (ship_id)},
                 3, &landing, &query_err)
      || !landing || !db_res_step (landing, &query_err))
    {
      if (landing)
        db_res_finalize (landing);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                           "You must have your active ship landed on this planet.");
      return 0;
    }
  int planet_sector = db_res_col_i32 (landing, 0, &query_err);
  int active_ship_id = db_res_col_i32 (landing, 1, &query_err);
  int landed_planet = db_res_col_i32 (landing, 2, &query_err);
  int ship_sector = db_res_col_i32 (landing, 3, &query_err);
  bool onplanet = db_res_col_bool (landing, 4, &query_err);
  db_res_finalize (landing);
  if (query_err.code || active_ship_id != ship_id
      || landed_planet != planet_id || !onplanet
      || ship_sector != planet_sector)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                           "You must have your active ship landed on this planet.");
      return 0;
    }

  /* Terra is public for colonist pickup only; all other population changes
   * there remain forbidden. */
  bool is_terra = h_planet_is_terra (db, planet_id);
  if (is_terra && !pickup)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                           "Terra accepts colonist pickup only.");
      return 0;
    }

  int ore = 0, organics = 0, equipment = 0, colonists = 0;
  int slaves = 0, weapons = 0, drugs = 0, holds = 0;
  int rc = h_get_ship_cargo_and_holds (db, ship_id, &ore, &organics,
                                        &equipment, &colonists, &slaves,
                                        &weapons, &drugs, &holds);
  if (rc != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB, "Failed to get ship info");
      return 0;
    }

  int next_ship_colonists = 0;
  if (pickup)
    {
      int64_t available = 0;
      if (db_planets_get_colonists_unassigned (db, planet_id, &available) != 0)
        rc = ERR_DB;
      else if (available < quantity)
        rc = ERR_INSUFFICIENT_TURNS;
      int64_t used = (int64_t) ore + organics + equipment + colonists
        + slaves + weapons + drugs;
      if (rc == 0 && (used + quantity > holds || colonists > INT_MAX - quantity))
        rc = ERR_INSUFFICIENT_TURNS;
      next_ship_colonists = colonists + quantity;
      if (rc == 0
          && h_update_ship_cargo (db, ship_id, "COL", quantity, NULL) != 0)
        rc = ERR_DB;
      if (rc == 0
          && db_planets_add_colonists_unassigned (db, planet_id, -quantity) != 0)
        rc = ERR_DB_CONSTRAINT;
    }
  else
    {
      if (colonists < quantity)
        rc = ERR_INSUFFICIENT_TURNS;
      next_ship_colonists = colonists - quantity;
      if (rc == 0
          && h_update_ship_cargo (db, ship_id, "COL", -quantity, NULL) != 0)
        rc = ERR_DB;
      if (rc == 0
          && db_planets_add_colonists_unassigned (db, planet_id, quantity) != 0)
        rc = ERR_DB_CONSTRAINT;
    }
  if (rc != 0)
    {
      db_tx_rollback (db, NULL);
      if (rc == ERR_INSUFFICIENT_TURNS)
        send_response_error (ctx, root, rc,
                             pickup ? "Not enough colonists or hold space."
                                    : "Not enough colonists on ship.");
      else if (rc == ERR_DB_CONSTRAINT)
        send_response_error (ctx, root, ERR_BAD_STATE,
                             "Colonists cannot be mixed with slave population.");
      else
        send_response_error (ctx, root, ERR_DB,
                             "Could not update colonist transfer.");
      return 0;
    }
  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not commit colonist transfer.");
      return 0;
    }

  json_t *payload = json_object ();
  json_object_set_new (payload, "action",
                       json_string (pickup ? "pickup" : "dropoff"));
  json_object_set_new (payload, "quantity", json_integer (quantity));
  json_object_set_new (payload, "planet_id", json_integer (planet_id));
  json_object_set_new (payload, "ship_colonists",
                       json_integer (next_ship_colonists));
  send_response_ok_take (ctx, root, "planet.colonists.set", &payload);
  return 0;
}


int
cmd_planet_colonists_get (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE,
                          "Database unavailable");
      return 0;
    }

  json_t *data = json_object_get (root, "data");
  if (!data)
    {
      send_response_error (ctx, root, ERR_MISSING_FIELD, "Missing data");
      return 0;
    }

  int planet_id = (int) json_integer_value (json_object_get (data, "planet_id"));
  
  if (planet_id <= 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG, "Missing planet_id");
      return 0;
    }

  /* Get planet's unassigned colonists */
  int64_t planet_colonists = 0;
  if (db_planets_get_colonists_unassigned (db, planet_id, &planet_colonists) != 0)
    {
      send_response_error (ctx, root, ERR_DB, "Database error");
      return 0;
    }

  /* Get active ship */
  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (ship_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Player has no active ship");
      return 0;
    }

  /* Get ship's colonist count and holds */
  int ore, organics, equipment, colonists, slaves, weapons, drugs, holds;
  if (repo_ships_get_cargo_and_holds(db, ship_id, &ore, &organics, &equipment, 
                                     &colonists, &slaves, &weapons, &drugs, &holds) != 0)
    {
      send_response_error (ctx, root, ERR_DB, "Failed to get ship info");
      return 0;
    }

  int total_cargo = ore + organics + equipment + colonists + slaves + weapons + drugs;
  int available_holds = holds - total_cargo;

  json_t *payload = json_object ();
  json_object_set_new (payload, "planet_id", json_integer (planet_id));
  json_object_set_new (payload, "planet_colonists", json_integer ((int) planet_colonists));
  json_object_set_new (payload, "ship_colonists", json_integer (colonists));
  json_object_set_new (payload, "ship_holds_available", json_integer (available_holds));
  send_response_ok_take (ctx, root, "planet.colonists.get", &payload);

  return 0;
}

int
cmd_planet_colonists_allocate (client_ctx_t *ctx, json_t *root)
{
  if (!require_auth (ctx, root))
    return 0;
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_SERVICE_UNAVAILABLE, "Database unavailable");
      return 0;
    }
  json_t *data = json_object_get (root, "data");
  int planet_id = 0, ore = 0, organics = 0, equipment = 0, weapons = 0;
  if (!json_get_int_flexible (data, "planet_id", &planet_id) || planet_id <= 0
      || !json_get_int_flexible (data, "ore", &ore) || ore < 0
      || !json_get_int_flexible (data, "organics", &organics) || organics < 0
      || !json_get_int_flexible (data, "equipment", &equipment) || equipment < 0)
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Provide planet_id and non-negative ore, organics, and equipment worker targets.");
      return 0;
    }
  if (h_refuse_terra_mutation (db, ctx, root, planet_id))
    return 0;
  json_t *weapons_value = json_object_get (data, "weapons");
  if (weapons_value
      && (!json_is_integer (weapons_value)
          || (weapons = (int) json_integer_value (weapons_value)) < 0))
    {
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Weapons workers must be a non-negative integer.");
      return 0;
    }

  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  int landed_planet_id = 0;
  if (ship_id <= 0 || repo_citadel_get_onplanet (db, ship_id, &landed_planet_id) != 0
      || landed_planet_id != planet_id)
    {
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "You must be landed on this planet to assign its colonists.", NULL);
      return 0;
    }

  db_error_t err;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Planet is busy; try again.");
      return 0;
    }
  char sql[1024];
  const char *query =
    "SELECT p.owner_id, p.owner_type, p.colonists_unassigned, p.colonists_ore, p.colonists_org, p.colonists_eq, p.colonists_weapons, "
    "COALESCE((SELECT pt.maxColonist_ore FROM planettypes pt WHERE pt.planettypes_id=p.type),0), "
    "COALESCE((SELECT pt.maxColonist_organics FROM planettypes pt WHERE pt.planettypes_id=p.type),0), "
    "COALESCE((SELECT pt.maxColonist_equipment FROM planettypes pt WHERE pt.planettypes_id=p.type),0), "
    "p.population_type "
    "FROM planets p WHERE p.planet_id={1} FOR UPDATE;";
  sql_build (db, query, sql, sizeof sql);
  db_res_t *res = NULL;
  if (!db_query (db, sql, (db_bind_t[]){db_bind_i64 (planet_id)}, 1, &res, &err)
      || !db_res_step (res, &err))
    {
      if (res) db_res_finalize (res);
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }
  int owner_id = db_res_col_i32 (res, 0, &err);
  const char *owner_type_db = db_res_col_text (res, 1, &err);
  char *owner_type = owner_type_db ? strdup (owner_type_db) : NULL;
  int64_t unassigned = db_res_col_i64 (res, 2, &err);
  int64_t old_ore = db_res_col_i64 (res, 3, &err);
  int64_t old_org = db_res_col_i64 (res, 4, &err);
  int64_t old_eq = db_res_col_i64 (res, 5, &err);
  int64_t old_weapons = db_res_col_i64 (res, 6, &err);
  int max_ore = db_res_col_i32 (res, 7, &err);
  int max_org = db_res_col_i32 (res, 8, &err);
  int max_eq = db_res_col_i32 (res, 9, &err);
  const char *population_type_db = db_res_col_text (res, 10, &err);
  bool is_slave_population = population_type_db
    && strcmp (population_type_db, "SLAVE") == 0;
  db_res_finalize (res);
  if (is_slave_population)
    {
      db_tx_rollback (db, NULL);
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "Colonist work assignments cannot be applied to a slave population.", NULL);
      return 0;
    }
  if (!weapons_value)
    weapons = (int) old_weapons;

  bool allowed = owner_type && strcmp (owner_type, "player") == 0
    && owner_id == ctx->player_id;
  if (owner_type
      && (strcmp (owner_type, "corp") == 0
          || strcmp (owner_type, "corporation") == 0)
      && owner_id > 0)
    {
      char role[64] = {0};
      /* The session's cached corp_id can be stale after a kick or leave.
       * Recheck membership against PostgreSQL inside the allocation
       * transaction instead of trusting that cached identifier. */
      allowed = repo_corp_check_member_role (db, owner_id, ctx->player_id,
                                             role, sizeof role) == 0;
    }
  free (owner_type);
  if (!allowed)
    {
      db_tx_rollback (db, NULL);
      send_response_refused_steal (ctx, root, ERR_PERMISSION_DENIED,
                                   "You do not control this planet.", NULL);
      return 0;
    }
  if (ore > max_ore || organics > max_org || equipment > max_eq)
    {
      db_tx_rollback (db, NULL);
      json_t *details = json_object ();
      json_object_set_new (details, "max_ore_workers", json_integer (max_ore));
      json_object_set_new (details, "max_organics_workers", json_integer (max_org));
      json_object_set_new (details, "max_equipment_workers", json_integer (max_eq));
      json_object_set_new (details, "max_weapons_workers", json_integer (unassigned + old_ore + old_org + old_eq + old_weapons));
      send_response_refused_steal (ctx, root, ERR_INVALID_ARG,
                                   "Worker assignment exceeds this planet class capacity.", details);
      return 0;
    }
  int64_t next_unassigned = unassigned + old_ore + old_org + old_eq + old_weapons - ore - organics - equipment - weapons;
  if (next_unassigned < 0)
    {
      db_tx_rollback (db, NULL);
      send_response_refused_steal (ctx, root, ERR_INVALID_ARG,
                                   "There are not enough unassigned colonists for these jobs.", NULL);
      return 0;
    }
  const char *update = "UPDATE planets SET population=GREATEST(COALESCE(population,0), {1}+{2}+{3}+{4}+{5}), population_type=CASE WHEN {1}+{2}+{3}+{4}+{5}>0 THEN 'COLONIST' ELSE 'UNPOPULATED' END, colonists_ore={1}, colonists_org={2}, colonists_eq={3}, colonists_weapons={4}, colonists_unassigned={5} WHERE planet_id={6} AND population_type <> 'SLAVE';";
  sql_build (db, update, sql, sizeof sql);
  if (!db_exec (db, sql,
                (db_bind_t[]){db_bind_i64 (ore), db_bind_i64 (organics),
                              db_bind_i64 (equipment), db_bind_i64 (weapons),
                              db_bind_i64 (next_unassigned),
                              db_bind_i64 (planet_id)}, 6, &err)
      || !db_tx_commit (db, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Could not save colonist assignments.");
      return 0;
    }
  json_t *payload = json_object ();
  json_object_set_new (payload, "planet_id", json_integer (planet_id));
  json_object_set_new (payload, "colonists_unassigned", json_integer ((json_int_t) next_unassigned));
  json_object_set_new (payload, "colonists_ore", json_integer (ore));
  json_object_set_new (payload, "colonists_org", json_integer (organics));
  json_object_set_new (payload, "colonists_eq", json_integer (equipment));
  json_object_set_new (payload, "colonists_weapons", json_integer (weapons));
  send_response_ok_take (ctx, root, "planet.colonists.allocate", &payload);
  return 0;
}


int
cmd_planet_transwarp (client_ctx_t *ctx, json_t *root)
{
  if (ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx,
				   root,
				   ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }

  json_t *data = json_object_get (root, "data");


  if (!data)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST, "Missing data");
      return 0;
    }

  int planet_id = 0;
  int to_sector_id = 0;


  json_unpack (data,
	       "{s:i, s:i}",
	       "planet_id", &planet_id, "to_sector_id", &to_sector_id);

  if (planet_id <= 1 || to_sector_id <= 1)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_ARG,
			   "Invalid planet or restricted sector.");
      return 0;
    }

  db_t *db = game_db_get_handle ();
  planet_t p = { 0 };


  if (h_get_planet_owner_info (db, planet_id, &p) != 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND, "Planet not found.");
      return 0;
    }

  bool allowed = false;


  if (p.owner_type && strcmp (p.owner_type,
			      "player") == 0 && p.owner_id == ctx->player_id)
    {
      allowed = true;
    }
  else if (p.owner_type && (strcmp (p.owner_type,
				    "corp") == 0 || strcmp (p.owner_type,
							    "corporation") ==
			    0))
    {
      if (ctx->corp_id > 0 && ctx->corp_id == p.owner_id)
	{
	  char role[16];


	  h_get_player_corp_role (db,
				  ctx->player_id,
				  ctx->corp_id, role, sizeof (role));
	  if (strcasecmp (role, "Leader") == 0 || strcasecmp (role,
							      "Officer") == 0)
	    {
	      allowed = true;
	    }
	}
    }
  h_free_planet_t (&p);

  if (!allowed)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_TURN_COST_EXCEEDS,
				   "Permission denied.", NULL);
      return 0;
    }

  int level = 0;
  db_planets_get_citadel_level (db, planet_id, &level);

  if (level < 4)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_NO_WARP_LINK,
				   "Citadel level too low (requires L4).",
				   NULL);
      return 0;
    }

  int fuel_on_hand = 0;
  db_planets_get_fuel_stock (db, planet_id, &fuel_on_hand);

  if (fuel_on_hand < 500)
    {
      send_response_refused_steal (ctx,
				   root,
				   REF_NO_WARP_LINK,
				   "Insufficient Fuel Ore (requires 500).",
				   NULL);
      return 0;
    }

  db_error_t err;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Database busy.");
      return 0;
    }

  if (h_update_entity_stock (db,
			     ENTITY_TYPE_PLANET,
			     planet_id, "FUE", -500, NULL) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR, "Fuel consumption failed.");
      return 0;
    }

  if (db_planets_set_sector (db, planet_id, to_sector_id) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_SERVER_ERROR, "Update failed.");
      return 0;
    }

  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR, "Transaction commit failed.");
      return 0;
    }

  json_t *resp = json_object ();


  json_object_set_new (resp, "planet_id", json_integer (planet_id));
  json_object_set_new (resp, "new_sector_id", json_integer (to_sector_id));
  send_response_ok_take (ctx, root, "planet.transwarp.success", &resp);
  return 0;
}


int
h_market_move_planet_stock (db_t *db, int pid, const char *code, int delta)
{
  if (!db || pid <= 0 || !code)
    {
      return ERR_DB_MISUSE;
    }

  if (delta == 0)
    {
      return 0;
    }
  if (delta == INT_MIN)
    return ERR_INVALID_ARG;

  /* Serialize all stock changes in the same entity-before-stock lock order. */
  int owner_id = 0;
  char *owner_type = NULL;
  if (db_planets_get_owner_info_for_update (db, pid, &owner_id,
                                             &owner_type) != 0)
    return ERR_NOT_FOUND;
  free (owner_type);

  /* Sales must be a conditional decrement; this prevents overselling even
   * when another transaction has read the same pre-transaction inventory. */
  if (delta < 0)
    return db_ports_decrement_stock (db, ENTITY_TYPE_PLANET, pid, code,
                                     -delta, (int64_t) time (NULL));

  // 1. Get current quantity and capacity
  int current_quantity = 0;
  int max_capacity = 0;

  if (db_planets_get_market_move_info
      (db, pid, code, &current_quantity, &max_capacity) != 0)
    {
      return ERR_NOT_FOUND;
    }

  /* Q46 returns the configured per-commodity planet_goods capacity. */

  // 2. Calculate new quantity with overflow and bounds checking
  int new_quantity;
  if (__builtin_add_overflow (current_quantity, delta, &new_quantity)
      || new_quantity < 0 || new_quantity > max_capacity)
    return ERR_DB_CONSTRAINT;

  // 3. Update DB
  return db_planets_upsert_stock (db, pid, code, new_quantity);
}

/* Look up commodity ID by code */
int
h_get_commodity_id_by_code (db_t *db, const char *code)
{
  int id = 0;
  db_planets_get_commodity_id_v2 (db, code, &id);
  return id;
}
