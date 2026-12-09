#include "db/repo/repo_universe.h"
#include "db/repo/repo_planets.h"
#include "ship_personality.h"
#include "db/repo/repo_players.h"
#include "db/repo/repo_cmd.h"
#include "db/repo/repo_clusters.h"
/* src/server_universe.c */
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <jansson.h>
#include <string.h>
#include <strings.h>
#include <inttypes.h>
#include <limits.h>

/* local includes */
#include "server_universe.h"
#include "server_autopilot.h"
#include "server_ports.h"
#include "db/repo/repo_database.h"
#include "game_db.h"
#include "server_cmds.h"
#include "server_rules.h"
#include "server_combat.h"
// #include "server_bigbang.h"
#include "server_news.h"
#include "server_envelope.h"
#include "server_loop.h"
#include "server_communication.h"
#include "server_sector_notices.h"
#include "schemas.h"
#include "common.h"
#include "errors.h"
#include "globals.h"
#include "server_players.h"
#include "server_config.h"
#include "server_log.h"
#include "server_combat.h"
#include "db/repo/repo_combat.h"
#include "repo_cmd.h"
#include "server_ships.h"
#include "server_corporation.h"
#include "repo_market.h"
#include "db/db_api.h"
#include "db/sql_driver.h"
#include "db/repo/repo_corporation.h"
#include "db/repo/repo_cmds.h"
#include "db/repo/repo_ports.h"
#include "db/repo/repo_cargo.h"
#include "db/repo/repo_bank.h"
#include "db/repo/repo_stardock.h"

#define UUID_STR_LEN 37

/* ============ Ferengi Trader Globals ============ */
static db_t *g_fer_db = NULL;
static int g_fer_inited = 0;
static int g_fer_corp_id = 0;
static int g_fer_player_id = 0;
static int g_fer_home_sector = 0;
static int64_t g_fer_last_tick_s = 0;

/* ============ ISS (Interpolar Security Station) Globals ============ */
static int g_iss_inited = 0;
static int g_iss_id = 0;
static int g_iss_sector = 0;
static int g_stardock_sector = 0;
static int g_patrol_budget = 0;
static int64_t g_iss_last_patrol_s = 0;
#define kIssPatrolBudget 5000

/* ============ Orion (Orion Syndicate) Globals ============ */
static db_t *ori_db = NULL;
static bool ori_initialized = false;
static int ori_owner_id = -1;
static int ori_corporation_id = -1;
static int ori_home_sector_id = -1;

/* ============ ISS Helper Function Forward Declarations ============ */
static int db_get_stardock_sector (db_t * db);
static int db_get_iss_player (db_t * db, int *out_player_id, int *out_sector);
static void iss_move_to (db_t * db, int sector_id, int warp_enabled,
			 const char *reason);
static int iss_try_consume_summon (db_t * db);
static void iss_patrol_step (db_t * db);
static int npc_trade_at_port (db_t *db, const char *faction, int trader_id,
                              int corp_id, int ship_id, int port_id,
                              int sector_id, int visit_number);
static int npc_deploy_defensive_fighter (db_t *db, int ship_id,
                                         int sector_id, int owner_id,
                                         int corp_id);
static int npc_deploy_defensive_mine (db_t *db, int ship_id, int sector_id,
                                      int owner_id, int corp_id);

/* ============ Ferengi Event Logging ============ */
/* Log events to engine_events table with formatted payload */
static void
fer_event_json (const char *type, int sector_id, const char *fmt, ...)
{
  if (!g_fer_db)
    {
      LOGE ("fer_event_json: Received NULL DB handle. Cannot proceed.");
      return;
    }
  if (!type)
    {
      LOGE ("fer_event_json: Event type is NULL. Cannot proceed.");
      return;
    }

  /* Format payload from variadic args */
  char payload[512];
  va_list ap;
  va_start (ap, fmt);
  vsnprintf (payload, sizeof payload, fmt, ap);
  va_end (ap);

  repo_universe_log_engine_event (g_fer_db, type, sector_id, payload);
}

/* ============ Navigation Helper Functions ============ */

/* Breadth-first search to find one hop toward goal sector from start sector */
int
nav_next_hop (db_t *db, int start, int goal)
{
  if (!db || start <= 0 || goal <= 0 || start == goal)
    {
      return 0;
    }

  enum
  { MAX_Q = 4096, MAX_SEEN = 8192 };
  int q[MAX_Q], head = 0, tail = 0;

  typedef struct
  {
    int key, prev;
  } kv_t;
  kv_t seen[MAX_SEEN];
  int seen_n = 0;

  /* Helper: lookup seen table */
  auto int seen_get (int key)
  {
    for (int i = 0; i < seen_n; ++i)
      {
	if (seen[i].key == key)
	  {
	    return i;
	  }
      }
    return -1;
  };

  /* Helper: insert into seen table */
  auto int seen_put (int key, int prev)
  {
    if (seen_n >= MAX_SEEN)
      {
	return -1;
      }
    seen[seen_n].key = key;
    seen[seen_n].prev = prev;
    return seen_n++;
  };

  /* Initialize BFS queue with start sector */
  q[0] = start;
  head = 0;
  tail = 1;
  seen_put (start, -1);

  db_error_t err;
  int found = -1;

  /* BFS to find goal */
  while (head != tail && found == -1)
    {
      int cur = q[head++ % MAX_Q];

      db_res_t *res = repo_universe_get_adjacent_sectors (db, cur, &err);
      if (!res)
	{
	  /* Query failed; return 0 to indicate no path */
	  return 0;
	}

      while (db_res_step (res, &err))
	{
	  int nb = db_res_col_int (res, 0, &err);

	  if (seen_get (nb) != -1)
	    {
	      continue;
	    }
	  seen_put (nb, cur);
	  if (nb == goal)
	    {
	      found = nb;
	      break;
	    }
	  if ((tail - head) < (MAX_Q - 1))
	    {
	      q[tail++ % MAX_Q] = nb;
	    }
	}

      db_res_finalize (res);
    }

  if (found == -1)
    {
      return 0;
    }

  /* Reconstruct one hop toward goal */
  int step = found, prev = -2;

  for (;;)
    {
      int i = seen_get (step);

      if (i < 0)
	{
	  break;
	}
      prev = seen[i].prev;
      if (prev == -1)
	{
	  break;		/* step == start */
	}
      if (prev == start)
	{
	  return step;		/* first hop away from start */
	}
      step = prev;
    }
  return step;			/* neighbour fallback */
}

/* Get random adjacent sector */
int
nav_random_neighbor (db_t *db, int sector)
{
  if (!db || sector <= 0)
    {
      return 0;
    }

  int result = 0;
  if (repo_universe_get_random_neighbor (db, sector, &result) == 0)
    {
      return result;
    }
  return 0;
}

/* Forward statics */
static void attach_sector_asset_counts (db_t * db,
					int sector_id, json_t * data_out);


int
no_zero_ship (db_t *db, int set_sector, int ship_id)
{
  if (!db)
    {
      return ERR_DB_CLOSED;
    }

  if (set_sector > 0 && ship_id > 0)
    {
      return repo_universe_update_ship_sector (db, ship_id, set_sector);
    }

  return repo_universe_mass_randomize_zero_sector_ships (db);
}


void
ori_attach_db (db_t *db)
{
  ori_db = db;
}


/* Loops through all Orion ships and executes their movement logic */
static void
ori_move_all_ships (int64_t now_s)
{
  db_error_t err;
  db_error_clear (&err);

  db_res_t *res = repo_universe_get_orion_ships (ori_db, ori_owner_id, &err);
  if (!res)
    {
      LOGE ("[cron] ori_move: Failed to query Orion ships: %s", err.message);
      return;
    }

  int ship_count = 0;
  while (db_res_step (res, &err))
    {
      int ship_id = db_res_col_i32 (res, 0, &err);
      int current_sector = db_res_col_i32 (res, 1, &err);
      char action_key[128];
      snprintf (action_key, sizeof action_key, "orion:move:%d:%" PRId64,
                ship_id, now_s / 60);
      int claimed = repo_npc_action_claim (ori_db, action_key, "ORION", "move",
                                           ship_id, 0, current_sector, "{}");
      if (claimed <= 0)
        continue;
      const char *ship_override = db_res_col_text (res, 2, &err);
      const char *corp_default = db_res_col_text (res, 3, &err);
      const char *type_default = db_res_col_text (res, 4, &err);
      ship_personality_t personality = ship_personality_resolve (
        ship_override, corp_default, type_default);
      int balanced_target = current_sector;
      int random_sector = 0;
      int adjacent_sector = 0;
      int port_sector = 0;

      /* Core Orion Movement Strategy:
         60% chance to target Black Market home sector for resupply/patrol
         40% chance to target a random unprotected sector for piracy */
      if (rand () % 10 < 6 && ori_home_sector_id != -1)
        balanced_target = ori_home_sector_id;
      else
        balanced_target = (rand () % (999 - 11 + 1)) + 11;

      if (personality == SHIP_PERSONALITY_OFFENSIVE)
        (void) repo_universe_get_random_unprotected_sector (ori_db,
                                                            &random_sector);
      else if (personality == SHIP_PERSONALITY_DEFENSIVE)
        (void) repo_universe_get_random_neighbor (ori_db, current_sector,
                                                 &adjacent_sector);
      else if (personality == SHIP_PERSONALITY_LOOTER)
        (void) repo_universe_get_random_port_sector (ori_db, &port_sector);

      int new_target = ship_personality_target (personality, current_sector,
                                                ori_home_sector_id,
                                                balanced_target, random_sector,
                                                adjacent_sector, port_sector);
      int intel_player = 0, intel_sector = 0;
      bool has_intel = false;
      if ((personality == SHIP_PERSONALITY_OFFENSIVE
           || personality == SHIP_PERSONALITY_LOOTER) &&
          repo_npc_intel_get_sector (ori_db, ship_id, &intel_player,
                                     &intel_sector) == 1 && intel_sector > 0)
        { new_target = intel_sector; has_intel = true; }
      (void) intel_player;
      if ((personality == SHIP_PERSONALITY_BALANCED
           || personality == SHIP_PERSONALITY_OFFENSIVE)
          && new_target == current_sector && !has_intel)
        new_target = (new_target % 999) + 1;

      /* Orion ships use the same authoritative market settlement as Ferengi
       * traders when they encounter a port.  Their personality still controls
       * movement, so this gives the syndicate an economic loop without adding
       * a second, weaker trading implementation. */
      int port_id = 0;
      if (db_ports_check_port_sector (ori_db, current_sector, &port_id) == 0
          && port_id > 0)
        (void) npc_trade_at_port (ori_db, "ORION", ship_id, ori_owner_id,
                                  ship_id, port_id, current_sector,
                                  (int) (now_s / 900));

      if (personality == SHIP_PERSONALITY_BLOCKADER && current_sector > 10)
        {
          /* Blockaders hold their assigned home sector.  Their persistent
           * assets and attacks are independently claimed so a duplicated
           * scheduler invocation cannot duplicate blockade work. */
          new_target = (ori_home_sector_id > 0)
            ? ori_home_sector_id : current_sector;

          /* A blockader can be displaced by legacy state or a prior failed
           * move.  Return it to its assigned post first; never lay assets or
           * attack from a sector other than that post. */
          if (current_sector > 10
              && (ori_home_sector_id <= 0
                  || current_sector == ori_home_sector_id))
            {
              char defense_key[128];
              snprintf (defense_key, sizeof defense_key,
                        "orion:blockade:fighters:%d:%" PRId64,
                        ship_id, now_s / 3600);
              int defense_claim = repo_npc_action_claim
                (ori_db, defense_key, "ORION", "blockade_deploy_fighters",
                 ship_id, 0, current_sector, "{}");
              if (defense_claim == 1)
                {
                  int defense_rc = npc_deploy_defensive_fighter
                    (ori_db, ship_id, current_sector, ori_owner_id, 0);
                  (void) repo_npc_action_complete
                    (ori_db, defense_key,
                     defense_rc == 0 ? "completed" : "failed", "{}");
                }

              char mine_key[128];
              snprintf (mine_key, sizeof mine_key,
                        "orion:blockade:mines:%d:%" PRId64,
                        ship_id, now_s / 3600);
              int mine_claim = repo_npc_action_claim
                (ori_db, mine_key, "ORION", "blockade_deploy_mines",
                 ship_id, 0, current_sector, "{}");
              if (mine_claim == 1)
                {
                  int mine_rc = npc_deploy_defensive_mine
                    (ori_db, ship_id, current_sector, ori_owner_id, 0);
                  (void) repo_npc_action_complete
                    (ori_db, mine_key,
                     mine_rc == 0 ? "completed" : "failed", "{}");
                }

              db_error_t blockade_err;
              db_error_clear (&blockade_err);
              db_res_t *targets = repo_universe_get_players_in_sector
                (ori_db, current_sector, &blockade_err);
              if (targets)
                {
                  while (db_res_step (targets, &blockade_err))
                    {
                      int target_player = db_res_col_i32
                        (targets, 0, &blockade_err);
                      int target_ship = h_get_active_ship_id
                        (ori_db, target_player);
                      int target_is_orion = 0;
                      if (target_ship <= 0 || target_ship == ship_id ||
                          repo_universe_ship_is_orion_owned
                            (ori_db, target_ship, &target_is_orion) < 0 ||
                          target_is_orion)
                        continue;
                      char attack_key[128];
                      snprintf (attack_key, sizeof attack_key,
                                "orion:blockade:attack:%d:%d:%" PRId64,
                                ship_id, target_player, now_s / 30);
                      int attack_claim = repo_npc_action_claim
                        (ori_db, attack_key, "ORION", "blockade_attack",
                         ship_id, target_player, current_sector, "{}");
                      if (attack_claim == 1)
                        {
                          int attack_rc = npc_combat_attack_ship
                            (ori_db, ship_id, target_ship, current_sector);
                          (void) repo_npc_action_complete
                            (ori_db, attack_key,
                             attack_rc == 0 ? "completed" : "failed", "{}");
                        }
                    }
                  db_res_finalize (targets);
                }
            }
        }

      if (current_sector > 10
          && (personality == SHIP_PERSONALITY_OFFENSIVE
              || personality == SHIP_PERSONALITY_LOOTER))
        {
          db_error_t target_err;
          db_error_clear (&target_err);
          db_res_t *targets = repo_universe_get_players_in_sector
            (ori_db, current_sector, &target_err);
          if (targets)
            {
              while (db_res_step (targets, &target_err))
                {
                  int target_player = db_res_col_i32 (targets, 0, &target_err);
                  int target_ship = h_get_active_ship_id (ori_db, target_player);
                  int target_is_orion = 0;
                  if (target_ship <= 0 || target_ship == ship_id
                      || repo_universe_ship_is_orion_owned
                           (ori_db, target_ship, &target_is_orion) < 0
                      || target_is_orion)
                    continue;
                  char attack_key[128];
                  snprintf (attack_key, sizeof attack_key,
                            "orion:attack:%d:%d:%" PRId64, ship_id,
                            target_player, now_s / 60);
                  int attack_claim = repo_npc_action_claim
                    (ori_db, attack_key, "ORION", "attack", ship_id,
                     target_player, current_sector, "{}");
                  if (attack_claim == 1)
                    {
                      int attack_rc = npc_combat_attack_ship
                        (ori_db, ship_id, target_ship, current_sector);
                      (void) repo_npc_action_complete
                        (ori_db, attack_key,
                         attack_rc == 0 ? "completed" : "failed", "{}");
                      (void) repo_npc_intel_upsert
                        (ori_db, ship_id, target_player, current_sector,
                         "same_sector_observation", now_s + 1800);
                    }
                }
              db_res_finalize (targets);
            }
        }

      if (personality == SHIP_PERSONALITY_DEFENSIVE)
        {
          char defense_key[128];
          snprintf (defense_key, sizeof defense_key,
                    "orion:defense:%d:%" PRId64, ship_id, now_s / 3600);
          int defense_claim = repo_npc_action_claim
            (ori_db, defense_key, "ORION", "deploy_fighters", ship_id, 0,
             current_sector, "{}");
          if (defense_claim == 1)
            {
              int defense_rc = npc_deploy_defensive_fighter
                (ori_db, ship_id, current_sector, ori_owner_id, 0);
              (void) repo_npc_action_complete
                (ori_db, defense_key,
                 defense_rc == 0 ? "completed" : "failed", "{}");
            }
          char mine_key[128];
          snprintf (mine_key, sizeof mine_key,
                    "orion:mine:%d:%" PRId64, ship_id, now_s / 3600);
          int mine_claim = repo_npc_action_claim
            (ori_db, mine_key, "ORION", "deploy_mines", ship_id, 0,
             current_sector, "{}");
          if (mine_claim == 1)
            {
              int mine_rc = npc_deploy_defensive_mine
                (ori_db, ship_id, current_sector, ori_owner_id, 0);
              (void) repo_npc_action_complete
                (ori_db, mine_key, mine_rc == 0 ? "completed" : "failed",
                 "{}");
            }
        }

      /* Move the ship to the new sector */
      if (repo_universe_update_ship_sector (ori_db, ship_id, new_target) == 0)
	{
	  LOGD ("[cron] ori_move: Ship %d (%s) moved to sector %d (from %d).",
	      ship_id, ship_personality_name (personality),
	      new_target, current_sector);
	}
      else
	{
	  LOGW ("[cron] ori_move: Failed to move ship %d to sector %d.",
	      ship_id, new_target);
	}
      (void) repo_npc_action_complete (ori_db, action_key, "completed", "{}");
      ship_count++;
    }

  LOGI ("[cron] Orion Syndicate processed %d ships for movement.", ship_count);
  db_res_finalize (res);
}


int
ori_init_once (db_t *db)
{
  if (ori_initialized)
    {
      return (ori_owner_id != -1 && ori_corporation_id != -1);
    }
  if (!db)
    {
      db = ori_db;
    }
  if (!db)
    {
      return 0;
    }

  db_error_t err;
  db_error_clear (&err);

  /* Step 1: Find the Orion Syndicate owner ID from corporation tag */
  if (repo_universe_get_corp_owner_by_tag (db, "ORION", &ori_owner_id) !=
      0 || repo_universe_get_corp_id_by_tag (db, "ORION",
                                              &ori_corporation_id) != 0)
    {
      LOGW ("[ori] Failed to find Orion Syndicate owner. Skipping.");
      /* BigBang or a disposable/test world may add faction records after the
       * server begins ticking. Keep initialization retryable so a missing
       * startup record does not permanently disable Orion for this process. */
      return 0;
    }

  /* Step 2: Find the Orion Syndicate home sector from clusters table */
  db_error_clear (&err);
  if (repo_universe_get_cluster_center_sector_by_role
      (db, "ORION", &ori_home_sector_id) != 0)
    {
      LOGW
	("[ori]: Failed to find Black Market sector. Movement will be random.");
    }

  LOGI ("[ori]: Orion Syndicate owner ID is %d, Home Sector is %d",
	ori_owner_id, ori_home_sector_id);
  if (repo_universe_ensure_orion_population
      (db, ori_corporation_id, ori_home_sector_id) != 0)
    LOGW ("[ori]: Could not reconcile configured Orion population");
  ori_initialized = true;
  return 1;
}


void
ori_tick (db_t *db, int64_t now_ms)
{
  if (!ori_initialized)
    {
      if (!ori_init_once (db))
	{
	  return;
	}
    }
  if (!db)
    {
      db = ori_db;
      if (!db)
	return;
    }
  int64_t now_s = now_ms >= INT64_C(1000000000000)
    ? now_ms / 1000 : (int64_t) time (NULL);
  ori_move_all_ships (now_s);
}


json_t *
make_player_object (int64_t player_id)
{
  db_t *db = game_db_get_handle ();
  json_t *player = json_object ();
  json_object_set_new (player, "id", json_integer (player_id));
  char *pname = NULL;
  if (db_player_name (db, player_id, &pname) == 0 && pname)
    {
      json_object_set_new (player, "name", json_string (pname));
      free (pname);
    }
  return player;
}


int
parse_sector_search_input (json_t *root,
			   char **q_out,
			   int *type_any, int *type_sector, int *type_port,
			   int *limit_out, int *offset_out)
{
  *q_out = NULL;
  *type_any = *type_sector = *type_port = 0;
  *limit_out = 20;		/* SEARCH_DEFAULT_LIMIT */
  *offset_out = 0;
  json_t *data = json_object_get (root, "data");

  if (!json_is_object (data))
    {
      return -1;
    }
  /* q (optional, empty means "match all") */
  json_t *jq = json_object_get (data, "q");

  if (json_is_string (jq))
    {
      const char *qs = json_string_value (jq);
      *q_out = strdup (qs ? qs : "");
    }
  else
    {
      *q_out = strdup ("");
    }
  if (!*q_out)
    {
      return -2;
    }
  /* type */
  const char *type = "any";
  json_t *jtype = json_object_get (data, "type");

  if (json_is_string (jtype))
    {
      type = json_string_value (jtype);
    }
  if (!type || strcasecmp (type, "any") == 0)
    {
      *type_any = 1;
    }
  else if (strcasecmp (type, "sector") == 0)
    {
      *type_sector = 1;
    }
  else if (strcasecmp (type, "port") == 0)
    {
      *type_port = 1;
    }
  else
    {
      free (*q_out);
      return -3;
    }
  /* limit */
  json_t *jlimit = json_object_get (data, "limit");

  if (json_is_integer (jlimit))
    {
      int lim = (int) json_integer_value (jlimit);
      if (lim <= 0)
	{
	  lim = 20;
	}
      if (lim > 100)		/* SEARCH_MAX_LIMIT */
	{
	  lim = 100;
	}
      *limit_out = lim;
    }
  /* cursor (offset) */
  json_t *jcur = json_object_get (data, "cursor");

  if (json_is_integer (jcur))
    {
      *offset_out = (int) json_integer_value (jcur);
      if (*offset_out < 0)
	{
	  *offset_out = 0;
	}
    }
  else if (json_is_string (jcur))
    {
      /* allow stringified integers too */
      const char *s = json_string_value (jcur);
      if (s && *s)
	{
	  *offset_out = atoi (s);
	  if (*offset_out < 0)
	    {
	      *offset_out = 0;
	    }
	}
    }
  return 0;
}

int
cmd_sector_search (client_ctx_t *ctx, json_t *root)
{
  if (!root)
    {
      return -1;
    }
  char *q = NULL;
  int type_any = 0, type_sector = 0, type_port = 0;
  int limit = 0, offset = 0;
  int prc = parse_sector_search_input (root, &q, &type_any, &type_sector,
				       &type_port, &limit, &offset);

  if (prc != 0)
    {
      free (q);
      send_response_error (ctx, root, ERR_BAD_REQUEST,
			   "Expected data { ... }");
      return 0;
    }

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      free (q);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
			   "No database handle.");
      return 0;
    }

  /* Build SQL query based on search type */

  db_error_t err;
  db_res_t *res = NULL;

  int search_type = 0;
  if (type_sector)
    search_type = 1;
  else if (type_port)
    search_type = 2;

  if ((res =
       repo_universe_search_index (db, q ? q : "", limit + 1, offset,
				   search_type, &err)) == NULL)
    {
      free (q);
      send_response_error (ctx, root, ERR_SERVER_ERROR,
			   "Search query failed");
      return 0;
    }

  json_t *items = json_array ();
  int row_count = 0;

  while (db_res_step (res, &err))
    {
      const char *kind = db_res_col_text (res, 0, &err);
      int id = (int) db_res_col_i64 (res, 1, &err);
      const char *name = db_res_col_text (res, 2, &err);
      int sector_id = (int) db_res_col_i64 (res, 3, &err);
      const char *sector_name = db_res_col_text (res, 4, &err);

      if (row_count < limit)
	{
	  json_t *it = json_object ();
	  json_object_set_new (it, "kind", json_string (kind ? kind : ""));
	  json_object_set_new (it, "id", json_integer (id));
	  json_object_set_new (it, "name", json_string (name ? name : ""));
	  json_object_set_new (it, "sector_id", json_integer (sector_id));
	  json_object_set_new (it, "sector_name",
			       json_string (sector_name ? sector_name : ""));
	  json_array_append_new (items, it);
	}
      row_count++;
      if (row_count >= limit + 1)
	{
	  break;
	}
    }
  db_res_finalize (res);
  free (q);

  json_t *jdata = json_object ();
  json_object_set_new (jdata, "items", items);

  if (row_count > limit)
    {
      json_object_set_new (jdata, "next_cursor",
			   json_integer (offset + limit));
    }
  else
    {
      json_object_set_new (jdata, "next_cursor", json_null ());
    }

  send_response_ok_take (ctx, root, "sector.search_results_v1", &jdata);
  return 0;
}


json_t *
build_sector_scan_json (db_t *db, int sector_id, int player_id, bool holo)
{
  json_t *root = json_object ();
  if (!root)
    {
      return NULL;
    }
  json_object_set_new (root, "server_tick", json_integer (g_server_tick));
  json_t *basic = NULL;


  if (db_sector_basic_json (db, sector_id, &basic) != 0 || !basic)
    {
      /* A missing or unreadable sector is a refused scan, not an empty
       * result.  Callers use NULL to avoid charging a turn or changing
       * cloak state after a failed lookup. */
      if (basic)
        json_decref (basic);
      json_decref (root);
      return NULL;
    }
  json_object_set_new (root, "sector_id", json_integer (sector_id));
  /* MSL membership is public sector state and is required by clients that
   * need to evaluate planet-creation eligibility before spending a Genesis
   * torpedo.  Fail closed if authoritative zone state cannot be read. */
  bool is_msl = false;
  if (db_planets_is_msl_sector (db, sector_id, &is_msl) != 0)
    {
      json_decref (root);
      return NULL;
    }
  json_object_set_new (root, "is_msl", json_boolean (is_msl));
  json_object_set (root, "name", json_object_get (basic, "name"));
  json_object_set (root, "beacon", json_object_get (basic, "beacon"));
  json_decref (basic);
  json_t *adj = NULL;


  if (db_adjacent_sectors_json (db, sector_id, &adj) != 0 || !adj)
    {
      /* Do not return a partial scan after a failed visibility query. */
      if (adj)
        json_decref (adj);
      json_decref (root);
      return NULL;
    }
  json_object_set_new (root, "adjacent_sectors", adj);
  json_t *ships = NULL;
  if (db_ships_at_sector_json (db, player_id, sector_id, &ships) != 0 || !ships)
    {
      if (ships)
        json_decref (ships);
      json_decref (root);
      return NULL;
    }
  json_object_set_new (root, "ships_present", ships);
  json_t *ports = NULL;


  if (db_ports_at_sector_json (db, sector_id, &ports) != 0 || !ports)
    {
      if (ports)
        json_decref (ports);
      json_decref (root);
      return NULL;
    }
  /* Port class determines its fixed buy/sell behavior. Do not expose it
   * through sector scans; clients learn trading details in port context. */
  size_t index;
  json_t *port;
  if (!holo)
    {
      json_array_foreach (ports, index, port)
	{
	  json_object_del (port, "type");
	}
    }
  json_object_set_new (root, "ports", ports);
  json_t *planets = NULL;


  if (db_planets_at_sector_json (db, sector_id, &planets) != 0 || !planets)
    {
      if (planets)
        json_decref (planets);
      json_decref (root);
      return NULL;
    }
  json_object_set_new (root, "celestial_objects", planets);


  attach_sector_asset_counts (db, sector_id, root);
  return root;
}

static int
ship_has_long_range_scanner (db_t *db, int player_id)
{
  if (!db || player_id <= 0)
    return -1;

  int ship_id = h_get_active_ship_id (db, player_id);
  if (ship_id <= 0)
    return -1;

  db_res_t *res = NULL;
  db_error_t err;
  if (repo_stardock_get_ship_state (db, ship_id, &res) != 0 || !res)
    return -1;

  int equipped = 0;
  if (db_res_step (res, &err))
    equipped = (int) db_res_col_i64 (res, 9, &err);
  else
    equipped = -1;
  db_res_finalize (res);
  return equipped > 0 ? 1 : equipped;
}

static json_t *
build_holographic_scan_json (db_t *db, int sector_id, int player_id)
{
  json_t *adjacent = NULL;
  if (db_adjacent_sectors_json (db, sector_id, &adjacent) != 0 || !adjacent)
    {
      if (adjacent)
	json_decref (adjacent);
      return NULL;
    }

  json_t *sectors = json_array ();
  json_t *root = json_object ();
  if (!sectors || !root)
    {
      if (sectors)
	json_decref (sectors);
      if (root)
	json_decref (root);
      json_decref (adjacent);
      return NULL;
    }

  size_t index;
  json_t *value;
  json_array_foreach (adjacent, index, value)
    {
	json_t *jid = json_is_integer (value) ? value :
	  (json_is_object (value) ? json_object_get (value, "to_sector") : NULL);
      if (!jid || !json_is_integer (jid))
	{
	  json_decref (sectors);
	  json_decref (root);
	  json_decref (adjacent);
	  return NULL;
	}
      int adjacent_id = (int) json_integer_value (jid);
      json_t *scan = build_sector_scan_json (db, adjacent_id, player_id, true);
      if (!scan || json_array_append_new (sectors, scan) != 0)
	{
	  if (scan)
	    json_decref (scan);
	  json_decref (sectors);
	  json_decref (root);
	  json_decref (adjacent);
	  return NULL;
	}
    }
  json_decref (adjacent);

  json_object_set_new (root, "sector_id", json_integer (sector_id));
  json_object_set_new (root, "scanner", json_string ("holographic"));
  json_object_set_new (root, "sectors", sectors);
  return root;
}

static int
sector_is_current_or_adjacent (db_t *db, int current_sector, int target_sector)
{
  if (!db || current_sector <= 0 || target_sector <= 0)
    {
      return 0;
    }
  if (current_sector == target_sector)
    {
      return 1;
    }

  int adjacent = 0;
  if (repo_universe_warp_exists (db, current_sector, target_sector, &adjacent)
      == 0 && adjacent)
    {
      return 1;
    }
  return 0;
}


void
cmd_sector_scan (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || !root)
    {
      return;
    }

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB_CLOSED,
                           "Database connection failed");
      return;
    }
  int ship_id = h_get_active_ship_id (db,
				      ctx->player_id);
  if (ship_id <= 0)
    {
      send_response_error (ctx, root, ERR_SHIP_NOT_FOUND, "No ship");
      return;
    }
  int sid = db_get_ship_sector_id (db, ship_id);

  json_t *data = json_object_get (root, "data");
  const char *mode = "detailed";
  if (data && json_is_object (data))
    {
      json_t *jmode = json_object_get (data, "mode");
      if (jmode)
	{
	  if (!json_is_string (jmode))
	    {
	      send_response_error (ctx, root, ERR_BAD_REQUEST,
				   "Scan mode must be a string");
	      return;
	    }
	  mode = json_string_value (jmode);
	}
    }

  if (strcmp (mode, "holographic") == 0)
    {
      int scanner = ship_has_long_range_scanner (db, ctx->player_id);
      if (scanner < 0)
	{
	  send_response_error (ctx, root, ERR_DB_QUERY_FAILED,
				       "Unable to verify holographic scanner");
	  return;
	}
      if (!scanner)
	{
	  send_response_error (ctx, root, ERR_BAD_REQUEST,
				       "Holographic scan requires a long-range scanner");
	  return;
	}

      json_t *holo_payload =
	build_holographic_scan_json (db, sid, ctx->player_id);
      if (!holo_payload)
	{
	  send_response_error (ctx, root, ERR_NOMEM,
				       "Unable to build holographic scan");
	  return;
	}

      TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);
      if (tc != TURN_CONSUME_SUCCESS)
	{
	  json_decref (holo_payload);
	  handle_turn_consumption_error (ctx, tc, "sector.scan", root, NULL);
	  return;
	}
      h_decloak_ship (db, ship_id);
      send_response_ok_take (ctx, root, "sector.holographic.scan",
				     &holo_payload);
      return;
    }
  if (strcmp (mode, "detailed") != 0)
    {
      send_response_error (ctx, root, ERR_BAD_REQUEST,
				   "Unknown scan mode");
      return;
    }

  json_t *payload = build_sector_scan_json (db, sid, ctx->player_id, false);


  if (!payload)
    {
      send_response_error (ctx, root, ERR_NOMEM, "OOM");
      return;
    }
  send_response_ok_take (ctx, root, "sector.scan", &payload);
}


void
cmd_sector_scan_density (void *ctx_in, json_t *root)
{
  client_ctx_t *ctx = (client_ctx_t *) ctx_in;

  if (!ctx || !root)
    {
      return;
    }

  /* Get target sector from context or request data */
  int target_sector = ctx->sector_id;
  json_t *jdata = json_object_get (root, "data");
  json_t *jsec = (jdata && json_is_object (jdata)) ?
    json_object_get (jdata, "sector_id") : NULL;
  if (jsec && json_is_integer (jsec))
    target_sector = (int) json_integer_value (jsec);

  if (target_sector <= 0)
    target_sector = ctx->sector_id;

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB, "Database connection failed");
      return;
    }

  /* Density is still sector intelligence: do not allow an arbitrary target
   * sector to bypass the same current/adjacent visibility boundary used by
   * sector descriptions.  Refuse before querying any target-sector data. */
  if (!ctx || !sector_is_current_or_adjacent (db, ctx->sector_id,
                                               target_sector))
    {
      send_response_error (ctx, root, ERR_FORBIDDEN_IN_SECTOR,
                           "Sector density is limited to your current or adjacent sectors");
      return;
    }

  db_error_t err;
  db_res_t *res = NULL;
  json_t *payload = json_object ();
  json_t *sectors = json_array ();

  if ((res =
       repo_universe_get_density_sector_list (db, target_sector,
					      &err)) == NULL)
    {
      send_response_error (ctx, root, ERR_DB, "Failed to get sector list");
      json_decref (payload);
      json_decref (sectors);
      return;
    }

  /* For each sector, calculate total density */
  while (db_res_step (res, &err))
    {
      int sector_id = (int) db_res_col_i64 (res, 0, &err);

      int density = 0;
      if (repo_universe_get_sector_density (db, sector_id, &density) == 0)
	{
	  /* Include all sectors found, even with 0 density */
	  json_array_append_new (sectors, json_integer (sector_id));
	  json_array_append_new (sectors, json_integer (density));
	}
    }
  db_res_finalize (res);

  json_object_set_new (payload, "sectors", sectors);

  send_response_ok_take (ctx, root, "sector.density.scan", &payload);
}


int
h_warp_exists (db_t *db, int from, int to)
{
  if (!db)
    {
      return 0;
    }
  int has = 0;
  repo_universe_warp_exists (db, from, to, &has);
  return has;
}

/* Check if sector has hostile interdictors */
int
h_check_interdiction (db_t *db, int sector_id, int player_id, int corp_id)
{
  if (!db || sector_id <= 0)
    {
      return 0;
    }

  int photon_active = server_combat_sector_photon_active
    (db, sector_id, (int64_t) time (NULL));
  if (photon_active < 0)
    return 1; /* Fail closed if temporary suppression state cannot be read. */
  if (photon_active)
    return 0;

  db_error_t err;
  db_res_t *res = repo_universe_get_interdictors (db, sector_id, &err);
  if (!res)
    {
      LOGE ("h_check_interdiction: query failed: %s", err.message);
      return 0;			/* Fail open */
    }

  int blocked = 0;
  while (db_res_step (res, &err))
    {
      int owner_id = db_res_col_int (res, 0, &err);
      const char *owner_type = db_res_col_text (res, 1, &err);

      int p_corp_id = 0;
      if (owner_type && (strcasecmp (owner_type, "corp") == 0
			 || strcasecmp (owner_type, "corporation") == 0))
	{
	  p_corp_id = owner_id;
	}

      if (is_asset_hostile (owner_id, p_corp_id, player_id, corp_id))
	{
	  blocked = 1;
	  break;
	}
    }

  db_res_finalize (res);
  return blocked;
}

/* Check if sector has a port */
int
sector_has_port (db_t *db, int sector)
{
  if (!db || sector <= 0)
    {
      return 0;
    }

  int has_port = 0;
  repo_universe_sector_has_port (db, sector, &has_port);
  return has_port;
}


int
universe_init (void)
{
  return 0;
}


void
universe_shutdown (void)
{
}


int
cmd_move_describe_sector (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || !root)
    {
      return 1;
    }

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB, "Database connection failed");
      return 0;
    }

  /* Default: caller's current sector */
  int sector_id = ctx->sector_id;

  json_t *data = json_object_get (root, "data");


  if (data && json_is_object (data))
    {
      json_t *j_sid = json_object_get (data, "sector_id");


      if (j_sid && json_is_integer (j_sid))
	{
	  sector_id = (int) json_integer_value (j_sid);
	}
    }

  if (sector_id <= 0)
    {
      send_response_error (ctx, root, ERR_INVALID_SCHEMA,
			   "Invalid sector_id");
      return 0;
    }

  if (!sector_is_current_or_adjacent (db, ctx->sector_id, sector_id))
    {
      send_response_error (ctx, root, ERR_FORBIDDEN_IN_SECTOR,
                           "Sector information is limited to your current or adjacent sectors");
      return 0;
    }

  /* Helper already exists; use it. */
  json_t *payload = build_sector_scan_json (db, sector_id, ctx->player_id,
					    false);


  if (!payload)
    {
      /* This covers: sector not found, DB error, allocation failure. */
      send_response_error (ctx,
			   root,
			   ERR_NOT_FOUND,
			   "Sector not found or could not be described");
      return 0;
    }

  send_response_ok_take (ctx, root, "sector.info", &payload);
  return 0;
}

/* Validate that a warp link exists between two sectors */
int
validate_warp_rule (int from_sector, int to_sector)
{
  if (to_sector <= 0)
    {
      return ERR_BAD_REQUEST;
    }
  if (from_sector <= 0)
    {
      return ERR_BAD_STATE;
    }
  if (from_sector == to_sector)
    {
      return 0;			/* no-op warp is fine (cheap "success") */
    }

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      return ERR_DB;
    }

  if (!h_warp_exists (db, from_sector, to_sector))
    {
      return REF_NO_WARP_LINK;
    }

  return 0;
}

/* Toll fighters require a player decision before sector entry. The first
 * movement request creates a short-lived quote and returns without charging
 * a turn. The same move command resumes with the quote identifier and a
 * boolean decision, keeping payment and passage inside the movement tx. */
static int
move_warp_toll_offer (client_ctx_t *ctx, json_t *root, db_t *db, int to,
                      bool transwarp)
{
  if (!ctx || !root || !db || g_cfg.toll_fighter_rate <= 0)
    return 0;
  json_t *data = json_object_get (root, "data");
  json_t *offer_value = json_object_get (data, "toll_offer_id");
  if (json_is_string (offer_value))
    return 0;
  json_t *id_value = json_object_get (root, "id");
  const char *request_id = json_is_string (id_value)
    ? json_string_value (id_value) : NULL;
  if (!request_id || !*request_id || strlen (request_id) > 128)
    return -1;

  db_error_t err = {0};
  db_res_t *res = NULL;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    return -1;
  if (!db_query (db,
       "SELECT player_id FROM players WHERE player_id={1} FOR UPDATE",
       (db_bind_t[]){db_bind_i32 (ctx->player_id)}, 1, &res, &err)
      || !db_res_step (res, &err))
    goto toll_offer_failed;
  db_res_finalize (res); res = NULL;
  if (!db_query (db,
       "SELECT offer_id,fighter_count,unit_rate,amount,state,expires_at,from_sector_id FROM toll_passage_offers "
       "WHERE player_id={1} AND request_id={2} AND to_sector_id={3}",
       (db_bind_t[]){db_bind_i32 (ctx->player_id), db_bind_text (request_id),
                     db_bind_i32 (to)}, 3, &res, &err))
    goto toll_offer_failed;
  if (db_res_step (res, &err))
    {
      char offer_id[160] = {0};
      const char *value = db_res_col_text (res, 0, &err);
      if (value) snprintf (offer_id, sizeof offer_id, "%s", value);
      int fighters = db_res_col_i32 (res, 1, &err);
      int rate = db_res_col_i32 (res, 2, &err);
      int64_t amount = db_res_col_i64 (res, 3, &err);
      const char *state_value = db_res_col_text (res, 4, &err);
      char state[16] = {0};
      if (state_value) snprintf (state, sizeof state, "%s", state_value);
      int64_t expires_at = db_res_col_i64 (res, 5, &err);
      int from_sector = db_res_col_i32 (res, 6, &err);
      db_res_finalize (res); res = NULL;
      if (err.code || !db_tx_commit (db, &err)) goto toll_offer_failed;
      if (strcmp (state, "pending") != 0)
        {
          json_t *repeat = NULL;
          if (transwarp)
            {
              int distance = 0;
              if (repo_universe_get_transwarp_distance (db, from_sector, to,
                                                        &distance) != 0)
                {
                  send_response_error (ctx, root, ERR_DB,
                                       "Could not reconcile transwarp toll retry");
                  return 1;
                }
              repeat = json_pack ("{s:i,s:s,s:i,s:I,s:b}", "sector_id", to,
                  "status", "transwarp_complete", "distance_sectors", distance,
                  "fuel_ore_consumed", (json_int_t) distance * 3,
                  "idempotent_retry", 1);
              send_response_ok_take (ctx, root, "move.transwarp", &repeat);
            }
          else
            {
              repeat = json_pack ("{s:i,s:i,s:b}", "sector_id", to,
                                  "to_sector_id", to, "idempotent_retry", 1);
              send_response_ok_take (ctx, root, "move.result", &repeat);
            }
          return 1;
        }
      if (expires_at <= (int64_t) time (NULL))
        {
          send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                               "Toll offer has expired; request a new passage");
          return 1;
        }
      json_t *out = json_pack ("{s:s,s:i,s:i,s:I}", "offer_id", offer_id,
                               "sector_id", to, "fighter_count", fighters,
                               "amount", (json_int_t) amount);
      if (out) json_object_set_new (out, "credits_per_fighter", json_integer (rate));
      send_response_ok_take (ctx, root, "move.toll_offer_v1", &out);
      return 1;
    }
  db_res_finalize (res); res = NULL;
  if (err.code) goto toll_offer_failed;

  if (!db_query (db,
       "SELECT owner_id,COALESCE(SUM(quantity),0) FROM sector_assets "
       "WHERE sector_id={1} AND asset_type=2 AND offensive_setting={4} AND quantity>0 "
       "AND owner_id<>{2} AND (COALESCE(corporation_id,0)=0 OR corporation_id<>{3}) "
       "GROUP BY owner_id ORDER BY owner_id",
       (db_bind_t[]){db_bind_i32 (to), db_bind_i32 (ctx->player_id),
                     db_bind_i32 (ctx->corp_id), db_bind_i32 (OFFENSE_TOLL)},
       4, &res, &err))
    goto toll_offer_failed;
  int payee_count = 0, payee_capacity = 4, fighters = 0;
  int *payee_ids = malloc ((size_t) payee_capacity * sizeof (int));
  int *payee_fighters = malloc ((size_t) payee_capacity * sizeof (int));
  if (!payee_ids || !payee_fighters)
    {
      free (payee_ids); free (payee_fighters);
      db_res_finalize (res); res = NULL;
      goto toll_offer_failed;
    }
  while (db_res_step (res, &err))
    {
      int owner = db_res_col_i32 (res, 0, &err);
      int quantity = db_res_col_i32 (res, 1, &err);
      if (err.code || owner <= 0 || quantity <= 0 || fighters > INT_MAX - quantity)
        { err.code = err.code ? err.code : 1; break; }
      if (payee_count == payee_capacity)
        {
          payee_capacity *= 2;
          int *new_ids = realloc (payee_ids, (size_t) payee_capacity * sizeof (int));
          int *new_fighters = realloc (payee_fighters,
                                      (size_t) payee_capacity * sizeof (int));
          if (!new_ids || !new_fighters)
            {
              free (new_ids ? new_ids : payee_ids);
              free (new_fighters ? new_fighters : payee_fighters);
              payee_ids = payee_fighters = NULL;
              err.code = 1;
              break;
            }
          payee_ids = new_ids; payee_fighters = new_fighters;
        }
      payee_ids[payee_count] = owner;
      payee_fighters[payee_count++] = quantity;
      fighters += quantity;
    }
  db_res_finalize (res); res = NULL;
  if (err.code || payee_count == 0)
    {
      free (payee_ids); free (payee_fighters);
      if (err.code) goto toll_offer_failed;
      if (!db_tx_commit (db, &err)) goto toll_offer_failed;
      return 0;
    }
  if (fighters <= 0
      || (int64_t) fighters > INT64_MAX / g_cfg.toll_fighter_rate)
    { free (payee_ids); free (payee_fighters); goto toll_offer_failed; }
  int64_t amount = (int64_t) fighters * g_cfg.toll_fighter_rate;
  char offer_id[160];
  snprintf (offer_id, sizeof offer_id, "toll-%d-%s", ctx->player_id, request_id);
  if (!db_exec (db,
       "INSERT INTO toll_passage_offers(offer_id,request_id,player_id,ship_id,from_sector_id,to_sector_id,owner_player_id,fighter_count,unit_rate,amount,state,expires_at) "
       "VALUES({1},{2},{3},{4},{5},{6},{7},{8},{9},{10},'pending',extract(epoch from now())::bigint+300)",
       (db_bind_t[]){db_bind_text (offer_id), db_bind_text (request_id),
                     db_bind_i32 (ctx->player_id), db_bind_i32 (h_get_active_ship_id (db, ctx->player_id)),
                     db_bind_i32 (ctx->sector_id), db_bind_i32 (to), db_bind_i32 (payee_ids[0]),
                     db_bind_i32 (fighters), db_bind_i32 (g_cfg.toll_fighter_rate),
                     db_bind_i64 (amount)}, 10, &err)
      )
    { free (payee_ids); free (payee_fighters); goto toll_offer_failed; }
  for (int i = 0; i < payee_count; i++)
    {
      int64_t payee_amount = (int64_t) payee_fighters[i] * g_cfg.toll_fighter_rate;
      if (!db_exec (db,
           "INSERT INTO toll_passage_payees(offer_id,owner_player_id,fighter_count,amount) VALUES({1},{2},{3},{4})",
           (db_bind_t[]){db_bind_text (offer_id), db_bind_i32 (payee_ids[i]),
                         db_bind_i32 (payee_fighters[i]), db_bind_i64 (payee_amount)},
           4, &err))
        { free (payee_ids); free (payee_fighters); goto toll_offer_failed; }
    }
  free (payee_ids); free (payee_fighters);
  if (!db_tx_commit (db, &err)) goto toll_offer_failed;
  json_t *out = json_pack ("{s:s,s:i,s:i,s:I,s:i}", "offer_id", offer_id,
      "sector_id", to, "fighter_count", fighters, "amount", (json_int_t) amount,
      "credits_per_fighter", g_cfg.toll_fighter_rate);
  send_response_ok_take (ctx, root, "move.toll_offer_v1", &out);
  return 1;

toll_offer_failed:
  if (res) db_res_finalize (res);
  db_tx_rollback (db, &err);
  return -1;
}

/* Settle the same durable toll quote used by ordinary warp, inside the
 * transwarp mutation transaction. Return 0 to continue movement, 1 when a
 * refusal/error/retry response was already sent, and -1 for a DB failure. */
static int
move_transwarp_toll_settle (client_ctx_t *ctx, json_t *root, db_t *db,
                            int destination, db_res_t **res,
                            db_error_t *txerr)
{
  json_t *data = json_object_get (root, "data");
  json_t *offer_value = json_object_get (data, "toll_offer_id");
  if (!json_is_string (offer_value)) return 0;
  const char *offer_id = json_string_value (offer_value);
  json_t *accept_value = json_object_get (data, "toll_accept");
  if (!json_is_boolean (accept_value))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_INVALID_ARG,
                           "Toll offer decision must be accept or refuse");
      return 1;
    }
  if (!db_query (db,
       "SELECT player_id,ship_id,from_sector_id,to_sector_id,amount,state,expires_at FROM toll_passage_offers WHERE offer_id={1} FOR UPDATE",
       (db_bind_t[]){db_bind_text (offer_id)}, 1, res, txerr))
    return -1;
  if (!db_res_step (*res, txerr))
    {
      db_res_finalize (*res); *res = NULL;
      if (txerr->code) return -1;
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_NOT_FOUND,
                           "Toll offer was not found or has expired");
      return 1;
    }
  int offer_player = db_res_col_i32 (*res, 0, txerr);
  int offer_ship = db_res_col_i32 (*res, 1, txerr);
  int offer_from = db_res_col_i32 (*res, 2, txerr);
  int offer_to = db_res_col_i32 (*res, 3, txerr);
  int64_t amount = db_res_col_i64 (*res, 4, txerr);
  const char *state_value = db_res_col_text (*res, 5, txerr);
  char state[16] = {0};
  if (state_value) snprintf (state, sizeof state, "%s", state_value);
  int64_t expires_at = db_res_col_i64 (*res, 6, txerr);
  db_res_finalize (*res); *res = NULL;
  if (txerr->code) return -1;
  if (offer_player != ctx->player_id || offer_to != destination)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                           "Toll offer does not match this transwarp");
      return 1;
    }
  if (strcmp (state, "pending") != 0)
    {
      int distance = 0;
      if (repo_universe_get_transwarp_distance (db, offer_from, offer_to,
                                                &distance) != 0)
        return -1;
      db_tx_rollback (db, NULL);
      json_t *repeat = json_pack ("{s:i,s:s,s:i,s:I,s:b}",
          "sector_id", offer_to, "status", "transwarp_complete",
          "distance_sectors", distance, "fuel_ore_consumed",
          (json_int_t) distance * 3, "idempotent_retry", 1);
      send_response_ok_take (ctx, root, "move.transwarp", &repeat);
      return 1;
    }
  if (offer_ship != h_get_active_ship_id (db, ctx->player_id)
      || offer_from != ctx->sector_id || expires_at <= (int64_t) time (NULL))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                           "Toll offer no longer matches the active transwarp");
      return 1;
    }
  bool accept = json_is_true (accept_value);
  if (accept && h_deduct_player_petty_cash_unlocked
      (db, ctx->player_id, amount, NULL) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_refused_steal (ctx, root, ERR_INSUFFICIENT_FUNDS,
                                   "Not enough credits to pay this toll", NULL);
      return 1;
    }
  if (accept)
    {
      if (!db_query (db,
           "SELECT owner_player_id,amount FROM toll_passage_payees WHERE offer_id={1} ORDER BY owner_player_id",
           (db_bind_t[]){db_bind_text (offer_id)}, 1, res, txerr))
        return -1;
      int payees = 0;
      while (db_res_step (*res, txerr))
        {
          int payee = db_res_col_i32 (*res, 0, txerr);
          int64_t payee_amount = db_res_col_i64 (*res, 1, txerr);
          if (txerr->code || h_add_player_petty_cash_unlocked
              (db, payee, payee_amount, NULL) != 0)
            { txerr->code = txerr->code ? txerr->code : 1; break; }
          payees++;
        }
      db_res_finalize (*res); *res = NULL;
      if (txerr->code || payees == 0) return -1;
    }
  if (!db_exec (db,
       "UPDATE toll_passage_offers SET state={1},resolved_at=CURRENT_TIMESTAMP WHERE offer_id={2} AND state='pending'",
       (db_bind_t[]){db_bind_text (accept ? "accepted" : "refused"),
                     db_bind_text (offer_id)}, 2, txerr))
    return -1;
  ctx->toll_refused_sector_id = accept ? 0 : destination;
  ctx->toll_paid_sector_id = accept ? destination : 0;
  return 0;
}

int
cmd_move_warp (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      return -1;
    }
  db_res_t *res = NULL;
  db_error_t err = {0};
  json_t *data = json_object_get (root, "data");
  int to = 0;
  if (!json_get_int_flexible (data, "to_sector_id", &to))
    {
      json_get_int_flexible (data, "sector_id", &to);
    }

  /* A completed toll movement may be retried after the player's location has
   * already changed, so resolve its receipt before checking adjacency. */
  json_t *toll_offer_value = json_object_get (data, "toll_offer_id");
  json_t *request_id_value = json_object_get (root, "id");
  const char *movement_request_id = json_is_string (request_id_value)
    ? json_string_value (request_id_value) : NULL;
  if (json_is_string (toll_offer_value) || movement_request_id)
    {
      const char *lookup = json_is_string (toll_offer_value)
        ? "SELECT player_id,to_sector_id,state,expires_at FROM toll_passage_offers WHERE offer_id={1}"
        : "SELECT player_id,to_sector_id,state,expires_at FROM toll_passage_offers WHERE player_id={1} AND request_id={2} AND to_sector_id={3}";
      db_bind_t binds[3]; size_t bind_count = 1;
      if (json_is_string (toll_offer_value))
        binds[0] = db_bind_text (json_string_value (toll_offer_value));
      else
        {
          binds[0] = db_bind_i32 (ctx->player_id);
          binds[1] = db_bind_text (movement_request_id);
          binds[2] = db_bind_i32 (to);
          bind_count = 3;
        }
      if (!db_query (db, lookup, binds, bind_count, &res, &err))
        {
          send_response_error (ctx, root, ERR_DB,
                               "Could not reconcile toll movement request");
          return 0;
        }
      if (db_res_step (res, &err))
        {
          int offer_player = db_res_col_i32 (res, 0, &err);
          int offer_to = db_res_col_i32 (res, 1, &err);
          const char *state_value = db_res_col_text (res, 2, &err);
          char state[16] = {0};
          if (state_value) snprintf (state, sizeof state, "%s", state_value);
          int64_t expires_at = db_res_col_i64 (res, 3, &err);
          db_res_finalize (res); res = NULL;
          if (err.code)
            {
              send_response_error (ctx, root, ERR_DB,
                                   "Could not read toll movement receipt");
              return 0;
            }
          if (offer_player != ctx->player_id || offer_to != to)
            {
              send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                                   "Toll receipt does not match this movement");
              return 0;
            }
          if (strcmp (state, "pending") != 0)
            {
              json_t *repeat = json_pack ("{s:i,s:i,s:b}", "sector_id", to,
                                          "to_sector_id", to,
                                          "idempotent_retry", 1);
              send_response_ok_take (ctx, root, "move.result", &repeat);
              return 0;
            }
          if (expires_at <= (int64_t) time (NULL))
            {
              send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                                   "Toll offer has expired; request a new passage");
              return 0;
            }
        }
      else
        {
          db_res_finalize (res); res = NULL;
          if (err.code)
            {
              send_response_error (ctx, root, ERR_DB,
                                   "Could not read toll movement receipt");
              return 0;
            }
        }
    }

  /* Check warp link exists */
  if (!h_warp_exists (db, ctx->sector_id, to))
    {
      send_response_error (ctx, root, REF_NO_WARP_LINK, "No link");
      return 0;
    }

  /* Check for hostile interdictors */
  if (h_check_interdiction (db, to, ctx->player_id, ctx->corp_id))
    {
      send_response_error (ctx, root, REF_TURN_COST_EXCEEDS,
			   "Warp interdicted by hostile planetary defences");
      return 0;
    }

  /* Phase C: Check ban enforcement */
  {
    int cluster_id = 0;
    int rc = repo_clusters_get_cluster_for_sector(db, to, &cluster_id);
    if (rc == 0)  /* Cluster found (not unclaimed) */
      {
        int is_banned = 0;
        if (repo_clusters_get_player_banned(db, cluster_id, ctx->player_id, &is_banned) == 0 && is_banned)
          {
            send_response_error(ctx, root, ERR_BANNED_FROM_JURISDICTION,
                              "You are banned from this jurisdiction.");
            return 0;
          }
      }
  }

  int toll_offer_rc = move_warp_toll_offer (ctx, root, db, to, false);
  if (toll_offer_rc > 0)
    return 0;
  if (toll_offer_rc < 0)
    {
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not prepare toll fighter passage");
      return 0;
    }

  /* Movement and entry hazards are one gameplay mutation.  Keep the outer
   * transaction open so a failed hazard lookup/application cannot leave the
   * player moved (or charged) without its entry outcome. */
  db_error_t txerr;
  db_error_clear (&txerr);
  if (!db_tx_begin (db, DB_TX_DEFAULT, &txerr))
    {
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not begin warp transaction");
      return 0;
    }
  if (db_combat_lock_sector_for_entry (db, to) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not serialize destination entry defenses");
      return 0;
    }

  json_t *toll_accept_value = json_object_get (data, "toll_accept");
  if (json_is_string (toll_offer_value))
    {
      const char *offer_id = json_string_value (toll_offer_value);
      if (!json_is_boolean (toll_accept_value))
        {
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_INVALID_ARG,
                               "Toll offer decision must be accept or refuse");
          return 0;
        }
      if (!db_query (db,
           "SELECT player_id,ship_id,from_sector_id,to_sector_id,owner_player_id,amount,state,expires_at FROM toll_passage_offers WHERE offer_id={1} FOR UPDATE",
           (db_bind_t[]){db_bind_text (offer_id)}, 1, &res, &txerr))
        goto toll_movement_failed;
      if (!db_res_step (res, &txerr))
        {
          db_res_finalize (res); res = NULL;
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_NOT_FOUND,
                               "Toll offer was not found or has expired");
          return 0;
        }
      int offer_player = db_res_col_i32 (res, 0, &txerr);
      int offer_ship = db_res_col_i32 (res, 1, &txerr);
      int offer_from = db_res_col_i32 (res, 2, &txerr);
      int offer_to = db_res_col_i32 (res, 3, &txerr);
      (void) db_res_col_i32 (res, 4, &txerr);
      int64_t amount = db_res_col_i64 (res, 5, &txerr);
      const char *state_text = db_res_col_text (res, 6, &txerr);
      char state[16] = {0};
      if (state_text) snprintf (state, sizeof state, "%s", state_text);
      int64_t expires_at = db_res_col_i64 (res, 7, &txerr);
      db_res_finalize (res); res = NULL;
      if (txerr.code) goto toll_movement_failed;
      if (offer_player != ctx->player_id)
        {
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                               "Toll offer does not match this passage");
          return 0;
        }
      if (strcmp (state, "pending") != 0)
        {
          db_tx_rollback (db, NULL);
          json_t *repeat = json_pack ("{s:i,s:i,s:b}", "sector_id", offer_to,
                                      "to_sector_id", offer_to,
                                      "idempotent_retry", 1);
          send_response_ok_take (ctx, root, "move.result", &repeat);
          return 0;
        }
      if (offer_ship != h_get_active_ship_id (db, ctx->player_id)
          || offer_from != ctx->sector_id || offer_to != to)
        {
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                               "Toll offer does not match this passage");
          return 0;
        }
      if (expires_at <= (int64_t) time (NULL))
        {
          db_tx_rollback (db, NULL);
          send_response_error (ctx, root, ERR_PERMISSION_DENIED,
                               "Toll offer has expired");
          return 0;
        }
      bool accept_toll = json_is_true (toll_accept_value);
      if (accept_toll
          && (h_deduct_player_petty_cash_unlocked (db, ctx->player_id,
                                                    amount, NULL) != 0))
        {
          db_tx_rollback (db, NULL);
          send_response_refused_steal (ctx, root, ERR_INSUFFICIENT_FUNDS,
                                       "Not enough credits to pay this toll", NULL);
          return 0;
        }
      if (accept_toll)
        {
          if (!db_query (db,
               "SELECT owner_player_id,amount FROM toll_passage_payees WHERE offer_id={1} ORDER BY owner_player_id",
               (db_bind_t[]){db_bind_text (offer_id)}, 1, &res, &txerr))
            goto toll_movement_failed;
          int payees = 0;
          while (db_res_step (res, &txerr))
            {
              int payee = db_res_col_i32 (res, 0, &txerr);
              int64_t payee_amount = db_res_col_i64 (res, 1, &txerr);
              if (txerr.code || h_add_player_petty_cash_unlocked
                  (db, payee, payee_amount, NULL) != 0)
                { txerr.code = txerr.code ? txerr.code : 1; break; }
              payees++;
            }
          db_res_finalize (res); res = NULL;
          if (txerr.code || payees == 0) goto toll_movement_failed;
        }
      if (!db_exec (db,
           "UPDATE toll_passage_offers SET state={1},resolved_at=CURRENT_TIMESTAMP WHERE offer_id={2} AND state='pending'",
           (db_bind_t[]){db_bind_text (accept_toll ? "accepted" : "refused"),
                         db_bind_text (offer_id)}, 2, &txerr))
        goto toll_movement_failed;
      ctx->toll_refused_sector_id = accept_toll ? 0 : to;
      ctx->toll_paid_sector_id = accept_toll ? to : 0;
    }

  int previous_sector = ctx->sector_id;

  /* Consume turn */
  TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);
  if (tc != TURN_CONSUME_SUCCESS)
    {
      db_tx_rollback (db, NULL);
      ctx->toll_refused_sector_id = 0;
      ctx->toll_paid_sector_id = 0;
      return handle_turn_consumption_error (ctx, tc, "move.warp", root, NULL);
    }

  int player_ship_id = h_get_active_ship_id (db, ctx->player_id);

  /* Movement owns player/ship/tow location consistency.  Keep the mutation
   * in the universe repository so a successful warp cannot leave the player
   * and active/towed ships in different sectors. */
  if (repo_universe_move_player_and_ship (db, ctx->player_id,
                                          player_ship_id, to) == 0)
    {
      /* Record visit */
      repo_players_record_visit (db, ctx->player_id, to);

      /* Clear ported status on warp */
      db_ports_set_ported_status (db, player_ship_id, 0);

      LOGD ("Player %d warped from %d to %d", ctx->player_id, ctx->sector_id, to);
      ctx->sector_id = to;
      if (server_autopilot_on_warp (db, ctx->player_id, to) != 0)
	{
	  /* Warp is already authoritative; status reconciliation can repair this. */
	  LOGE ("Failed to advance autopilot route for player %d after warp",
		ctx->player_id);
	}

      /* Canon #471: Sector assets engage on entry */
      json_t *hazard_report = NULL;
      int hazard_rc = server_combat_apply_entry_hazards_report
        (db, ctx, to, &hazard_report);
      ctx->toll_refused_sector_id = 0;
      ctx->toll_paid_sector_id = 0;
      if (hazard_rc < 0)
        {
          if (hazard_report)
            json_decref (hazard_report);
          db_tx_rollback (db, NULL);
          ctx->sector_id = previous_sector;
          send_response_error (ctx, root, ERR_DB,
                               "Warp could not resolve sector defenses; no movement was committed.");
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
                                   "Warp aftermath could not be committed.");
              return 0;
            }
          json_t *data = json_object ();
          json_object_set_new (data, "sector_id", json_integer (to));
          json_object_set_new (data, "current_sector_id",
                               json_integer (ctx->sector_id));
          json_object_set_new (data, "ship_destroyed", json_true ());
          json_object_set_new (data, "hazards",
                               hazard_report ? hazard_report : json_array ());
          send_response_error_data (ctx, root, ERR_PERMISSION_DENIED,
                                    "Ship destroyed by sector hazards.", data);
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
                               "Warp and entry hazards could not be committed.");
          return 0;
        }

      json_t *resp = json_object ();
      json_object_set_new (resp, "sector_id", json_integer (to));
      json_object_set_new (resp, "to_sector_id", json_integer (to));
      if (hazard_report && json_array_size (hazard_report) > 0)
        json_object_set_new (resp, "message",
                             json_string ("Environmental hazards damaged your ship."));
      json_object_set_new (resp, "hazards",
                           hazard_report ? hazard_report : json_array ());
      send_response_ok_take (ctx, root, "move.result", &resp);
    }
  else
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB, "Failed");
      ctx->sector_id = previous_sector;
      ctx->toll_refused_sector_id = 0;
      ctx->toll_paid_sector_id = 0;
      return 0;
    }

  return 0;

toll_movement_failed:
  if (res) db_res_finalize (res);
  ctx->toll_refused_sector_id = 0;
  ctx->toll_paid_sector_id = 0;
  db_tx_rollback (db, &txerr);
  send_response_error (ctx, root, ERR_DB_TX,
                       "Toll passage could not be committed");
  return 0;
}


int
cmd_move_pathfind (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB, "Database connection failed");
      return 0;
    }

  json_t *data = json_object_get (root, "data");
  int from = ctx->sector_id;
  int to = -1;

  /* TURN CHECK - #461 parity fix */
  int turns_remaining = 0;
  if (repo_players_get_turns (db, ctx->player_id, &turns_remaining) != 0)
    {
      turns_remaining = 0;	/* Fallback to 0 if check fails */
    }

  if (turns_remaining <= 0)
    {
      send_response_error (ctx, root, ERR_INSUFFICIENT_TURNS,
			   "You have no turns remaining.");
      return 0;
    }

  if (data)
    {
      if (!json_get_int_flexible (data, "from_sector_id", &from))
        json_get_int_flexible (data, "from", &from);
      if (!json_get_int_flexible (data, "to_sector_id", &to)
          && !json_get_int_flexible (data, "to", &to))
        json_get_int_flexible (data, "sector_id", &to);
    }

  if (to <= 0)
    {
      send_response_error (ctx,
			   root,
			   ERR_INVALID_SCHEMA,
			   "Target sector 'to' not specified");
      return 0;
    }

  int max_id = 0;
  db_error_t err;
  db_res_t *res = NULL;


  if (repo_universe_get_max_sector_id (db, &max_id) != 0)
    {
      send_response_error (ctx, root, ERR_DB,
			   "Failed to query universe size");
      return 0;
    }

  if (max_id <= 0)
    {
      send_response_error (ctx, root, ERR_NOT_FOUND,
			   "No sectors in universe");
      return 0;
    }

  if (from <= 0 || from > max_id || to <= 0 || to > max_id)
    {
      send_response_error (ctx, root, ERR_SECTOR_NOT_FOUND,
			   "Sector not found");
      return 0;
    }

  size_t N = (size_t) max_id + 1;
  unsigned char *avoid = calloc (N, 1);
  unsigned char *seen = calloc (N, 1);
  unsigned char *known = calloc (N, 1);
  int *prev = malloc (N * sizeof (int));
  int *queue = malloc (N * sizeof (int));


  if (!avoid || !seen || !known || !prev || !queue)
    {
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx, root, ERR_NOMEM, "Out of memory");
      return 0;
    }
  for (size_t i = 0; i < N; ++i)
    {
      prev[i] = -1;
    }

  /* Persisted player avoids apply to ordinary route finding as well as the
   * autopilot planner. A failed read must not silently route through an
   * avoided sector. */
  db_res_t *avoid_res = repo_players_get_avoids (db, ctx->player_id, &err);
  if (!avoid_res)
    {
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx, root, ERR_DB,
                           "Failed to load avoided sectors");
      return 0;
    }
  while (db_res_step (avoid_res, &err))
    {
      int avoided_sector = db_res_col_i32 (avoid_res, 0, &err);
      if (avoided_sector > 0 && avoided_sector <= max_id)
        avoid[avoided_sector] = 1;
    }
  db_res_finalize (avoid_res);

  /* Pathfinding must not disclose routes through sectors the player has not
   * discovered. The live sector is known even if an older account lacks a
   * visit row. */
  db_res_t *visited_res = repo_players_get_visited_sectors (db, ctx->player_id,
                                                             &err);
  if (!visited_res)
    {
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx, root, ERR_DB,
                           "Failed to load discovered sectors");
      return 0;
    }
  while (db_res_step (visited_res, &err))
    {
      int visited_sector = db_res_col_i32 (visited_res, 0, &err);
      if (visited_sector > 0 && visited_sector <= max_id)
        known[visited_sector] = 1;
    }
  db_res_finalize (visited_res);
  if (ctx->sector_id > 0 && ctx->sector_id <= max_id)
    known[ctx->sector_id] = 1;

  /* Direct exits are already visible in sector.info. Treat them as known
   * endpoints so plotting a route to an adjacent sector works before the
   * player has physically visited it. */
  db_res_t *adjacent_res = repo_universe_get_adjacent_sectors
    (db, ctx->sector_id, &err);
  if (!adjacent_res)
    {
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx, root, ERR_DB,
                           "Failed to load adjacent sectors");
      return 0;
    }
  while (db_res_step (adjacent_res, &err))
    {
      int adjacent_sector = db_res_col_i32 (adjacent_res, 0, &err);
      if (adjacent_sector > 0 && adjacent_sector <= max_id)
        known[adjacent_sector] = 1;
    }
  db_res_finalize (adjacent_res);

  if (!known[from])
    {
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Path not found");
      return 0;
    }

  if (from == to)
    {
      json_t *steps = json_array ();


      json_array_append_new (steps, json_integer (from));
      json_t *out = json_object ();


      json_object_set_new (out, "steps", steps);
      json_object_set_new (out, "hops", json_integer (0));
      send_response_ok_take (ctx, root, "move.pathfind", &out);
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      return 0;
    }

  int *head = malloc (N * sizeof (int));
  int *to_v = NULL;
  int *next = NULL;
  int edges = 0;


  for (size_t i = 0; i < N; i++)
    {
      head[i] = -1;
    }

  if (repo_universe_get_warp_count (db, &edges) != 0)
    {
      // Memory cleanup
      free (head);
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx,
			   root, ERR_DB, "Pathfind init failed (edge count)");
      return 0;
    }

  if (edges > 0)
    {
      to_v = malloc ((size_t) edges * sizeof (int));
      next = malloc ((size_t) edges * sizeof (int));
      if (!to_v || !next)
	{
	  free (to_v);
	  free (next);
          free (head);
          free (avoid);
          free (seen);
          free (known);
          free (prev);
          free (queue);
	  send_response_error (ctx, root, ERR_NOMEM, "Out of memory");
	  return 0;
	}

      /* The repository returns only directed exits from the live or visited
       * sectors. Keep the response graph scoped to player-known topology. */
      if ((res = repo_universe_get_player_known_warps
	   (db, ctx->player_id, ctx->sector_id, &err)) == NULL)
	{
      free (to_v);
      free (next);
      free (head);
      free (avoid);
      free (seen);
      free (known);
      free (prev);
	  free (queue);
	  send_response_error (ctx,
			       root,
			       ERR_DB, "Pathfind init failed (known edge read)");
	  return 0;
	}
      int e = 0;


      while (db_res_step (res, &err))
	{
	  if (e >= edges)
	    {
	      break;
	    }
	  int u = (int) db_res_col_i64 (res, 0, &err);
	  int v = (int) db_res_col_i64 (res, 1, &err);


      if (u > 0 && u <= max_id && v > 0 && v <= max_id)
	    {
              /* Exits from a visited/current sector are already visible to
               * this player and therefore valid route endpoints. */
              known[u] = 1;
              known[v] = 1;
	      to_v[e] = v;
	      next[e] = head[u];
	      head[u] = e++;
	    }
	}
      db_res_finalize (res);
    }

  int qh = 0, qt = 0;


  queue[qt++] = from;
  seen[from] = 1;
  int found = 0;


  while (qh < qt)
    {
      int u = queue[qh++];


      for (int ei = head[u]; ei != -1; ei = next[ei])
	{
	  int v = to_v[ei];


          if (avoid[v] || seen[v] || !known[v])
	    {
	      continue;
	    }
	  seen[v] = 1;
	  prev[v] = u;
	  queue[qt++] = v;
	  if (v == to)
	    {
	      found = 1;
	      break;
	    }
	}
      if (found)
	{
	  break;
	}
    }

  free (to_v);
  free (next);
  free (head);

  if (!known[to])
    {
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Path not found");
      return 0;
    }

  if (!found)
    {
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx, root, ERR_NOT_FOUND, "Path not found");
      return 0;
    }

  int *stack = malloc (N * sizeof (int));
  int sp = 0;
  int cur = to;


  while (cur != -1)
    {
      stack[sp++] = cur;
      if (cur == from)
	{
	  break;
	}
      cur = prev[cur];
    }

  if (sp <= 0 || stack[sp - 1] != from)
    {
      free (stack);
      free (avoid);
      free (seen);
      free (known);
      free (prev);
      free (queue);
      send_response_error (ctx,
			   root,
			   ERR_SERVER_ERROR, "Path reconstruction failed");
      return 0;
    }

  json_t *steps = json_array ();


  for (int i = sp - 1; i >= 0; --i)
    {
      json_array_append_new (steps, json_integer (stack[i]));
    }

  json_t *out = json_object ();


  json_object_set_new (out, "steps", steps);
  json_object_set_new (out, "hops", json_integer (sp - 1));
  send_response_ok_take (ctx, root, "move.pathfind", &out);

  free (stack);
  free (avoid);
  free (seen);
  free (known);
  free (prev);
  free (queue);
  return 0;
}


static void
attach_sector_asset_counts (db_t *db, int sid, json_t *out)
{
  int ftrs = 0, armid = 0, limpet = 0;
  json_t *ships_present = json_object_get (out, "ships_present");
  json_t *celestial_objects = json_object_get (out, "celestial_objects");
  db_res_t *res = NULL;
  db_error_t err;

  if ((res = repo_universe_get_asset_counts (db, sid, &err)) != NULL)
    {
      while (db_res_step (res, &err))
	{
	  int type = db_res_col_i32 (res, 0, &err);
	  int qty = db_res_col_i32 (res,
				    1,
				    &err);


	  if (type == 2)
	    {
	      ftrs += qty;
	    }
	  else if (type == 1)
	    {
	      armid += qty;
	    }
	  else if (type == 4)
	    {
	      limpet += qty;
	    }
	}
      db_res_finalize (res);
    }
  json_t *c = json_object ();

  /* The summary scan already fetched these current-sector rows. Include their
   * cardinalities in the summary instead of forcing clients to infer missing
   * counts or issue a second visibility request. */
  json_object_set_new (c, "ships",
                       json_integer (json_is_array (ships_present)
                                     ? json_array_size (ships_present) : 0));
  json_object_set_new (c, "planets",
                       json_integer (json_is_array (celestial_objects)
                                     ? json_array_size (celestial_objects) : 0));


  json_object_set_new (c, "fighters", json_integer (ftrs));


  json_object_set_new (c, "mines", json_integer (armid + limpet));
  json_object_set_new (out, "counts", c);
}


void
cmd_sector_info (client_ctx_t *ctx, int fd, json_t *root, int sid, int pid)
{
  (void) fd;
  (void) pid;
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB_CLOSED,
			   "Database connection failed");
      return;
    }

  if (!ctx || !sector_is_current_or_adjacent (db, ctx->sector_id, sid))
    {
      send_response_error (ctx, root, ERR_FORBIDDEN_IN_SECTOR,
                           "Sector information is limited to your current or adjacent sectors");
      return;
    }

  json_t *payload = build_sector_info_json (db, sid);
  if (!payload)
    {
      send_response_error (ctx, root, ERR_PLANET_NOT_FOUND,
			   "Out of memory building sector info");
      return;
    }

  send_response_ok_take (ctx, root, "sector.info", &payload);
}


json_t *
build_sector_info_json (db_t *db, int sid)
{
  return build_sector_scan_json (db, sid, 0, false);
}


int
cmd_move_scan (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || !root)
    {
      return 1;
    }
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB_CLOSED,
			   "Database connection failed");
      return 0;
    }

  /* Never substitute a public/default sector for an invalid session
   * location.  Doing so would disclose sector 1 and charge a turn despite
   * the caller having no authoritative location. */
  int sector_id = ctx->sector_id;
  if (sector_id <= 0)
    {
      send_response_error (ctx, root, ERR_FORBIDDEN_IN_SECTOR,
                           "Current sector is unavailable");
      return 0;
    }
  LOGI ("[move.scan] sector_id=%d\n", sector_id);

  /* Build the read-only result before charging the scan.  A database or
   * allocation failure must not consume a turn or alter cloak state. */
  json_t *payload =
    build_sector_scan_json (db, sector_id, ctx->player_id, false);
  if (!payload)
    {
      send_response_error (ctx, root, ERR_SECTOR_NOT_FOUND,
                           "Sector not found");
      return 0;
    }

  TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);

  if (tc != TURN_CONSUME_SUCCESS)
    {
      json_decref (payload);
      return handle_turn_consumption_error (ctx, tc, "move.scan", root, NULL);
    }

  /* A refused scan must not reveal the ship.  Decloak only after the
   * turn check has succeeded, so zero-turn requests remain side-effect free. */
  h_decloak_ship (db, h_get_active_ship_id (db, ctx->player_id));

  send_response_ok_take (ctx, root, "sector.scan", &payload);
  return 0;
}


int
cmd_sector_mine_disrupt (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || !root)
    {
      return 1;
    }

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB_CLOSED,
			   "Database connection failed");
      return 1;
    }

  h_decloak_ship (db, h_get_active_ship_id (db, ctx->player_id));

  /* Use a transaction to ensure atomic removal */
  db_error_t err;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      send_response_error (ctx, root, ERR_DB, "Failed to begin transaction.");
      return 1;
    }

  int removed_count = 0;
  int mine_types[] = { 1, 4 };	/* Armid, Limpet */

  for (size_t i = 0; i < sizeof (mine_types) / sizeof (mine_types[0]); ++i)
    {
      json_t *mines = NULL;
      if (db_combat_select_mines_locked (db, ctx->sector_id, mine_types[i],
					 &mines) == 0 && mines)
	{
	  size_t index;
	  json_t *mine_obj;
	  json_array_foreach (mines, index, mine_obj)
	  {
	    int owner_id =
	      (int) json_integer_value (json_object_get (mine_obj, "player"));
	    int corp_id =
	      (int)
	      json_integer_value (json_object_get (mine_obj, "corporation"));
	    int asset_id =
	      (int) json_integer_value (json_object_get (mine_obj, "id"));

	    bool is_owner = (owner_id == ctx->player_id);
	    if (!is_owner && corp_id > 0 && corp_id == ctx->corp_id)
	      {
		is_owner = true;	/* Corp member can disrupt corp mines */
	      }

	    if (is_owner)
	      {
		if (db_combat_delete_sector_asset (db, asset_id) == 0)
		  {
		    removed_count++;
		  }
	      }
	  }
	  json_decref (mines);
	}
    }

  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB, "Failed to commit transaction.");
      return 1;
    }

  json_t *data = json_object ();
  json_object_set_new (data, "removed_count", json_integer (removed_count));
  send_response_ok_take (ctx, root, "sector.mine_disrupt.response", &data);
  return 0;
}


int
cmd_sector_set_beacon (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || !root)
    {
      return 1;
    }

  db_t *db = game_db_get_handle ();
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB_CLOSED,
			   "Database connection failed");
      return 1;
    }

  h_decloak_ship (db, h_get_active_ship_id (db, ctx->player_id));

  json_t *jdata = json_object_get (root, "data");
  json_t *jsector_id = json_object_get (jdata, "sector_id");
  json_t *jtext = json_object_get (jdata, "text");

  if (!json_is_integer (jsector_id) || !json_is_string (jtext))
    {
      send_response_error (ctx, root, ERR_INVALID_SCHEMA,
			   "Invalid request schema");
      return 1;
    }

  int req_sector_id = (int) json_integer_value (jsector_id);

  if (ctx->sector_id != req_sector_id)
    {
      send_response_error (ctx, root, REF_NOT_IN_SECTOR,
			   "Player is not in the specified sector.");
      return 1;
    }

  if (req_sector_id >= 1 && req_sector_id <= 10)
    {
      send_response_refused_steal (ctx, root, 1454,
                                   "Cannot set a beacon in FedSpace.", NULL);
      return 1;
    }

  const char *beacon_text = json_string_value (jtext);
  if (!beacon_text)
    {
      beacon_text = "";
    }

  if ((int) strlen (beacon_text) > 80)
    {
      send_response_error (ctx, root, REF_NOT_IN_SECTOR,
			   "Beacon text is too long (max 80 characters).");
      return 1;
    }

  /* Update beacon with collision rule - #251 */
  json_t *existing_basic = NULL;
  bool collision = false;
  if (db_sector_basic_json(db, req_sector_id, &existing_basic) == 0 && existing_basic) {
      json_t *jexisting = json_object_get(existing_basic, "beacon");
      if (jexisting && !json_is_null(jexisting)) {
          const char *existing_text = json_string_value(jexisting);
          if (existing_text && strlen(existing_text) > 0) {
              collision = true;
          }
      }
      json_decref(existing_basic);
  }

  if (collision) {
      /* BOTH beacons destroyed */
      if (repo_universe_set_beacon(db, req_sector_id, NULL) != 0) {
          send_response_error(ctx, root, ERR_DB, "Database error during beacon collision.");
          return 1;
      }
  } else {
      if (repo_universe_set_beacon (db, req_sector_id, beacon_text) != 0)
        {
          send_response_error (ctx, root, ERR_DB,
    			   "Database error updating beacon.");
          return 1;
      }
    }

  json_t *notice_details = json_object ();
  if (notice_details)
    {
      if (!collision)
        json_object_set_new (notice_details, "beacon",
                             json_string (beacon_text));
      server_sector_notice_publish (ctx, root, req_sector_id,
                                    collision ? "beacon_destroyed" :
                                    "beacon_set", notice_details);
      json_decref (notice_details);
    }

  json_t *payload = build_sector_info_json (db, req_sector_id);
  if (!payload)
    {
      send_response_error (ctx, root, ERR_PLANET_NOT_FOUND,
			   "Out of memory building sector info");
      return 1;
    }

  send_response_ok_take (ctx, root, "sector.beacon_set", &payload);
  return 0;
}


int
cmd_move_transwarp (client_ctx_t *ctx, json_t *root)
{
  db_t *db = game_db_get_handle ();
  db_res_t *res = NULL;
  if (!db)
    {
      send_response_error (ctx, root, ERR_DB_CLOSED, "No database handle");
      return 0;
    }

  if (!ctx || ctx->player_id <= 0)
    {
      send_response_refused_steal (ctx, root, ERR_NOT_AUTHENTICATED,
				   "Not authenticated", NULL);
      return 0;
    }

  json_t *jdata = json_object_get (root, "data");
  int to_sector_id = 0;

  if (json_is_object (jdata))
    {
      if (!json_get_int_flexible (jdata, "to_sector_id", &to_sector_id))
	{
	  json_get_int_flexible (jdata, "sector_id", &to_sector_id);
	}
    }

  if (to_sector_id <= 0)
    {
      send_response_refused_steal (ctx, root, ERR_INVALID_ARG,
				   "Target sector not specified", NULL);
      return 0;
    }

  /* Reject destinations outside the generated universe before charging a
     turn. Universe sector IDs are generated as the contiguous range 1..max. */
  int max_sector_id = 0;
  if (repo_universe_get_max_sector_id (db, &max_sector_id) != 0)
    {
      send_response_error (ctx, root, ERR_DB,
                           "Failed to validate transwarp destination");
      return 0;
    }
  if (max_sector_id <= 0 || to_sector_id > max_sector_id)
    {
      send_response_refused_steal (ctx, root, ERR_SECTOR_NOT_FOUND,
                                   "Transwarp destination does not exist.",
                                   NULL);
      return 0;
    }

  int ship_id = h_get_active_ship_id (db, ctx->player_id);
  if (ship_id <= 0)
    {
      send_response_refused_steal (ctx, root, ERR_NO_ACTIVE_SHIP,
				   "No active ship found.", NULL);
      return 0;
    }

  /* Check transwarp capability */
  int has_transwarp = 0;
  if (repo_universe_check_transwarp (db, ship_id, &has_transwarp) != 0)
    {
      send_response_error (ctx, root, ERR_DB,
                           "Failed to verify transwarp capability");
      return 0;
    }

  if (!has_transwarp)
    {
      send_response_refused_steal (ctx, root, REF_TRANSWARP_UNAVAILABLE,
				   "Ship does not have transwarp capability.",
				   NULL);
      return 0;
    }

  /* Transwarp arrival uses the same durable toll quote as normal warp. The
   * quote is created before the movement transaction and charges nothing;
   * fuel, turns, payment/refusal and entry combat settle together below. */
  int toll_offer_rc = move_warp_toll_offer (ctx, root, db, to_sector_id, true);
  if (toll_offer_rc > 0) return 0;
  if (toll_offer_rc < 0)
    {
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not prepare toll fighter passage");
      return 0;
    }

  /* Keep turn consumption, relocation and entry hazards in one authoritative
   * transaction. A failed hazard resolution must not strand a moved ship or
   * consume the turn. */
  db_error_t txerr;
  db_error_clear (&txerr);
  if (!db_tx_begin (db, DB_TX_DEFAULT, &txerr))
    {
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not begin transwarp transaction");
      return 0;
    }
  if (db_combat_lock_sector_for_entry (db, to_sector_id) != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB_TX,
                           "Could not serialize destination entry defenses");
      return 0;
    }
  int previous_sector = ctx->sector_id;

  /* Lock the authenticated player's row and active ship in the same order as
   * the movement repository. Fuel is priced by directed warp-hop distance in
   * the authoritative universe graph, not by client-supplied coordinates. */
  int origin_sector = 0;
  int state_rc = repo_universe_lock_player_ship_sector
    (db, ctx->player_id, ship_id, &origin_sector);
  if (state_rc != 0 || origin_sector <= 0)
    {
      db_tx_rollback (db, NULL);
      if (state_rc == ERR_NO_ACTIVE_SHIP || state_rc == ERR_SHIP_NOT_FOUND)
        send_response_refused_steal (ctx, root, ERR_NO_ACTIVE_SHIP,
                                     "No active ship found.", NULL);
      else
        send_response_error (ctx, root, ERR_DB,
                             "Could not lock transwarp ship state.");
      return 0;
    }

  int distance = 0;
  int distance_rc = repo_universe_get_transwarp_distance
    (db, origin_sector, to_sector_id, &distance);
  if (distance_rc != 0)
    {
      db_tx_rollback (db, NULL);
      if (distance_rc == REF_NO_WARP_LINK)
        send_response_refused_steal (ctx, root, REF_NO_WARP_LINK,
                                     "No directed warp route establishes transwarp distance.",
                                     NULL);
      else
        send_response_error (ctx, root, ERR_DB,
                             "Could not calculate transwarp fuel requirement.");
      return 0;
    }
  int64_t fuel_required = (int64_t) distance * 3;

  /* The player/ship row lock serializes this cargo read and debit with every
   * repository cargo operation. Keep the debit in the same transaction as
   * turn consumption, movement and destination hazards. */
  int cargo_rc = repo_cargo_lock_ships_for_update (db, ship_id, ship_id);
  int64_t fuel_available = 0;
  if (cargo_rc == 0)
    cargo_rc = repo_cargo_get (db, ship_id, "ORE", &fuel_available);
  if (cargo_rc != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not validate transwarp Fuel Ore.");
      return 0;
    }
  if (fuel_available < fuel_required)
    {
      db_tx_rollback (db, NULL);
      char message[160];
      snprintf (message, sizeof(message),
                "Transwarp requires %" PRId64 " Fuel Ore; ship has %" PRId64 ".",
                fuel_required, fuel_available);
      send_response_refused_steal (ctx, root, REF_INSUFFICIENT_RES,
                                   message, NULL);
      return 0;
    }

  /* The original TradeWars manual describes a destination fighter as the
   * transwarp homing reference. Lock it before any turn or location mutation
   * so it cannot disappear between validation and arrival. */
  int homing_fighter = 0;
  int fighter_rc = repo_universe_lock_sector_fighter
    (db, to_sector_id, &homing_fighter);
  if (fighter_rc != 0)
    {
      db_tx_rollback (db, NULL);
      send_response_error (ctx, root, ERR_DB,
                           "Could not verify transwarp homing reference.");
      return 0;
    }
  if (!homing_fighter)
    {
      db_tx_rollback (db, NULL);
      send_response_refused_steal (ctx, root, REF_TRANSWARP_UNAVAILABLE,
                                   "Transwarp requires a fighter in the destination sector.",
                                   NULL);
      return 0;
    }

  int toll_settle_rc = move_transwarp_toll_settle
    (ctx, root, db, to_sector_id, &res, &txerr);
  if (toll_settle_rc != 0)
    {
      ctx->toll_refused_sector_id = 0;
      ctx->toll_paid_sector_id = 0;
      if (toll_settle_rc < 0)
        {
          if (res) db_res_finalize (res);
          db_tx_rollback (db, &txerr);
          send_response_error (ctx, root, ERR_DB_TX,
                               "Toll transwarp could not be committed");
        }
      return 0;
    }

  cargo_rc = repo_cargo_consume_locked (db, ship_id, "ORE", fuel_required);
  if (cargo_rc != 0)
    {
      db_tx_rollback (db, NULL);
      ctx->toll_refused_sector_id = 0;
      ctx->toll_paid_sector_id = 0;
      send_response_error (ctx, root, ERR_DB,
                           "Could not debit transwarp Fuel Ore.");
      return 0;
    }

  /* Try to perform transwarp */
  TurnConsumeResult tc = h_consume_player_turn (db, ctx, 1);
  if (tc != TURN_CONSUME_SUCCESS)
    {
      db_tx_rollback (db, NULL);
      ctx->toll_refused_sector_id = 0;
      ctx->toll_paid_sector_id = 0;
      return handle_turn_consumption_error (ctx, tc, "move.transwarp", root,
					    NULL);
    }

  /* Update player sector (and ship/towed ships) */
  /* Use the same authoritative movement primitive as ordinary warp.  This
   * updates the player, active ship and tow chain atomically. */
  if (repo_universe_move_player_and_ship (db, ctx->player_id, ship_id,
                                          to_sector_id) != 0)
    {
      db_tx_rollback (db, NULL);
      ctx->toll_refused_sector_id = 0;
      ctx->toll_paid_sector_id = 0;
      send_response_error (ctx, root, ERR_DB,
			   "Database error during transwarp");
      return 0;
    }

  ctx->sector_id = to_sector_id;

  /* Canon #471: Sector assets engage on entry */
  json_t *hazard_report = NULL;
  int hazard_rc = server_combat_apply_entry_hazards_report
    (db, ctx, to_sector_id, &hazard_report);
  ctx->toll_refused_sector_id = 0;
  ctx->toll_paid_sector_id = 0;
  if (hazard_rc < 0)
    {
      if (hazard_report)
        json_decref (hazard_report);
      db_tx_rollback (db, NULL);
      ctx->sector_id = previous_sector;
      send_response_error (ctx, root, ERR_DB,
                           "Transwarp could not resolve sector defenses; no movement was committed.");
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
                               "Transwarp aftermath could not be committed.");
          return 0;
        }
      json_t *data = json_object ();
      json_object_set_new (data, "sector_id", json_integer (to_sector_id));
      json_object_set_new (data, "current_sector_id",
                           json_integer (ctx->sector_id));
      json_object_set_new (data, "ship_destroyed", json_true ());
      json_object_set_new (data, "distance_sectors", json_integer (distance));
      json_object_set_new (data, "fuel_ore_consumed",
                           json_integer ((json_int_t) fuel_required));
      json_object_set_new (data, "hazards",
                           hazard_report ? hazard_report : json_array ());
      send_response_error_data (ctx, root, ERR_PERMISSION_DENIED,
                                "Ship destroyed by sector hazards during transwarp.", data);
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
                           "Transwarp and entry hazards could not be committed.");
      return 0;
    }

  json_t *data = json_object ();
  json_object_set_new (data, "sector_id", json_integer (to_sector_id));
  json_object_set_new (data, "distance_sectors", json_integer (distance));
  json_object_set_new (data, "fuel_ore_consumed",
                       json_integer ((json_int_t) fuel_required));
  json_object_set_new (data, "status", json_string ("transwarp_complete"));
  if (hazard_report && json_array_size (hazard_report) > 0)
    json_object_set_new (data, "message",
                         json_string ("Environmental hazards damaged your ship."));
  json_object_set_new (data, "hazards",
                       hazard_report ? hazard_report : json_array ());

  send_response_ok_take (ctx, root, "move.transwarp", &data);
  return 0;
}


static int
npc_deploy_defensive_fighter (db_t *db, int ship_id, int sector_id,
                              int owner_id, int corp_id)
{
  if (!db || ship_id <= 0 || sector_id <= 10) return ERR_INVALID_ARG;
  int ship_sector = 0, fighters = 0, max_fighters = 0, ship_corp = 0;
  if (db_combat_get_ship_fighter_capacity (db, ship_id, &ship_sector,
                                            &fighters, &max_fighters,
                                            &ship_corp) != 0 ||
      ship_sector != sector_id || fighters <= 0)
    return ERR_BAD_STATE;
  db_error_t err;
  db_error_clear (&err);
  if (!db_tx_begin (db, DB_TX_DEFAULT, &err)) return ERR_DB_TX;
  if (db_combat_lock_sector (db, sector_id) != 0)
    { db_tx_rollback (db, NULL); return ERR_DB_BUSY; }
  int total = 0;
  if (db_combat_sum_sector_fighters (db, sector_id, &total) != 0 ||
      total >= SECTOR_FIGHTER_CAP ||
      db_combat_consume_ship_fighters (db, ship_id, 1) != 0 ||
      db_combat_insert_sector_fighters (db, sector_id, owner_id,
                                        corp_id > 0 ? corp_id : ship_corp,
                                        1, 1) != 0 ||
      !db_tx_commit (db, &err))
    { db_tx_rollback (db, NULL); return ERR_DB_EXEC_FAILED; }
  return 0;
}

static int
npc_deploy_defensive_mine (db_t *db, int ship_id, int sector_id,
                           int owner_id, int corp_id)
{
  if (!db || ship_id <= 0 || sector_id <= 10) return ERR_INVALID_ARG;
  int ship_sector = 0, mines = 0, max_mines = 0;
  if (db_combat_get_ship_mine_capacity (db, ship_id, &ship_sector, &mines,
                                         &max_mines) != 0 ||
      ship_sector != sector_id || mines <= 0)
    return ERR_BAD_STATE;
  db_error_t err;
  db_error_clear (&err);
  if (!db_tx_begin (db, DB_TX_DEFAULT, &err)) return ERR_DB_TX;
  if (db_combat_lock_sector (db, sector_id) != 0)
    { db_tx_rollback (db, NULL); return ERR_DB_BUSY; }
  if (db_combat_consume_ship_mines (db, ship_id, 1, 1) != 0 ||
      db_combat_insert_sector_mines (db, sector_id, owner_id,
                                     corp_id, 1, 1, 1) != 0 ||
      !db_tx_commit (db, &err))
    { db_tx_rollback (db, NULL); return ERR_DB_EXEC_FAILED; }
  return 0;
}

/* Ferengi Trading at Port - Core NPC trading logic */
static int
npc_trade_at_port (db_t *db, const char *faction, int trader_id, int corp_id,
                   int ship_id, int port_id, int sector_id, int visit_number)
{
  if (!db || ship_id <= 0 || port_id <= 0)
    return 1;

  char action_key[128];
  snprintf (action_key, sizeof action_key, "%s:trade:%d:%d:%d:%d",
            faction ? faction : "NPC", trader_id, ship_id, port_id,
            visit_number);
  int claimed = repo_npc_action_claim (db, action_key,
                                       faction ? faction : "NPC", "trade",
                                       ship_id, 0, sector_id, "{}");
  if (claimed < 0 || claimed == 0)
    return claimed < 0 ? 1 : 0;

  db_error_t err;
  db_error_clear (&err);
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    {
      (void) repo_npc_action_complete (db, action_key, "failed",
                                       "{\"reason\":\"transaction\"}");
      return 1;
    }
  char tx_group_id[UUID_STR_LEN];
  if (h_generate_hex_uuid (tx_group_id, sizeof (tx_group_id)) != 0)
    {
      db_tx_rollback (db, NULL);
      return 1;
    }

  int fer_ore = 0, fer_organics = 0, fer_equipment = 0;
  int fer_colonists = 0, fer_slaves = 0, fer_weapons = 0, fer_drugs = 0;
  int fer_holds = 0;

  if (h_get_ship_cargo_and_holds (db, ship_id,
				  &fer_ore, &fer_organics, &fer_equipment,
                                  &fer_colonists, &fer_slaves, &fer_weapons,
                                  &fer_drugs, &fer_holds) != 0)
    {
      LOGW ("[fer] Failed to get ship %d cargo", ship_id);
      db_tx_rollback (db, &err);
      (void) repo_npc_action_complete (db, action_key, "failed",
                                       "{\"reason\":\"cargo\"}");
      return 1;
    }

  int fer_current_cargo_total = fer_ore + fer_organics + fer_equipment
    + fer_colonists + fer_slaves + fer_weapons + fer_drugs;
  int fer_empty_holds = fer_holds - fer_current_cargo_total;

  long long fer_credits = 0;
  db_error_clear (&err);
  db_get_corp_bank_balance (db, corp_id, &fer_credits);

  int port_ore_qty = 0, port_org_qty = 0, port_equ_qty = 0;
  int dummy_cap = 0;
  bool dummy_buys = false, dummy_sells = false;

  h_get_port_commodity_details (db, port_id, "ORE", &port_ore_qty, &dummy_cap,
				&dummy_buys, &dummy_sells);
  h_get_port_commodity_details (db, port_id, "ORG", &port_org_qty, &dummy_cap,
				&dummy_buys, &dummy_sells);
  h_get_port_commodity_details (db, port_id, "EQU", &port_equ_qty, &dummy_cap,
				&dummy_buys, &dummy_sells);

  int port_ore_buy = h_calculate_port_buy_price (db, port_id, "ORE");
  int port_ore_sell = h_calculate_port_sell_price (db, port_id, "ORE");
  int port_org_buy = h_calculate_port_buy_price (db, port_id, "ORG");
  int port_org_sell = h_calculate_port_sell_price (db, port_id, "ORG");
  int port_equ_buy = h_calculate_port_buy_price (db, port_id, "EQU");
  int port_equ_sell = h_calculate_port_sell_price (db, port_id, "EQU");

  const char *commodities[] = { "ORE", "ORG", "EQU" };
  int fer_hold_values[] = { fer_ore, fer_organics, fer_equipment };
  int port_buy_prices[] = { port_ore_buy, port_org_buy, port_equ_buy };

  int port_sell_prices[] = { port_ore_sell, port_org_sell, port_equ_sell };
  int port_quantities[] = { port_ore_qty, port_org_qty, port_equ_qty };

  int best_sell_idx = -1;
  int best_buy_idx = -1;

  for (int c_idx = 0; c_idx < 3; ++c_idx)
    {
      if (fer_hold_values[c_idx] > 0 && port_buy_prices[c_idx] > 0)
	{
	  if (best_sell_idx == -1
	      || port_buy_prices[c_idx] > port_buy_prices[best_sell_idx])
	    best_sell_idx = c_idx;
	}
    }

  for (int c_idx = 0; c_idx < 3; ++c_idx)
    {
      if (fer_empty_holds > 0 && port_quantities[c_idx] > 0
	  && port_sell_prices[c_idx] > 0)
	{
	  if (best_buy_idx == -1
	      || port_sell_prices[c_idx] < port_sell_prices[best_buy_idx])
	    best_buy_idx = c_idx;
	}
    }

  int rc = 0;

  if (best_sell_idx != -1)
    {
      const char *commodity = commodities[best_sell_idx];
      int price_per_unit = port_buy_prices[best_sell_idx];
      int max_sell_to_port = port_quantities[best_sell_idx] / 2;
      if (max_sell_to_port == 0)
	max_sell_to_port = 1;

      int qty_to_trade =
	MIN (fer_hold_values[best_sell_idx], max_sell_to_port);
      long long port_balance = 0;
      db_get_port_bank_balance (db, port_id, &port_balance);
      qty_to_trade =
	MIN (qty_to_trade, (int) (port_balance / price_per_unit));

      if (qty_to_trade > 0 && price_per_unit > 0)
	{
	  long long total_credits = (long long) qty_to_trade * price_per_unit;

	  db_error_clear (&err);
	  rc =
	    h_bank_transfer_unlocked (db, "port", port_id, "corp",
				      corp_id, total_credits,
				      "TRADE_SELL", tx_group_id);
	  if (rc == 0)
	    {
	      rc =
		h_update_ship_cargo (db, ship_id, commodity, -qty_to_trade,
				     NULL);
	      if (rc == 0)
		rc =
		  h_market_move_port_stock (db, port_id, commodity,
					    qty_to_trade);
	    }

	  if (rc == 0)
	    {
	      fer_event_json ("npc.trade", sector_id,
			      "{ \"kind\":\"ferrengi_sell\", \"ship_id\":%d, \"port_id\":%d, "
			      "\"commodity\":\"%s\", \"qty\":%d, \"price\":%d, \"total_credits\":%"
			      PRId64 " }", ship_id, port_id, commodity,
			      qty_to_trade, price_per_unit, total_credits);
	      LOGI ("[fer] Sold %d %s to Port %d for %lld credits.",
		    qty_to_trade, commodity, port_id, total_credits);
	    }
	  else
	    {
	      LOGW ("[fer] Failed to sell %d %s to Port %d (rc=%d)",
		    qty_to_trade, commodity, port_id, rc);
	    }
	}
    }

  if (rc == 0 && best_buy_idx != -1 && fer_empty_holds > 0)
    {
      const char *commodity = commodities[best_buy_idx];
      int price_per_unit = port_sell_prices[best_buy_idx];
      int qty_to_trade = MIN (fer_empty_holds, port_quantities[best_buy_idx]);
      if (qty_to_trade <= 0)
	qty_to_trade = 1;

      long long total_credits = (long long) qty_to_trade * price_per_unit;

      if (qty_to_trade > 0 && total_credits > 0
	  && fer_credits >= total_credits)
	{
	  db_error_clear (&err);
	  rc =
				      h_bank_transfer_unlocked (db, "corp", corp_id, "port",
				      port_id, total_credits, "TRADE_BUY",
				      tx_group_id);
	  if (rc == 0)
	    {
	      rc =
		h_update_ship_cargo (db, ship_id, commodity, qty_to_trade,
				     NULL);
	      if (rc == 0)
		rc =
		  h_market_move_port_stock (db, port_id, commodity,
					    -qty_to_trade);
	    }

	  if (rc == 0)
	    {
	      fer_event_json ("npc.trade", sector_id,
			      "{ \"kind\":\"ferrengi_buy\", \"ship_id\":%d, \"port_id\":%d, "
			      "\"commodity\":\"%s\", \"qty\":%d, \"price\":%d, \"total_credits\":%"
			      PRId64 " }", ship_id, port_id, commodity,
			      qty_to_trade, price_per_unit, total_credits);
	      LOGI ("[fer] Bought %d %s from Port %d for %lld credits.",
		    qty_to_trade, commodity, port_id, total_credits);
	    }
	  else
	    {
	      LOGW ("[fer] Failed to buy %d %s from Port %d (rc=%d)",
		    qty_to_trade, commodity, port_id, rc);
	    }
	}
    }

  if (rc != 0)
    {
      db_tx_rollback (db, &err);
      (void) repo_npc_action_complete (db, action_key, "failed",
                                       "{\"reason\":\"settlement\"}");
      return rc;
    }
  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, &err);
      (void) repo_npc_action_complete (db, action_key, "failed",
                                       "{\"reason\":\"commit\"}");
      return 1;
    }
  (void) repo_npc_action_complete (db, action_key, "completed", "{}");
  return 0;
}


int
fer_init_once (db_t *db)
{
  if (g_fer_inited)
    {
      if (!db)
	db = g_fer_db;
      int32_t current_corp_id = 0;
      int32_t current_player_id = 0;
      if (db && repo_universe_get_ferengi_corp_info
	  (db, &current_corp_id, &current_player_id) == 0)
	{
	  /* The durable universe may have been restored or re-rigged while this
	   * process remained alive.  Refresh cached identity from PostgreSQL so a
	   * stale in-memory initialized flag cannot suppress NPC recovery. */
	  g_fer_db = db;
	  g_fer_corp_id = current_corp_id;
	  g_fer_player_id = current_player_id;
	  return 1;
	}

      g_fer_inited = 0;
      g_fer_corp_id = 0;
      g_fer_player_id = 0;
    }
  if (!db)
    {
      db = g_fer_db;
    }
  if (!db)
    {
      LOGW ("[fer] no DB handle; traders disabled");
      return 0;
    }

  if (repo_universe_get_ferengi_corp_info
      (db, &g_fer_corp_id, &g_fer_player_id) != 0)
    {
      LOGI ("[fer] Ferengi Alliance corporation not found. Creating...");

      /* Resolve System player ID */
      int32_t system_pid = 1;
      {
	int32_t pid = 0;
	char dummy_pass[256];
	bool dummy_is_npc;
	if (repo_cmds_get_login_info (db, "System", &pid, dummy_pass, sizeof (dummy_pass), &dummy_is_npc) == 0)
	  {
	    system_pid = pid;
	  }
	else
	  {
	    LOGW ("[fer] System user not found; defaulting to player_id 1");
	  }
      }

      int64_t new_id = 0;
      int rc = repo_corp_create_with_tag (db, "Ferengi Alliance", "FENG", (int) system_pid, &new_id);
      if (rc != 0)
	{
	  /* Maybe race condition? Try fetching again */
	  if (repo_universe_get_ferengi_corp_info (db, &g_fer_corp_id, &g_fer_player_id) != 0)
	    {
	      LOGE ("[fer] Failed to create Ferengi Alliance (rc=%d). Traders disabled.", rc);
	      return 0;
	    }
	}
      else
	{
	  g_fer_corp_id = (int) new_id;
	  g_fer_player_id = (int) system_pid;
	  LOGI ("[fer] Ferengi Alliance created with ID %d (owner=%d).", g_fer_corp_id, g_fer_player_id);
	  /* Ensure bank account exists */
	  repo_bank_create_account_if_not_exists (db, "corp", g_fer_corp_id,
	                                          1000000);
	}
    }

  if (g_fer_player_id == 0)
    {
      g_fer_player_id = 1;
    }
  LOGD ("[fer] Found Ferengi corp_id=%d, player_id=%d", g_fer_corp_id,
	g_fer_player_id);

  int home = 0;
  if (repo_universe_get_ferengi_homeworld_sector (db, &home) != 0
      || home <= 0)
    {
      LOGW ("[fer] Ferengi homeworld not found; disabling traders");
      return 0;
    }
  g_fer_home_sector = home;

  int ship_type_id = 0;
  if (repo_universe_get_ferengi_warship_type_id (db, &ship_type_id) != 0
      || ship_type_id == 0)
    {
      LOGW ("[fer] No suitable shiptype found. Combat disabled, but traders active.");
      /* Non-fatal: traders can still trade (conceptually), just can't spawn warships */
    }

  if (repo_bank_create_account_if_not_exists (db, "corp", g_fer_corp_id,
	                                              1000000) != 0)
    {
      LOGW ("[fer] Ferengi treasury unavailable; trader purchases disabled");
    }
  if (repo_universe_ensure_ferengi_traders (db, g_fer_corp_id, home) != 0)
    {
      LOGE ("[fer] Could not ensure named travelling trader records");
      return 0;
    }

  g_fer_inited = 1;
  LOGI ("[fer] Ferengi traders initialized");
  return 1;
}


static json_t *
ferengi_deal_json (const ferengi_deal_t *deal, int reputation)
{
  json_t *out = json_object ();
  if (!out) return NULL;
  json_object_set_new (out, "deal_id", json_integer (deal->deal_id));
  json_object_set_new (out, "trader_id", json_integer (deal->trader_id));
  json_object_set_new (out, "trader_code", json_string (deal->trader_code));
  json_object_set_new (out, "display_name", json_string (deal->display_name));
  json_object_set_new (out, "commodity", json_string (deal->commodity_code));
  json_object_set_new (out, "side", json_string (deal->side));
  json_object_set_new (out, "quantity", json_integer (deal->quantity));
  json_object_set_new (out, "unit_price", json_integer (deal->unit_price));
  json_object_set_new (out, "status", json_string (deal->status));
  json_object_set_new (out, "expires_at", json_string (deal->expires_at));
  json_object_set_new (out, "reputation", json_integer (reputation));
  return out;
}

static void
ferengi_copy_text (char *out, size_t out_size, const char *in)
{
  if (!out || out_size == 0) return;
  snprintf (out, out_size, "%s", in ? in : "");
}

static json_t *
ferengi_empty_object_schema (const char *id)
{
  json_t *schema = json_object ();
  json_object_set_new (schema, "$id", json_string (id));
  json_object_set_new (schema, "$schema", json_string ("https://json-schema.org/draft/2020-12/schema"));
  json_object_set_new (schema, "type", json_string ("object"));
  json_object_set_new (schema, "properties", json_object ());
  json_object_set_new (schema, "required", json_array ());
  json_object_set_new (schema, "additionalProperties", json_false ());
  return schema;
}

json_t *schema_ferengi_traders (void)
{
  return ferengi_empty_object_schema ("ge://schema/ferengi.traders.json");
}

json_t *schema_ferengi_deal_action (void)
{
  json_t *schema = ferengi_empty_object_schema ("ge://schema/ferengi.deal.action.json");
  json_t *properties = json_object ();
  json_t *deal_id = json_object ();
  json_object_set_new (deal_id, "type", json_string ("integer"));
  json_object_set_new (deal_id, "minimum", json_integer (1));
  json_object_set_new (properties, "deal_id", deal_id);
  json_object_set_new (schema, "properties", properties);
  json_t *required = json_array ();
  json_array_append_new (required, json_string ("deal_id"));
  json_object_set_new (schema, "required", required);
  return schema;
}

static int
ferengi_get_reputation (db_t *db, int trader_id, int player_id, int *out)
{
  const char *q = "SELECT COALESCE(reputation,0) FROM ferengi_player_relationships WHERE ferengi_trader_id={1} AND player_id={2}";
  char sql[512]; sql_build (db, q, sql, sizeof sql);
  db_res_t *res = NULL; db_error_t err;
  if (!db_query (db, sql, (db_bind_t[]){db_bind_i64 (trader_id), db_bind_i64 (player_id)}, 2, &res, &err)) return err.code;
  if (db_res_step (res, &err)) *out = db_res_col_i32 (res, 0, &err);
  else *out = 0;
  db_res_finalize (res);
  return err.code;
}

static void
ferengi_send_deal_state (client_ctx_t *ctx, json_t *root, const char *type,
                         ferengi_deal_t *deal)
{
  int reputation = 0;
  (void) ferengi_get_reputation (game_db_get_handle (), deal->trader_id,
                                 ctx->player_id, &reputation);
  json_t *data = ferengi_deal_json (deal, reputation);
  if (data) send_response_ok_take (ctx, root, type, &data);
  else send_response_error (ctx, root, ERR_NOMEM, "Could not serialize trader deal");
}

int
cmd_ferengi_traders (client_ctx_t *ctx, json_t *root)
{
  if (!ctx || ctx->player_id <= 0)
    { send_response_error (ctx, root, ERR_NOT_AUTHENTICATED, "Authentication required"); return 0; }
  db_t *db = game_db_get_handle ();
  db_error_t err;
  db_res_t *res = repo_universe_get_ferengi_traders_at_sector (db, ctx->sector_id,
                                                                ctx->player_id, &err);
  if (!res) { send_response_error (ctx, root, ERR_DB_QUERY_FAILED, "Could not load traders"); return 0; }
  json_t *traders = json_array ();
  while (db_res_step (res, &err))
    {
      json_t *trader = json_object ();
      json_object_set_new (trader, "trader_id", json_integer (db_res_col_i32 (res, 0, &err)));
      const char *code = db_res_col_text (res, 1, &err);
      const char *name = db_res_col_text (res, 2, &err);
      json_object_set_new (trader, "trader_code", json_string (code ? code : ""));
      json_object_set_new (trader, "display_name", json_string (name ? name : ""));
      json_object_set_new (trader, "faction_reputation", json_integer (db_res_col_i32 (res, 3, &err)));
      json_object_set_new (trader, "reputation", json_integer (db_res_col_i32 (res, 4, &err)));
      json_object_set_new (trader, "ship_id", json_integer (db_res_col_i32 (res, 5, &err)));
      json_object_set_new (trader, "sector_id", json_integer (db_res_col_i32 (res, 6, &err)));
      json_object_set_new (trader, "visit_number", json_integer (db_res_col_i64 (res, 7, &err)));
      json_object_set_new (trader, "offers", json_array ());
      json_array_append_new (traders, trader);
    }
  db_res_finalize (res);

  res = repo_universe_get_ferengi_trader_deals (db, ctx->player_id, &err);
  if (!res) { json_decref (traders); send_response_error (ctx, root, ERR_DB_QUERY_FAILED, "Could not load trader offers"); return 0; }
  json_t *offers = json_array ();
  while (db_res_step (res, &err))
    {
      int trader_id = db_res_col_i32 (res, 1, &err);
      json_t *offer = json_object ();
      json_object_set_new (offer, "deal_id", json_integer (db_res_col_i64 (res, 0, &err)));
      json_object_set_new (offer, "trader_id", json_integer (trader_id));
      const char *code = db_res_col_text (res, 2, &err);
      const char *name = db_res_col_text (res, 3, &err);
      const char *commodity = db_res_col_text (res, 4, &err);
      const char *side = db_res_col_text (res, 5, &err);
      const char *expires = db_res_col_text (res, 9, &err);
      int trader_sector_id = db_res_col_i32 (res, 10, &err);
      json_object_set_new (offer, "trader_code", json_string (code ? code : ""));
      json_object_set_new (offer, "display_name", json_string (name ? name : ""));
      json_object_set_new (offer, "commodity", json_string (commodity ? commodity : ""));
      json_object_set_new (offer, "side", json_string (side ? side : ""));
      json_object_set_new (offer, "quantity", json_integer (db_res_col_i32 (res, 6, &err)));
      json_object_set_new (offer, "unit_price", json_integer (db_res_col_i64 (res, 7, &err)));
      json_object_set_new (offer, "status", json_string (db_res_col_text (res, 8, &err)));
      json_object_set_new (offer, "expires_at", json_string (expires ? expires : ""));
      json_object_set_new (offer, "trader_sector_id", json_integer (trader_sector_id));
      json_array_append (offers, offer);
      for (size_t i = 0; i < json_array_size (traders); ++i)
        {
          json_t *trader = json_array_get (traders, i);
          if (json_integer_value (json_object_get (trader, "trader_id")) == trader_id)
            { json_array_append (json_object_get (trader, "offers"), offer); break; }
        }
      json_decref (offer);
    }
  db_res_finalize (res);
  json_t *data = json_object ();
  json_object_set_new (data, "sector_id", json_integer (ctx->sector_id));
  json_object_set_new (data, "traders", traders);
  json_object_set_new (data, "offers", offers);
  send_response_ok_take (ctx, root, "ferengi.traders_v1", &data);
  return 0;
}

static int
ferengi_settle_deal (db_t *db, client_ctx_t *ctx, ferengi_deal_t *deal)
{
  if (deal->quantity <= 0 || deal->unit_price < 0
      || (deal->unit_price > 0 && deal->quantity > INT64_MAX / deal->unit_price))
    return ERR_INVALID_ARG;
  int64_t total = deal->unit_price * deal->quantity;
  int player_ship = h_get_active_ship_id (db, ctx->player_id);
  if (player_ship <= 0 || player_ship == deal->ship_id) return ERR_NO_ACTIVE_SHIP;
  int lock_rc = repo_cargo_lock_ships_for_update (db, player_ship,
                                                   deal->ship_id);
  if (lock_rc != 0)
    return lock_rc;
  int account_id = repo_corp_get_bank_account_id (db, deal->corporation_id);
  if (account_id <= 0) return ERR_DB_NOT_FOUND;
  int rc;
  if (strcmp (deal->side, "trader_sells") == 0)
    {
      long long credits = 0;
      if (repo_players_get_credits (db, ctx->player_id, &credits) != 0 || credits < total)
        return ERR_INSUFFICIENT_FUNDS;
      rc = repo_cargo_add (db, deal->ship_id, deal->commodity_code, -deal->quantity, NULL);
      if (rc != 0) return ERR_BAD_STATE;
      rc = repo_cargo_add (db, player_ship, deal->commodity_code, deal->quantity, NULL);
      if (rc != 0) return rc;
      rc = repo_players_update_credits_safe (db, ctx->player_id, -total, NULL);
      if (rc != 0) return ERR_INSUFFICIENT_FUNDS;
      rc = repo_bank_add_credits_returning (db, account_id, total, NULL);
      return rc == 0 ? 0 : rc;
    }
  if (strcmp (deal->side, "trader_buys") == 0)
    {
      rc = repo_cargo_add (db, player_ship, deal->commodity_code, -deal->quantity, NULL);
      if (rc != 0) return ERR_BAD_STATE;
      rc = repo_cargo_add (db, deal->ship_id, deal->commodity_code, deal->quantity, NULL);
      if (rc != 0) return rc;
      rc = repo_bank_deduct_credits_returning (db, account_id, total, NULL);
      if (rc != 0) return ERR_INSUFFICIENT_FUNDS;
      rc = repo_players_update_credits_safe (db, ctx->player_id, total, NULL);
      return rc == 0 ? 0 : rc;
    }
  return ERR_BAD_STATE;
}

static int
ferengi_deal_action (client_ctx_t *ctx, json_t *root, bool accept)
{
  if (!ctx || ctx->player_id <= 0)
    { send_response_error (ctx, root, ERR_NOT_AUTHENTICATED, "Authentication required"); return 0; }
  json_t *data_in = json_object_get (root, "data");
  json_t *j_id = json_object_get (data_in, "deal_id");
  int64_t deal_id = json_is_integer (j_id) ? json_integer_value (j_id) : 0;
  if (deal_id <= 0) { send_response_error (ctx, root, ERR_BAD_REQUEST, "deal_id is required"); return 0; }
  db_t *db = game_db_get_handle (); db_error_t err;
  if (!db_tx_begin (db, DB_TX_IMMEDIATE, &err))
    { send_response_error (ctx, root, ERR_DB_BUSY, "Could not lock trader offer"); return 0; }
  ferengi_deal_t deal;
  int rc = repo_universe_get_ferengi_deal (db, deal_id, 1, &deal);
  if (rc != 0)
    { db_tx_rollback (db, &err); send_response_error (ctx, root, ERR_NOT_FOUND, "Trader offer not found"); return 0; }
  if (deal.player_id != ctx->player_id)
    { db_tx_rollback (db, &err); send_response_error (ctx, root, ERR_PERMISSION_DENIED, "This offer belongs to another player"); return 0; }
  const char *success_type = accept ? "ferengi.deal.accepted_v1" : "ferengi.deal.rejected_v1";
  if (strcmp (deal.status, "settled") == 0 && accept)
    { db_tx_commit (db, &err); ferengi_send_deal_state (ctx, root, success_type, &deal); return 0; }
  if (strcmp (deal.status, "declined") == 0 && !accept)
    { db_tx_commit (db, &err); ferengi_send_deal_state (ctx, root, success_type, &deal); return 0; }
  if (strcmp (deal.status, "expired") == 0)
    { db_tx_commit (db, &err); ferengi_send_deal_state (ctx, root, "ferengi.deal.expired_v1", &deal); return 0; }
  if (strcmp (deal.status, "open") != 0)
    { db_tx_rollback (db, &err); send_response_error (ctx, root, ERR_BAD_STATE, "Offer already completed differently"); return 0; }

  int changed = 0; int64_t now_s = (int64_t) time (NULL);
  rc = repo_universe_transition_ferengi_deal (db, deal_id, "expired", now_s, &changed);
  if (rc != 0)
    { db_tx_rollback (db, &err); send_response_error (ctx, root, ERR_DB_QUERY_FAILED, "Could not validate expiry"); return 0; }
  if (changed)
    {
      strcpy (deal.status, "expired");
      char key[64]; snprintf (key, sizeof key, "deal:%" PRId64 ":expired", deal_id);
      (void) repo_universe_record_ferengi_interaction (db, &deal, "expired", 0, key);
      if (!db_tx_commit (db, &err)) { db_tx_rollback (db, &err); }
      ferengi_send_deal_state (ctx, root, "ferengi.deal.expired_v1", &deal); return 0;
    }
  if (accept)
    {
      rc = ferengi_settle_deal (db, ctx, &deal);
      if (rc != 0)
        { db_tx_rollback (db, &err); send_response_error (ctx, root, rc, "Trader offer cannot be settled"); return 0; }
      rc = repo_universe_transition_ferengi_deal (db, deal_id, "settled", now_s, &changed);
      if (rc != 0 || !changed)
        { db_tx_rollback (db, &err); send_response_error (ctx, root, ERR_BAD_STATE, "Trader offer state changed"); return 0; }
      strcpy (deal.status, "settled");
    }
  else
    {
      rc = repo_universe_transition_ferengi_deal (db, deal_id, "declined", now_s, &changed);
      if (rc != 0 || !changed)
        { db_tx_rollback (db, &err); send_response_error (ctx, root, ERR_BAD_STATE, "Trader offer state changed"); return 0; }
      strcpy (deal.status, "declined");
    }
  char key[64]; snprintf (key, sizeof key, "deal:%" PRId64 ":%s", deal_id, accept ? "accepted" : "rejected");
  rc = repo_universe_record_ferengi_interaction (db, &deal,
       accept ? "accepted" : "declined", accept ? 5 : -1, key);
  if (rc < 0 || !db_tx_commit (db, &err))
    { db_tx_rollback (db, &err); send_response_error (ctx, root, ERR_DB_QUERY_FAILED, "Could not record trader relationship"); return 0; }
  ferengi_send_deal_state (ctx, root, success_type, &deal);
  return 0;
}

int cmd_ferengi_deal_accept (client_ctx_t *ctx, json_t *root)
{ return ferengi_deal_action (ctx, root, true); }

int cmd_ferengi_deal_reject (client_ctx_t *ctx, json_t *root)
{ return ferengi_deal_action (ctx, root, false); }

void
fer_tick (db_t *db, int64_t now_ms)
{
  if (!fer_init_once (db)) return;
  if (!db) db = g_fer_db;
  if (!db) return;
  int64_t now_s = now_ms >= INT64_C(1000000000000)
    ? now_ms / 1000 : (int64_t) time (NULL);
  if (now_ms != 0 && g_fer_last_tick_s && now_s - g_fer_last_tick_s < 900) return;
  g_fer_last_tick_s = now_s;
  if (repo_universe_ensure_ferengi_traders (db, g_fer_corp_id,
                                             g_fer_home_sector) != 0)
    LOGW ("[fer] could not provision configured trader definitions");
  if (repo_universe_expire_ferengi_deals (db, now_s) != 0)
    LOGW ("[fer] offer expiry pass failed");

  db_error_t err;
  db_res_t *traders = repo_universe_get_all_ferengi_traders (db, &err);
  if (!traders) { LOGE ("[fer] could not load travelling trader records"); return; }
  while (db_res_step (traders, &err))
    {
      int trader_id = db_res_col_i32 (traders, 0, &err);
      const char *trader_code_ptr = db_res_col_text (traders, 1, &err);
      const char *display_name_ptr = db_res_col_text (traders, 2, &err);
      int ship_id = db_res_col_i32 (traders, 3, &err);
      int corporation_id = db_res_col_i32 (traders, 4, &err);
      int sector_id = db_res_col_i32 (traders, 5, &err);
      int visit_number = (int) db_res_col_i64 (traders, 6, &err);
      char trader_code[32], display_name[96];
      ferengi_copy_text (trader_code, sizeof trader_code, trader_code_ptr);
      ferengi_copy_text (display_name, sizeof display_name, display_name_ptr);
      db_res_t *players = repo_universe_get_players_in_sector (db, sector_id, &err);
      if (players)
        {
          while (db_res_step (players, &err))
            {
              int player_id = db_res_col_i32 (players, 0, &err);
              ferengi_deal_t encounter = {0};
              encounter.trader_id = trader_id; encounter.player_id = player_id;
              char encounter_key[96];
              snprintf (encounter_key, sizeof encounter_key,
                        "encounter:%d:%d:%d", trader_id, visit_number, player_id);
              if (repo_universe_record_ferengi_interaction (db, &encounter,
                    "encounter", 0, encounter_key) != 0) continue;
              int64_t deal_id = 0;
              int created = repo_universe_create_ferengi_offer (db, trader_id,
                    player_id, visit_number, ship_id, corporation_id, now_s,
                    &deal_id);
              if (created == 0 && deal_id > 0)
                {
                  ferengi_deal_t deal;
                  if (repo_universe_get_ferengi_deal (db, deal_id, 0, &deal) == 0)
                    {
                      int reputation = 0;
                      (void) ferengi_get_reputation (db, trader_id, player_id,
                                                     &reputation);
                      json_t *payload = ferengi_deal_json (&deal, reputation);
                      if (payload)
                        {
                          json_object_set_new (payload, "trader_code", json_string (trader_code));
                          json_object_set_new (payload, "display_name", json_string (display_name));
                          (void) server_deliver_to_player (player_id,
                            "ferengi.trader.offer_v1", payload);
                          json_decref (payload);
                        }
                    }
                }
            }
          db_res_finalize (players);
        }
      int port_id = 0;
      if (db_ports_check_port_sector (db, sector_id, &port_id) == 0
          && port_id > 0)
        (void) npc_trade_at_port (db, "FERENGI", trader_id, corporation_id,
                                  ship_id, port_id, sector_id, visit_number);

      /* Ferengi traders remember an attacker briefly.  The attacked trader
       * escapes first; the strongest surviving Ferengi ship hunts the
       * attacker.  Both paths use the normal warp/combat helpers and durable
       * action keys, so duplicate scheduler ticks cannot repeat an action. */
      int intel_player = 0, intel_sector = 0;
      char intel_source[64] = {0};
      int has_intel = repo_npc_intel_get_sector_source
        (db, ship_id, &intel_player, &intel_sector, intel_source,
         sizeof intel_source) == 1;
      int captain_trader = 0, captain_ship = 0;
      (void) repo_universe_get_ferengi_captain (db, &captain_trader,
                                                &captain_ship);
      int next_sector = sector_id;
      if (has_intel && strcmp (intel_source, "ferengi_escape") == 0)
        {
          next_sector = nav_random_neighbor (db, sector_id);
          if (next_sector > 0 && next_sector != sector_id)
            {
              char escape_key[128];
              snprintf (escape_key, sizeof escape_key,
                        "ferengi:escape:%d:%d:%" PRId64,
                        ship_id, intel_player, now_s / 30);
              int claim = repo_npc_action_claim
                (db, escape_key, "FERENGI", "escape", ship_id,
                 intel_player, sector_id, "{}");
              if (claim == 1)
                {
                  int move_rc = repo_universe_advance_ferengi_trader
                    (db, trader_id, ship_id, next_sector);
                  (void) repo_npc_action_complete
                    (db, escape_key, move_rc == 0 ? "completed" : "failed",
                     "{}");
                }
              continue;
            }

          /* A trader at a dead end may defend itself, but only through the
           * existing NPC combat implementation and only outside FedSpace. */
          if (sector_id > 10)
            {
              int target_ship = h_get_active_ship_id (db, intel_player);
              if (target_ship > 0 && target_ship != ship_id)
                {
                  char defend_key[128];
                  snprintf (defend_key, sizeof defend_key,
                            "ferengi:defend:%d:%d:%" PRId64,
                            ship_id, intel_player, now_s / 30);
                  int claim = repo_npc_action_claim
                    (db, defend_key, "FERENGI", "defend", ship_id,
                     intel_player, sector_id, "{}");
                  if (claim == 1)
                    {
                      int combat_rc = npc_combat_attack_ship
                        (db, ship_id, target_ship, sector_id);
                      (void) repo_npc_action_complete
                        (db, defend_key,
                         combat_rc == 0 ? "completed" : "failed", "{}");
                    }
                }
            }
        }
      else if (has_intel && strcmp (intel_source, "ferengi_hunt") == 0 &&
               ship_id == captain_ship)
        {
          if (sector_id == intel_sector && sector_id > 10)
            {
              int target_ship = h_get_active_ship_id (db, intel_player);
              if (target_ship > 0 && target_ship != ship_id)
                {
                  char hunt_key[128];
                  snprintf (hunt_key, sizeof hunt_key,
                            "ferengi:hunt:%d:%d:%" PRId64,
                            ship_id, intel_player, now_s / 30);
                  int claim = repo_npc_action_claim
                    (db, hunt_key, "FERENGI", "hunt", ship_id,
                     intel_player, sector_id, "{}");
                  if (claim == 1)
                    {
                      int combat_rc = npc_combat_attack_ship
                        (db, ship_id, target_ship, sector_id);
                      (void) repo_npc_action_complete
                        (db, hunt_key,
                         combat_rc == 0 ? "completed" : "failed", "{}");
                    }
                }
            }
          else if (intel_sector > 0)
            next_sector = nav_next_hop (db, sector_id, intel_sector);
        }
      else
        next_sector = nav_random_neighbor (db, sector_id);

      if (next_sector > 0 && next_sector != sector_id)
        (void) repo_universe_advance_ferengi_trader (db, trader_id, ship_id,
                                                     next_sector);
      else
        {
          /* A trader's visit advances even in a dead-end sector, so an
           * encounter can recur after the next route discovery. */
          (void) repo_universe_advance_ferengi_trader (db, trader_id, ship_id,
                                                       sector_id);
        }
    }
  db_res_finalize (traders);
}


void
fer_attach_db (db_t *db)
{
  g_fer_db = db;
}

int
ferengi_handle_hostile_attack (db_t *db, int attacker_player_id,
                               int target_ship_id, int sector_id,
                               int64_t now_s)
{
  if (!db || attacker_player_id <= 0 || target_ship_id <= 0 ||
      sector_id <= 0 || now_s <= 0)
    return 0;

  int trader_id = 0, corporation_id = 0;
  int trader_rc = repo_universe_get_ferengi_trader_by_ship
    (db, target_ship_id, &trader_id, &corporation_id);
  if (trader_rc != 0)
    return trader_rc < 0 ? -1 : 0;

  char action_key[128];
  snprintf (action_key, sizeof action_key, "ferengi:hostile:%d:%d",
            trader_id, attacker_player_id);
  int claimed = repo_npc_action_claim
    (db, action_key, "FERENGI", "wanted_attack", target_ship_id,
     attacker_player_id, sector_id, "{}");
  if (claimed != 1)
    return claimed < 0 ? -1 : 0;

  /* NPC bounties use the existing bounty table.  The action key makes this
   * wanted-list offence idempotent across duplicate combat processing. */
  if (db_bounty_create
        (db, "npc", corporation_id, "player", attacker_player_id, 5000,
         "Wanted by the Ferengi Empire for attacking a Ferengi trader.") != 0)
    {
      if (repo_npc_action_complete (db, action_key, "failed",
                                   "{\"reason\":\"bounty\"}") != 0)
        LOGW ("ferengi retaliation: failed to mark bounty action failed");
      return -1;
    }

  int captain_trader = 0, captain_ship = 0;
  int captain_rc = repo_universe_get_ferengi_captain
    (db, &captain_trader, &captain_ship);
  if (captain_rc < 0)
    return -1;
  if (captain_rc == 0)
    {
      if (repo_npc_intel_upsert (db, target_ship_id, attacker_player_id,
                                 sector_id, "ferengi_escape",
                                 now_s + 1800) != 0)
        return -1;
      if (captain_ship != target_ship_id)
        if (repo_npc_intel_upsert (db, captain_ship, attacker_player_id,
                                   sector_id, "ferengi_hunt",
                                   now_s + 86400) != 0)
          return -1;
    }
  else
    {
      if (repo_npc_intel_upsert (db, target_ship_id, attacker_player_id,
                                 sector_id, "ferengi_escape",
                                 now_s + 1800) != 0)
        return -1;
    }

  if (repo_npc_action_complete (db, action_key, "completed", "{}") != 0)
    return -1;
  return 1;
}


void
iss_init (db_t *db)
{
  if (!db)
    {
      return;
    }
  if (!iss_init_once ())
    {
      LOGW ("[iss] ISS initialization failed");
    }
}


void
iss_tick (db_t *db, int64_t now_ms)
{
  int64_t now_s = now_ms >= INT64_C(1000000000000)
    ? now_ms / 1000 : (int64_t) time (NULL);
  if (g_iss_last_patrol_s != 0 && now_s - g_iss_last_patrol_s < 30)
    return;
  if (!g_iss_inited)
    {
      if (!iss_init_once ())
	{
	  return;
	}
    }
  if (iss_try_consume_summon (db))
    {
      g_iss_last_patrol_s = now_s;
      return;
    }
  g_iss_last_patrol_s = now_s;
  iss_patrol_step (db);
}


int
db_pick_adjacent (db_t *db, int sid)
{
  if (!db || sid <= 0)
    {
      return 0;
    }

  int adjacent_id = 0;
  repo_universe_get_random_wormhole_neighbor (db, sid, &adjacent_id);
  return adjacent_id;
}


int
iss_init_once (void)
{
  if (g_iss_inited)
    {
      return 1;
    }
  db_t *db = game_db_get_handle ();
  if (!db)
    {
      return 0;
    }
  g_stardock_sector = db_get_stardock_sector (db);
  if (g_stardock_sector <= 0)
    {
      LOGW ("[iss] Stardock sector not found");
      return 0;
    }
  int sector = 0;

  if (!db_get_iss_player (db, &g_iss_id, &sector))
    {
      LOGW ("[iss] ISS player not found in database");
      return 0;
    }
  if (sector <= 0)
    {
      g_iss_sector = g_stardock_sector;
      iss_move_to (db, g_stardock_sector, 1, "initialization");
    }
  else
    {
      g_iss_sector = sector;
    }
  g_patrol_budget = kIssPatrolBudget;
  srand ((unsigned) time (NULL));
  g_iss_inited = 1;
  LOGI ("[iss] ISS initialization complete (sector=%d)", g_iss_sector);
  return 1;
}

/* ============ NPC Encounter Handler ============ */

void
h_handle_npc_encounters (db_t *db, client_ctx_t *ctx, int new_sector_id)
{
  if (!db || !ctx || new_sector_id <= 0)
    {
      LOGE ("h_handle_npc_encounters: Invalid input.");
      return;
    }

  /* 10% chance of a generic NPC encounter */
  if (rand () % 10 == 0)
    {
      json_t *payload = json_object ();

      if (!payload)
	{
	  LOGE ("h_handle_npc_encounters: Out of memory for event payload.");
	  return;
	}
      json_object_set_new (payload, "player_id",
			   json_integer (ctx->player_id));
      json_object_set_new (payload, "sector_id",
			   json_integer (new_sector_id));
      json_object_set_new (payload, "npc_type", json_string ("Generic NPC"));
      json_object_set_new (payload, "message",
			   json_string
			   ("A generic NPC has been encountered!"));

      db_log_engine_event (time (NULL),
			   "npc.encounter",
			   "player",
			   ctx->player_id, new_sector_id, payload, NULL);
      json_decref (payload);
      LOGI
	("h_handle_npc_encounters: Generic NPC encounter logged for player %d in sector %d.",
	 ctx->player_id, new_sector_id);
    }
}

/* ============ ISS Security Response Helpers ============ */

int
db_get_stardock_sector (db_t *db)
{
  int *sectors = NULL, count = 0, result = 0;
  if (!db || db_combat_get_stardock_locations (db, &sectors, &count) != 0)
    return 0;
  if (count > 0) result = sectors[0];
  free (sectors);
  return result;
}

int
db_get_iss_player (db_t *db, int *out_player_id, int *out_sector)
{
  if (!db || !out_player_id || !out_sector) return 0;
  db_error_t err;
  db_error_clear (&err);
  db_res_t *res = NULL;
  const char *query =
    "SELECT player_id, COALESCE(sector_id, 0) FROM players "
    "WHERE lower(name) IN ('iss','interpolar security station',"
    "'federation security','federation administrator') "
    "ORDER BY CASE lower(name) WHEN 'iss' THEN 0 "
    "WHEN 'interpolar security station' THEN 1 "
    "WHEN 'federation security' THEN 2 ELSE 3 END, player_id LIMIT 1";
  if (!db_query (db, query, NULL, 0, &res, &err) || !res)
    return 0;
  int found = db_res_step (res, &err) ? 1 : 0;
  if (found)
    {
      *out_player_id = db_res_col_i32 (res, 0, &err);
      *out_sector = db_res_col_i32 (res, 1, &err);
    }
  db_res_finalize (res);
  return found;
}

void
iss_move_to (db_t *db, int sector_id, int warp_enabled, const char *reason)
{
  (void) warp_enabled;
  if (!db || sector_id <= 0 || g_iss_id <= 0) return;
  int ship_id = h_get_active_ship_id (db, g_iss_id);
  if (ship_id <= 0) return;
  int next = nav_next_hop (db, g_iss_sector, sector_id);
  if (next <= 0) return;
  if (repo_universe_update_ship_sector (db, ship_id, next) == 0)
    {
      (void) repo_universe_update_player_sector (db, g_iss_id, next);
      g_iss_sector = next;
      LOGI ("[iss] moved ship %d to sector %d (%s)", ship_id, next,
            reason ? reason : "patrol");
    }
}

int
iss_try_consume_summon (db_t *db)
{
  (void) db;
  /* Security incidents are durable and consumed by iss_patrol_step.  The old
   * summon stub is intentionally a no-op so transient duplicate scheduler
   * calls cannot create duplicate dispatches. */
  return 0;
}

void
iss_patrol_step (db_t *db)
{
  if (!db) return;
  db_error_t err;
  db_error_clear (&err);
  db_res_t *incidents = NULL;
  const char *query =
    "SELECT incident_id, offender_player_id, origin_sector_id "
    "FROM npc_security_incidents "
    "WHERE status IN ('open','dispatched','pursuing') "
    "AND expires_at > CURRENT_TIMESTAMP "
    "ORDER BY created_at, incident_id LIMIT 16";
  if (!db_query (db, query, NULL, 0, &incidents, &err) || !incidents)
    return;
  int iss_ship = h_get_active_ship_id (db, g_iss_id);
  while (db_res_step (incidents, &err))
    {
      int64_t incident_id = db_res_col_i64 (incidents, 0, &err);
      int offender = db_res_col_i32 (incidents, 1, &err);
      int origin = db_res_col_i32 (incidents, 2, &err);
      if (g_iss_sector != origin)
        {
          iss_move_to (db, origin, 1, "security incident");
          continue;
        }
      if (iss_ship > 0)
        {
          int target_ship = h_get_active_ship_id (db, offender);
          if (target_ship > 0 && target_ship != iss_ship)
            {
              char action_key[128];
              snprintf (action_key, sizeof action_key,
                        "iss:response:%" PRId64 ":%lld", incident_id,
                        (long long) time (NULL) / 30);
              if (repo_npc_action_claim (db, action_key, "ISS", "attack",
                                         iss_ship, offender, origin,
                                         "{}") == 1)
                {
                  int attack_rc = npc_combat_attack_ship
                    (db, iss_ship, target_ship, origin);
                  (void) repo_npc_action_complete
                    (db, action_key,
                     attack_rc == 0 ? "completed" : "failed", "{}");
                }
            }
        }
      char sql[512];
      if (sql_build (db,
          "UPDATE npc_security_incidents SET status='pursuing' "
          "WHERE incident_id={1} AND status IN ('open','dispatched','pursuing')",
          sql, sizeof sql) == 0)
        (void) db_exec (db, sql, (db_bind_t[]){db_bind_i64(incident_id)}, 1,
                        &err);
    }
  db_res_finalize (incidents);
}
