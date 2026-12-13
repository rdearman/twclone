#ifndef REPO_SHIPS_H
#define REPO_SHIPS_H

#include "db/db_api.h"
#include <stdint.h>

int repo_ships_handle_destruction(db_t *db,
                                  int64_t victim_pid,
                                  int64_t victim_sid,
                                  int64_t killer_pid,
                                  const char *cause,
                                  int64_t sector_id,
                                  int64_t xp_loss_flat,
                                  int64_t xp_loss_percent,
                                  int64_t max_per_day,
                                  int64_t big_sleep,
                                  int64_t now_ts,
                                  int32_t *result_code_out);
/* Same COMBAT-01 recovery settlement, inside a caller-owned transaction. */
int repo_ships_handle_destruction_in_transaction(db_t *db,
                                  int64_t victim_pid, int64_t victim_sid,
                                  int64_t killer_pid, const char *cause,
                                  int64_t sector_id, int64_t xp_loss_flat,
                                  int64_t xp_loss_percent, int64_t max_per_day,
                                  int64_t big_sleep, int64_t now_ts,
                                  int32_t *result_code_out);

int repo_ships_get_active_id(db_t *db, int32_t player_id, int32_t *ship_id_out);
/* Lock the player row and return its current active ship within a transaction. */
int repo_ships_get_active_id_for_update(db_t *db, int32_t player_id,
                                        int32_t *ship_id_out);

int repo_ships_rename_active(db_t *db, int32_t player_id, int32_t ship_id,
                             const char *name, int64_t *rows_out);

/* Transfer the primary ownership row when the source ship is not active.
 * The caller owns the surrounding transaction and must commit/rollback it. */
int repo_ships_transfer_primary(db_t *db, int32_t ship_id,
                                int32_t source_player_id,
                                int32_t target_player_id,
                                int64_t *rows_out);

int repo_ships_get_towing_id(db_t *db, int32_t ship_id, int32_t *towing_id_out);

int repo_ships_clear_towing_id(db_t *db, int32_t ship_id);

int repo_ships_clear_is_being_towed_by(db_t *db, int32_t ship_id);

int repo_ships_get_is_being_towed_by(db_t *db, int32_t ship_id, int32_t *towed_by_id_out);

int repo_ships_get_towed_ship_info(db_t *db, int32_t tower_ship_id, int32_t *towed_ship_id_out, int32_t *towed_player_id_out, int32_t *towed_corp_id_out);

int repo_ships_set_towing_id(db_t *db, int32_t ship_id, int32_t target_ship_id);

int repo_ships_set_is_being_towed_by(db_t *db, int32_t target_ship_id, int32_t player_ship_id);

int repo_ships_get_cargo_and_holds(db_t *db,
                                   int32_t ship_id,
                                   int *ore,
                                   int *organics,
                                   int *equipment,
                                   int *colonists,
                                   int *slaves,
                                   int *weapons,
                                   int *drugs,
                                   int *holds);

int repo_ships_update_cargo_column(db_t *db, int32_t ship_id, const char *col_name, int32_t new_qty);

/* Clear a ship's active cloak marker. The caller controls transaction scope. */
int repo_ships_decloak(db_t *db, int32_t ship_id);

/* Portable transactional equivalents of the insurance policy/claim
 * operations. The server remains responsible for protocol validation. */
int repo_ships_insurance_buy_policy(db_t *db, int32_t player_id,
                                    const char *subject_type,
                                    int64_t subject_id, int64_t premium,
                                    int64_t payout, int64_t fund_id,
                                    const char *start_ts,
                                    const char *expiry_ts,
                                    int64_t *policy_id_out);
int repo_ships_insurance_settle_claim(db_t *db, int32_t player_id,
                                      int64_t claim_id, const char *event_id,
                                      int64_t amount, int64_t *claim_id_out);

#endif
