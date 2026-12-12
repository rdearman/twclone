extends SceneTree

const PlanetWorkflow = preload("res://PlanetWorkflow.gd")

var failures: Array[String] = []
var captured: Array[Dictionary] = []
var checks := 0

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var workflow = PlanetWorkflow.new()
	root.add_child(workflow)
	await process_frame
	workflow.command_requested.connect(func(command: String, data: Dictionary, label: String, mutating: bool) -> void:
		captured.append({"command": command, "data": data, "label": label, "mutating": mutating})
	)
	for malformed_id in [true, 77.0, "77", 0, null]:
		workflow.open_planet(malformed_id)
	_check(captured.is_empty(), "malformed planet metadata was coerced into a surface request")
	workflow.open_planet(77)
	_check(captured.size() == 2, "opening the landed-planet view did not request authoritative details")
	_check(captured[0]["command"] == "planet.info" and captured[1]["command"] == "planet.colonists.get", "planet screen requested unexpected operations")
	var confirmed_planet_info := {
		"planet_id": 77, "sector_id": 7, "name": "Test World", "population": 40, "population_type": "SLAVE", "morale_status": "LOW", "fighters": 12, "citadel_level": 1,
		"colonists_unassigned": 10, "colonists_ore": 8, "colonists_org": 6,
		"colonists_eq": 4, "colonists_weapons": 12,
		"max_colonists_ore": 20, "max_colonists_organics": 20,
		"max_colonists_equipment": 20,
		"goods": [{"commodity": "ORE", "quantity": 5, "max_capacity": 50}],
	}
	workflow.set_planet_info(confirmed_planet_info)
	workflow.set_colonist_state({"planet_id": 77, "planet_colonists": 8, "ship_colonists": 3, "ship_holds_available": 4})
	_check(not workflow._pickup.disabled and not workflow._dropoff.disabled, "valid pickup/dropoff actions remained disabled")
	workflow.set_colonist_state({"planet_id": 77, "planet_colonists": "8", "ship_colonists": 3.5, "ship_holds_available": true})
	_check(workflow._pickup.disabled and workflow._dropoff.disabled, "malformed colony counts became actionable transfer limits")
	workflow.set_colonist_state({"planet_id": 77, "planet_colonists": 8, "ship_colonists": 3, "ship_holds_available": 4})
	_check(workflow._info_label.text.to_lower().contains("fighters: 12"), "confirmed planetary fighter count was not displayed")
	_check(workflow._info_label.text.contains("Population Type: SLAVE"), "slave population type was not displayed")
	_check(workflow._info_label.text.contains("Morale Status: LOW"), "permanently low slave morale was not displayed")
	_check(int(workflow._labor_weapons.value) == 12, "confirmed weapons workforce was not loaded")
	_check(workflow._labor_status.text.contains("weapons 12"), "weapons assignment was not shown in workforce status")
	var malformed_citadel_info: Dictionary = confirmed_planet_info.duplicate()
	malformed_citadel_info["citadel_level"] = "1"
	workflow.set_planet_info(malformed_citadel_info)
	_check(workflow._citadel_button.disabled, "malformed citadel level enabled development action")
	workflow.set_planet_info(confirmed_planet_info)
	_check(not workflow._citadel_button.disabled, "valid citadel level did not enable development action")
	workflow._labor_weapons.value = 11
	workflow._save_labor_assignments()
	_check(captured.size() == 3 and captured[2]["command"] == "planet.colonists.allocate", "workforce save did not use the existing allocation command")
	if captured.size() > 2:
		_check(captured[2]["data"].get("weapons") == 11, "weapons worker target was omitted from allocation payload")
	var nullable_planet_fields: Dictionary = confirmed_planet_info.duplicate(true)
	nullable_planet_fields["max_colonists_ore"] = null
	nullable_planet_fields["max_colonists_organics"] = null
	nullable_planet_fields["max_colonists_equipment"] = null
	nullable_planet_fields["colonists_ore"] = null
	nullable_planet_fields["colonists_org"] = null
	nullable_planet_fields["colonists_eq"] = null
	nullable_planet_fields["colonists_weapons"] = null
	nullable_planet_fields["goods"] = [{"commodity": "ORE", "quantity": null, "max_capacity": null}]
	workflow.set_planet_info(nullable_planet_fields)
	_check(workflow._labor_max["ore"] == 0 and workflow._labor_ore.value == 0, "nullable server production fields were not handled safely")
	var empty_unowned_world := confirmed_planet_info.duplicate(true)
	empty_unowned_world["owner_id"] = 0
	empty_unowned_world["owner_type"] = "none"
	empty_unowned_world["population"] = 0
	empty_unowned_world["population_type"] = "UNPOPULATED"
	workflow.set_planet_info(empty_unowned_world)
	_check(workflow._planet_unowned and workflow._citadel_button.disabled and workflow._rename_button.disabled,
		"unowned planet exposed owner-only development actions")
	_check(not workflow._claim_button.disabled and workflow._claim_button.text == "CLAIM THIS PLANET",
		"landed unowned planet did not expose the explicit claim action")
	_check(workflow._development_status.text.contains("Claim it explicitly"),
		"unowned planet screen did not explain explicit claiming")
	workflow._claim_selected_owner()
	_check(captured.size() == 4 and captured[3]["command"] == "planet.claim"
		and captured[3]["data"] == {"planet_id": 77, "owner_type": "player"},
		"personal planet claim did not send the explicit landed claim request")
	workflow.set_claim_context(42)
	_check(workflow._claim_owner_choice.item_count == 2,
		"eligible corporation claimant did not receive both claim choices")
	workflow._claim_owner_choice.select(1)
	workflow._claim_selected_owner()
	_check(captured.size() == 5 and captured[4]["data"] == {"planet_id": 77, "owner_type": "corporation"},
		"corporation claim did not send the explicit corporation owner choice")
	workflow._fighter_quantity.value = 3
	workflow._confirm_fighter_transfer("ship_to_planet")
	var fighter_dialog: ConfirmationDialog = workflow.get_child(workflow.get_child_count() - 1)
	fighter_dialog.confirmed.emit()
	await process_frame
	_check(captured.size() == 6 and captured[5]["command"] == "planet.fighters.transfer", "fighter transfer did not use the documented server command")
	if captured.size() > 5:
		_check(captured[5]["data"] == {"planet_id": 77, "direction": "ship_to_planet", "quantity": 3} and captured[5]["mutating"], "fighter transfer payload did not match the public V3 contract")
	workflow._quantity.value = 4
	workflow._confirm_transfer("pickup")
	var transfer_dialogs := workflow.find_children("*", "ConfirmationDialog", true, false)
	_check(transfer_dialogs.size() == 1, "colonist transfer did not present its confirmation dialog")
	if transfer_dialogs.size() == 1:
		var transfer_dialog := transfer_dialogs[0] as ConfirmationDialog
		transfer_dialog.confirmed.emit()
	_check(captured.size() == 7 and captured[6]["command"] == "planet.colonists.set", "colonist transfer did not submit after confirmation")
	if captured.size() > 6:
		_check(captured[6]["data"] == {"planet_id": 77, "action": "pickup", "quantity": 4} and captured[6]["mutating"], "colonist transfer payload did not match the implemented handler")
	workflow._launch_now()
	_check(captured.size() == 8 and captured[7]["command"] == "planet.launch" and captured[7]["mutating"], "planet launch action did not use server-confirmed command flow")
	workflow.open_planet(1)
	workflow.set_planet_info({"planet_id": 1, "sector_id": 1, "owner_id": 0, "owner_type": "none", "citadel_level": 0})
	_check(not workflow._claim_button.visible or workflow._claim_button.disabled, "Earth exposed a functioning claim action")
	var requests_before_invalid_selection := captured.size()
	workflow.open_planet("77")
	_check(captured.size() == requests_before_invalid_selection, "malformed replacement selection sent a surface request")
	_check(not workflow.visible and workflow._planet_id == 0 and not workflow._surface_identity_confirmed, "malformed replacement selection left stale planet actions visible")
	workflow.queue_free()
	await process_frame
	if failures.is_empty():
		print("Godot planet workflow tests: %d checks passed" % checks)
		quit(0)
	else:
		for failure in failures:
			push_error(failure)
		quit(1)

func _check(condition: bool, message: String) -> void:
	checks += 1
	if not condition:
		failures.append(message)
