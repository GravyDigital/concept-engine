/**************************************************************************/
/*  engine_update_label.cpp                                               */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "engine_update_label.h"

#include "core/io/json.h"
#include "core/object/callable_mp.h"
#include "core/os/os.h"
#include "core/os/time.h"
#include "core/version.h"
#include "editor/editor_string_names.h"
#include "editor/settings/editor_settings.h"
#include "scene/main/http_request.h"

bool EngineUpdateLabel::_can_check_updates() const {
	// Concept Engine: the GitHub release check runs whatever the network mode is,
	// and only "Check for Updates: Disable" turns it off.
	return UpdateMode(int(EDITOR_GET("network/connection/check_for_updates"))) != UpdateMode::DISABLED;
}

void EngineUpdateLabel::_check_update() {
	checked_update = true;
	_set_status(UpdateStatus::BUSY);
	PackedStringArray headers;
	headers.push_back("Accept: application/vnd.github+json");
	http->request("https://api.github.com/repos/" CONCEPT_RELEASES_REPO "/releases/latest", headers);
}

void EngineUpdateLabel::_http_request_completed(int p_result, int p_response_code, const PackedStringArray &p_headers, const PackedByteArray &p_body) {
	if (p_result != OK) {
		_set_status(UpdateStatus::ERROR);
		_set_message(TTRC("Failed to check for updates. Error: %d."), theme_cache.error_color, p_result);
		return;
	}

	if (p_response_code == 404) {
		// No release yet, or the repository is private (GitHub answers 404 to anonymous requests then).
		_set_status(UpdateStatus::ERROR);
		_set_message(TTRC("Couldn't find Concept Engine releases on GitHub (repository private?)."), theme_cache.error_color);
		return;
	}

	if (p_response_code != 200) {
		_set_status(UpdateStatus::ERROR);
		_set_message(TTRC("Failed to check for updates. Response code: %d."), theme_cache.error_color, p_response_code);
		return;
	}

	const Variant result = JSON::parse_string(String::utf8((const char *)p_body.ptr(), p_body.size()));
	if (result.get_type() != Variant::DICTIONARY) {
		_set_status(UpdateStatus::ERROR);
		_set_message(TTRC("Failed to parse the GitHub release JSON."), theme_cache.error_color);
		return;
	}
	const Dictionary release = result;

	// Release tags are "concept-<short commit hash>".
	const String tag = release.get("tag_name", "");
	const String release_hash = tag.trim_prefix("concept-");
	const String current_hash = String(GODOT_VERSION_HASH);

	available_newer_version = String();
	download_url = String();

	bool newer = false;
	if (!release_hash.is_empty() && !current_hash.begins_with(release_hash)) {
		// A different build: it's newer only if it was published after this build's commit,
		// so a local build of a later commit doesn't offer an older release.
		const String published_at = String(release.get("published_at", "")).trim_suffix("Z");
		const int64_t published = published_at.is_empty() ? 0 : Time::get_singleton()->get_unix_time_from_datetime_string(published_at);
		newer = GODOT_VERSION_TIMESTAMP == 0 || published > int64_t(GODOT_VERSION_TIMESTAMP);
	}

	if (newer) {
		available_newer_version = release_hash;
		download_url = release.get("html_url", "https://github.com/" CONCEPT_RELEASES_REPO "/releases/latest");
		// Prefer the editor zip itself, so the button downloads it directly.
		const Array assets = release.get("assets", Array());
		for (const Variant &asset_variant : assets) {
			const Dictionary asset = asset_variant;
			const String name = asset.get("name", "");
			if (name.contains("editor") && name.ends_with(".zip")) {
				download_url = asset.get("browser_download_url", download_url);
				break;
			}
		}

		_set_status(UpdateStatus::UPDATE_AVAILABLE);
		_set_message(TTRC("Update available: %s."), theme_cache.update_color, available_newer_version);
		emit_signal("update_available", available_newer_version, download_url);
	} else {
		_set_status(UpdateStatus::UP_TO_DATE);
	}
}

void EngineUpdateLabel::_set_message(const String &p_message, const Color &p_color, const Variant &p_message_argument) {
	if (is_disabled()) {
		add_theme_color_override("font_disabled_color", p_color);
	} else {
		add_theme_color_override(SceneStringName(font_color), p_color);
	}
	current_message = p_message;
	message_argument = p_message_argument;
	_update_message();
}

void EngineUpdateLabel::_set_status(UpdateStatus p_status) {
	status = p_status;
	if (status == UpdateStatus::BUSY || status == UpdateStatus::UP_TO_DATE) {
		// Hide the label to prevent unnecessary distraction.
		hide();
		return;
	} else {
		show();
	}

	switch (status) {
		case UpdateStatus::OFFLINE: {
			set_disabled(false);
			if (int(EDITOR_GET("network/connection/network_mode")) == EditorSettings::NETWORK_OFFLINE) {
				_set_message(TTRC("Offline mode, update checks disabled."), theme_cache.disabled_color);
			} else {
				_set_message(TTRC("Update checks disabled."), theme_cache.disabled_color);
			}
			set_accessibility_live(AccessibilityServerEnums::AccessibilityLiveMode::LIVE_OFF);
			set_tooltip_text("");
			break;
		}

		case UpdateStatus::ERROR: {
			set_disabled(false);
			set_accessibility_live(AccessibilityServerEnums::AccessibilityLiveMode::LIVE_POLITE);
			set_tooltip_text(TTR("An error has occurred. Click to try again."));
		} break;

		case UpdateStatus::UPDATE_AVAILABLE: {
			set_disabled(false);
			set_accessibility_live(AccessibilityServerEnums::AccessibilityLiveMode::LIVE_POLITE);
			set_tooltip_text(TTR("Click to open download page."));
		} break;

		default: {
		}
	}
}

void EngineUpdateLabel::_update_message() {
	if (message_argument.get_type() == Variant::NIL) {
		set_text(TTR(current_message));
	} else {
		set_text(vformat(TTR(current_message), message_argument));
	}
}

EngineUpdateLabel::VersionType EngineUpdateLabel::_get_version_type(const String &p_string, int *r_index) const {
	VersionType type = VersionType::UNKNOWN;
	String index_string;

	static HashMap<String, VersionType> type_map;
	if (type_map.is_empty()) {
		type_map["stable"] = VersionType::STABLE;
		type_map["rc"] = VersionType::RC;
		type_map["beta"] = VersionType::BETA;
		type_map["alpha"] = VersionType::ALPHA;
		type_map["dev"] = VersionType::DEV;
	}

	for (const KeyValue<String, VersionType> &kv : type_map) {
		if (p_string.begins_with(kv.key)) {
			index_string = p_string.trim_prefix(kv.key);
			type = kv.value;
			break;
		}
	}

	if (r_index) {
		if (index_string.is_empty()) {
			*r_index = DEV_VERSION;
		} else {
			*r_index = index_string.to_int();
		}
	}
	return type;
}

String EngineUpdateLabel::_extract_sub_string(const String &p_line) const {
	int j = p_line.find_char('"') + 1;
	return p_line.substr(j, p_line.find_char('"', j) - j);
}

void EngineUpdateLabel::_notification(int p_what) {
	switch (p_what) {
		case EditorSettings::NOTIFICATION_EDITOR_SETTINGS_CHANGED: {
			if (!EditorSettings::get_singleton()->check_changed_settings_in_group("network/connection")) {
				break;
			}

			if (_can_check_updates()) {
				_check_update();
			} else {
				http->cancel_request();
				_set_status(UpdateStatus::OFFLINE);
			}
		} break;

		case NOTIFICATION_THEME_CHANGED: {
			theme_cache.default_color = get_theme_color(SceneStringName(font_color), "Button");
			theme_cache.disabled_color = get_theme_color("font_disabled_color", "Button");
			theme_cache.error_color = get_theme_color("error_color", EditorStringName(Editor));
			theme_cache.update_color = get_theme_color("warning_color", EditorStringName(Editor));
		} break;

		case NOTIFICATION_TRANSLATION_CHANGED: {
			if (!current_message.is_empty()) {
				_update_message();
			}
		} break;

		case NOTIFICATION_READY: {
			if (_can_check_updates()) {
				_check_update();
			} else {
				_set_status(UpdateStatus::OFFLINE);
			}
		} break;
	}
}

void EngineUpdateLabel::_bind_methods() {
	ADD_SIGNAL(MethodInfo("offline_clicked"));
	ADD_SIGNAL(MethodInfo("update_available", PropertyInfo(Variant::STRING, "version"), PropertyInfo(Variant::STRING, "download_url")));
}

void EngineUpdateLabel::pressed() {
	switch (status) {
		case UpdateStatus::OFFLINE: {
			emit_signal("offline_clicked");
		} break;

		case UpdateStatus::ERROR: {
			_check_update();
		} break;

		case UpdateStatus::UPDATE_AVAILABLE: {
			OS::get_singleton()->shell_open(download_url);
		} break;

		default: {
		}
	}
}

EngineUpdateLabel::EngineUpdateLabel() {
	set_underline_mode(UNDERLINE_MODE_ON_HOVER);
	set_auto_translate_mode(AUTO_TRANSLATE_MODE_DISABLED);

	http = memnew(HTTPRequest);
	http->set_https_proxy(EDITOR_GET("network/http_proxy/host"), EDITOR_GET("network/http_proxy/port"));
	http->set_timeout(10.0);
	add_child(http);
	http->connect("request_completed", callable_mp(this, &EngineUpdateLabel::_http_request_completed));
}
