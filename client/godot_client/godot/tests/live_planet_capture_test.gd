extends SceneTree

const MainScene = preload("res://Main.tscn")

var app
var failures: Array[String] = []
var checks := 0
var target_planet_id := 0

func _initialize() -> void:
	call_deferred("_run")

func _run() -> void:
	if OS.get_environment("TWCLONE_GODOT_CAPTURE_LIVE") != "1":
		print("SKIP: set TWCLONE_GODOT_CAPTURE_LIVE=1 for disposable planet-claim acceptance")
		quit(0)
		return
	target_planet_id = int(OS.get_environment("TWCLONE_GODOT_CAPTURE_PLANET_ID"))
	app = MainScene.instantiate()
	root.add_child(app)
	await process_frame
	var login = app.get_node("LoginView")
	login.host_input.text = "127.0.0.1"
	login.port_input.text = OS.get_environment("TWCLONE_GODOT_PORT")
	login.username_input.text = OS.get_environment("TWCLONE_GODOT_USERNAME")
	login.password_input.text = OS.get_environment("TWCLONE_GODOT_PASSWORD")
	login.connect_button.pressed.emit()
	var ready := await _wait_until(func() -> bool:
		var snapshot: Dictionary = app.client_state.snapshot()
		var freshness: Dictionary = snapshot.get("freshness", {})
		return app.auth_session.is_authenticated() and freshness.get("sector") == "fresh" \
			and freshness.get("ship") == "fresh" and app._pending_game_commands.is_empty() \
			and not app._command_refresh_pending,
		300)
	_check(ready, "ordinary player did not authenticate and receive fresh ship/sector state")
	if not ready or target_planet_id <= 0:
		_finish()
		return
	var before: Dictionary = app.client_state.snapshot()
	var selected_planet: Dictionary = {}
	for row in before.get("sector", {}).get("planets", []):
		if row is Dictionary and int(row.get("planet_id", row.get("id", 0))) == target_planet_id:
			selected_planet = row
			break
	_check(not selected_planet.is_empty(), "target planet was absent from the confirmed current sector")
	if selected_planet.is_empty():
		_finish()
		return
	var previous_owner_id: Variant = selected_planet.get("owner_id", null)
	var menu = app.gameplay_view.command_menu
	app.gameplay_view.select_object_key("planet:%d" % target_planet_id)
	await process_frame
	menu.open_for(app.client_state.snapshot(), app.gameplay_view.sector_view.selected_object())
	await process_frame
	var land_button: Button
	for button in menu._action_list.get_children():
		if button is Button and button.text == "Land on planet":
			land_button = button
			break
	_check(land_button != null and not land_button.disabled, "selected planet did not expose an enabled landing action")
	if land_button == null or land_button.disabled:
		_finish()
		return
	land_button.pressed.emit()
	var landed := await _wait_until(func() -> bool:
		return app._landed_planet_id == target_planet_id and app._landing_surface_ready \
			and app.gameplay_view.planet_workflow.visible and app._pending_game_commands.is_empty() \
			and not app._command_refresh_pending,
		360)
	_check(landed, "ordinary player could not land and receive authoritative surface state")
	if not landed:
		_finish()
		return
	var surface = app.gameplay_view.planet_workflow
	_check(surface._surface_identity_confirmed, "planet surface actions appeared without confirmed planet identity")
	var before_claim_text := str(surface._info_label.text)
	if previous_owner_id is int:
		_check(before_claim_text.contains("Owner id: %d" % int(previous_owner_id)), "landing changed ownership before an explicit claim")
	_check(not surface._claim_button.disabled and surface._claim_button.text == "CLAIM THIS PLANET", "landed eligible planet did not offer the explicit claim action")
	# The player selects an ownership option and activates the explicit claim
	# button. No attack or client-side ownership change occurs during landing.
	surface._claim_owner_choice.select(0)
	var refresh_before := int(app.client_state.snapshot().get("refresh_generation", 0))
	surface._claim_button.pressed.emit()
	var claimed := await _wait_until(func() -> bool:
		return app._pending_game_commands.is_empty() and not app._command_refresh_pending \
			and int(app.client_state.snapshot().get("refresh_generation", 0)) > refresh_before \
			and str(surface._info_label.text).contains("Owner id: %d" % int(app.auth_session.player_id)),
		360)
	_check(claimed, "server-confirmed personal claim did not refresh planet ownership: %s" % str(surface._info_label.text))
	_check(str(app.gameplay_view.notification_label.text).contains("Planet claimed"), "client did not present the server-confirmed claim result")
	_check(app.auth_session.is_authenticated(), "player session was lost during the explicit claim workflow")
	if failures.is_empty():
		print("LIVE_PLANET_CLAIM_PASS client=Godot player_id=%d planet_id=%d" % [app.auth_session.player_id, target_planet_id])
	_finish()

func _wait_until(predicate: Callable, max_frames: int) -> bool:
	for _frame in range(max_frames):
		await process_frame
		if predicate.call():
			return true
	return false

func _check(condition: bool, message: String) -> void:
	checks += 1
	if not condition:
		failures.append(message)

func _finish() -> void:
	if not failures.is_empty():
		for failure in failures:
			push_error(failure)
		quit(1)
		return
	print("Godot planet claim UI checks: %d passed" % checks)
	quit(0)
