#include "agent_bridge.h"

#include "core/config/project_settings.h"
#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/io/image.h"
#include "core/io/json.h"
#include "core/io/resource_loader.h"
#include "core/object/class_db.h"
#include "core/object/editor_language.h"
#include "core/object/script_language.h"
#include "core/os/os.h"
#include "core/string/print_string.h"
#include "scene/main/node.h"
#include "scene/main/scene_tree.h"
#include "scene/main/viewport.h"
#include "scene/main/window.h"
#include "scene/resources/shader.h"
#include "scene/resources/texture.h"
#include "servers/rendering/shader_language.h"
#include "servers/rendering/shader_preprocessor.h"
#include "servers/rendering/shader_types.h"

#ifdef TOOLS_ENABLED
#include "editor/editor_interface.h"
#include "editor/editor_node.h"
#include "editor/editor_undo_redo_manager.h"
#include "editor/settings/editor_settings.h"
#endif

#include <cstdio>

// ============================================================================
// StructuredJSONLogger (--structured-logs)
// ============================================================================

void StructuredJSONLogger::logv(const char *p_format, va_list p_list, bool p_err) {
	if (!p_err) {
		return;
	}
	char buf[2048];
	vsnprintf(buf, sizeof(buf), p_format, p_list);
	String msg = String::utf8(buf).strip_edges();
	if (msg.is_empty() || msg.begins_with("{")) {
		return;
	}
	Dictionary d;
	d["severity"] = "error";
	d["file"] = "";
	d["line"] = 0;
	d["column"] = 0;
	d["message"] = msg;
	d["stack_trace"] = "";
	CharString out = JSON::stringify(d).utf8();
	fprintf(stdout, "%s\n", out.get_data());
	fflush(stdout);
}

void StructuredJSONLogger::log_error(const char *p_function, const char *p_file, int p_line, const char *p_code, const char *p_rationale, bool p_editor_notify, ErrorType p_type, const Vector<Ref<ScriptBacktrace>> &p_script_backtraces) {
	const char *sev = "error";
	switch (p_type) {
		case ERR_WARNING:
			sev = "warning";
			break;
		case ERR_SCRIPT:
			sev = "script_error";
			break;
		case ERR_SHADER:
			sev = "shader_error";
			break;
		default:
			sev = "error";
			break;
	}

	String msg = (p_rationale && p_rationale[0] != '\0') ? String::utf8(p_rationale) : String::utf8(p_code ? p_code : "");
	String trace;
	for (int i = 0; i < p_script_backtraces.size(); i++) {
		if (p_script_backtraces[i].is_valid()) {
			trace += p_script_backtraces[i]->format();
		}
	}

	Dictionary d;
	d["severity"] = sev;
	d["file"] = p_file ? String::utf8(p_file) : "";
	d["line"] = p_line;
	d["column"] = 0;
	d["function"] = p_function ? String::utf8(p_function) : "";
	d["message"] = msg;
	d["stack_trace"] = trace;

	CharString out = JSON::stringify(d).utf8();
	fprintf(stdout, "%s\n", out.get_data());
	fflush(stdout);
}

// ============================================================================
// AgentBridgeValidator (--validate-only)
// ============================================================================

static void _collect_project_files(const String &p_dir, Vector<String> &r_gd, Vector<String> &r_scenes, Vector<String> &r_shaders) {
	Ref<DirAccess> da = DirAccess::open(p_dir);
	if (da.is_null()) {
		return;
	}
	da->list_dir_begin();
	String name = da->get_next();
	while (!name.is_empty()) {
		if (name == "." || name == ".." || name.begins_with(".")) {
			name = da->get_next();
			continue;
		}
		String full = p_dir.path_join(name);
		if (da->current_is_dir()) {
			_collect_project_files(full, r_gd, r_scenes, r_shaders);
		} else {
			String ext = name.get_extension().to_lower();
			if (ext == "gd") {
				r_gd.push_back(full);
			} else if (ext == "tscn" || ext == "tres") {
				r_scenes.push_back(full);
			} else if (ext == "gdshader") {
				r_shaders.push_back(full);
			}
		}
		name = da->get_next();
	}
	da->list_dir_end();
}

int AgentBridgeValidator::run_validate_only() {
	uint64_t t0 = OS::get_singleton()->get_ticks_usec();

	Vector<String> gd_files;
	Vector<String> scene_files;
	Vector<String> shader_files;
	_collect_project_files("res://", gd_files, scene_files, shader_files);

	Array errors;

	// 1. Validate .tscn / .tres external res:// references.
	for (const String &path : scene_files) {
		Ref<FileAccess> fa = FileAccess::open(path, FileAccess::READ);
		if (fa.is_null()) {
			continue;
		}
		int line_no = 0;
		while (!fa->eof_reached()) {
			String line = fa->get_line();
			line_no++;
			if (line.begins_with("[ext_resource ")) {
				int p_idx = line.find("path=\"res://");
				if (p_idx >= 0) {
					int start = p_idx + 6;
					int end = line.find("\"", start);
					if (end > start) {
						String ref_path = line.substr(start, end - start);
						if (!FileAccess::exists(ref_path)) {
							Dictionary e;
							e["severity"] = "error";
							e["file"] = path;
							e["line"] = line_no;
							e["column"] = start;
							e["message"] = vformat("Missing ext_resource target: %s", ref_path);
							errors.push_back(e);
						}
					}
				}
			}
		}
	}

	// 2. Validate .gdshader syntax via ShaderPreprocessor + ShaderLanguage.
	for (const String &path : shader_files) {
		Ref<FileAccess> fa = FileAccess::open(path, FileAccess::READ);
		if (fa.is_null()) {
			continue;
		}
		String raw_code = fa->get_as_text();
		String code;
		ShaderPreprocessor pp;
		Error pp_err = pp.preprocess(raw_code, path, code);
		if (pp_err != OK) {
			Dictionary e;
			e["severity"] = "shader_error";
			e["file"] = path;
			e["line"] = 0;
			e["column"] = 0;
			e["message"] = vformat("Shader preprocessing failed (err=%d)", int(pp_err));
			errors.push_back(e);
			continue;
		}
		String shader_type = ShaderLanguage::get_shader_type(code);
		RSE::ShaderMode mode = RSE::SHADER_SPATIAL;
		if (shader_type == "canvas_item") {
			mode = RSE::SHADER_CANVAS_ITEM;
		} else if (shader_type == "particles") {
			mode = RSE::SHADER_PARTICLES;
		} else if (shader_type == "sky") {
			mode = RSE::SHADER_SKY;
		} else if (shader_type == "fog") {
			mode = RSE::SHADER_FOG;
		}

		ShaderLanguage sl;
		ShaderLanguage::ShaderCompileInfo info;
		info.functions = ShaderTypes::get_singleton()->get_functions(mode);
		info.render_modes = ShaderTypes::get_singleton()->get_modes(mode);
		info.shader_types = ShaderTypes::get_singleton()->get_types();

		Error err = sl.compile(code, info);
		if (err != OK) {
			Dictionary e;
			e["severity"] = "shader_error";
			e["file"] = path;
			e["line"] = sl.get_error_line();
			e["column"] = 0;
			e["message"] = sl.get_error_text();
			errors.push_back(e);
		}
	}

	// 3. Validate .gd scripts via ScriptLanguage/EditorLanguage::validate (fast, no scene/asset loading).
#ifdef TOOLS_ENABLED
	EditorLanguage *gd_editor_lang = nullptr;
	for (int i = 0; i < ScriptServer::get_language_count(); i++) {
		ScriptLanguage *sl = ScriptServer::get_language(i);
		if (sl && sl->get_extension() == "gd") {
			gd_editor_lang = sl->get_editor_language();
			break;
		}
	}
	if (gd_editor_lang) {
		for (const String &path : gd_files) {
			Ref<FileAccess> fa = FileAccess::open(path, FileAccess::READ);
			if (fa.is_null()) {
				continue;
			}
			String code = fa->get_as_text();
			List<EditorLanguage::ScriptError> script_errors;
			List<EditorLanguage::Warning> script_warnings;
			if (!gd_editor_lang->validate(code, path, &script_errors, &script_warnings, nullptr, nullptr)) {
				for (const EditorLanguage::ScriptError &se : script_errors) {
					Dictionary e;
					e["severity"] = "script_error";
					e["file"] = se.path.is_empty() ? path : se.path;
					e["line"] = se.start_line;
					e["column"] = se.start_column;
					e["message"] = se.message;
					errors.push_back(e);
				}
			}
		}
	}
#endif

	double elapsed_ms = double(OS::get_singleton()->get_ticks_usec() - t0) / 1000.0;
	Dictionary report;
	report["validate_only"] = true;
	report["scripts_checked"] = gd_files.size();
	report["scenes_checked"] = scene_files.size();
	report["shaders_checked"] = shader_files.size();
	report["error_count"] = errors.size();
	report["passed"] = errors.is_empty();
	report["elapsed_ms"] = elapsed_ms;
	report["errors"] = errors;

	CharString out = JSON::stringify(report).utf8();
	OS::get_singleton()->print("%s\n", out.get_data());
	return errors.is_empty() ? 0 : 1;
}

// ============================================================================
// AgentBridgeServer (Opt-In Local 127.0.0.1 TCP JSON-RPC Bridge)
// ============================================================================

AgentBridgeServer *AgentBridgeServer::singleton = nullptr;
static bool s_agent_bridge_cli_enabled = false;
static int s_agent_bridge_cli_port = 9001;

void AgentBridgeServer::set_cli_enabled(bool p_enabled) {
	s_agent_bridge_cli_enabled = p_enabled;
}

void AgentBridgeServer::set_cli_port(int p_port) {
	if (p_port > 0 && p_port < 65536) {
		s_agent_bridge_cli_port = p_port;
	}
}

bool AgentBridgeServer::is_cli_enabled() {
	return s_agent_bridge_cli_enabled;
}

int AgentBridgeServer::get_cli_port() {
	return s_agent_bridge_cli_port;
}

AgentBridgeServer *AgentBridgeServer::get_singleton() {
	if (singleton == nullptr) {
		singleton = memnew(AgentBridgeServer);
	}
	return singleton;
}

void AgentBridgeServer::destroy_singleton() {
	if (singleton != nullptr) {
		singleton->stop();
		memdelete(singleton);
		singleton = nullptr;
	}
}

AgentBridgeServer::AgentBridgeServer() {}

AgentBridgeServer::~AgentBridgeServer() {
	stop();
}

void AgentBridgeServer::_bind_methods() {
	ClassDB::bind_method(D_METHOD("start", "port"), &AgentBridgeServer::start, DEFVAL(9001));
	ClassDB::bind_method(D_METHOD("stop"), &AgentBridgeServer::stop);
	ClassDB::bind_method(D_METHOD("is_running"), &AgentBridgeServer::is_running);
	ClassDB::bind_method(D_METHOD("get_port"), &AgentBridgeServer::get_port);
}

Error AgentBridgeServer::start(int p_port) {
	if (running) {
		return OK;
	}
	server.instantiate();
	Error err = server->listen(uint16_t(p_port), IPAddress("127.0.0.1"));
	if (err != OK) {
		server.unref();
		ERR_PRINT(vformat("AgentBridge: Failed to listen on 127.0.0.1:%d (err=%d).", p_port, int(err)));
		return err;
	}
	listen_port = p_port;
	running = true;
	print_line(vformat("AgentBridge: Listening on 127.0.0.1:%d (JSON-RPC 2.0, Undo/Redo enabled).", listen_port));
	return OK;
}

void AgentBridgeServer::stop() {
	if (!running) {
		return;
	}
	for (int i = 0; i < clients.size(); i++) {
		if (clients[i].is_valid()) {
			clients[i]->disconnect_from_host();
		}
	}
	clients.clear();
	client_buffers.clear();
	pending_advances.clear();
	if (server.is_valid()) {
		server->stop();
		server.unref();
	}
	running = false;
}

Dictionary AgentBridgeServer::_make_result(const Variant &p_id, const Variant &p_result) {
	Dictionary d;
	d["jsonrpc"] = "2.0";
	d["id"] = p_id;
	d["result"] = p_result;
	return d;
}

Dictionary AgentBridgeServer::_make_error(const Variant &p_id, int p_code, const String &p_message) {
	Dictionary err;
	err["code"] = p_code;
	err["message"] = p_message;
	Dictionary d;
	d["jsonrpc"] = "2.0";
	d["id"] = p_id;
	d["error"] = err;
	return d;
}

void AgentBridgeServer::_send_json(Ref<StreamPeerTCP> p_peer, const Dictionary &p_obj) {
	if (p_peer.is_null() || p_peer->get_status() != StreamPeerTCP::STATUS_CONNECTED) {
		return;
	}
	CharString payload = (JSON::stringify(p_obj) + "\n").utf8();
	p_peer->put_data(reinterpret_cast<const uint8_t *>(payload.get_data()), payload.length());
}

#ifdef TOOLS_ENABLED
Dictionary AgentBridgeServer::_serialize_node_tree(Node *p_node, Node *p_root, int p_depth) {
	Dictionary d;
	if (!p_node) {
		return d;
	}
	d["name"] = String(p_node->get_name());
	d["type"] = p_node->get_class();
	d["path"] = p_root ? String(p_root->get_path_to(p_node)) : String(p_node->get_name());
	Array children;
	if (p_depth < 16) {
		for (int i = 0; i < p_node->get_child_count(); i++) {
			children.push_back(_serialize_node_tree(p_node->get_child(i), p_root, p_depth + 1));
		}
	}
	d["children"] = children;
	return d;
}

Node *AgentBridgeServer::_resolve_scene_node(const String &p_path) {
	EditorInterface *ei = EditorInterface::get_singleton();
	if (!ei) {
		return nullptr;
	}
	Node *root = ei->get_edited_scene_root();
	if (!root) {
		return nullptr;
	}
	if (p_path.is_empty() || p_path == "." || p_path == root->get_name()) {
		return root;
	}
	return root->get_node_or_null(NodePath(p_path));
}
#endif

Dictionary AgentBridgeServer::_handle_request(const Dictionary &p_req, Ref<StreamPeerTCP> p_peer, bool &r_deferred) {
	r_deferred = false;
	Variant id = p_req.get("id", Variant());
	String method = String(p_req.get("method", ""));
	Dictionary params = p_req.get("params", Dictionary());

	if (method == "ping") {
		Dictionary res;
		res["status"] = "ok";
		res["engine"] = "Concept Engine";
		return _make_result(id, res);
	}

	if (method == "advance_frames") {
		int frames = MAX(1, int(params.get("frames", 1)));
		PendingAdvance pa;
		pa.peer = p_peer;
		pa.id = id;
		pa.frames_remaining = frames;
		pending_advances.push_back(pa);
		r_deferred = true;
		return Dictionary();
	}

#ifdef TOOLS_ENABLED
	EditorInterface *ei = EditorInterface::get_singleton();
	EditorUndoRedoManager *ur = EditorUndoRedoManager::get_singleton();
	if (!ei || !ur) {
		return _make_error(id, -32000, "EditorInterface is not available.");
	}

	if (method == "get_scene_tree") {
		Node *root = ei->get_edited_scene_root();
		if (!root) {
			return _make_error(id, -32001, "No active edited scene.");
		}
		return _make_result(id, _serialize_node_tree(root, root, 0));
	}

	if (method == "get_node_properties") {
		String path = String(params.get("path", "."));
		Node *node = _resolve_scene_node(path);
		if (!node) {
			return _make_error(id, -32002, vformat("Node not found: %s", path));
		}
		Dictionary props;
		props["name"] = String(node->get_name());
		props["type"] = node->get_class();
		List<PropertyInfo> plist;
		node->get_property_list(&plist);
		Array filter = params.get("properties", Array());
		for (const PropertyInfo &pi : plist) {
			if (!(pi.usage & PROPERTY_USAGE_STORAGE)) {
				continue;
			}
			if (!filter.is_empty() && !filter.has(pi.name)) {
				continue;
			}
			Variant v = node->get(pi.name);
			if (v.get_type() == Variant::BOOL || v.get_type() == Variant::INT || v.get_type() == Variant::FLOAT || v.get_type() == Variant::STRING) {
				props[pi.name] = v;
			} else {
				props[pi.name] = String(v);
			}
		}
		return _make_result(id, props);
	}

	if (method == "spawn_node") {
		Node *root = ei->get_edited_scene_root();
		if (!root) {
			return _make_error(id, -32001, "No active edited scene.");
		}
		String type_name = String(params.get("type", "Node3D"));
		String parent_path = String(params.get("parent", "."));
		String node_name = String(params.get("name", type_name));

		Node *parent = _resolve_scene_node(parent_path);
		if (!parent) {
			return _make_error(id, -32002, vformat("Parent node not found: %s", parent_path));
		}
		Object *obj = ClassDB::instantiate(StringName(type_name));
		Node *new_node = Object::cast_to<Node>(obj);
		if (!new_node) {
			if (obj) {
				memdelete(obj);
			}
			return _make_error(id, -32003, vformat("Failed to instantiate Node type: %s", type_name));
		}
		new_node->set_name(node_name);

		ur->create_action(vformat("AgentBridge: Spawn %s", node_name));
		ur->add_do_method(parent, "add_child", new_node, true);
		ur->add_do_method(new_node, "set_owner", root);
		ur->add_do_reference(new_node);
		ur->add_undo_method(parent, "remove_child", new_node);
		ur->commit_action();

		Dictionary res;
		res["path"] = String(root->get_path_to(new_node));
		res["name"] = String(new_node->get_name());
		res["type"] = new_node->get_class();
		return _make_result(id, res);
	}

	if (method == "set_node_property") {
		String path = String(params.get("path", "."));
		String prop = String(params.get("property", ""));
		Variant new_val = params.get("value", Variant());
		Node *node = _resolve_scene_node(path);
		if (!node) {
			return _make_error(id, -32002, vformat("Node not found: %s", path));
		}
		Variant old_val = node->get(prop);
		ur->create_action(vformat("AgentBridge: Set %s.%s", path, prop));
		ur->add_do_property(node, prop, new_val);
		ur->add_undo_property(node, prop, old_val);
		ur->commit_action();

		Dictionary res;
		res["ok"] = true;
		res["path"] = path;
		res["property"] = prop;
		return _make_result(id, res);
	}

	if (method == "delete_node") {
		String path = String(params.get("path", ""));
		Node *root = ei->get_edited_scene_root();
		Node *node = _resolve_scene_node(path);
		if (!node || node == root || !node->get_parent()) {
			return _make_error(id, -32002, vformat("Cannot delete node: %s", path));
		}
		Node *parent = node->get_parent();
		ur->create_action(vformat("AgentBridge: Delete %s", path));
		ur->add_do_method(parent, "remove_child", node);
		ur->add_undo_method(parent, "add_child", node, true);
		ur->add_undo_method(node, "set_owner", root);
		ur->add_undo_reference(node);
		ur->commit_action();

		Dictionary res;
		res["deleted"] = path;
		return _make_result(id, res);
	}

	if (method == "undo") {
		bool ok = ur->undo();
		Dictionary res;
		res["undone"] = ok;
		return _make_result(id, res);
	}

	if (method == "redo") {
		bool ok = ur->redo();
		Dictionary res;
		res["redone"] = ok;
		return _make_result(id, res);
	}

	if (method == "capture_viewport_png") {
		String out_path = String(params.get("path", "user://agent_viewport_capture.png"));
		Viewport *vp = ei->get_editor_viewport_3d(0);
		if (!vp) {
			vp = SceneTree::get_singleton() ? SceneTree::get_singleton()->get_root() : nullptr;
		}
		if (!vp || vp->get_texture().is_null()) {
			return _make_error(id, -32004, "Viewport texture unavailable.");
		}
		Ref<Image> img = vp->get_texture()->get_image();
		if (img.is_null()) {
			return _make_error(id, -32004, "Failed to capture viewport image.");
		}
		String abs_path = ProjectSettings::get_singleton()->globalize_path(out_path);
		Error save_err = img->save_png(abs_path);
		if (save_err != OK) {
			return _make_error(id, -32005, vformat("Failed to save PNG to %s (err=%d)", abs_path, int(save_err)));
		}
		Dictionary res;
		res["path"] = abs_path;
		res["width"] = img->get_width();
		res["height"] = img->get_height();
		return _make_result(id, res);
	}
#endif

	return _make_error(id, -32601, vformat("Method not found: %s", method));
}

void AgentBridgeServer::poll() {
	if (!running || server.is_null()) {
		return;
	}

	// Process deferred advance_frames replies.
	for (int i = pending_advances.size() - 1; i >= 0; i--) {
		pending_advances.write[i].frames_remaining--;
		if (pending_advances[i].frames_remaining <= 0) {
			Dictionary res;
			res["advanced"] = true;
			_send_json(pending_advances[i].peer, _make_result(pending_advances[i].id, res));
			pending_advances.remove_at(i);
		}
	}

	// Accept new localhost connections.
	while (server->is_connection_available()) {
		Ref<StreamPeerTCP> peer = server->take_connection();
		if (peer.is_valid()) {
			peer->set_no_delay(true);
			clients.push_back(peer);
			client_buffers.push_back("");
		}
	}

	// Poll active clients for newline-delimited JSON-RPC requests.
	for (int i = clients.size() - 1; i >= 0; i--) {
		Ref<StreamPeerTCP> peer = clients[i];
		if (peer.is_null()) {
			clients.remove_at(i);
			client_buffers.remove_at(i);
			continue;
		}
		peer->poll();
		StreamPeerTCP::Status st = peer->get_status();
		if (st == StreamPeerTCP::STATUS_NONE || st == StreamPeerTCP::STATUS_ERROR) {
			clients.remove_at(i);
			client_buffers.remove_at(i);
			continue;
		}
		int avail = peer->get_available_bytes();
		if (avail > 0) {
			Vector<uint8_t> raw;
			raw.resize(avail);
			if (peer->get_data(raw.ptrw(), avail) == OK) {
				String chunk = String::utf8(reinterpret_cast<const char *>(raw.ptr()), avail);
				client_buffers.write[i] += chunk;
				while (true) {
					int nl = client_buffers[i].find("\n");
					if (nl < 0) {
						break;
					}
					String line = client_buffers[i].substr(0, nl).strip_edges();
					client_buffers.write[i] = client_buffers[i].substr(nl + 1);
					if (line.is_empty()) {
						continue;
					}
					Ref<JSON> json;
					json.instantiate();
					if (json->parse(line) != OK || json->get_data().get_type() != Variant::DICTIONARY) {
						_send_json(peer, _make_error(Variant(), -32700, "Parse error"));
						continue;
					}
					bool deferred = false;
					Dictionary resp = _handle_request(json->get_data(), peer, deferred);
					if (!deferred) {
						_send_json(peer, resp);
					}
				}
			}
		}
	}
}

// ============================================================================
// AgentBridgeEditorPlugin (Opt-In Editor Activation)
// ============================================================================

#ifdef TOOLS_ENABLED
AgentBridgeEditorPlugin::AgentBridgeEditorPlugin() {
	set_process(true);
}

void AgentBridgeEditorPlugin::_notification(int p_what) {
	if (p_what == NOTIFICATION_ENTER_TREE) {
		EditorSettings *es = EditorSettings::get_singleton();
		if (es) {
			if (!es->has_setting("network/agent_bridge/enabled")) {
				es->set_setting("network/agent_bridge/enabled", false);
			}
			if (!es->has_setting("network/agent_bridge/port")) {
				es->set_setting("network/agent_bridge/port", 9001);
			}
		}

		bool enabled = es ? bool(es->get_setting("network/agent_bridge/enabled")) : false;
		int port = es ? int(es->get_setting("network/agent_bridge/port")) : 9001;

		if (AgentBridgeServer::is_cli_enabled()) {
			enabled = true;
			port = AgentBridgeServer::get_cli_port();
		}

		if (enabled) {
			AgentBridgeServer::get_singleton()->start(port);
		}
		set_process(true);
	} else if (p_what == NOTIFICATION_PROCESS) {
		if (AgentBridgeServer::get_singleton()->is_running()) {
			AgentBridgeServer::get_singleton()->poll();
		}
	} else if (p_what == NOTIFICATION_EXIT_TREE) {
		AgentBridgeServer::get_singleton()->stop();
	}
}
#endif
