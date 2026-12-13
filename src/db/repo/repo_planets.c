#define TW_DB_INTERNAL 1
#include "db_int.h"
#include "repo_planets.h"
#include "repo_corporation.h"
#include "repo_cargo.h"
#include "repo_ships.h"
#include "repo_cmd.h"
#include "repo_ports.h"
#include "db/sql_driver.h"
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <limits.h>

int db_planets_sync_id_sequence(db_t *db) {
    db_error_t err;
    if (!db_tx_begin(db, DB_TX_DEFAULT, &err)) return -1;

    /* Serialize reconciliation with planet inserts. Sequence values are not
       transactional, so preserve the current sequence value as well as MAX. */
    if (!db_exec(db, "LOCK TABLE public.planets IN ACCESS EXCLUSIVE MODE", NULL, 0, &err)) {
        db_tx_rollback(db, NULL);
        return -1;
    }

    const char *sql = "SELECT setval('public.planets_planet_id_seq', "
                      "GREATEST(COALESCE((SELECT MAX(planet_id) FROM public.planets), 1), last_value), TRUE) "
                      "FROM public.planets_planet_id_seq";
    if (!db_exec(db, sql, NULL, 0, &err)) {
        db_tx_rollback(db, NULL);
        return -1;
    }
    if (!db_tx_commit(db, &err)) {
        db_tx_rollback(db, NULL);
        return -1;
    }
    return 0;
}

int db_planets_get_ship_sector(db_t *db, int ship_id, int *sector_id) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q6 */
    const char *q6 = "SELECT sector_id FROM ships WHERE ship_id={1};";
    char sql[512]; sql_build(db, q6, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(ship_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *sector_id = db_res_col_int(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_attack_info(db_t *db, int planet_id, int *sector_id, int *owner_id, int *fighters) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q7 */
    const char *q7 = "SELECT sector_id, owner_id, fighters FROM planets WHERE planet_id={1};";
    char sql[512]; sql_build(db, q7, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *sector_id = db_res_col_int(res, 0, &err);
        *owner_id = db_res_col_int(res, 1, &err);
        *fighters = db_res_col_int(res, 2, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_ship_fighters(db_t *db, int ship_id, int *fighters) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q8 */
    const char *q8 = "SELECT fighters FROM ships WHERE ship_id={1};";
    char sql[512]; sql_build(db, q8, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(ship_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *fighters = db_res_col_int(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_citadel_defenses(db_t *db, int planet_id, int *level, int *shields, int *reaction) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q9 */
    const char *q9 = "SELECT level, planetaryShields, militaryReactionLevel FROM citadels WHERE planet_id={1};";
    char sql[512]; sql_build(db, q9, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *level = db_res_col_int(res, 0, &err);
        *shields = db_res_col_int(res, 1, &err);
        *reaction = db_res_col_int(res, 2, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_citadel_defenses_ex(db_t *db, int planet_id,
                                      bool *has_active_defenses, int *level,
                                      int *shields, int *reaction) {
    if (!db || planet_id <= 0 || !has_active_defenses || !level || !shields
        || !reaction)
        return ERR_INVALID_ARG;
    *has_active_defenses = false;
    *level = *shields = *reaction = 0;
    const char *query =
        "SELECT COALESCE(level,0), COALESCE(planetaryShields,0), "
        "COALESCE(militaryReactionLevel,0) FROM citadels WHERE planet_id={1};";
    char sql[512];
    if (sql_build(db, query, sql, sizeof sql) != 0)
        return ERR_DB_QUERY_FAILED;
    db_res_t *res = NULL;
    db_error_t err = {0};
    if (!db_query(db, sql, (db_bind_t[]){db_bind_i64(planet_id)}, 1,
                  &res, &err))
        return err.code ? err.code : ERR_DB_QUERY_FAILED;
    if (!db_res_step(res, &err)) {
        db_res_finalize(res);
        return err.code ? err.code : 0;
    }
    *level = db_res_col_int(res, 0, &err);
    *shields = db_res_col_int(res, 1, &err);
    *reaction = db_res_col_int(res, 2, &err);
    db_res_finalize(res);
    if (err.code)
        return err.code;
    *has_active_defenses = *shields > 0 || *reaction > 0;
    return 0;
}

int db_planets_update_citadel_shields(db_t *db, int planet_id, int new_shields) {
    db_error_t err;
    /* SQL_VERBATIM: Q10 */
    const char *q10 = "UPDATE citadels SET planetaryShields={1} WHERE planet_id={2};";
    char sql[512]; sql_build(db, q10, sql, sizeof(sql));
    if (db_exec(db, sql, (db_bind_t[]){ db_bind_i64(new_shields), db_bind_i64(planet_id) }, 2, &err)) return 0;
    return -1;
}

int db_planets_consume_citadel_shields(db_t *db, int planet_id,
                                      int expected_shields, int amount,
                                      int *remaining) {
    if (!db || planet_id <= 0 || expected_shields < 0 || amount <= 0
        || expected_shields < amount || !remaining)
        return ERR_INVALID_ARG;
    const char *query =
        "UPDATE citadels SET planetaryShields=planetaryShields-{1} "
        "WHERE planet_id={2} AND COALESCE(planetaryShields,0)={3} "
        "AND COALESCE(planetaryShields,0)>={1};";
    char sql[512];
    if (sql_build(db, query, sql, sizeof sql) != 0)
        return ERR_DB_QUERY_FAILED;
    db_error_t err = {0};
    int64_t rows = 0;
    if (!db_exec_rows_affected(db, sql,
                               (db_bind_t[]){db_bind_i64(amount),
                                             db_bind_i64(planet_id),
                                             db_bind_i64(expected_shields)},
                               3, &rows, &err))
        return err.code ? err.code : ERR_DB_QUERY_FAILED;
    if (rows != 1)
        return ERR_DB_BUSY;
    *remaining = expected_shields - amount;
    return 0;
}

int db_planets_update_ship_fighters(db_t *db, int ship_id, int loss) {
    if (!db || ship_id <= 0 || loss < 0) return -1;
    db_error_t err;
    int64_t rows = 0;
    /* SQL_VERBATIM: Q11 */
    const char *q11 = "UPDATE ships SET fighters = COALESCE(fighters, 0) - {1} WHERE ship_id = {2} AND COALESCE(fighters, 0) >= {1};";
    char sql[512];
    if (sql_build(db, q11, sql, sizeof(sql)) != 0) return -1;
    if (db_exec_rows_affected(db, sql,
                              (db_bind_t[]){ db_bind_i64(loss), db_bind_i64(ship_id) },
                              2, &rows, &err) && rows == 1) return 0;
    return -1;
}

int db_planets_lose_fighters(db_t *db, int planet_id, int loss) {
    if (!db || planet_id <= 0 || loss < 0) return -1;
    db_error_t err;
    int64_t rows = 0;
    /* SQL_VERBATIM: Q13 */
    const char *q13 = "UPDATE planets SET fighters = COALESCE(fighters, 0) - {1} WHERE planet_id = {2} AND COALESCE(fighters, 0) >= {1};";
    char sql[512];
    if (sql_build(db, q13, sql, sizeof(sql)) != 0) return -1;
    if (db_exec_rows_affected(db, sql,
                              (db_bind_t[]){ db_bind_i64(loss), db_bind_i64(planet_id) },
                              2, &rows, &err) && rows == 1) return 0;
    return -1;
}

int db_planets_is_commodity_illegal(db_t *db, const char *code, bool *illegal) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q14 */
    const char *q14 = "SELECT illegal FROM commodities WHERE code = {1} LIMIT 1";
    char sql[512]; sql_build(db, q14, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_text(code) }, 1, &res, &err)) {
        if (db_res_step(res, &err)) *illegal = (db_res_col_i32(res, 0, &err) != 0);
        else *illegal = false;
        db_res_finalize(res);
        return 0;
    }
    return -1;
}

int db_planets_get_sector(db_t *db, int planet_id, int *sector_id) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q15 */
    const char *q15 = "SELECT sector_id FROM planets WHERE planet_id = {1}";
    char sql[512]; sql_build(db, q15, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *sector_id = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_owner_info(db_t *db, int planet_id, int *owner_id, char **owner_type) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q16 */
    const char *q16 = "SELECT owner_id, owner_type FROM planets WHERE planet_id = {1};";
    char sql[512]; sql_build(db, q16, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *owner_id = db_res_col_i32(res, 0, &err);
        const char *ot = db_res_col_text(res, 1, &err);
        *owner_type = ot ? strdup(ot) : NULL;
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_owner_info_for_update(db_t *db, int planet_id,
                                        int *owner_id, char **owner_type) {
    if (!db || planet_id <= 0 || !owner_id || !owner_type
        || db->tx_nest_level <= 0)
        return ERR_INVALID_ARG;
    *owner_type = NULL;
    db_res_t *res = NULL;
    db_error_t err = {0};
    const char *query = "SELECT owner_id, owner_type FROM planets WHERE planet_id = {1} FOR UPDATE;";
    char sql[512];
    if (sql_build(db, query, sql, sizeof(sql)) != 0)
        return ERR_DB_QUERY_FAILED;
    if (!db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1,
                  &res, &err))
        return err.code ? err.code : ERR_DB_QUERY_FAILED;
    if (!db_res_step(res, &err)) {
        db_res_finalize(res);
        return err.code ? err.code : ERR_DB_NOT_FOUND;
    }
    *owner_id = db_res_col_i32(res, 0, &err);
    const char *type = db_res_col_text(res, 1, &err);
    if (type)
        *owner_type = strdup(type);
    db_res_finalize(res);
    if (err.code != 0 || (type && !*owner_type)) {
        free(*owner_type);
        *owner_type = NULL;
        return err.code ? err.code : ERR_DB_NOMEM;
    }
    return 0;
}

int
repo_planets_emancipate (db_t *db, int planet_id, int player_id,
                         int64_t *population_out)
{
    if (!db || planet_id <= 0 || player_id <= 0 || !population_out)
        return ERR_INVALID_ARG;
    *population_out = 0;
    db_error_t err = {0};
    if (!db_tx_begin(db, DB_TX_DEFAULT, &err))
        return err.code ? err.code : ERR_DB_TX;

    int owner_id = 0;
    char *owner_type = NULL;
    int rc = db_planets_get_owner_info_for_update(db, planet_id, &owner_id,
                                                   &owner_type);
    if (rc != 0) {
        db_tx_rollback(db, &err);
        free(owner_type);
        return rc;
    }
    bool authorized = false;
    if (owner_type && strcmp(owner_type, "player") == 0)
        authorized = owner_id == player_id;
    else if (owner_type && (strcmp(owner_type, "corp") == 0
                            || strcmp(owner_type, "corporation") == 0)) {
        char role[32] = {0};
        rc = repo_corp_lock_member_role(db, owner_id, player_id,
                                        role, sizeof(role));
        authorized = rc == 0 && (strcasecmp(role, "Leader") == 0
                                 || strcasecmp(role, "Officer") == 0);
    }
    free(owner_type);
    if (!authorized) {
        db_tx_rollback(db, &err);
        return ERR_PERMISSION_DENIED;
    }

    const char *update =
      "UPDATE planets SET population_type='COLONIST', slave_unrest_stopped=FALSE, "
      "slave_unrest_next_at=NULL, slave_unrest_stoppage_until=NULL, "
      "slave_unrest_last_event_at=NULL "
      "WHERE planet_id={1} AND population_type='SLAVE';";
    char sql[512];
    int64_t rows = 0;
    if (sql_build(db, update, sql, sizeof(sql)) != 0
        || !db_exec_rows_affected(db, sql, (db_bind_t[]){db_bind_i32(planet_id)},
                                  1, &rows, &err)
        || rows != 1) {
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_CONSTRAINT;
    }
    const char *count_query =
      "SELECT COALESCE(population,0) FROM planets WHERE planet_id={1};";
    if (sql_build(db, count_query, sql, sizeof(sql)) != 0) {
        db_tx_rollback(db, &err);
        return ERR_DB_QUERY_FAILED;
    }
    db_res_t *res = NULL;
    if (!db_query(db, sql, (db_bind_t[]){db_bind_i32(planet_id)}, 1, &res,
                  &err) || !db_res_step(res, &err)) {
        if (res) db_res_finalize(res);
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_QUERY_FAILED;
    }
    int64_t population = db_res_col_i64(res, 0, &err);
    db_res_finalize(res);
    if (err.code || !db_tx_commit(db, &err)) {
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_TX;
    }
    *population_out = population;
  return 0;
}

int
repo_planets_harvest (db_t *db, int player_id, int ship_id, int planet_id,
                      int64_t harvested_out[3], int64_t *holds_remaining_out)
{
  if (!db || player_id <= 0 || ship_id <= 0 || planet_id <= 0
      || !harvested_out || !holds_remaining_out)
    return ERR_INVALID_ARG;
  memset (harvested_out, 0, sizeof (int64_t) * 3);
  *holds_remaining_out = 0;
  db_error_t err = {0};
  if (!db_tx_begin (db, DB_TX_DEFAULT, &err))
    return err.code ? err.code : ERR_DB_TX;

  const char *select_template =
    "SELECT p.owner_id, COALESCE(p.owner_type,''), p.sector_id, "
    "pl.ship_id, COALESCE(pl.lastplanet,0), s.sector_id, COALESCE(s.onplanet,FALSE) "
    "FROM planets p JOIN players pl ON pl.player_id={1} "
    "JOIN ships s ON s.ship_id=pl.ship_id "
    "WHERE p.planet_id={2} AND pl.ship_id={3}";
  char lock_clause[96], query_template[1024], sql[1024];
  if (sql_for_update_of (db, "p, pl, s", lock_clause,
                         sizeof (lock_clause)) != 0
      || snprintf (query_template, sizeof (query_template), "%s%s;",
                   select_template, lock_clause) >= (int) sizeof (query_template)
      || sql_build (db, query_template, sql, sizeof (sql)) != 0)
    {
      db_tx_rollback (db, &err);
      return ERR_DB_QUERY_FAILED;
    }
  db_res_t *res = NULL;
  if (!db_query (db, sql,
                 (db_bind_t[]){db_bind_i32 (player_id),
                               db_bind_i32 (planet_id),
                               db_bind_i32 (ship_id)}, 3, &res, &err))
    {
      db_tx_rollback (db, &err);
      return err.code ? err.code : ERR_DB_QUERY_FAILED;
    }
  if (!db_res_step (res, &err))
    {
      db_res_finalize (res);
      db_tx_rollback (db, &err);
      return err.code ? err.code : ERR_DB_NOT_FOUND;
    }
  int owner_id = db_res_col_i32 (res, 0, &err);
  const char *owner_type_text = db_res_col_text (res, 1, &err);
  char owner_type[24] = {0};
  if (owner_type_text)
    snprintf (owner_type, sizeof (owner_type), "%s", owner_type_text);
  int planet_sector = db_res_col_i32 (res, 2, &err);
  int active_ship_id = db_res_col_i32 (res, 3, &err);
  int landed_planet = db_res_col_i32 (res, 4, &err);
  int ship_sector = db_res_col_i32 (res, 5, &err);
  bool onplanet = db_res_col_bool (res, 6, &err);
  db_res_finalize (res);
  if (err.code)
    {
      db_tx_rollback (db, &err);
      return err.code;
    }
  if (active_ship_id != ship_id || landed_planet != planet_id || !onplanet
      || ship_sector != planet_sector)
    {
      db_tx_rollback (db, &err);
      return ERR_PERMISSION_DENIED;
    }

  bool authorized = strcmp (owner_type, "player") == 0
    && owner_id == player_id;
  if (!authorized && (strcmp (owner_type, "corp") == 0
                      || strcmp (owner_type, "corporation") == 0))
    {
      char role[32] = {0};
      int role_rc = repo_corp_lock_member_role (db, owner_id, player_id,
                                                role, sizeof (role));
      authorized = role_rc == 0 && (strcasecmp (role, "Leader") == 0
                                     || strcasecmp (role, "Officer") == 0);
    }
  if (!authorized)
    {
      db_tx_rollback (db, &err);
      return ERR_PERMISSION_DENIED;
    }

  int ignored_ore = 0, ignored_org = 0, ignored_equ = 0;
  int ignored_col = 0, ignored_slv = 0, ignored_wpn = 0, ignored_drg = 0;
  int holds = 0;
  int rc = repo_ships_get_cargo_and_holds (db, ship_id, &ignored_ore,
                                           &ignored_org, &ignored_equ,
                                           &ignored_col, &ignored_slv,
                                           &ignored_wpn, &ignored_drg, &holds);
  int64_t cargo_total = 0;
  if (rc == 0)
    rc = repo_cargo_get_total (db, ship_id, &cargo_total);
  if (rc != 0 || holds < 0 || cargo_total > holds)
    {
      db_tx_rollback (db, &err);
      return rc ? rc : ERR_DB_CONSTRAINT;
    }

  static const char *codes[] = {"ORE", "ORG", "EQU"};
  int64_t available_holds = (int64_t) holds - cargo_total;
  int64_t staged[3] = {0, 0, 0};
  for (size_t i = 0; i < 3 && available_holds > 0; ++i)
    {
      int stock = 0, stock_capacity = 0;
      rc = db_planets_get_market_move_info (db, planet_id, codes[i],
                                             &stock, &stock_capacity);
      if (rc != 0)
        {
          db_tx_rollback (db, &err);
          return ERR_DB_QUERY_FAILED;
        }
      (void) stock_capacity;
      int64_t take = stock < available_holds ? stock : available_holds;
      if (take <= 0)
        continue;
      rc = db_ports_decrement_stock (db, "planet", planet_id, codes[i],
                                     (int) take, (int64_t) time (NULL));
      if (rc == 0)
        rc = repo_cargo_add (db, ship_id, codes[i], take, NULL);
      if (rc == 0)
        rc = repo_cargo_sync_legacy_columns (db, ship_id);
      if (rc != 0)
        {
          db_tx_rollback (db, &err);
          return rc;
        }
      staged[i] = take;
      available_holds -= take;
    }

  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, &err);
      return err.code ? err.code : ERR_DB_TX;
    }
  memcpy (harvested_out, staged, sizeof staged);
  *holds_remaining_out = available_holds;
  return 0;
}

int
repo_planets_deposit_slaves (db_t *db, int player_id, int ship_id,
                             int planet_id, int64_t quantity,
                             int64_t *population_out)
{
  if (!db || player_id <= 0 || ship_id <= 0 || planet_id <= 0
      || quantity <= 0 || !population_out)
    return ERR_INVALID_ARG;
  *population_out = 0;
  db_error_t err = {0};
  if (!db_tx_begin (db, DB_TX_DEFAULT, &err))
    return err.code ? err.code : ERR_DB_TX;

  const char *select_template =
    "SELECT p.owner_id, COALESCE(p.owner_type,''), p.sector_id, "
    "COALESCE(p.population_type,'UNPOPULATED'), pl.ship_id, "
    "COALESCE(pl.lastplanet,0), s.sector_id, COALESCE(s.onplanet,FALSE), "
    "COALESCE(ab.is_evil,FALSE), COALESCE(p.population,0), "
    "COALESCE(p.colonists_unassigned,0)+COALESCE(p.colonists_ore,0)+ "
    "COALESCE(p.colonists_org,0)+COALESCE(p.colonists_eq,0)+ "
    "COALESCE(p.colonists_weapons,0) "
    "FROM planets p JOIN players pl ON pl.player_id={1} "
    "JOIN ships s ON s.ship_id=pl.ship_id "
    "LEFT JOIN alignment_band ab ON pl.alignment BETWEEN ab.min_align AND ab.max_align "
    "WHERE p.planet_id={2} AND pl.ship_id={3}";
  char lock_clause[96], query_template[1536], sql[1536];
  if (sql_for_update_of (db, "p, pl, s", lock_clause,
                         sizeof (lock_clause)) != 0
      || snprintf (query_template, sizeof (query_template), "%s%s;",
                   select_template, lock_clause) >= (int) sizeof (query_template)
      || sql_build (db, query_template, sql, sizeof (sql)) != 0)
    {
      db_tx_rollback (db, &err);
      return ERR_DB_QUERY_FAILED;
    }
  db_res_t *res = NULL;
  if (!db_query (db, sql,
                 (db_bind_t[]){db_bind_i32 (player_id),
                               db_bind_i32 (planet_id),
                               db_bind_i32 (ship_id)}, 3, &res, &err))
    {
      db_tx_rollback (db, &err);
      return err.code ? err.code : ERR_DB_QUERY_FAILED;
    }
  if (!db_res_step (res, &err))
    {
      db_res_finalize (res);
      db_tx_rollback (db, &err);
      return err.code ? err.code : ERR_DB_NOT_FOUND;
    }
  int owner_id = db_res_col_i32 (res, 0, &err);
  const char *owner_type_text = db_res_col_text (res, 1, &err);
  char owner_type[24] = {0};
  if (owner_type_text)
    snprintf (owner_type, sizeof (owner_type), "%s", owner_type_text);
  int planet_sector = db_res_col_i32 (res, 2, &err);
  const char *population_type_text = db_res_col_text (res, 3, &err);
  char population_type[24] = {0};
  if (population_type_text)
    snprintf (population_type, sizeof (population_type), "%s",
              population_type_text);
  int active_ship_id = db_res_col_i32 (res, 4, &err);
  int landed_planet_id = db_res_col_i32 (res, 5, &err);
  int ship_sector = db_res_col_i32 (res, 6, &err);
  bool onplanet = db_res_col_bool (res, 7, &err);
  bool is_evil = db_res_col_bool (res, 8, &err);
  int64_t population = db_res_col_i64 (res, 9, &err);
  int64_t allocated_population = db_res_col_i64 (res, 10, &err);
  db_res_finalize (res);
  if (err.code)
    {
      db_tx_rollback (db, &err);
      return err.code;
    }
  if (!is_evil)
    {
      db_tx_rollback (db, &err);
      return ERR_PERMISSION_DENIED;
    }
  if (!((strcmp (population_type, "SLAVE") == 0)
        || (strcmp (population_type, "UNPOPULATED") == 0)))
    {
      db_tx_rollback (db, &err);
      return ERR_DB_CONSTRAINT;
    }
  if (active_ship_id != ship_id || landed_planet_id != planet_id || !onplanet
      || ship_sector != planet_sector)
    {
      db_tx_rollback (db, &err);
      return ERR_PERMISSION_DENIED;
    }
  bool authorized = strcmp (owner_type, "player") == 0
    && owner_id == player_id;
  if (!authorized && (strcmp (owner_type, "corp") == 0
                      || strcmp (owner_type, "corporation") == 0))
    {
      char role[32] = {0};
      authorized = repo_corp_lock_member_role (db, owner_id, player_id,
                                                role, sizeof (role)) == 0;
    }
  if (!authorized)
    {
      db_tx_rollback (db, &err);
      return ERR_PERMISSION_DENIED;
    }

  int rc = repo_cargo_add (db, ship_id, "SLV", -quantity, NULL);
  if (rc == 0)
    rc = repo_cargo_sync_legacy_columns (db, ship_id);
  if (rc != 0)
    {
      db_tx_rollback (db, &err);
      return rc;
    }
  const char *update =
    "UPDATE planets SET population=GREATEST(COALESCE(population,0), {1})+{2}, "
    "colonists_unassigned=COALESCE(colonists_unassigned,0)+{2}, "
    "population_type='SLAVE' "
    "WHERE planet_id={3} AND population_type IN ('SLAVE','UNPOPULATED');";
  if (sql_build (db, update, sql, sizeof (sql)) != 0)
    {
      db_tx_rollback (db, &err);
      return ERR_DB_QUERY_FAILED;
    }
  int64_t population_base = population > allocated_population
    ? population : allocated_population;
  int64_t next_population = 0;
  if (__builtin_add_overflow (population_base, quantity, &next_population))
    {
      db_tx_rollback (db, &err);
      return ERR_INVALID_ARG;
    }
  int64_t rows = 0;
  if (!db_exec_rows_affected (db, sql,
        (db_bind_t[]){db_bind_i64 (allocated_population),
                      db_bind_i64 (quantity), db_bind_i32 (planet_id)},
        3, &rows, &err) || rows != 1)
    {
      db_tx_rollback (db, &err);
      return err.code ? err.code : ERR_DB_CONSTRAINT;
    }
  if (!db_tx_commit (db, &err))
    {
      db_tx_rollback (db, &err);
      return err.code ? err.code : ERR_DB_TX;
    }
  *population_out = next_population;
  return 0;
}

int db_planets_rename(db_t *db, int planet_id, const char *new_name) {
    db_error_t err;
    /* SQL_VERBATIM: Q17 */
    const char *q17 = "UPDATE planets SET name = {1} WHERE planet_id = {2};";
    char sql[512]; sql_build(db, q17, sql, sizeof(sql));
    if (db_exec(db, sql, (db_bind_t[]){ db_bind_text(new_name), db_bind_i64(planet_id) }, 2, &err)) return 0;
    return -1;
}

int db_planets_get_land_info(db_t *db, int planet_id, int *sector_id, int *owner_id, char **owner_type) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q18 */
    const char *q18 = "SELECT sector_id, owner_id, owner_type FROM planets WHERE planet_id = {1};";
    char sql[512]; sql_build(db, q18, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *sector_id = db_res_col_i32(res, 0, &err);
        *owner_id = db_res_col_i32(res, 1, &err);
        const char *ot = db_res_col_text(res, 2, &err);
        *owner_type = ot ? strdup(ot) : NULL;
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_check_player_exists(db_t *db, int player_id, bool *exists) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q19 */
    const char *q19 = "SELECT player_id FROM players WHERE player_id={1}";
    char sql[512]; sql_build(db, q19, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(player_id) }, 1, &res, &err)) {
        *exists = db_res_step(res, &err);
        db_res_finalize(res);
        return 0;
    }
    return -1;
}

int db_planets_check_corp_exists(db_t *db, int corp_id, bool *exists) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q20 */
    const char *q20 = "SELECT corporation_id FROM corporations WHERE corporation_id={1}";
    char sql[512]; sql_build(db, q20, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(corp_id) }, 1, &res, &err)) {
        *exists = db_res_step(res, &err);
        db_res_finalize(res);
        return 0;
    }
    return -1;
}

int db_planets_transfer_ownership(db_t *db, int planet_id, int target_id, const char *target_type) {
    db_error_t err;
    /* SQL_VERBATIM: Q21 */
    const char *q21 = "UPDATE planets SET owner_id = {1}, owner_type = {2} WHERE planet_id = {3};";
    char sql[512]; sql_build(db, q21, sql, sizeof(sql));
    if (db_exec(db, sql, (db_bind_t[]){ db_bind_i64(target_id), db_bind_text(target_type), db_bind_i64(planet_id) }, 3, &err)) return 0;
    return -1;
}

int db_planets_get_citadel_level(db_t *db, int planet_id, int *level) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q22 */
    const char *q22 = "SELECT level FROM citadels WHERE planet_id = {1};";
    char sql[512]; sql_build(db, q22, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *level = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_add_treasury(db_t *db, int planet_id, int amount) {
    if (!db || planet_id <= 0 || amount <= 0) return -1;
    db_error_t err;
    int64_t rows = 0;
    /* SQL_VERBATIM: Q23 */
    const char *q23 = "UPDATE citadels SET treasury = COALESCE(treasury, 0) + {1} WHERE planet_id = {2};";
    char sql[512];
    if (sql_build(db, q23, sql, sizeof(sql)) != 0) return -1;
    if (db_exec_rows_affected(db, sql,
                              (db_bind_t[]){ db_bind_i64(amount), db_bind_i64(planet_id) },
                              2, &rows, &err) && rows == 1) return 0;
    return -1;
}

int db_planets_get_treasury(db_t *db, int planet_id, long long *balance) {
    db_res_t *res = NULL;
    db_error_t err = {0};
    /* SQL_VERBATIM: Q24 */
    const char *q24 = "SELECT COALESCE(treasury, 0) FROM citadels WHERE planet_id = {1};";
    char sql[512];
    if (!db || !balance || planet_id <= 0
        || sql_build(db, q24, sql, sizeof(sql)) != 0) return -1;
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *balance = db_res_col_i64(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_citadel_info(db_t *db, int planet_id, int *level, long long *treasury) {
    db_res_t *res = NULL;
    db_error_t err = {0};
    /* SQL_VERBATIM: Q25 */
    const char *q25 = "SELECT level, COALESCE(treasury, 0) FROM citadels WHERE planet_id = {1};";
    char sql[512];
    if (!db || !level || !treasury || planet_id <= 0
        || sql_build(db, q25, sql, sizeof(sql)) != 0) return -1;
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *level = db_res_col_i32(res, 0, &err);
        *treasury = db_res_col_i64(res, 1, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_deduct_treasury(db_t *db, int planet_id, int amount) {
    if (!db || planet_id <= 0 || amount <= 0) return -1;
    db_error_t err;
    int64_t rows = 0;
    /* SQL_VERBATIM: Q26 */
    const char *q26 = "UPDATE citadels SET treasury = COALESCE(treasury, 0) - {1} WHERE planet_id = {2} AND COALESCE(treasury, 0) >= {1};";
    char sql[512];
    if (sql_build(db, q26, sql, sizeof(sql)) != 0) return -1;
    if (db_exec_rows_affected(db, sql,
                              (db_bind_t[]){ db_bind_i64(amount), db_bind_i64(planet_id) },
                              2, &rows, &err) && rows == 1) return 0;
    return -1;
}

int db_planets_lookup_genesis_idem(db_t *db, const char *key, char **prev_json) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q27 */
    const char *q27 = "SELECT response FROM idempotency WHERE key = {1} AND cmd = 'planet.genesis_create';";
    char sql[512]; sql_build(db, q27, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_text(key) }, 1, &res, &err) && db_res_step(res, &err)) {
        const char *tmp = db_res_col_text(res, 0, &err);
        *prev_json = tmp ? strdup(tmp) : NULL;
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_is_msl_sector(db_t *db, int sector_id, bool *is_msl) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q28 */
    const char *q28 = "SELECT 1 FROM msl_sectors WHERE sector_id = {1};";
    char sql[512]; sql_build(db, q28, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(sector_id) }, 1, &res, &err)) {
        *is_msl = db_res_step(res, &err);
        db_res_finalize(res);
        return 0;
    }
    return -1;
}

int db_planets_count_in_sector(db_t *db, int sector_id, int *count) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q29 */
    const char *q29 = "SELECT COUNT(*) FROM planets WHERE sector_id = {1};";
    char sql[512]; sql_build(db, q29, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(sector_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *count = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_ship_genesis(db_t *db, int ship_id, int *torps) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q30 */
    const char *q30 = "SELECT genesis FROM ships WHERE ship_id = {1};";
    char sql[512]; sql_build(db, q30, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(ship_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *torps = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_type_weights(db_t *db, json_t **weights_array) {
    db_res_t *res = NULL;
    db_error_t err;
    *weights_array = json_array();
    /* SQL_VERBATIM: Q31 */
    const char *q31 = "SELECT code, genesis_weight FROM planettypes ORDER BY planettypes_id;";
    if (db_query(db, q31, NULL, 0, &res, &err)) {
        while (db_res_step(res, &err)) {
            json_t *entry = json_object();
            json_object_set_new(entry, "code", json_string(db_res_col_text(res, 0, &err)));
            json_object_set_new(entry, "weight", json_integer(db_res_col_i32(res, 1, &err)));
            json_array_append_new(*weights_array, entry);
        }
        db_res_finalize(res);
        return 0;
    }
    return -1;
}

int db_planets_get_type_id_by_code(db_t *db, const char *code, int *type_id) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q32 */
    const char *q32 = "SELECT planettypes_id FROM planettypes WHERE code = {1};";
    char sql[512]; sql_build(db, q32, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_text(code) }, 1, &res, &err) && db_res_step(res, &err)) {
        *type_id = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_create(db_t *db, int sector_id, const char *name, int owner_id, const char *owner_type, const char *class_str, int type_id, long long ts, int created_by, int64_t *new_id) {
    db_error_t err;
    /* SQL_VERBATIM: Q33 */
    const char *q33 = "INSERT INTO planets (sector_id, name, owner_id, owner_type, class, type, created_at, created_by, genesis_flag) VALUES ({1}, {2}, {3}, {4}, {5}, {6}, {7}, {8}, TRUE)";
    char sql[1024]; sql_build(db, q33, sql, sizeof(sql));
    db_bind_t params[] = {
        db_bind_i64 (sector_id), db_bind_text (name), db_bind_i64 (owner_id),
        db_bind_text (owner_type), db_bind_text (class_str), db_bind_i64 (type_id),
        db_bind_timestamp_text (ts), db_bind_i64 (created_by)
    };
    if (db_exec_insert_id(db, sql, params, 8, "planet_id", new_id, &err)) {
        /* New planets begin with the built-in commodity capacities of their class.
         * These rows also define which goods the planet accepts. */
        db_res_t *type_res = NULL;
        char type_sql[256];
        sql_build(db, "SELECT maxore, maxorganics, maxequipment FROM planettypes WHERE planettypes_id = {1}", type_sql, sizeof(type_sql));
        if (!db_query(db, type_sql,
                      (db_bind_t[]){db_bind_i64(type_id)}, 1, &type_res, &err) ||
            !db_res_step(type_res, &err)) {
            if (type_res) db_res_finalize(type_res);
            return -1;
        }
        int capacities[] = {db_res_col_i32(type_res, 0, &err),
                            db_res_col_i32(type_res, 1, &err),
                            db_res_col_i32(type_res, 2, &err)};
        db_res_finalize(type_res);
        const char *codes[] = {"ORE", "ORG", "EQU"};
        char capacity_stmt[512];
        sql_build(db, "INSERT INTO planet_goods (planet_id, commodity, quantity, max_capacity, production_rate) VALUES ({1}, {2}, 0, {3}, 0)", capacity_stmt, sizeof(capacity_stmt));
        for (int i = 0; i < 3; i++) {
            if (!db_exec(db, capacity_stmt,
                         (db_bind_t[]){db_bind_i64(*new_id), db_bind_text(codes[i]), db_bind_i64(capacities[i])}, 3, &err)) return -1;
        }
        if (db_planets_upsert_stock(db, (int)*new_id, "ORE", 0) != 0 ||
            db_planets_upsert_stock(db, (int)*new_id, "ORG", 0) != 0 ||
            db_planets_upsert_stock(db, (int)*new_id, "EQU", 0) != 0) {
            return -1;
        }
        return 0;
    }
    return -1;
}

int db_planets_consume_genesis(db_t *db, int ship_id) {
    db_error_t err;
    int64_t rows_affected = 0;
    /* SQL_VERBATIM: Q34 */
    const char *q34 = "UPDATE ships SET genesis = genesis - 1 WHERE ship_id = {1} AND genesis >= 1;";
    char sql[512]; sql_build(db, q34, sql, sizeof(sql));
    if (db_exec_rows_affected(db, sql, (db_bind_t[]){ db_bind_i64(ship_id) }, 1, &rows_affected, &err) && rows_affected > 0) return 0;
    return -1;
}

int db_planets_update_navhaz(db_t *db, int sector_id, int delta) {
    db_error_t err;
    /* SQL_VERBATIM: Q35 */
    const char *q35 = "UPDATE sectors SET navhaz = GREATEST(0, COALESCE(navhaz, 0) + {1}) WHERE sector_id = {2};";
    char sql[512]; sql_build(db, q35, sql, sizeof(sql));
    if (db_exec(db, sql, (db_bind_t[]){ db_bind_i64(delta), db_bind_i64(sector_id) }, 2, &err)) return 0;
    return -1;
}

int db_planets_insert_genesis_idem(db_t *db, const char *key, const char *request_fingerprint, const char *payload, long long ts) {
    db_error_t err;
    /* SQL_VERBATIM: Q36 */
    const char *q36 = "INSERT INTO idempotency (key, cmd, req_fp, response, created_at) VALUES ({1}, 'planet.genesis_create', {2}, {3}, {4}) ON CONFLICT (key) DO NOTHING;";
    char sql[1024]; sql_build(db, q36, sql, sizeof(sql));
    if (db_exec(db, sql, (db_bind_t[]){ db_bind_text(key), db_bind_text(request_fingerprint), db_bind_text(payload), db_bind_timestamp_text(ts) }, 4, &err)) return 0;
    return -1;
}

int db_planets_get_stock(db_t *db, int planet_id, const char *code, int *stock) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q37 */
    const char *q37 = "SELECT quantity FROM entity_stock WHERE entity_type='planet' AND entity_id={1} AND commodity_code={2}";
    char sql[512]; sql_build(db, q37, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id), db_bind_text(code) }, 2, &res, &err) && db_res_step(res, &err)) {
        *stock = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_commodity_price(db_t *db, const char *code, int *price) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q38 */
    const char *q38 = "SELECT base_price FROM commodities WHERE code={1}";
    char sql[512]; sql_build(db, q38, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_text(code) }, 1, &res, &err) && db_res_step(res, &err)) {
        *price = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_get_commodity_id(db_t *db, const char *code, int *id) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q39 */
    const char *q39 = "SELECT commodities_id FROM commodities WHERE code = {1};";
    char sql[512]; sql_build(db, q39, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_text(code) }, 1, &res, &err) && db_res_step(res, &err)) {
        *id = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_add_treasury_buy(db_t *db, int planet_id, long long amount) {
    if (!db || planet_id <= 0 || amount <= 0) return -1;
    db_error_t err;
    int64_t rows = 0;
    /* SQL_VERBATIM: Q41 */
    const char *q41 = "UPDATE citadels SET treasury = COALESCE(treasury, 0) + {1} WHERE planet_id = {2}";
    char sql[512];
    if (sql_build(db, q41, sql, sizeof(sql)) != 0) return -1;
    if (db_exec_rows_affected(db, sql,
                              (db_bind_t[]){ db_bind_i64(amount), db_bind_i64(planet_id) },
                              2, &rows, &err) && rows == 1) return 0;
    return -1;
}

int repo_planets_transfer_fighters(db_t *db, int player_id, int ship_id,
                                  int planet_id, const char *direction,
                                  int quantity, int *planet_after,
                                  int *ship_after) {
    if (!db || player_id <= 0 || ship_id <= 0 || planet_id <= 0
        || quantity <= 0 || !direction || !planet_after || !ship_after
        || (strcmp(direction, "ship_to_planet") != 0
            && strcmp(direction, "planet_to_ship") != 0))
        return ERR_INVALID_ARG;
    *planet_after = 0;
    *ship_after = 0;

    db_error_t err;
    db_error_clear(&err);
    if (!db_tx_begin(db, DB_TX_DEFAULT, &err))
        return err.code ? err.code : ERR_DB_TX;

    /* Lock the authoritative owner, planet and active ship rows together.
     * Ship type and planet type are read for their existing fighter caps. */
    const char *select_template =
        "SELECT p.owner_id, p.owner_type, p.sector_id, COALESCE(p.fighters, 0), "
        "COALESCE(pt.maxfighters, 0), pl.ship_id, pl.lastplanet, s.sector_id, "
        "s.onplanet, COALESCE(s.fighters, 0), COALESCE(st.maxfighters, 0), "
        "EXISTS (SELECT 1 FROM corp_members cm WHERE cm.corporation_id = p.owner_id AND cm.player_id = pl.player_id) "
        "FROM players pl JOIN ships s ON s.ship_id = pl.ship_id "
        "JOIN shiptypes st ON st.shiptypes_id = s.type_id "
        "JOIN planets p ON p.planet_id = {3} "
        "JOIN planettypes pt ON pt.planettypes_id = p.type "
        "WHERE pl.player_id = {1} AND pl.ship_id = {2}";
    char lock_clause[96], query_template[1024], sql[1024];
    if (sql_for_update_of(db, "p, pl, s", lock_clause,
                          sizeof(lock_clause)) != 0
        || snprintf(query_template, sizeof(query_template), "%s%s;",
                    select_template, lock_clause) >= (int) sizeof(query_template)
        || sql_build(db, query_template, sql, sizeof(sql)) != 0) {
        db_tx_rollback(db, &err);
        return ERR_DB_QUERY_FAILED;
    }

    db_res_t *res = NULL;
    db_bind_t params[] = { db_bind_i32(player_id), db_bind_i32(ship_id),
                           db_bind_i32(planet_id) };
    if (!db_query(db, sql, params, 3, &res, &err)) {
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_QUERY_FAILED;
    }
    if (!db_res_step(res, &err)) {
        db_res_finalize(res);
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_NOT_FOUND;
    }

    int owner_id = db_res_col_i32(res, 0, &err);
    const char *owner_type_value = db_res_col_text(res, 1, &err);
    char owner_type[24] = {0};
    if (owner_type_value)
        snprintf(owner_type, sizeof(owner_type), "%s", owner_type_value);
    int planet_sector = db_res_col_i32(res, 2, &err);
    int64_t p_fighters = db_res_col_i64(res, 3, &err);
    int64_t p_capacity = db_res_col_i64(res, 4, &err);
    int active_ship_id = db_res_col_i32(res, 5, &err);
    int landed_planet_id = db_res_col_i32(res, 6, &err);
    int ship_sector = db_res_col_i32(res, 7, &err);
    bool onplanet = db_res_col_bool(res, 8, &err);
    int64_t s_fighters = db_res_col_i64(res, 9, &err);
    int64_t s_capacity = db_res_col_i64(res, 10, &err);
    bool corp_member = db_res_col_bool(res, 11, &err);
    db_res_finalize(res);
    if (err.code != 0) {
        db_tx_rollback(db, &err);
        return err.code;
    }

    bool player_owned = strcmp(owner_type, "player") == 0
        && owner_id == player_id;
    bool corp_owned = (strcmp(owner_type, "corp") == 0
                       || strcmp(owner_type, "corporation") == 0)
        && corp_member;
    if ((!player_owned && !corp_owned) || active_ship_id != ship_id
        || landed_planet_id != planet_id || !onplanet
        || ship_sector != planet_sector) {
        db_tx_rollback(db, &err);
        return ERR_PERMISSION_DENIED;
    }

    int64_t qty = quantity;
    bool ship_to_planet = strcmp(direction, "ship_to_planet") == 0;
    if ((ship_to_planet && (s_fighters < qty || p_capacity < 0
                            || p_fighters > p_capacity - qty))
        || (!ship_to_planet && (p_fighters < qty || s_capacity < 0
                                || s_fighters > s_capacity - qty))) {
        db_tx_rollback(db, &err);
        return ERR_DB_CONSTRAINT;
    }

    int64_t rows = 0;
    const char *planet_update = ship_to_planet
        ? "UPDATE planets SET fighters = COALESCE(fighters, 0) + {1} WHERE planet_id = {2} AND COALESCE(fighters, 0) + {1} <= (SELECT COALESCE(maxfighters, 0) FROM planettypes WHERE planettypes_id = planets.type);"
        : "UPDATE planets SET fighters = COALESCE(fighters, 0) - {1} WHERE planet_id = {2} AND COALESCE(fighters, 0) >= {1};";
    const char *ship_update = ship_to_planet
        ? "UPDATE ships SET fighters = COALESCE(fighters, 0) - {1} WHERE ship_id = {2} AND COALESCE(fighters, 0) >= {1};"
        : "UPDATE ships SET fighters = COALESCE(fighters, 0) + {1} WHERE ship_id = {2} AND COALESCE(fighters, 0) + {1} <= (SELECT COALESCE(maxfighters, 0) FROM shiptypes WHERE shiptypes_id = ships.type_id);";
    char planet_sql[512], ship_sql[512];
    if (sql_build(db, planet_update, planet_sql, sizeof(planet_sql)) != 0
        || sql_build(db, ship_update, ship_sql, sizeof(ship_sql)) != 0
        || !db_exec_rows_affected(db, planet_sql,
                                  (db_bind_t[]){db_bind_i32(quantity), db_bind_i32(planet_id)},
                                  2, &rows, &err)
        || rows != 1) {
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_CONSTRAINT;
    }
    rows = 0;
    if (!db_exec_rows_affected(db, ship_sql,
                               (db_bind_t[]){db_bind_i32(quantity), db_bind_i32(ship_id)},
                               2, &rows, &err)
        || rows != 1) {
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_CONSTRAINT;
    }

    int64_t final_planet = p_fighters + (ship_to_planet ? qty : -qty);
    int64_t final_ship = s_fighters + (ship_to_planet ? -qty : qty);
    if (final_planet > INT_MAX || final_ship > INT_MAX
        || !db_tx_commit(db, &err)) {
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_TX;
    }
    *planet_after = (int) final_planet;
    *ship_after = (int) final_ship;
    return 0;
}

int db_planets_destroy(db_t *db, int player_id, int planet_id) {
    if (!db || player_id <= 0 || planet_id <= 0) return ERR_INVALID_ARG;
    db_error_t err;
    db_error_clear(&err);
    if (!db_tx_begin(db, DB_TX_DEFAULT, &err))
        return err.code ? err.code : ERR_DB_TX;

    char sql[768];
    db_res_t *res = NULL;
    /* Match player_land's player-before-planet lock order to avoid a cycle
     * with a concurrent landing or launch on this planet. */
    if (sql_build(db,
          "SELECT player_id FROM players WHERE lastplanet={1} ORDER BY player_id FOR UPDATE;",
          sql, sizeof(sql)) != 0
        || !db_query(db, sql, (db_bind_t[]){db_bind_i32(planet_id)}, 1,
                     &res, &err)) {
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_QUERY_FAILED;
    }
    while (db_res_step(res, &err)) { /* acquire every landed player's lock */ }
    db_res_finalize(res);
    if (err.code != 0) {
        db_tx_rollback(db, &err);
        return err.code;
    }

    char lock_clause[64], query_template[768];
    const char *planet_query =
        "SELECT p.owner_id, p.owner_type, "
        "EXISTS (SELECT 1 FROM corp_members cm WHERE cm.corporation_id=p.owner_id AND cm.player_id={1}) "
        "FROM planets p WHERE p.planet_id={2}";
    if (sql_for_update_of(db, "p", lock_clause, sizeof(lock_clause)) != 0
        || snprintf(query_template, sizeof(query_template), "%s%s;",
                    planet_query, lock_clause) >= (int) sizeof(query_template)
        || sql_build(db, query_template, sql, sizeof(sql)) != 0
        || !db_query(db, sql,
             (db_bind_t[]){db_bind_i32(player_id), db_bind_i32(planet_id)},
             2, &res, &err)) {
        if (res) db_res_finalize(res);
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_QUERY_FAILED;
    }
    if (!db_res_step(res, &err)) {
        db_res_finalize(res);
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_NOT_FOUND;
    }
    int owner_id = db_res_col_i32(res, 0, &err);
    const char *owner_type_value = db_res_col_text(res, 1, &err);
    char owner_type[24] = {0};
    if (owner_type_value)
        snprintf(owner_type, sizeof(owner_type), "%s", owner_type_value);
    bool corp_member = db_res_col_bool(res, 2, &err);
    db_res_finalize(res);
    if (err.code != 0) {
        db_tx_rollback(db, &err);
        return err.code;
    }
    bool player_owned = strcmp(owner_type, "player") == 0
        && owner_id == player_id;
    bool corp_owned = (strcmp(owner_type, "corp") == 0
                       || strcmp(owner_type, "corporation") == 0)
        && corp_member;
    if (!player_owned && !corp_owned) {
        db_tx_rollback(db, &err);
        return ERR_PERMISSION_DENIED;
    }

    const char *steps[] = {
        "UPDATE ships SET onplanet=FALSE WHERE ship_id IN (SELECT ship_id FROM players WHERE lastplanet={1});",
        "UPDATE players SET lastplanet=NULL WHERE lastplanet={1};",
        "DELETE FROM planet_goods WHERE planet_id={1};",
        "DELETE FROM entity_stock WHERE entity_type='planet' AND entity_id={1};",
        "DELETE FROM planets WHERE planet_id={1};"
    };
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        int64_t rows = 0;
        if (sql_build(db, steps[i], sql, sizeof(sql)) != 0
            || !db_exec_rows_affected(db, sql,
                 (db_bind_t[]){db_bind_i32(planet_id)}, 1, &rows, &err)
            || (i == 4 && rows != 1)) {
            db_tx_rollback(db, &err);
            return err.code ? err.code : ERR_DB_EXEC_FAILED;
        }
    }
    if (!db_tx_commit(db, &err)) {
        db_tx_rollback(db, &err);
        return err.code ? err.code : ERR_DB_TX;
    }
    return 0;
}

/* Each due detonator is settled in one transaction. The precomputed disarm
 * roll and policy snapshot make retries and restarts deterministic. */
int db_planet_detonations_resolve_due(db_t *db, int64_t now_s,
                                      int64_t xp_loss_flat,
                                      int64_t xp_loss_percent,
                                      int64_t max_per_day,
                                      int64_t big_sleep)
{
    if (!db || now_s <= 0) return ERR_INVALID_ARG;
    int settled = 0;
    for (int n = 0; n < 32; ++n) {
        db_error_t err = {0};
        db_res_t *res = NULL;
        if (!db_tx_begin(db, DB_TX_IMMEDIATE, &err))
            return err.code ? err.code : ERR_DB_TX;
        const char *due_sql =
          "SELECT detonation_id,actor_player_id,planet_id,sector_id,"
          "disarm_roll,disarm_percent,alignment_penalty FROM planet_detonations "
          "WHERE status='pending' AND detonates_at<={1} ORDER BY detonates_at,"
          "detonation_id LIMIT 1 FOR UPDATE SKIP LOCKED";
        char sql[2048];
        if (sql_build(db, due_sql, sql, sizeof sql) != 0
            || !db_query(db, sql, (db_bind_t[]){db_bind_i64(now_s)}, 1,
                         &res, &err)) {
            if (res) db_res_finalize(res);
            db_tx_rollback(db, NULL);
            return err.code ? err.code : ERR_DB_QUERY_FAILED;
        }
        if (!db_res_step(res, &err)) {
            db_res_finalize(res);
            db_tx_rollback(db, NULL);
            if (err.code) return err.code;
            return settled;
        }
        int64_t det_id = db_res_col_i64(res, 0, &err);
        int actor_id = db_res_col_i32(res, 1, &err);
        int planet_id = db_res_col_i32(res, 2, &err);
        int sector_id = db_res_col_i32(res, 3, &err);
        int roll = db_res_col_i32(res, 4, &err);
        int disarm_percent = db_res_col_i32(res, 5, &err);
        int alignment_penalty = db_res_col_i32(res, 6, &err);
        db_res_finalize(res); res = NULL;
        if (err.code || det_id <= 0 || actor_id <= 0 || planet_id <= 0) {
            db_tx_rollback(db, NULL);
            return err.code ? err.code : ERR_DB_CONSTRAINT;
        }

        /* Match landing/claim lock order: landed player rows, then planet. */
        const char *players_sql =
          "SELECT p.player_id,p.ship_id,s.sector_id FROM players p "
          "JOIN ships s ON s.ship_id=p.ship_id WHERE p.lastplanet={1} "
          "AND s.onplanet=TRUE AND COALESCE(s.destroyed,FALSE)=FALSE "
          "ORDER BY p.player_id FOR UPDATE OF p,s";
        if (sql_build(db, players_sql, sql, sizeof sql) != 0
            || !db_query(db, sql, (db_bind_t[]){db_bind_i32(planet_id)}, 1,
                         &res, &err)) {
            db_tx_rollback(db, NULL);
            return err.code ? err.code : ERR_DB_QUERY_FAILED;
        }
        typedef struct { int player_id, ship_id, sector_id; } landed_t;
        landed_t *landed = NULL; size_t count = 0, capacity = 0;
        while (db_res_step(res, &err)) {
            if (count == capacity) {
                size_t next = capacity ? capacity * 2 : 4;
                landed_t *grown = realloc(landed, next * sizeof *landed);
                if (!grown) { err.code = ERR_DB_EXEC_FAILED; break; }
                landed = grown; capacity = next;
            }
            landed[count].player_id = db_res_col_i32(res, 0, &err);
            landed[count].ship_id = db_res_col_i32(res, 1, &err);
            landed[count].sector_id = db_res_col_i32(res, 2, &err);
            if (err.code) break;
            count++;
        }
        db_res_finalize(res); res = NULL;
        if (err.code) { free(landed); db_tx_rollback(db, NULL); return err.code; }

        const char *planet_sql =
          "SELECT p.sector_id,(p.sector_id BETWEEN 1 AND 10),"
          "(COALESCE(p.population,0)+COALESCE(p.colonists_ore,0)+"
          "COALESCE(p.colonists_org,0)+COALESCE(p.colonists_eq,0)+"
          "COALESCE(p.colonists_mil,0)+COALESCE(p.colonists_weapons,0)+"
          "COALESCE(p.colonists_unassigned,0))>0 FROM planets p "
          "WHERE p.planet_id={1} FOR UPDATE OF p";
        if (sql_build(db, planet_sql, sql, sizeof sql) != 0
            || !db_query(db, sql, (db_bind_t[]){db_bind_i32(planet_id)}, 1,
                         &res, &err)) {
            free(landed); db_tx_rollback(db, NULL);
            return err.code ? err.code : ERR_DB_QUERY_FAILED;
        }
        bool planet_exists = db_res_step(res, &err);
        bool populated = false;
        bool fedspace = false;
        if (planet_exists) {
            sector_id = db_res_col_i32(res, 0, &err);
            fedspace = db_res_col_bool(res, 1, &err);
            populated = db_res_col_bool(res, 2, &err);
        }
        db_res_finalize(res); res = NULL;
        if (err.code) { free(landed); db_tx_rollback(db, NULL); return err.code; }

        bool disarmed = planet_exists && populated && roll < disarm_percent;
        bool federation_protected = planet_exists && fedspace;
        char outcome[24] = "cancelled";
        if (federation_protected) {
            const char *cancel = "UPDATE planet_detonations SET status='cancelled',resolved_at={1},outcome='federation_protected' WHERE detonation_id={2} AND status='pending'";
            if (sql_build(db, cancel, sql, sizeof sql) != 0
                || !db_exec(db, sql, (db_bind_t[]){db_bind_i64(now_s),db_bind_i64(det_id)}, 2, &err))
                goto detonation_fail;
        } else if (!planet_exists) {
            const char *cancel = "UPDATE planet_detonations SET status='cancelled',resolved_at={1},outcome='planet_missing' WHERE detonation_id={2} AND status='pending'";
            if (sql_build(db, cancel, sql, sizeof sql) != 0
                || !db_exec(db, sql, (db_bind_t[]){db_bind_i64(now_s),db_bind_i64(det_id)}, 2, &err))
                goto detonation_fail;
        } else if (disarmed) {
            snprintf(outcome, sizeof outcome, "disarmed");
            const char *disarm = "UPDATE planet_detonations SET status='disarmed',resolved_at={1},outcome='disarmed' WHERE detonation_id={2} AND status='pending'";
            if (sql_build(db, disarm, sql, sizeof sql) != 0
                || !db_exec(db, sql, (db_bind_t[]){db_bind_i64(now_s),db_bind_i64(det_id)}, 2, &err))
                goto detonation_fail;
        } else {
            snprintf(outcome, sizeof outcome, "destroyed");
            for (size_t i = 0; i < count; ++i) {
                int32_t result = -1;
                int rc = repo_ships_handle_destruction_in_transaction(db,
                    landed[i].player_id, landed[i].ship_id, actor_id,
                    "planetary detonation", landed[i].sector_id,
                    xp_loss_flat, xp_loss_percent, max_per_day, big_sleep,
                    now_s, &result);
                if (rc != 0 || result != 0) {
                    err.code = rc ? rc : ERR_DB_EXEC_FAILED;
                    goto detonation_fail;
                }
            }
            const char *cancel_build =
              "UPDATE planet_port_constructions SET status='cancelled' "
              "WHERE planet_id={1} AND status='building'";
            if (sql_build(db, cancel_build, sql, sizeof sql) != 0
                || !db_exec(db, sql, (db_bind_t[]){db_bind_i32(planet_id)}, 1, &err))
                goto detonation_fail;
            const char *cancel_orders =
              "UPDATE commodity_orders SET status='cancelled',"
              "cancellation_reason='planet destroyed' WHERE location_type='planet' "
              "AND location_id={1} AND status='open'";
            if (sql_build(db, cancel_orders, sql, sizeof sql) != 0
                || !db_exec(db, sql, (db_bind_t[]){db_bind_i32(planet_id)}, 1, &err))
                goto detonation_fail;
            const char *clear_goods = "DELETE FROM planet_goods WHERE planet_id={1}";
            const char *clear_stock = "DELETE FROM entity_stock WHERE entity_type='planet' AND entity_id={1}";
            const char *remove_planet = "DELETE FROM planets WHERE planet_id={1}";
            const char *destroy_update = "UPDATE planet_detonations SET status='destroyed',resolved_at={1},outcome='destroyed' WHERE detonation_id={2} AND status='pending'";
            const char *queries[] = {clear_goods, clear_stock, remove_planet};
            for (size_t i=0;i<sizeof queries/sizeof queries[0];++i)
                if (sql_build(db, queries[i], sql, sizeof sql) != 0
                    || !db_exec(db, sql, (db_bind_t[]){db_bind_i32(planet_id)}, 1, &err))
                    goto detonation_fail;
            if (sql_build(db, destroy_update, sql, sizeof sql) != 0
                || !db_exec(db, sql, (db_bind_t[]){db_bind_i64(now_s),db_bind_i64(det_id)}, 2, &err))
                goto detonation_fail;
            const char *align_sql = "UPDATE players SET alignment=alignment-{1} WHERE player_id={2}";
            if (sql_build(db, align_sql, sql, sizeof sql) != 0
                || !db_exec(db, sql, (db_bind_t[]){db_bind_i32(alignment_penalty),db_bind_i32(actor_id)}, 2, &err))
                goto detonation_fail;
        }
        {
            json_t *payload = json_pack("{s:I,s:i,s:i,s:s,s:i}",
                "detonation_id", (json_int_t)det_id, "planet_id", planet_id,
                "actor_player_id", actor_id, "outcome", outcome,
                "ships_destroyed", (int)(planet_exists && !disarmed && !federation_protected ? count : 0));
            char *serialized = payload ? json_dumps(payload, JSON_COMPACT) : NULL;
            json_decref(payload);
            if (!serialized) { err.code = ERR_DB_EXEC_FAILED; goto detonation_fail; }
            const char *event_sql =
              "INSERT INTO engine_events(ts,type,actor_player_id,sector_id,payload,idem_key) "
              "VALUES({1},{2},{3},{4},{5},{6}) ON CONFLICT(idem_key) DO NOTHING";
            char idem[96]; snprintf(idem, sizeof idem, "planet-detonation:%lld", (long long)det_id);
            int event_ok = sql_build(db, event_sql, sql, sizeof sql) == 0
              && db_exec(db, sql, (db_bind_t[]){db_bind_timestamp_text(now_s),
                    db_bind_text(disarmed ? "planet.detonation.disarmed.v1" :
                                  planet_exists && !federation_protected ? "planet.destroyed.v1" : "planet.detonation.cancelled.v1"),
                    db_bind_i32(actor_id), db_bind_i32(sector_id),
                    db_bind_text(serialized), db_bind_text(idem)}, 6, &err);
            free(serialized);
            if (!event_ok) goto detonation_fail;
        }
        free(landed);
        if (!db_tx_commit(db, &err)) {
            db_tx_rollback(db, NULL);
            return err.code ? err.code : ERR_DB_TX;
        }
        settled++;
        continue;

detonation_fail:
        free(landed);
        db_tx_rollback(db, NULL);
        return err.code ? err.code : ERR_DB_EXEC_FAILED;
    }
    return settled;
}

int db_planets_insert_buy_order(db_t *db, int player_id, int planet_id,
                                int commodity_id, int qty, int price,
                                int64_t expires_at, int64_t *order_id) {
    db_error_t err;
    int64_t now = (int64_t)time(NULL);
    /* SQL_VERBATIM: Q42 */
    const char *q42 = "INSERT INTO commodity_orders (actor_type, actor_id, location_type, location_id, commodity_id, side, quantity, price, status, ts, expires_at, filled_quantity, cancellation_reason) VALUES ({1}, {2}, 'planet', {3}, {4}, 'buy', {5}, {6}, 'open', {7}, {8}, 0, NULL)";
    char sql[1024]; sql_build(db, q42, sql, sizeof(sql));
    db_bind_t params[] = {
        db_bind_text("player"), db_bind_i64(player_id),
        db_bind_i64(planet_id), db_bind_i64(commodity_id),
        db_bind_i64(qty), db_bind_i64(price),
        db_bind_timestamp_text(now), db_bind_timestamp_text(expires_at)
    };
    if (db_exec_insert_id(db, sql, params, 8, "commodity_orders_id", order_id, &err)) return 0;
    return -1;
}

int db_planets_get_fuel_stock(db_t *db, int planet_id, int *stock) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q44 */
    const char *q44 = "SELECT quantity FROM entity_stock WHERE entity_type='planet' AND entity_id={1} AND commodity_code='FUE'";
    char sql[512]; sql_build(db, q44, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        *stock = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_set_sector(db_t *db, int planet_id, int sector_id) {
    db_error_t err;
    /* SQL_VERBATIM: Q45 */
    const char *q45 = "UPDATE planets SET sector_id={1} WHERE planet_id={2}";
    char sql[512]; sql_build(db, q45, sql, sizeof(sql));
    if (db_exec(db, sql, (db_bind_t[]){ db_bind_i64(sector_id), db_bind_i64(planet_id) }, 2, &err)) return 0;
    return -1;
}

int db_planets_get_market_move_info(db_t *db, int planet_id, const char *code, int *current_qty, int *capacity) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q46 */
    const char *q46 = "SELECT COALESCE(es.quantity, 0), pg.max_capacity FROM planets p JOIN planet_goods pg ON pg.planet_id = p.planet_id AND pg.commodity = {2} LEFT JOIN entity_stock es ON p.planet_id = es.entity_id AND es.entity_type = 'planet' AND es.commodity_code = pg.commodity WHERE p.planet_id = {1};";
    char sql[1024]; sql_build(db, q46, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id), db_bind_text(code) }, 2, &res, &err) && db_res_step(res, &err)) {
        *current_qty = db_res_col_i32(res, 0, &err);
        *capacity = db_res_col_i32(res, 1, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_upsert_stock(db_t *db, int planet_id, const char *code, int quantity) {
    int current_quantity = 0, capacity = 0;
    if (!db || !code || quantity < 0 ||
        db_planets_get_market_move_info(db, planet_id, code, &current_quantity, &capacity) != 0 ||
        quantity > capacity) return -1;
    db_error_t err;
    const char *epoch_expr = sql_epoch_now(db);
    const char *sql_fmt = sql_entity_stock_upsert_epoch_fmt(db);
    /* SQL_VERBATIM: Q47 */
    char sql[512];
    snprintf(sql, sizeof(sql), sql_fmt, epoch_expr, epoch_expr);
    if (db_exec(db, sql, (db_bind_t[]){ db_bind_i64(planet_id), db_bind_text(code), db_bind_i64(quantity) }, 3, &err)) return 0;
    return -1;
}

int db_planets_get_commodity_id_v2(db_t *db, const char *code, int *id) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q48 */
    const char *q48 = "SELECT commodities_id FROM commodities WHERE code = {1} LIMIT 1;";
    char sql[512]; sql_build(db, q48, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_text(code) }, 1, &res, &err) && db_res_step(res, &err)) {
        if (id) *id = db_res_col_i32(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_add_colonists_unassigned(db_t *db, int planet_id, int quantity) {
    db_error_t err;
    /* SQL_VERBATIM: Q90 */
    const char *q90 = "UPDATE planets SET population = GREATEST(0, GREATEST(COALESCE(population, 0), colonists_unassigned + colonists_ore + colonists_org + colonists_eq + colonists_weapons) + {1}), colonists_unassigned = GREATEST(0, colonists_unassigned + {1}), population_type = CASE WHEN GREATEST(COALESCE(population, 0), colonists_unassigned + colonists_ore + colonists_org + colonists_eq + colonists_weapons) + {1} > 0 THEN 'COLONIST' ELSE 'UNPOPULATED' END WHERE planet_id = {2} AND population_type <> 'SLAVE'";
    char sql[768]; sql_build(db, q90, sql, sizeof(sql));
    int64_t affected = 0;
    if (db_exec_rows_affected(db, sql,
                              (db_bind_t[]){ db_bind_i64(quantity),
                                             db_bind_i64(planet_id) },
                              2, &affected, &err) && affected == 1)
        return 0;
    return -1;
}

int db_planets_get_colonists_unassigned(db_t *db, int planet_id, int64_t *count) {
    db_res_t *res = NULL;
    db_error_t err;
    /* SQL_VERBATIM: Q91 */
    const char *q91 = "SELECT colonists_unassigned FROM planets WHERE planet_id={1}";
    char sql[512]; sql_build(db, q91, sql, sizeof(sql));
    if (db_query(db, sql, (db_bind_t[]){ db_bind_i64(planet_id) }, 1, &res, &err) && db_res_step(res, &err)) {
        if (count) *count = db_res_col_i64(res, 0, &err);
        db_res_finalize(res);
        return 0;
    }
    if (res) db_res_finalize(res);
    return -1;
}

int db_planets_add_ore_on_hand(db_t *db, int planet_id, int quantity) {
    int current = 0;
    if (db_planets_get_stock(db, planet_id, "ORE", &current) != 0) current = 0;
    int64_t updated = (int64_t)current + quantity;
    if (updated < 0) updated = 0;
    if (updated > INT_MAX) return -1;
    return db_planets_upsert_stock(db, planet_id, "ORE", (int)updated);
}

int db_planets_get_ore_on_hand(db_t *db, int planet_id, int64_t *count) {
    int stock = 0;
    int rc = db_planets_get_stock(db, planet_id, "ORE", &stock);
    if (count) *count = rc == 0 ? stock : 0;
    return rc;
}

int db_planets_add_organics_on_hand(db_t *db, int planet_id, int quantity) {
    int current = 0;
    if (db_planets_get_stock(db, planet_id, "ORG", &current) != 0) current = 0;
    int64_t updated = (int64_t)current + quantity;
    if (updated < 0) updated = 0;
    if (updated > INT_MAX) return -1;
    return db_planets_upsert_stock(db, planet_id, "ORG", (int)updated);
}

int db_planets_get_organics_on_hand(db_t *db, int planet_id, int64_t *count) {
    int stock = 0;
    int rc = db_planets_get_stock(db, planet_id, "ORG", &stock);
    if (count) *count = rc == 0 ? stock : 0;
    return rc;
}

int db_planets_add_equipment_on_hand(db_t *db, int planet_id, int quantity) {
    int current = 0;
    if (db_planets_get_stock(db, planet_id, "EQU", &current) != 0) current = 0;
    int64_t updated = (int64_t)current + quantity;
    if (updated < 0) updated = 0;
    if (updated > INT_MAX) return -1;
    return db_planets_upsert_stock(db, planet_id, "EQU", (int)updated);
}

int db_planets_get_equipment_on_hand(db_t *db, int planet_id, int64_t *count) {
    int stock = 0;
    int rc = db_planets_get_stock(db, planet_id, "EQU", &stock);
    if (count) *count = rc == 0 ? stock : 0;
    return rc;
}
