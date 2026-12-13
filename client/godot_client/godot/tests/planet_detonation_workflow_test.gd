extends SceneTree

const PlanetWorkflow = preload("res://PlanetWorkflow.gd")

var failures: Array[String] = []
var checks := 0
var captured: Array[Dictionary] = []

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	var workflow = PlanetWorkflow.new()
	root.add_child(workflow)
	await process_frame
	workflow.command_requested.connect(func(command: String, data: Dictionary, label: String, mutating: bool) -> void:
		captured.append({"command": command, "data": data, "label": label, "mutating": mutating})
	)
	workflow.open_planet(88)
	workflow.set_planet_info({"planet_id": 88, "sector_id": 28, "owner_id": 0, "owner_type": "none", "population": 0, "population_type": "UNPOPULATED", "citadel_level": 0})
	workflow.set_detonator_count(2)
	_check(not workflow._detonate_button.disabled, "eligible landed planet with a detonator did not expose placement")
	workflow._detonate_button.pressed.emit()
	var dialogs := workflow.find_children("*", "ConfirmationDialog", true, false)
	_check(dialogs.size() == 1, "placing a detonator did not require a separate confirmation")
	if dialogs.size() == 1:
		var dialog := dialogs[0] as ConfirmationDialog
		_check(dialog.dialog_text.contains("uses one turn") and dialog.dialog_text.contains("permanently destroyed"), "confirmation omitted cost or irreversible effect")
		_check(dialog.dialog_text.contains("Launch before the fuse expires"), "confirmation omitted escape option")
		dialog.confirmed.emit()
	_check(captured.size() == 3 and captured[2]["command"] == "planet.detonate", "confirmed placement did not use the public protocol command")
	if captured.size() > 2:
		_check(captured[2]["data"] == {"planet_id": 88, "confirm": true} and captured[2]["mutating"], "detonation request did not explicitly target and confirm the selected planet")
	workflow.open_planet(1)
	workflow.set_planet_info({"planet_id": 1, "sector_id": 1, "owner_id": 0, "owner_type": "none", "population": 0, "population_type": "UNPOPULATED", "citadel_level": 0})
	workflow.set_detonator_count(2)
	_check(workflow._detonate_button.disabled, "Earth exposed Atomic Detonator placement")
	var request_count := captured.size()
	workflow._confirm_planet_detonation()
	_check(captured.size() == request_count, "Earth bypassed the disabled placement action")
	workflow.queue_free()
	await process_frame
	if failures.is_empty():
		print("Godot planet detonation workflow tests: %d checks passed" % checks)
		quit(0)
	else:
		for failure in failures:
			push_error(failure)
		quit(1)

func _check(condition: bool, message: String) -> void:
	checks += 1
	if not condition:
		failures.append(message)
