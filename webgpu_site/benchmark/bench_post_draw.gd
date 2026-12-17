extends Node
## One-shot main-scene post-draw marker, not proof of playability or of complete shader readiness.
func _ready() -> void:
	if not OS.has_feature("web"):
		return
	await get_tree().process_frame
	while get_tree().current_scene == null:
		await get_tree().process_frame
	await RenderingServer.frame_post_draw
	JavaScriptBridge.eval("window.__benchPostDraw && window.__benchPostDraw()", true)
