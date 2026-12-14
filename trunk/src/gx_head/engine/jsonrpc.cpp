/*
 * Copyright (C) 2013 Andreas Degert
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include "jsonrpc.h"
#include "gx_harmoniser_plugin.h"
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <ctime>
#include <chrono>
#include <sys/types.h>
#include <sys/socket.h>
#if HAVE_BLUEZ
#include <bluetooth/bluetooth.h>
#include <bluetooth/rfcomm.h>
#endif

#ifndef GUITARIX_AS_PLUGIN
#include "jsonrpc_methods.cc"
#else
#include "jsonrpc_methods-generated.cc"
#endif

const char *engine_state_to_string(gx_engine::GxEngineState s) {
    switch (s) {
    case gx_engine::kEngineOff: return "stopped";
    case gx_engine::kEngineOn: return "running";
    case gx_engine::kEngineBypass: return "bypassed";
    }
    assert(false);
    return 0;
}

gx_engine::GxEngineState string_to_engine_state(const std::string& s) {
    if (s == "stopped") {
        return gx_engine::kEngineOff;
    }
    if (s == "running") {
        return gx_engine::kEngineOn;
    }
    if (s == "bypassed") {
        return gx_engine::kEngineBypass;
    }
    assert(false);
    return gx_engine::kEngineOff;
}

class RpcError: public exception {
public:
    int code;
    Glib::ustring message;
public:
    RpcError(int code_, Glib::ustring message_): code(code_), message(message_) {}
    ~RpcError() throw() { }
    virtual const char* what() const throw() { return message.c_str(); }
};

static std::string rpc_log_timestamp() {
    char buf[32];
    time_t now = time(0);
    struct tm tm_now;
    if (localtime_r(&now, &tm_now)) {
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_now);
        return std::string(buf);
    }
    return "unknown-time";
}

static void trim_line_end(std::string& s) {
    while (!s.empty() && (s[s.size() - 1] == '\n' || s[s.size() - 1] == '\r')) {
        s.erase(s.size() - 1);
    }
}

class JsonString: public JsonValue {
private:
    Glib::ustring string;
    JsonString(Glib::ustring s): JsonValue(), string(s) {}
    ~JsonString() {}
    friend class JsonArray;
    virtual const Glib::ustring& getString() const;
};

class JsonFloat: public JsonValue {
private:
    double value;
    JsonFloat(double v): value(v) {}
    ~JsonFloat() {}
    friend class JsonArray;
    virtual double getFloat() const;
};

class JsonInt: public JsonValue {
private:
    int value;
    JsonInt(int v): value(v) {}
    ~JsonInt() {}
    friend class JsonArray;
    virtual double getFloat() const;
    virtual int getInt() const;
};

class JsonObject: public JsonValue {
private:
    streampos position;
    gx_system::JsonParser& jp;
    JsonObject(gx_system::JsonParser& jp_): JsonValue(), position(jp_.get_streampos()), jp(jp_) {}
    ~JsonObject() {}
    friend class JsonArray;
    virtual gx_system::JsonSubParser getSubParser() const;
};

JsonArray::~JsonArray() {
    for (iterator i = begin(); i != end(); ++i) {
        delete *i;
    }
}

JsonValue *JsonArray::operator[](unsigned int i) {
    if (i >= size()) {
        throw RpcError(-32602, "Invalid param -- wrong argument count");
    }
    return std::vector<JsonValue*>::operator[](i);
}

void JsonArray::append(gx_system::JsonParser& jp) {
    if (jp.peek() == gx_system::JsonParser::value_string) {
        jp.next();
        push_back(new JsonString(jp.current_value()));
    } else if (jp.peek() == gx_system::JsonParser::value_number) {
        jp.next();
        std::string str = jp.current_value();
        char *endptr;
        int n = strtol(str.c_str(), &endptr, 10);
        if (*endptr == '\0') {
            push_back(new JsonInt(n));
        } else {
            istringstream b(str.c_str());
            float f;
            b >> f;
            push_back(new JsonFloat(f));
        }
    } else if (jp.peek() & (gx_system::JsonParser::begin_array|gx_system::JsonParser::begin_object)) {
        push_back(new JsonObject(jp));
        jp.skip_object();
    } else {
        throw gx_system::JsonException("unexpected token");
    }
}

double JsonValue::getFloat() const {
    throw RpcError(-32602, "Invalid param -- float expected");
}

int JsonValue::getInt() const {
    throw RpcError(-32602, "Invalid param -- int expected");
}

const Glib::ustring& JsonValue::getString() const {
    throw RpcError(-32602, "Invalid param -- string expected");
}

gx_system::JsonSubParser JsonValue::getSubParser() const {
    throw RpcError(-32602, "Invalid param -- object expected");
}

double JsonFloat::getFloat() const {
    return value;
}

double JsonInt::getFloat() const {
    return value;
}

int JsonInt::getInt() const {
    return value;
}

const Glib::ustring& JsonString::getString() const {
    return string;
}

gx_system::JsonSubParser JsonObject::getSubParser() const {
    return gx_system::JsonSubParser(jp, position);
}


/****************************************************************
 ** class UiBuilderVirt
 */

class CmdConnection;

class UiBuilderVirt: public UiBuilder {
private:
    static gx_system::JsonWriter *jw;
    static const gx_system::CmdlineOptions *options;
    static void openTabBox_(const char* label);
    static void openVerticalBox_(const char* label);
    static void openVerticalBox1_(const char* label);
    static void openVerticalBox2_(const char* label);
    static void openHorizontalBox_(const char* label);
    static void openHorizontalhideBox_(const char* label);
    static void openHorizontalTableBox_(const char* label);
    static void openFrameBox_(const char* label);
    static void openFlipLabelBox_(const char* label);
    static void openpaintampBox_(const char* label);
    static void insertSpacer_();
    static void set_next_flags_(int flags);
    static void create_big_rackknob_(const char *id, const char *label);
    static void create_mid_rackknob_(const char *id, const char *label);
    static void create_small_rackknob_(const char *id, const char *label);
    static void create_small_rackknobr_(const char *id, const char *label);
    static void create_master_slider_(const char *id, const char *label);
    static void create_feedback_slider_(const char *id, const char *label);
    static void create_selector_no_caption_(const char *id);
    static void create_selector_(const char *id, const char *label);
    static void create_simple_meter_(const char *id);
    static void create_simple_c_meter_(const char *id,const char *idl, const char *label);
    static void create_spin_value_(const char *id, const char *label);
    static void create_switch_no_caption_(const char *sw_type,const char * id);
    static void create_feedback_switch_(const char *sw_type,const char * id);
    static void create_fload_switch_(const char *sw_type,const char * id,const char * idf);
    static void create_switch_(const char *sw_type,const char * id, const char *label);
    static void create_wheel_(const char * id, const char *label);
    static void create_port_display_(const char *id, const char *label);
    static void create_p_display_(const char *id, const char *idl, const char *idh);
    static void create_simple_spin_value_(const char *id);
    static void create_eq_rackslider_no_caption_(const char *id);
    static void closeBox_();
    static void load_glade_(const char *data);
    static void load_glade_file_(const char *fname);
public:
    UiBuilderVirt(gx_system::JsonWriter *jw, const gx_system::CmdlineOptions *options, PluginDef *pd);
    ~UiBuilderVirt();
};


/****************************************************************
 ** class CmdConnection
 */

const static int InterfaceVersionMajor = 1;
const static int InterfaceVersionMinor = 2;

CmdConnection::CmdConnection(GxService& serv_, const Glib::RefPtr<Gio::SocketConnection>& connection_)
    : serv(serv_),
      connection(connection_),
      outgoing(),
      current_offset(0),
      midi_config_mode(false),
      flags(),
      maxlevel() {
    gx_engine::ParamMap& pmap = serv.settings.get_param();
    for (gx_engine::ParamMap::iterator i = pmap.begin(); i != pmap.end(); ++i) {
        if (i->second->isMaxlevel()) {
            maxlevel[i->first] = i->second->getFloat().get_value();
        }
    }
    jp.start_parser();
}

CmdConnection::~CmdConnection() {
    if (midi_config_mode) {
        serv.jack.get_engine().controller_map.set_config_mode(false, -1);
    }
    
}

static struct {
    const char *token;
    CmdConnection::msg_type start;
    CmdConnection::msg_type end;
} token_range[] = {
    { "all", (CmdConnection::msg_type)0, (CmdConnection::msg_type)(CmdConnection::END_OF_FLAGS-1) },
    { "preset", CmdConnection::f_preset_changed, CmdConnection::f_preset_changed },
    { "state", CmdConnection::f_state_changed, CmdConnection::f_state_changed },
    { "freq", CmdConnection::f_freq_changed, CmdConnection::f_freq_changed },
    { "display", CmdConnection::f_display, CmdConnection::f_display_state },
    { "tuner", CmdConnection::f_selection_done, CmdConnection::f_selection_done },
    { "presetlist_changed", CmdConnection::f_presetlist_changed, CmdConnection::f_presetlist_changed },
    { "logger", CmdConnection::f_log_message, CmdConnection::f_log_message },
    { "midi", CmdConnection::f_midi_changed, CmdConnection::f_midi_value_changed },
    { "param", CmdConnection::f_parameter_change_notify, CmdConnection::f_parameter_change_notify },
    { "plugins_changed", CmdConnection::f_plugins_changed, CmdConnection::f_plugins_changed },
    { "misc", CmdConnection::f_misc_msg, CmdConnection::f_misc_msg },
    { "units_changed", CmdConnection::f_units_changed, CmdConnection::f_units_changed },
};

bool CmdConnection::find_token(const Glib::ustring& token, msg_type *start, msg_type *end) {
    for (unsigned int i = 0; i < sizeof(token_range) / sizeof(token_range[0]); ++i) {
        if (token == token_range[i].token) {
            *start = token_range[i].start;
            *end = token_range[i].end;
            return true;
        }
    }
    return false;
}

void CmdConnection::listen(const Glib::ustring& tp) {
    msg_type start, end;
    if (!find_token(tp, &start, &end)) {
        cerr << "unknown listen token: " << tp << endl;
        return;
    }
    for (int i = start; i <= end; i++) {
        activate(i, true);
    }
}

void CmdConnection::unlisten(const Glib::ustring& tp) {
    msg_type start, end;
    if (!find_token(tp, &start, &end)) {
        cerr << "unknown listen token: " << tp << endl;
        return;
    }
    for (int i = start; i <= end; i++) {
        activate(i, false);
    }
}

void CmdConnection::send_notify_end(gx_system::JsonStringWriter& jw, bool send_out) {
    jw.send_notify_end();
    if (send_out) {
        jw.finish();
        send(jw);
    }
}

static void write_plugin_state(gx_system::JsonWriter& jw, gx_engine::Plugin *i) {
    jw.begin_object();
    jw.write_kv("id", i->get_pdef()->id);
    jw.write_kv("on_off", i->get_on_off());
    jw.write_kv("box_visible", i->get_box_visible());
    jw.write_kv("position", i->get_position());
    jw.write_kv("post_pre", i->get_effect_post_pre());
    jw.write_kv("stereo", (i->get_pdef()->flags & PGN_STEREO) == PGN_STEREO);
    const char *p;
    p = i->get_pdef()->category;
    if (p) {
        jw.write_kv("category", p);
    }
    p = i->get_pdef()->name;
    if (p) {
        jw.write_kv("name", p);
    }
    p = i->get_pdef()->shortname;
    if (p) {
        jw.write_kv("shortname", p);
    }
    p = i->get_pdef()->description;
    if (p) {
        jw.write_kv("description", p);
    }
    jw.end_object();
}

static void write_parameter_state(gx_system::JsonWriter& jw, const gx_engine::Parameter& p) {
    jw.begin_object();
    if (p.hasRange()) {
        jw.write_kv("lower_bound", p.getLowerAsFloat());
        jw.write_kv("upper_bound", p.getUpperAsFloat());
        jw.write_kv("step", p.getStepAsFloat());
    }
    const value_pair *pairs = p.getValueNames();
    if (pairs) {
        jw.write_key("value_names");
        jw.begin_array();
        for (; pairs->value_id; pairs++) {
            jw.begin_array();
            jw.write(pairs->value_id);
            jw.write(p.value_label(*pairs));
            jw.end_array();
        }
        jw.end_array();
    }
    jw.write_kv("name", p.l_name());
    jw.write_kv("group", p.l_group());
    jw.write_kv("type", p.get_typename());
    gx_engine::Parameter::ctrl_type t = p.getControlType();
    if (t == gx_engine::Parameter::Continuous) {
        jw.write_key("ctl_continous");
        jw.write(1);
    } else if (t == gx_engine::Parameter::Switch) {
        jw.write_key("ctl_switch");
        jw.write(1);
    } else if (t == gx_engine::Parameter::Enum) {
        jw.write_key("ctl_enum");
        jw.write(1);
    }
    jw.write_key("value");
    jw.begin_object();
    p.writeJSON(jw);
    jw.end_object();
    jw.end_object();
}

static void write_jack_client_activity_status(
    gx_system::JsonWriter& jw,
    const gx_jack::JackClientActivityStatus& status) {
    jw.begin_object();
    jw.write_kv("ok", status.ok);
    jw.write_kv("changed", status.changed);
    jw.write_kv("active", status.active);
    jw.write_kv("allActive", status.active);
    jw.write_kv("anyActive", status.any_active);
    jw.write_kv("inactive", status.inactive);
    jw.write_kv("ampActive", status.amp_active);
    jw.write_kv("fxActive", status.fx_active);
    jw.write_kv("ampPresent", status.amp_present);
    jw.write_kv("fxPresent", status.fx_present);
    jw.write_kv("singleClient", status.single_client);
    jw.write_kv("generation", static_cast<double>(status.generation));
    jw.write_kv(
        "transitionUsecs", static_cast<double>(status.transition_usecs));
    jw.write_kv(
        "ampCallbackCount", static_cast<double>(status.amp_callback_count));
    jw.write_kv(
        "fxCallbackCount", static_cast<double>(status.fx_callback_count));
    jw.write_kv(
        "ampCallbacksSinceActivate",
        static_cast<double>(status.amp_callbacks_since_activate));
    jw.write_kv(
        "fxCallbacksSinceActivate",
        static_cast<double>(status.fx_callbacks_since_activate));
    jw.write_kv("ampRampMode", status.amp_ramp_mode);
    jw.write_kv("fxRampMode", status.fx_ramp_mode);
    jw.write_kv("engineReady", status.engine_ready);
    jw.write_kv("ampRc", status.amp_rc);
    jw.write_kv("fxRc", status.fx_rc);
    jw.write_kv("rollbackAmpRc", status.rollback_amp_rc);
    jw.write_kv("rollbackFxRc", status.rollback_fx_rc);
    jw.write_kv("rollbackIncomplete", status.rollback_incomplete);
    jw.write_kv("lastError", status.last_error);
    jw.end_object();
}

static inline bool unit_match(const Glib::ustring& id, const Glib::ustring& prefix, const char** gl) {
    if (id.compare(0, prefix.size(), prefix) == 0) {
        return true;
    }
    if (!gl) {
        return false;
    }
    while (*gl) {
        const char *p = *gl;
        if (p[0] == '.') {
            p += 1;
            int n = strlen(p);
            if (strncmp(id.c_str(), p, n) == 0 && id[n] == '.') {
                return true;
            }
        }
        gl += 2;
    }
    return false;
}

#define START_FUNCTION_SWITCH(v)    switch (v) {
#define FUNCTION(n)                 break; case RPCM_##n:
#define PROCEDURE(n)                break; case RPNM_##n:
#define END_FUNCTION_SWITCH(s)      break; default: s; }

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-enum-enum-conversion"

void CmdConnection::call(gx_system::JsonWriter& jw, const methodnames *mn, JsonArray& params) {
    START_FUNCTION_SWITCH(mn->m_id);

    // `set` predates request/response use and remains classified as a
    // notification in the generated interface. Accepting its existing enum in
    // the call path lets newer clients attach an id and receive an
    // acknowledgement without changing notification behaviour for old clients.
    case RPNM_set: {
        apply_parameter_set(params);
        jw.write_lit("true");
        break;
    }

    FUNCTION(prepare_mnam_models)
    case RPCM_prepare_nam_models: {
        if (params.empty() || (params.size() - 1) % 3 != 0) {
            throw RpcError(
                -32602,
                "Invalid param -- expected generation followed by slot/path/size triples");
        }
        const Glib::ustring generation = params[0]->getString();
        if (generation.empty()) {
            throw RpcError(-32602, "Invalid param -- generation must not be empty");
        }
        if ((params.size() - 1) / 3 > 32) {
            throw RpcError(-32602, "Invalid param -- too many prepared NAM models");
        }
        std::vector<gx_engine::PreparedNamModelDescriptor> descriptors, pedals, secondary_pedals;
        for (unsigned int i = 1; i < params.size(); i += 3) {
            const Glib::ustring slot_name = params[i]->getString();
            const Glib::ustring filename = params[i+1]->getString();
            const float size = params[i+2]->getFloat();
            const bool standalone = mn->m_id == RPCM_prepare_nam_models &&
                (slot_name == "NAM" || slot_name == "SNAM");
            if ((!standalone && slot_name != "A" && slot_name != "B") || filename.empty() ||
                !std::isfinite(size) || size < 0.0f || size > 1.0f) {
                throw RpcError(-32602, "Invalid prepared NAM model descriptor");
            }
            auto& target = slot_name == "NAM" ? pedals :
                slot_name == "SNAM" ? secondary_pedals : descriptors;
            target.push_back(gx_engine::PreparedNamModelDescriptor{
                static_cast<char>(slot_name[0]), filename, size,
            });
        }
        auto& engine = serv.jack.get_engine();
        gx_engine::PreparedNamModelResult result =
            engine.mneural_amp.prepare_song_models(generation, descriptors);
        // Legacy amp-only preparation also releases preceding pedal pins.
        for (const auto& pedal_result : {
            engine.neural_amp.prepare_song_models(pedals),
            engine.sneural_amp.prepare_song_models(secondary_pedals)}) {
            if (mn->m_id == RPCM_prepare_nam_models) {
                result.requested += pedal_result.requested;
                result.active_hits += pedal_result.active_hits;
                result.cache_hits += pedal_result.cache_hits;
                result.loaded += pedal_result.loaded;
                result.capacity += pedal_result.capacity;
                result.rapid_switch_ready = result.rapid_switch_ready &&
                    pedal_result.rapid_switch_ready;
            }
        }
        jw.begin_object();
        jw.write_kv("requested", result.requested);
        jw.write_kv("activeHits", result.active_hits);
        jw.write_kv("cacheHits", result.cache_hits);
        jw.write_kv("loaded", result.loaded);
        jw.write_kv("capacity", result.capacity);
        jw.write_kv("hostSampleRate", result.host_sample_rate);
        jw.write_bool_kv("rapidSwitchReady", result.rapid_switch_ready);
        jw.end_object();
    }

    FUNCTION(nam_has_lite_model) {
        if (params.size() != 1) throw RpcError(-32602, "Expected one NAM file path");
        try {
            jw.write_lit(gx_engine::NeuralAmp::has_lite_model(params[0]->getString()) ? "true" : "false");
        } catch (const std::exception& error) {
            throw RpcError(-32602, error.what());
        }
    }
    FUNCTION(prepare_ir_configs)
    case RPCM_prepare_inline_ir_configs: {
        if (params.empty() || params.size() > 33 || params[0]->getString().empty()) {
            throw RpcError(-32602, "Expected generation followed by at most 32 IR configurations");
        }
        std::vector<gx_engine::GxJConvSettings> settings;
        for (unsigned int i = 1; i < params.size(); ++i) {
            gx_engine::GxJConvSettings setting;
            gx_system::JsonSubParser parser = params[i]->getSubParser();
            setting.readJSON(parser);
            if (setting.getFullIRPath().empty()) {
                throw RpcError(-32602, "Prepared IR path must not be empty");
            }
            settings.push_back(setting);
        }
        auto& engine = serv.jack.get_engine();
        auto& convolver = mn->m_id == RPCM_prepare_inline_ir_configs ? engine.inline_convolver : engine.mono_convolver;
        const auto result = convolver.prepare_song_irs(settings);
        jw.begin_object();
        jw.write_kv("requested", result.requested);
        jw.write_kv("activeHits", result.active_hits);
        jw.write_kv("cacheHits", result.cache_hits);
        jw.write_kv("loaded", result.loaded);
        jw.write_kv("capacity", result.capacity);
        jw.write_kv("hostSampleRate", result.host_sample_rate);
        jw.write_bool_kv("rapidSwitchReady", result.rapid_switch_ready);
        jw.end_object();
    }

    FUNCTION(set_scene)
    case RPCM_set_scene_muted: {
        typedef std::chrono::steady_clock SceneClock;
        const auto scene_started_at = SceneClock::now();
        const auto elapsed_ms = [](SceneClock::time_point start,
                                   SceneClock::time_point end) {
            return std::chrono::duration<double, std::milli>(end - start).count();
        };
        const bool externally_muted = mn->m_id == RPCM_set_scene_muted;
        bool snap_output_gain = false;
        bool snap_nam_gain_rt = false;
        bool snap_snam_gain_rt = false;
        bool snap_mnam_gain_rt = false;
        bool snap_rack_gain = false;
        bool snap_cab_gain = false;
        bool snap_ir_gain = false;
        bool snap_inline_gain = false;
        if (params.size() & 1) {
            throw RpcError(-32602, "Invalid param -- array length must be even");
        }
        const auto jack_status = serv.jack.get_jack_client_activity_status();
        if (!jack_status.ok || !jack_status.active ||
            !serv.jack.get_engine().scene_commit_ready()) {
            // Do not apply half a scene before JACK has supplied the engine's
            // runtime dimensions: module activation may allocate buffers from
            // both values. The client can retry without any parameter having
            // changed.
            throw RpcError(-32000, "Audio engine is not ready");
        }

        // Unlike legacy `set`, a scene transaction rejects unknown ids and
        // validates every value before changing the first parameter. This
        // catches malformed scene payloads without leaving a partially applied
        // rack merely because a later pair had the wrong type.
        gx_engine::ParamMap& param = serv.settings.get_param();
        for (unsigned int i = 0; i < params.size(); i += 2) {
            const Glib::ustring& parameter_id = params[i]->getString();
            if (!param.hasId(parameter_id)) {
                throw RpcError(
                    -32602,
                    Glib::ustring::compose("Invalid param -- variable %1 unknown", parameter_id));
            }
            gx_engine::Parameter& p = param[parameter_id];
            JsonValue *v = params[i+1];
            if (p.isFloat()) {
                if (p.getControlType() == gx_engine::Parameter::Enum &&
                    dynamic_cast<JsonString*>(v)) {
                    if (p.getFloat().idx_from_id(v->getString()) < 0) {
                        throw RpcError(
                            -32602,
                            Glib::ustring::compose(
                                "Invalid param -- enum value %1 unknown for %2",
                                v->getString(), parameter_id));
                    }
                } else {
                    v->getFloat();
                }
            } else if (p.isInt()) {
                if (p.getControlType() == gx_engine::Parameter::Enum &&
                    dynamic_cast<JsonString*>(v)) {
                    if (p.getInt().idx_from_id(v->getString()) < 0) {
                        throw RpcError(
                            -32602,
                            Glib::ustring::compose(
                                "Invalid param -- enum value %1 unknown for %2",
                                v->getString(), parameter_id));
                    }
                } else {
                    v->getInt();
                }
            } else if (p.isBool()) {
                v->getInt();
            } else if (p.isFile() || p.isString()) {
                v->getString();
            } else if (dynamic_cast<gx_engine::JConvParameter*>(&p) != 0) {
                gx_engine::GxJConvSettings s;
                gx_system::JsonSubParser jps = v->getSubParser();
                s.readJSON(jps);
            } else if (dynamic_cast<gx_engine::SeqParameter*>(&p) != 0) {
                gx_engine::GxSeqSettings s;
                gx_system::JsonSubParser jps = v->getSubParser();
                s.readJSON(jps);
            } else {
                throw RpcError(-32602, "Invalid param -- unknown variable type");
            }

            if (externally_muted) {
                // Protocol IDs use the same byte identity as ParamMap keys.
                const std::string& attr = parameter_id.raw();
                snap_output_gain = snap_output_gain || attr == "amp.out_master";
                snap_rack_gain = snap_rack_gain ||
                    attr == "gain.gain" || attr == "gain.on_off";
                snap_cab_gain = snap_cab_gain ||
                    attr == "cab.output" || attr == "cab.on_off";
                snap_inline_gain |= attr == "inline_ir.gain" || attr == "inline_ir.wet_dry" || attr == "inline_ir.on_off";
                snap_ir_gain = snap_ir_gain ||
                    attr == "jconv_mono.gain" || attr == "jconv_mono.wet_dry" ||
                    attr == "jconv_mono.on_off";
                snap_nam_gain_rt = snap_nam_gain_rt ||
                    attr == "nam.input" || attr == "nam.output" ||
                    attr == "nam.on_off";
                snap_snam_gain_rt = snap_snam_gain_rt ||
                    attr == "snam.input" || attr == "snam.output" ||
                    attr == "snam.on_off";
                snap_mnam_gain_rt = snap_mnam_gain_rt ||
                    attr == "mnam.input" || attr == "mnam.inputb" ||
                    attr == "mnam.output" || attr == "mnam.mix" ||
                    attr == "mnam.on_off";
            }
        }

        const auto validation_finished_at = SceneClock::now();
        gx_engine::GxEngine& engine = serv.jack.get_engine();
        // A model replacement already obtains exclusive ownership of its DSP
        // state via sync(). During an externally-muted scene, finish the gain
        // accumulators under that ownership rather than requiring a second RT
        // callback solely to observe the same state. The batch guard lets the
        // model callback report whether that safe fast path actually ran.
        engine.neural_amp.begin_scene_parameter_batch(externally_muted);
        engine.sneural_amp.begin_scene_parameter_batch(externally_muted);
        engine.mneural_amp.begin_scene_parameter_batch(externally_muted);
        bool output_gain_preset = false;
        bool nam_gain_preset = false;
        bool snam_gain_preset = false;
        bool mnam_gain_preset = false;
        bool output_gain_control_preset = false;
        bool nam_gain_control_preset = false;
        bool snam_gain_control_preset = false;
        bool mnam_gain_control_preset = false;
        bool rack_gain_control_preset = false;
        bool cab_gain_control_preset = false;
        bool ir_gain_control_preset = false;
        try {
            apply_parameter_set(params);
            nam_gain_preset = engine.neural_amp.finish_scene_parameter_batch();
            snam_gain_preset = engine.sneural_amp.finish_scene_parameter_batch();
            mnam_gain_preset = engine.mneural_amp.finish_scene_parameter_batch();
        } catch (...) {
            // Never leak an external-mute context into a later interactive
            // parameter change if a plugin callback rejects this batch.
            engine.neural_amp.finish_scene_parameter_batch();
            engine.sneural_amp.finish_scene_parameter_batch();
            engine.mneural_amp.finish_scene_parameter_batch();
            throw;
        }
        const auto parameters_finished_at = SceneClock::now();


        // Do not arm a bypassed NAM wrapper: it cannot consume an RT request,
        // and carrying the request into a later unmuted activation would turn
        // a scene-only snap into an interactive one.
        snap_nam_gain_rt = snap_nam_gain_rt &&
            engine.neural_amp.plugin.get_on_off();
        snap_snam_gain_rt = snap_snam_gain_rt &&
            engine.sneural_amp.plugin.get_on_off();
        snap_mnam_gain_rt = snap_mnam_gain_rt &&
            engine.mneural_amp.plugin.get_on_off();
        snap_rack_gain = snap_rack_gain &&
            engine.pluginlist.lookup_plugin("gain")->get_on_off();
        snap_cab_gain = snap_cab_gain && engine.cabinet.plugin.get_on_off();
        snap_ir_gain = snap_ir_gain && engine.mono_convolver.plugin.get_on_off();
        snap_inline_gain &= engine.inline_convolver.plugin.get_on_off();
        const int requested_gain_snaps = static_cast<int>(snap_inline_gain) +
            static_cast<int>(snap_output_gain) +
            static_cast<int>(snap_nam_gain_rt) +
            static_cast<int>(snap_snam_gain_rt) +
            static_cast<int>(snap_mnam_gain_rt) +
            static_cast<int>(snap_rack_gain) + static_cast<int>(snap_cab_gain) +
            static_cast<int>(snap_ir_gain);
        bool commit_ok = false;
        bool processing_topology_changed = false;
        bool rt_state_changed = false;
        bool topology_changed = engine.commit_pending_module_lists(
            externally_muted, &commit_ok,
            &processing_topology_changed, &rt_state_changed);
        const auto module_commit_finished_at = SceneClock::now();
        // Built-in cabinets use a periodic updater for interactive edits.
        // A guarded scene must install its IR before acknowledging readiness,
        // rather than allowing that timer to reload it after output reopens.
        if (externally_muted) {
            const bool mono_cab_ready = engine.cabinet.settle_muted_scene();
            const bool stereo_cab_ready = engine.cabinet_st.settle_muted_scene();
            if (!mono_cab_ready || !stereo_cab_ready) {
                throw RpcError(-32000, "Scene cabinet did not become ready");
            }
        }
        const auto cabinets_finished_at = SceneClock::now();

        bool chain_settled = !topology_changed ||
            engine.wait_ramp_up_finished();
        const auto chain_ramp_finished_at = SceneClock::now();

        // Commit first: activation of a newly inserted processor may clear its
        // state. Once the final chain is published, quiesce every changed
        // smoother together and use one callback completion as an ownership
        // barrier. This is independent of processor position and closes the
        // race where a callback had already passed mNAM/output before the old
        // RT snap was armed, yet its later completion satisfied the wait.
        const bool scene_control_barrier_requested =
            commit_ok && chain_settled && requested_gain_snaps > 0;
        bool scene_control_barrier_finished =
            !scene_control_barrier_requested;
        if (scene_control_barrier_requested) {
            scene_control_barrier_finished =
                engine.preset_muted_scene_smoothers(
                    snap_output_gain, snap_nam_gain_rt,
                    snap_snam_gain_rt, snap_mnam_gain_rt,
                    snap_rack_gain, snap_cab_gain, snap_ir_gain, snap_inline_gain);
            if (scene_control_barrier_finished) {
                output_gain_control_preset = snap_output_gain;
                nam_gain_control_preset = snap_nam_gain_rt;
                snam_gain_control_preset = snap_snam_gain_rt;
                mnam_gain_control_preset = snap_mnam_gain_rt;
                rack_gain_control_preset = snap_rack_gain;
                cab_gain_control_preset = snap_cab_gain;
                ir_gain_control_preset = snap_ir_gain;
                output_gain_preset = output_gain_control_preset;
                nam_gain_preset = nam_gain_preset || nam_gain_control_preset;
                snam_gain_preset = snam_gain_preset || snam_gain_control_preset;
                mnam_gain_preset = mnam_gain_preset || mnam_gain_control_preset;
            }
        }
        const auto smoother_barrier_finished_at = SceneClock::now();

        // A timed-out ownership barrier leaves accumulator state untouched and
        // restores every processor. Retain the RT request as a bounded fallback
        // so a transient scheduling delay can still complete this transaction.
        const bool output_gain_rt_requested =
            snap_output_gain && !output_gain_control_preset;
        const bool nam_gain_rt_requested =
            snap_nam_gain_rt && !nam_gain_control_preset;
        const bool snam_gain_rt_requested =
            snap_snam_gain_rt && !snam_gain_control_preset;
        const bool mnam_gain_rt_requested =
            snap_mnam_gain_rt && !mnam_gain_control_preset;
        const bool rack_gain_rt_requested = snap_rack_gain && !rack_gain_control_preset;
        const bool cab_gain_rt_requested = snap_cab_gain && !cab_gain_control_preset;
        const bool inline_gain_rt_requested = snap_inline_gain && !scene_control_barrier_finished;
        if (inline_gain_rt_requested) engine.inline_convolver.request_scene_smoother_snap();
        const bool ir_gain_rt_requested = snap_ir_gain && !ir_gain_control_preset;
        if (rack_gain_rt_requested) engine.scene_rack_gain.request_scene_smoother_snap();
        if (cab_gain_rt_requested) engine.cabinet.request_scene_smoother_snap();
        if (ir_gain_rt_requested) engine.mono_convolver.request_scene_smoother_snap();
        if (output_gain_rt_requested) {
            engine.scene_outputlevel.request_scene_smoother_snap();
        }
        if (nam_gain_rt_requested) {
            engine.neural_amp.request_scene_smoother_snap();
        }
        if (snam_gain_rt_requested) {
            engine.sneural_amp.request_scene_smoother_snap();
        }
        if (mnam_gain_rt_requested) {
            engine.mneural_amp.request_scene_smoother_snap();
        }

        // A snap can be consumed while module-list publication/release is
        // completing.  Only arm a chain which still owns a pending request;
        // waiting for the unrelated chain made mono mNAM-B swaps depend on an
        // idle/stalled stereo client and doubled the worst-case timeout.
        const bool output_gain_pending = output_gain_rt_requested &&
            engine.scene_outputlevel.is_scene_smoother_snap_pending();
        const bool nam_gain_pending = nam_gain_rt_requested &&
            engine.neural_amp.is_scene_smoother_snap_pending();
        const bool snam_gain_pending = snam_gain_rt_requested &&
            engine.sneural_amp.is_scene_smoother_snap_pending();
        const bool mnam_gain_pending = mnam_gain_rt_requested &&
            engine.mneural_amp.is_scene_smoother_snap_pending();
        const bool mono_gain_pending =
            nam_gain_pending || snam_gain_pending || mnam_gain_pending ||
            (rack_gain_rt_requested && engine.scene_rack_gain.is_scene_smoother_snap_pending()) ||
            (cab_gain_rt_requested && engine.cabinet.is_scene_smoother_snap_pending()) ||
            (ir_gain_rt_requested && engine.mono_convolver.is_scene_smoother_snap_pending()) ||
            (inline_gain_rt_requested && engine.inline_convolver.is_scene_smoother_snap_pending());
        // Control callbacks and chain publication alone do not prove that the
        // new resident scene has reached audio. While Houston owns the hardware
        // mute, observe callback entry on both chains after publication. This
        // is independent of effect type and avoids making acknowledgement wait
        // for an expensive plugin to finish its whole DSP block. Callback
        // completion remains a separate lifetime/smoother predicate and is
        // requested only on chains which still own a gain snap.
        const gx_engine::SceneAudioCycleStatus scene_audio_status =
            engine.wait_scene_audio_cycle(
                mono_gain_pending, output_gain_pending, externally_muted);
        const bool gain_audio_cycle_finished = scene_audio_status.finished();
        const bool scene_audio_ready = scene_audio_status.started();
        const auto audio_cycle_finished_at = SceneClock::now();

        bool output_gain_settled =
            !snap_output_gain || output_gain_control_preset;
        bool nam_gain_settled =
            !snap_nam_gain_rt || nam_gain_control_preset;
        bool snam_gain_settled =
            !snap_snam_gain_rt || snam_gain_control_preset;
        bool mnam_gain_settled =
            !snap_mnam_gain_rt || mnam_gain_control_preset;
        if (output_gain_rt_requested) {
            output_gain_settled =
                engine.scene_outputlevel.finish_scene_smoother_snap();
        }
        if (nam_gain_rt_requested) {
            nam_gain_settled = engine.neural_amp.finish_scene_smoother_snap();
        }
        if (snam_gain_rt_requested) {
            snam_gain_settled =
                engine.sneural_amp.finish_scene_smoother_snap();
        }
        if (mnam_gain_rt_requested) {
            mnam_gain_settled =
                engine.mneural_amp.finish_scene_smoother_snap();
        }
        const bool rack_gain_settled = rack_gain_rt_requested
            ? engine.scene_rack_gain.finish_scene_smoother_snap()
            : !snap_rack_gain || rack_gain_control_preset;
        const bool cab_gain_settled = cab_gain_rt_requested
            ? engine.cabinet.finish_scene_smoother_snap()
            : !snap_cab_gain || cab_gain_control_preset;
        const bool ir_gain_settled = ir_gain_rt_requested
            ? engine.mono_convolver.finish_scene_smoother_snap()
            : !snap_ir_gain || ir_gain_control_preset;
        const bool inline_gain_settled = !inline_gain_rt_requested || engine.inline_convolver.finish_scene_smoother_snap();
        const bool gain_smoothers_settled = inline_gain_settled &&
            output_gain_settled && nam_gain_settled &&
            snam_gain_settled && mnam_gain_settled &&
            rack_gain_settled && cab_gain_settled && ir_gain_settled;

        gx_engine::ScenePrefixPrerollStatus scene_prefix_preroll;
        const bool scene_prefix_preroll_ready =
            !(commit_ok && chain_settled && gain_smoothers_settled && scene_audio_ready) ||
            engine.mono_chain.preroll_scene_prefix(
                externally_muted, scene_prefix_preroll);
        const auto prefix_preroll_finished_at = SceneClock::now();

        if (!commit_ok || !chain_settled || !gain_smoothers_settled ||
            !scene_audio_ready || !scene_prefix_preroll_ready) {
            // Callback entry is the scene-cutover predicate. Callback finish
            // is only a bounded wake-up aid for smoother work: a processor can
            // consume its snap and then exceed the finish wait while completing
            // the block, which is safe to acknowledge. Conversely, any
            // unconsumed snap is cancelled below and remains fatal.
            std::ostringstream details;
            details << "Scene transaction did not settle:"
                    << " commitOk=" << (commit_ok ? "true" : "false")
                    << " topologyChanged=" << (topology_changed ? "true" : "false")
                    << " chainSettled=" << (chain_settled ? "true" : "false")
                    << " monoAudioStartRequested="
                    << (scene_audio_status.mono_start_requested ? "true" : "false")
                    << " monoAudioStarted="
                    << (scene_audio_status.mono_started ? "true" : "false")
                    << " stereoAudioStartRequested="
                    << (scene_audio_status.stereo_start_requested ? "true" : "false")
                    << " stereoAudioStarted="
                    << (scene_audio_status.stereo_started ? "true" : "false")
                    << " monoAudioFinishRequested="
                    << (scene_audio_status.mono_finish_requested ? "true" : "false")
                    << " monoAudioFinished="
                    << (scene_audio_status.mono_finished ? "true" : "false")
                    << " stereoAudioFinishRequested="
                    << (scene_audio_status.stereo_finish_requested ? "true" : "false")
                    << " stereoAudioFinished="
                    << (scene_audio_status.stereo_finished ? "true" : "false")
                    << " sceneAudioReady="
                    << (scene_audio_ready ? "true" : "false")
                    << " prefixPrerollReady="
                    << (scene_prefix_preroll_ready ? "true" : "false")
                    << " waitBudgetUsecs=" << scene_audio_status.wait_budget_usecs
                    << " sceneControlBarrierRequested="
                    << (scene_control_barrier_requested ? "true" : "false")
                    << " sceneControlBarrierFinished="
                    << (scene_control_barrier_finished ? "true" : "false")
                    << " outputGainRequested=" << (snap_output_gain ? "true" : "false")
                    << " outputGainPreset=" << (output_gain_preset ? "true" : "false")
                    << " outputGainSettled=" << (output_gain_settled ? "true" : "false")
                    << " namGainRequested=" << (snap_nam_gain_rt ? "true" : "false")
                    << " namGainPreset=" << (nam_gain_preset ? "true" : "false")
                    << " namGainSettled=" << (nam_gain_settled ? "true" : "false")
                    << " snamGainRequested=" << (snap_snam_gain_rt ? "true" : "false")
                    << " snamGainPreset=" << (snam_gain_preset ? "true" : "false")
                    << " snamGainSettled=" << (snam_gain_settled ? "true" : "false")
                    << " mnamGainRequested=" << (snap_mnam_gain_rt ? "true" : "false")
                    << " mnamGainPreset=" << (mnam_gain_preset ? "true" : "false")
                    << " mnamGainSettled=" << (mnam_gain_settled ? "true" : "false")
                    << " rackGainSettled=" << (rack_gain_settled ? "true" : "false")
                    << " cabGainSettled=" << (cab_gain_settled ? "true" : "false")
                    << " irGainSettled=" << (ir_gain_settled ? "true" : "false");
            gx_print_warning("scene switch", details.str());
            // -32001 means publication/activation itself is uncertain and
            // requires Houston's authoritative full reconciliation. -32002
            // means the complete parameter set and chain commit succeeded but
            // the bounded post-commit observation did not; the exact scene
            // delta can be replayed once without clearing a resident graph.
            const int error_code = (!commit_ok || !chain_settled)
                ? -32001 : -32002;
            throw RpcError(error_code, details.str());
        }

        // The response is written only after any pending module-list commit
        // has published its processing-chain pointer and its chain ramp-up has
        // finished. Under an external hardware mute it also covers the narrow
        // gain-smoother whitelist and callback entry on each processing chain.
        // This is an audible-cutover boundary, not a claim that a stateful
        // processor has reached its later mature output.
        jw.begin_object();
        jw.write_kv("applied", static_cast<int>(params.size() / 2));
        // Preserve the historical aggregate for older clients. It includes
        // resident bypass changes, so use the explicit field below to measure
        // real processing-graph churn.
        jw.write_bool_kv("topologyChanged", topology_changed);
        jw.write_bool_kv("processingTopologyChanged", processing_topology_changed);
        jw.write_bool_kv("rtStateChanged", rt_state_changed);
        jw.write_bool_kv("commitOk", commit_ok);
        jw.write_bool_kv("chainCommitted", topology_changed);
        jw.write_bool_kv("chainSettled", chain_settled);
        jw.write_bool_kv(
            "rampSuppressed", externally_muted && topology_changed);
        jw.write_bool_kv(
            "gainSmoothersSnapped",
            requested_gain_snaps > 0 || output_gain_preset || nam_gain_preset ||
                snam_gain_preset || mnam_gain_preset);
        jw.write_bool_kv(
            "gainSmoothersPreset",
            output_gain_preset || nam_gain_preset ||
                snam_gain_preset || mnam_gain_preset ||
                rack_gain_control_preset || cab_gain_control_preset || ir_gain_control_preset);
        jw.write_kv("gainSmootherVersion", 3);
        jw.write_bool_kv("gainSmoothersSettled", gain_smoothers_settled);
        jw.write_bool_kv("audioReady", scene_audio_ready);
        jw.write_bool_kv("prefixPrerollAttempted", scene_prefix_preroll.attempted);
        jw.write_bool_kv("prefixPrerollReady", scene_prefix_preroll_ready);
        jw.write_kv("prefixPrerollFrames", static_cast<int>(
            scene_prefix_preroll.history_frames + scene_prefix_preroll.catchup_frames));
        jw.write_kv("prefixPrerollHistoryFrames", static_cast<int>(scene_prefix_preroll.history_frames));
        jw.write_kv("prefixPrerollCatchupFrames", static_cast<int>(scene_prefix_preroll.catchup_frames));
        jw.write_kv("prefixPrerollSkipReason", scene_prefix_preroll.skip_reason);
        // No crossfade/mature-DSP observation exists yet. Null explicitly
        // means unknown; neither callback entry nor gain snapping proves it.
        jw.write_key("steadyReady");
        jw.write_null();
        jw.write_kv("readinessBoundary",
                    externally_muted ? "callback-entry" : "control-commit");
        jw.write_bool_kv("gainAudioCycleFinished", gain_audio_cycle_finished);
        jw.write_bool_kv(
            "monoAudioCycleStartRequested",
            scene_audio_status.mono_start_requested);
        jw.write_bool_kv(
            "monoAudioCycleStarted", scene_audio_status.mono_started);
        jw.write_bool_kv(
            "stereoAudioCycleStartRequested",
            scene_audio_status.stereo_start_requested);
        jw.write_bool_kv(
            "stereoAudioCycleStarted", scene_audio_status.stereo_started);
        jw.write_bool_kv(
            "monoAudioCycleRequested", scene_audio_status.mono_finish_requested);
        jw.write_bool_kv(
            "monoAudioCycleFinished", scene_audio_status.mono_finished);
        jw.write_bool_kv(
            "stereoAudioCycleRequested",
            scene_audio_status.stereo_finish_requested);
        jw.write_bool_kv(
            "stereoAudioCycleFinished", scene_audio_status.stereo_finished);
        jw.write_kv("gainAudioCycleWaitUsecs",
                    scene_audio_status.wait_budget_usecs);
        jw.write_bool_kv(
            "sceneControlBarrierRequested", scene_control_barrier_requested);
        jw.write_bool_kv(
            "sceneControlBarrierFinished", scene_control_barrier_finished);
        jw.write_bool_kv("outputGainSmootherRequested", snap_output_gain);
        jw.write_bool_kv("outputGainSmootherPreset", output_gain_preset);
        jw.write_bool_kv("outputGainSmootherRtRequested", output_gain_rt_requested);
        jw.write_bool_kv("outputGainSmootherSettled", output_gain_settled);
        jw.write_bool_kv("namGainSmootherRequested", snap_nam_gain_rt);
        jw.write_bool_kv("namGainSmootherPreset", nam_gain_preset);
        jw.write_bool_kv("namGainSmootherRtRequested", nam_gain_rt_requested);
        jw.write_bool_kv("namGainSmootherSettled", nam_gain_settled);
        jw.write_bool_kv("snamGainSmootherRequested", snap_snam_gain_rt);
        jw.write_bool_kv("snamGainSmootherPreset", snam_gain_preset);
        jw.write_bool_kv("snamGainSmootherRtRequested", snam_gain_rt_requested);
        jw.write_bool_kv("snamGainSmootherSettled", snam_gain_settled);
        jw.write_bool_kv("mnamGainSmootherRequested", snap_mnam_gain_rt);
        jw.write_bool_kv("mnamGainSmootherPreset", mnam_gain_preset);
        jw.write_bool_kv("mnamGainSmootherRtRequested", mnam_gain_rt_requested);
        jw.write_bool_kv("mnamGainSmootherSettled", mnam_gain_settled);
        jw.write_bool_kv("rackGainSmootherRequested", snap_rack_gain);
        jw.write_bool_kv("rackGainSmootherPreset", rack_gain_control_preset);
        jw.write_bool_kv("rackGainSmootherRtRequested", rack_gain_rt_requested);
        jw.write_bool_kv("rackGainSmootherSettled", rack_gain_settled);
        jw.write_bool_kv("cabGainSmootherRequested", snap_cab_gain);
        jw.write_bool_kv("cabGainSmootherPreset", cab_gain_control_preset);
        jw.write_bool_kv("cabGainSmootherRtRequested", cab_gain_rt_requested);
        jw.write_bool_kv("cabGainSmootherSettled", cab_gain_settled);
        jw.write_bool_kv("irGainSmootherRequested", snap_ir_gain);
        jw.write_bool_kv("irGainSmootherPreset", ir_gain_control_preset);
        jw.write_bool_kv("irGainSmootherRtRequested", ir_gain_rt_requested);
        jw.write_bool_kv("irGainSmootherSettled", ir_gain_settled);
        jw.write_key("phaseTimingsMs");
        jw.begin_object();
        jw.write_kv("validation", elapsed_ms(scene_started_at, validation_finished_at));
        jw.write_kv("parameterApply", elapsed_ms(validation_finished_at, parameters_finished_at));
        jw.write_kv("cabinetPrepare", elapsed_ms(module_commit_finished_at, cabinets_finished_at));
        jw.write_kv("moduleCommit", elapsed_ms(parameters_finished_at, module_commit_finished_at));
        jw.write_kv("chainRampWait", elapsed_ms(cabinets_finished_at, chain_ramp_finished_at));
        jw.write_kv("smootherBarrier", elapsed_ms(chain_ramp_finished_at, smoother_barrier_finished_at));
        jw.write_kv("audioCycleWait", elapsed_ms(smoother_barrier_finished_at, audio_cycle_finished_at));
        jw.write_kv("prefixPreroll", elapsed_ms(audio_cycle_finished_at, prefix_preroll_finished_at));
        jw.write_kv("total", elapsed_ms(scene_started_at, prefix_preroll_finished_at));
        jw.end_object();
        jw.end_object();
    }

    FUNCTION(get) {
        gx_engine::ParamMap& param = serv.settings.get_param();
        jw.begin_object();
        for (JsonArray::iterator i = params.begin(); i != params.end(); ++i) {
            const Glib::ustring& attr = (*i)->getString();
            if (!param.hasId(attr)) {
                jw.write_key(attr);
                if (attr == "sys.active_mono_plugins") {
                    list<gx_engine::Plugin*> l;
                    serv.jack.get_engine().pluginlist.ordered_mono_list(l, PGN_MODE_NORMAL);
                    jw.begin_array();
                    for (list<gx_engine::Plugin*>::iterator i = l.begin(); i != l.end(); ++i) {
                        write_plugin_state(jw, *i);
                    }
                    jw.end_array();
                } else if (attr == "sys.active_stereo_plugins") {
                    list<gx_engine::Plugin*> l;
                    serv.jack.get_engine().pluginlist.ordered_stereo_list(l, PGN_MODE_NORMAL);
                    jw.begin_array();
                    for (list<gx_engine::Plugin*>::iterator i = l.begin(); i != l.end(); ++i) {
                        write_plugin_state(jw, *i);
                    }
                    jw.end_array();
                } else if (attr == "sys.visible_mono_plugins") {
                    list<gx_engine::Plugin*> l;
                    const int bits = (PGN_GUI|gx_engine::PGNI_DYN_POSITION);
                    serv.jack.get_engine().pluginlist.ordered_list(l, false, bits, bits);
                    jw.begin_array();
                    for (list<gx_engine::Plugin*>::iterator i = l.begin(); i != l.end(); ++i) {
                        write_plugin_state(jw, *i);
                    }
                    jw.end_array();
                } else if (attr == "sys.visible_stereo_plugins") {
                    list<gx_engine::Plugin*> l;
                    const int bits = (PGN_GUI|gx_engine::PGNI_DYN_POSITION);
                    serv.jack.get_engine().pluginlist.ordered_list(l, true, bits, bits);
                    jw.begin_array();
                    for (list<gx_engine::Plugin*>::iterator i = l.begin(); i != l.end(); ++i) {
                        write_plugin_state(jw, *i);
                    }
                    jw.end_array();
                } else {
                    jw.write("unknown");
                }
                continue;
            }
            param[attr].writeJSON(jw);
        }
        jw.end_object();
    }

    FUNCTION(parameterlist) {
        serv.settings.get_param().writeJSON(jw);
    }

    FUNCTION(pluginlist) {
        serv.jack.get_engine().pluginlist.writeJSON(jw);
    }

    FUNCTION(harmoniser_status) {
        if (params.size() != 1) throw RpcError(-32602, "expected harmoniser plugin id");
        const std::string id = params[0]->getString();
        if (id != "harmoniser" && id != "dual_harmoniser")
            throw RpcError(-32602, "unknown harmoniser");
        auto& engine = serv.jack.get_engine();
        auto* plugin = engine.pluginlist.find_plugin(id);
        if (!plugin) throw RpcError(-32602, "harmoniser unavailable");
        const unsigned int status = id == "harmoniser"
            ? static_cast<gx_engine::Harmoniser<false>*>(plugin->get_pdef())->tracking_status()
            : static_cast<gx_engine::Harmoniser<true>*>(plugin->get_pdef())->tracking_status();
        const bool active = plugin->get_on_off() && engine.get_state() == gx_engine::kEngineOn;
        jw.begin_object();
        jw.write_kv("active", static_cast<int>(active));
        jw.write_kv("locked", static_cast<int>(active && (status & 1)));
        jw.write_kv("outOfKey", static_cast<int>(active && (status & 2)));
        jw.write_kv("note", active ? static_cast<int>((status >> 2) & 15) - 1 : -1);
        jw.write_kv("generation", status >> 6);
        jw.end_object();
    }

    FUNCTION(plugin_load_ui) {
        PluginDef *pd = serv.jack.get_engine().pluginlist.lookup_plugin(params[0]->getString())->get_pdef();
        if (!pd->load_ui) {
            jw.write_null();
        } else {
            UiBuilderVirt bld(&jw, &serv.settings.get_options(), pd);
            jw.begin_array();
            pd->load_ui(bld, params[1]->getInt());
            jw.end_array();
        }
    }

    FUNCTION(get_rack_unit_order) {
        std::vector<std::string>& ul = serv.settings.get_rack_unit_order(params[0]->getInt());
        jw.begin_array();
        for (std::vector<std::string>::iterator i = ul.begin(); i != ul.end(); ++i) {
            jw.write(*i);
        }
        jw.end_array();
    }

    FUNCTION(get_file_list) {
        std::vector<Glib::ustring>& ul = serv.jack.get_engine().get_file_list_by_id(params[0]->getString());
        jw.begin_array();
        for (std::vector<Glib::ustring>::iterator i = ul.begin(); i != ul.end(); ++i) {
            jw.write(*i);
        }
        jw.end_array();
    }

    FUNCTION(get_parameter) {
        gx_engine::ParamMap& param = serv.settings.get_param();
        jw.begin_object();
        if (params.size() == 0) {
            for (gx_engine::ParamMap::iterator i = param.begin(); i != param.end(); ++i) {
                jw.write_key(i->first);
                write_parameter_state(jw, *i->second);
            }
        } else {
            for (JsonArray::iterator i = params.begin(); i != params.end(); ++i) {
                const Glib::ustring& attr = (*i)->getString();
                if (param.hasId(attr)) {
                    jw.write_key(attr);
                    write_parameter_state(jw, param[attr]);
                }
            }
        }
        jw.end_object();
    }

    FUNCTION(get_parameter_value) {
        gx_engine::ParamMap& param = serv.settings.get_param();
        const Glib::ustring& id = params[0]->getString();
        float f = 0.0;
        if (param[id.substr(0,id.find_last_of(".")+1)+"on_off"].getInt().get_value())
            f = param[id].getFloat().get_value();
        jw.begin_array();
        jw.write(f);
        jw.end_array();
    }

    FUNCTION(get_bank) {
        gx_system::PresetFile* pf = serv.settings.banks.get_file(params[0]->getString());
        if (!pf) {
            throw RpcError(-32602, "Invalid params -- unknown bank");
        }
        pf->writeJSON_remote(jw);
    }

    FUNCTION(banks) {
        gx_system::PresetBanks& banks = serv.settings.banks;
        jw.begin_array();
        for (gx_system::PresetBanks::iterator i = banks.begin(); i != banks.end(); ++i) {
            (*i)->writeJSON_remote(jw);
        }
        jw.end_array();
    }

    FUNCTION(presets) {
        gx_system::PresetFile* pf = serv.settings.banks.get_file(params[0]->getString());
        if (!pf) {
            throw RpcError(-32602, "Invalid params -- unknown bank");
        }
        jw.begin_array();
        for (gx_system::PresetFile::iterator i = pf->begin(); i != pf->end(); ++i) {
            jw.write(i->name);
        }
        jw.end_array();
    }

    FUNCTION(bank_insert_content) {
        gx_system::PresetFile *f = serv.settings.bank_insert_content(params[0]->getString(), params[1]->getString(), params[2]->getInt());
        if (f) {
            f->writeJSON_remote(jw);
        }
    }

    FUNCTION(bank_insert_new) {
        gx_system::PresetFile *f = serv.settings.bank_insert_new(params[0]->getString());
        f->writeJSON_remote(jw);
    }

    FUNCTION(rename_bank) {
        Glib::ustring newname = params[1]->getString();
        jw.begin_array();
        jw.write(serv.settings.rename_bank(params[0]->getString(), newname));
        jw.write(newname);
        jw.end_array();
    }

    FUNCTION(rename_preset) {
        jw.write(
            serv.settings.rename_preset(
                *serv.settings.banks.get_file(params[0]->getString()), params[1]->getString(), params[2]->getString()));
    }

    FUNCTION(bank_check_reparse) {
        jw.write(serv.settings.banks.check_reparse());
    }

    FUNCTION(bank_get_filename) {
        jw.write(serv.settings.banks.get_file(params[0]->getString())->get_filename());
    }

    FUNCTION(bank_get_contents) {
        const std::string& fname = serv.settings.banks.get_file(params[0]->getString())->get_filename();
        jw.begin_array();
        jw.write(fname);
        stringstream s;
        s << ifstream(fname.c_str()).rdbuf();
        jw.write(s.str());
        jw.end_array();
    }

    FUNCTION(convert_preset) {
        jw.write(serv.settings.convert_preset(*serv.settings.banks.get_file(params[0]->getString())));
    }

    FUNCTION(bank_remove) {
        jw.write(serv.settings.remove_bank(params[0]->getString()));
    }

    FUNCTION(get_midi_controller_map) {
        serv.jack.get_engine().controller_map.writeJSON(jw);
    }

    FUNCTION(get_last_midi_control_value) {
        jw.begin_object();
        jw.write(serv.jack.get_engine().controller_map.get_last_midi_control_value(params[0]->getInt()));
        jw.end_object();
    }

    FUNCTION(midi_get_config_mode) {
        bool mode = serv.jack.get_engine().controller_map.get_config_mode();
        jw.begin_array();
        jw.write(mode);
        jw.write(mode ? serv.jack.get_engine().controller_map.get_current_control() : -1);
        jw.end_array();
    }

    FUNCTION(midi_size) {
        jw.write(serv.jack.get_engine().controller_map.size());
    }

    FUNCTION(get_midi_feedback) {
        jw.begin_object();
        jw.write(serv.settings.get_options().system_midiout);
        jw.end_object();
    }

    FUNCTION(getstate) {
        gx_engine::GxEngineState s = serv.jack.get_engine().get_state();
        jw.write(engine_state_to_string(s));
    }

    FUNCTION(getversion) {
        jw.begin_array();
        jw.write(InterfaceVersionMajor);
        jw.write(InterfaceVersionMinor);
        jw.write(GX_VERSION);
        jw.end_array();
    }

    FUNCTION(get_tuning) {
        jw.begin_object();
        jw.write_kv("frequency", serv.jack.get_engine().tuner.get_freq());
        jw.write_kv("note", serv.jack.get_engine().tuner.get_note());
        jw.end_object();
    }

    FUNCTION(get_tuner_freq) {
        jw.write(serv.jack.get_engine().tuner.get_freq());
    }

    FUNCTION(get_tuner_note) {
        jw.write(serv.jack.get_engine().tuner.get_note());
    }

    FUNCTION(get_oscilloscope_mul_buffer) {
        jw.write(serv.jack.get_engine().oscilloscope.get_mul_buffer());
    }

    FUNCTION(get_tuner_switcher_active) {
        jw.write(serv.tuner_switcher.get_active());
    }

    FUNCTION(jack_cpu_load) {
        jw.write(serv.jack.get_jcpu_load());
    }

    FUNCTION(jack_performance_status) {
        unsigned long long callback_count = 0;
        unsigned int callback_sample_count = 0;
        unsigned int callback_p99_usecs = 0;
        unsigned int callback_p999_usecs = 0;
        unsigned int callback_max_usecs = 0;
        unsigned long long amp_callback_count = 0;
        unsigned int amp_callback_sample_count = 0;
        unsigned int amp_callback_p99_usecs = 0;
        unsigned int amp_callback_p999_usecs = 0;
        unsigned int amp_callback_max_usecs = 0;
        unsigned long long fx_callback_count = 0;
        unsigned int fx_callback_sample_count = 0;
        unsigned int fx_callback_p99_usecs = 0;
        unsigned int fx_callback_p999_usecs = 0;
        unsigned int fx_callback_max_usecs = 0;
        serv.jack.get_callback_performance(
            callback_count,
            callback_sample_count,
            callback_p99_usecs,
            callback_p999_usecs,
            callback_max_usecs);
        serv.jack.get_callback_performance_for_stream(
            false, amp_callback_count, amp_callback_sample_count,
            amp_callback_p99_usecs, amp_callback_p999_usecs,
            amp_callback_max_usecs);
        serv.jack.get_callback_performance_for_stream(
            true, fx_callback_count, fx_callback_sample_count,
            fx_callback_p99_usecs, fx_callback_p999_usecs,
            fx_callback_max_usecs);
        const unsigned int sample_rate = serv.jack.get_jack_sr();
        const unsigned int buffer_size = serv.jack.get_jack_bs();
        const unsigned int callback_deadline_usecs = sample_rate
            ? static_cast<unsigned int>(
                (static_cast<unsigned long long>(buffer_size) * 1000000ULL +
                 sample_rate - 1) / sample_rate)
            : 0;
        const gx_engine::NeuralAmp::RuntimeStatus nam_runtime =
            serv.jack.get_engine().neural_amp.get_runtime_status();
        const char* nam_runtime_class = "generic";
        const char* nam_compute_profile = "non-a2";
        switch (nam_runtime.dsp_info.runtime_class) {
        case nam::RuntimeDSPClass::None:
            nam_runtime_class = "none";
            nam_compute_profile = "none";
            break;
        case nam::RuntimeDSPClass::A2Fast3:
            nam_runtime_class = "A2FastModel<3>";
            nam_compute_profile = "a2-lite";
            break;
        case nam::RuntimeDSPClass::A2Fast8:
            nam_runtime_class = "A2FastModel<8>";
            nam_compute_profile = "a2-full";
            break;
        case nam::RuntimeDSPClass::Generic:
            break;
        }
        const gx_engine::NeuralAmp::RuntimeStatus snam_runtime =
            serv.jack.get_engine().sneural_amp.get_runtime_status();
        const gx_engine::NeuralAmp::RuntimeStatus mnam_a_runtime =
            serv.jack.get_engine().mneural_amp.get_runtime_status(false);
        const gx_engine::NeuralAmp::RuntimeStatus mnam_b_runtime =
            serv.jack.get_engine().mneural_amp.get_runtime_status(true);
        const auto write_nam_runtime = [&jw](
            const char* plugin_id,
            const gx_engine::NeuralAmp::RuntimeStatus& runtime) {
            const char* runtime_class = "generic";
            const char* compute_profile = "non-a2";
            switch (runtime.dsp_info.runtime_class) {
            case nam::RuntimeDSPClass::None:
                runtime_class = "none";
                compute_profile = "none";
                break;
            case nam::RuntimeDSPClass::A2Fast3:
                runtime_class = "A2FastModel<3>";
                compute_profile = "a2-lite";
                break;
            case nam::RuntimeDSPClass::A2Fast8:
                runtime_class = "A2FastModel<8>";
                compute_profile = "a2-full";
                break;
            case nam::RuntimeDSPClass::Generic:
                break;
            }
            jw.begin_object();
            jw.write_kv("pluginId", plugin_id);
            jw.write_kv("schemaVersion", 1);
            jw.write_kv(
                "ready",
                static_cast<int>(runtime.dsp_info.runtime_class != nam::RuntimeDSPClass::None));
            jw.write_kv("source", "instantiated-dsp");
            jw.write_kv("modelPath", std::string(runtime.model_path));
            jw.write_kv("runtimeClass", runtime_class);
            jw.write_kv("computeProfile", compute_profile);
            jw.write_kv(
                "containerClass",
                runtime.dsp_info.is_container ? "ContainerModel" : "");
            jw.write_kv("activeSubmodelIndex", runtime.dsp_info.active_submodel_index);
            jw.write_kv("generation", static_cast<double>(runtime.generation));
            jw.end_object();
        };
        jw.begin_object();
        jw.write_kv("cpuLoad", serv.jack.get_jcpu_load());
        jw.write_kv("xrunCount", static_cast<double>(serv.jack.get_xrun_count()));
        jw.write_kv("lastXrunUsecs", serv.jack.get_last_xrun());
        jw.write_kv("sampleRate", sample_rate);
        jw.write_kv("bufferSize", buffer_size);
        jw.write_kv("callbackDeadlineUsecs", callback_deadline_usecs);
        jw.write_kv("realtime", static_cast<int>(serv.jack.get_is_rt()));
        jw.write_kv("callbackCount", static_cast<double>(callback_count));
        jw.write_kv("callbackSampleCount", callback_sample_count);
        jw.write_kv("callbackP99Usecs", callback_p99_usecs);
        jw.write_kv("callbackP999Usecs", callback_p999_usecs);
        jw.write_kv("callbackMaxUsecs", callback_max_usecs);
        const auto write_callback_stream = [&jw](
            const char* name, unsigned long long count,
            unsigned int sample_count, unsigned int p99_usecs,
            unsigned int p999_usecs, unsigned int max_usecs) {
            jw.write_key(name);
            jw.begin_object();
            jw.write_kv("count", static_cast<double>(count));
            jw.write_kv("sampleCount", sample_count);
            jw.write_kv("p99Usecs", p99_usecs);
            jw.write_kv("p999Usecs", p999_usecs);
            jw.write_kv("maxUsecs", max_usecs);
            jw.end_object();
        };
        write_callback_stream(
            "ampCallback", amp_callback_count, amp_callback_sample_count,
            amp_callback_p99_usecs, amp_callback_p999_usecs,
            amp_callback_max_usecs);
        write_callback_stream(
            "fxCallback", fx_callback_count, fx_callback_sample_count,
            fx_callback_p99_usecs, fx_callback_p999_usecs,
            fx_callback_max_usecs);
        jw.write_kv(
            "serialP999UpperBoundUsecs",
            amp_callback_p999_usecs + fx_callback_p999_usecs);
        jw.write_kv(
            "serialMaxUpperBoundUsecs",
            amp_callback_max_usecs + fx_callback_max_usecs);
        jw.write_kv(
            "parallelDispatchFallbackCount",
            static_cast<double>(
                serv.jack.get_engine().pro.getDispatchFallbackCount()));
        jw.write_kv(
            "parallelCompletionDeadlineMissCount",
            static_cast<double>(
                serv.jack.get_engine().pro.getCompletionDeadlineMissCount()));
        jw.write_key("namRuntime");
        jw.begin_object();
        jw.write_kv("schemaVersion", 1);
        jw.write_kv(
            "ready",
            static_cast<int>(nam_runtime.dsp_info.runtime_class != nam::RuntimeDSPClass::None));
        jw.write_kv("source", "instantiated-dsp");
        jw.write_kv("modelPath", std::string(nam_runtime.model_path));
        jw.write_kv("runtimeClass", nam_runtime_class);
        jw.write_kv("computeProfile", nam_compute_profile);
        jw.write_kv(
            "containerClass",
            nam_runtime.dsp_info.is_container ? "ContainerModel" : "");
        jw.write_kv(
            "activeSubmodelIndex",
            nam_runtime.dsp_info.active_submodel_index);
        jw.write_kv(
            "generation",
            static_cast<double>(nam_runtime.generation));
        jw.end_object();
        jw.write_key("namRuntimes");
        jw.begin_array();
        write_nam_runtime("nam", nam_runtime);
        write_nam_runtime("snam", snam_runtime);
        write_nam_runtime("mnam.a", mnam_a_runtime);
        write_nam_runtime("mnam.b", mnam_b_runtime);
        jw.end_array();
        jw.end_object();
    }

    FUNCTION(set_split_blend) {
        if (params.size() != 1)
            throw RpcError(-32602, "expected split blend percentage");
        const int percent = params[0]->getInt();
        if (percent < 0 || percent > 100)
            throw RpcError(-32602, "split blend must be between 0 and 100");
        serv.jack.set_split_blend(percent);
        jw.write(percent);
    }

    FUNCTION(route_input_hold) {
        if (params.size() != 1 || (params[0]->getInt() != 0 && params[0]->getInt() != 1))
            throw RpcError(-32602, "expected hold flag (0 or 1)");
        auto& chain = serv.jack.get_engine().mono_chain;
        auto& stereo = serv.jack.get_engine().stereo_chain;
        if (chain.is_stopped() || chain.is_down_dead() ||
            stereo.is_stopped() || stereo.is_down_dead())
            throw RpcError(-32001, "Route input gate requires an active audio callback");
        const bool hold = params[0]->getInt() != 0;
        timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += 100000000;
        if (deadline.tv_nsec >= 1000000000) {
            ++deadline.tv_sec;
            deadline.tv_nsec -= 1000000000;
        }
        const auto fade = [&](gx_engine::RouteInputGate& gate,
                              gx_engine::ProcessingChainBase& callback, bool close) {
            const unsigned token = gate.request(close);
            while (!gate.ready(token)) {
                callback.set_latch();
                if (!callback.wait_rt_finished_until(deadline))
                    throw RpcError(-32001, "Route audio gate callback timed out");
            }
        };
        fade(chain.route_input_gate, chain, hold);
        if (hold) {
            fade(stereo.route_output_gate, stereo, true);
            const auto mono_mode = chain.get_ramp_mode();
            const auto stereo_mode = stereo.get_ramp_mode();
            chain.set_down_dead();
            stereo.set_down_dead();
            chain.set_latch();
            stereo.set_latch();
            try {
                if (!chain.wait_rt_finished_until(deadline) ||
                    !stereo.wait_rt_finished_until(deadline))
                    throw RpcError(-32001, "Route history ownership timed out");
                // A moved loop must not replay the previous pedal's amplified
                // history into that pedal again. No plugin activation, allocation,
                // model reload or worker restart is needed to clear resident state.
                chain.clear_route_states();
                stereo.clear_route_states();
            } catch (...) {
                // Keep both gates closed, but allow a later route retry to
                // reach its callback barrier rather than stranding down_dead.
                chain.resume_route_processing(mono_mode);
                stereo.resume_route_processing(stereo_mode);
                throw;
            }
            chain.resume_route_processing(mono_mode);
            stereo.resume_route_processing(stereo_mode);
            // Run zeros through the resident chain during the relay operation.
            // Both converter ramps stay closed until its acknowledgement.
        } else {
            fade(stereo.route_output_gate, stereo, false);
        }
        jw.begin_object();
        jw.write_bool_kv("held", hold);
        jw.end_object();
    }

    FUNCTION(jack_deactivate) {
        if (!params.empty()) {
            throw RpcError(-32602, "expected no parameters");
        }
        write_jack_client_activity_status(
            jw, serv.jack.jack_deactivate_clients());
    }

    FUNCTION(jack_activate) {
        if (!params.empty()) {
            throw RpcError(-32602, "expected no parameters");
        }
        write_jack_client_activity_status(
            jw, serv.jack.jack_activate_clients());
    }

    FUNCTION(jack_status) {
        if (!params.empty()) {
            throw RpcError(-32602, "expected no parameters");
        }
        write_jack_client_activity_status(
            jw, serv.jack.get_jack_client_activity_status());
    }

    FUNCTION(load_impresp_dirs) {
        std::vector<gx_system::FileName> dirs;
        gx_system::list_subdirs(serv.settings.get_options().get_IR_pathlist(), dirs);
        jw.begin_array();
        for (std::vector<gx_system::FileName>::iterator i = dirs.begin(); i != dirs.end(); ++i) {
            jw.begin_array();
            jw.write(i->filename);
            jw.write(i->displayname);
            jw.end_array();
        }
        jw.end_array();
    }

    FUNCTION(read_audio) {
        unsigned int audio_size;
        int audio_chan, audio_type, audio_form, audio_rate;
        float *buffer;
        bool ret = gx_engine::read_audio(params[0]->getString(), &audio_size, &audio_chan,
                                         &audio_type, &audio_form, &audio_rate, &buffer);
        if (!ret) {
            return;
        }
        jw.begin_array();
        jw.write(audio_size);
        jw.write(audio_chan);
        jw.write(audio_type);
        jw.write(audio_form);
        jw.write(audio_rate);
        jw.begin_array();
        for (unsigned int i = 0; i < audio_size*audio_chan; i++) {
            jw.write(buffer[i]);
        }
        jw.end_array();
        jw.end_array();
        delete[] buffer;
    }

    FUNCTION(load_ladspalist) {
        std::vector<std::string> old_not_found;
        ladspa::LadspaPluginList pluginlist;
        pluginlist.load(serv.settings.get_options(), old_not_found);
        jw.begin_array();
        for (std::vector<std::string>::iterator i = old_not_found.begin(); i != old_not_found.end(); ++i) {
            jw.write(*i);
        }
        jw.end_array();
        pluginlist.writeJSON(jw);
    }

    FUNCTION(ladspaloader_update_plugins) {
        serv.ladspaloader_update_plugins(&jw, this);
    }

    FUNCTION(plugin_preset_list_load) {
        gx_preset::UnitPresetList presetnames;
        serv.settings.plugin_preset_list_load(
            serv.jack.get_engine().pluginlist.find_plugin(params[0]->getString())->get_pdef(),
            presetnames);
        jw.begin_array();
        for (gx_preset::UnitPresetList::iterator i = presetnames.begin(); i != presetnames.end(); ++i) {
            jw.begin_array();
            jw.write(i->name);
            jw.write(i->is_set);
            jw.end_array();
        }
        jw.end_array();
    }

    FUNCTION(queryunit) {
        if (params.size() != 1) {
            throw RpcError(-32602, "Invalid params -- 1 parameter expected");
        }
        gx_engine::Plugin *p = serv.jack.get_engine().pluginlist.find_plugin(params[0]->getString());
        if (!p) {
            throw RpcError(-32602, "Invalid params -- plugin not found");
        }
        Glib::ustring unitprefix = p->get_pdef()->id;
        unitprefix += ".";
        const char **gl = p->get_pdef()->groups;
        gx_engine::ParamMap& param = serv.settings.get_param();
        jw.begin_object();
        for (gx_engine::ParamMap::iterator i = param.begin(); i != param.end(); ++i) {
            if (unit_match(i->first, unitprefix, gl)) {
                jw.write_key(i->first);
                write_parameter_state(jw, *i->second);
            }
        }
        jw.end_object();
    }

    FUNCTION(desc) {
        gx_engine::ParamMap& param = serv.settings.get_param();
        jw.begin_object();
        for (JsonArray::iterator i = params.begin(); i != params.end(); ++i) {
            const Glib::ustring& attr = (*i)->getString();
            jw.write_key(attr);
            if (!param.hasId(attr)) {
                jw.write("unknown");
                continue;
            }
            write_parameter_state(jw, param[attr]);
        }
        jw.end_object();
    }

    FUNCTION(list) {
        const Glib::ustring& prefix = params[0]->getString();
        gx_engine::ParamMap& param = serv.settings.get_param();
        jw.begin_array();
        for (gx_engine::ParamMap::iterator i = param.begin(); i != param.end(); ++i) {
            if (i->first.compare(0, prefix.size(), prefix) == 0) {
                jw.write(i->first);
            }
        }
        jw.end_array();
    }

    END_FUNCTION_SWITCH(cerr << "Method not found: " << mn->name << endl; assert(false));
}
#pragma GCC diagnostic pop

static void save_preset(gx_preset::GxSettings& settings, const Glib::ustring& bank,
                        const Glib::ustring& preset) {
    gx_system::PresetFile *pf = settings.banks.get_file(bank);
    if (!pf) {
        Glib::ustring newbank = bank;
        std::string newfile;
        settings.banks.make_bank_unique(newbank, &newfile);
        pf = new gx_system::PresetFile();
        if (pf->create_file(newbank, newfile, gx_system::PresetFile::PRESET_FILE, 0)) {
            settings.banks.insert(pf);
        } else {
            delete pf;
            throw RpcError(-32001, "bank not found");
        }
    }
    if (!pf->is_mutable()) {
        throw RpcError(-32001, "bank is immutable");
    }
    settings.save(*pf, preset);
}

void CmdConnection::apply_parameter_set(JsonArray& params) {
    if (params.size() & 1) {
        throw RpcError(-32602, "Invalid param -- array length must be even");
    }
    gx_engine::ParamMap& param = serv.settings.get_param();
    for (unsigned int i = 0; i < params.size(); i += 2) {
        const Glib::ustring& attr = params[i]->getString();
        if (!param.hasId(attr)) {
            continue;
        }
        gx_engine::Parameter& p = param[attr];
        p.set_blocked(true);
        try {
            JsonValue *v = params[i+1];
            if (p.isFloat()) {
                gx_engine::FloatParameter& pf = p.getFloat();
                float f;
                if (p.getControlType() == gx_engine::Parameter::Enum && dynamic_cast<JsonString*>(v)) {
                    f = pf.idx_from_id(v->getString());
                } else {
                    f = v->getFloat();
                }
                pf.set(f);
            } else if (p.isInt()) {
                gx_engine::IntParameter& pi = p.getInt();
                int value;
                if (p.getControlType() == gx_engine::Parameter::Enum && dynamic_cast<JsonString*>(v)) {
                    value = pi.idx_from_id(v->getString());
                } else {
                    value = v->getInt();
                }
                pi.set(value);
            } else if (p.isBool()) {
                p.getBool().set(v->getInt());
            } else if (p.isFile()) {
                p.getFile().set(Gio::File::create_for_path(v->getString()));
            } else if (p.isString()) {
                p.getString().set(v->getString());
            } else if (dynamic_cast<gx_engine::JConvParameter*>(&p) != 0) {
                gx_engine::GxJConvSettings s;
                gx_system::JsonSubParser jps = v->getSubParser();
                s.readJSON(jps);
                dynamic_cast<gx_engine::JConvParameter*>(&p)->set(s);
            } else if (dynamic_cast<gx_engine::SeqParameter*>(&p) != 0) {
                gx_engine::GxSeqSettings s;
                gx_system::JsonSubParser jps = v->getSubParser();
                s.readJSON(jps);
                dynamic_cast<gx_engine::SeqParameter*>(&p)->set(s);
            } else {
                throw RpcError(-32602, "Invalid param -- unknown variable");
            }
        } catch (...) {
            p.set_blocked(false);
            throw;
        }
        p.set_blocked(false);
    }
    if (serv.broadcast_listeners(f_parameter_change_notify, this)) {
        gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
        send_notify_begin((*jw), "set");
        for (unsigned int i = 0; i < params.size(); i += 2) {
            jw->write(params[i]->getString());
            JsonValue *v = params[i+1];
            if (dynamic_cast<JsonFloat*>(v)) {
                jw->write(v->getFloat());
            } else if (dynamic_cast<JsonInt*>(v)) {
                jw->write(v->getInt());
            } else if (dynamic_cast<JsonString*>(v)) {
                jw->write(v->getString());
            } else if (dynamic_cast<JsonObject*>(v)) {
                v->getSubParser().copy_object((*jw));
            }
        }
        broadcast_data bd = {jw,CmdConnection::f_parameter_change_notify,this};
        serv.broadcast_list.push(bd);
    }
    serv.save_state();
}

void CmdConnection::notify(gx_system::JsonStringWriter& jw, const methodnames *mn, JsonArray& params) {
    START_FUNCTION_SWITCH(mn->m_id);

    PROCEDURE(insert_rack_unit) {
        Glib::ustring unit = params[0]->getString();
        gx_engine::Plugin *pl = serv.jack.get_engine().pluginlist.find_plugin(unit);
        if (!pl) {
            throw RpcError(-32602, Glib::ustring::compose("Invalid param -- unit %1 unknown", unit));
        }
        bool stereo = params[2]->getInt();
        serv.settings.insert_rack_unit(unit, params[1]->getString(), stereo);
        gx_engine::Parameter& p = serv.settings.get_param()[pl->id_box_visible()];
        p.set_blocked(true);
        pl->set_box_visible(true);
        p.set_blocked(false);
        serv.send_rack_changed(stereo, this);
    }

    PROCEDURE(remove_rack_unit) {
        Glib::ustring unit = params[0]->getString();
        gx_engine::Plugin *pl = serv.jack.get_engine().pluginlist.find_plugin(unit);
        if (!pl) {
            throw RpcError(-32602, Glib::ustring::compose("Invalid param -- unit %1 unknown", unit));
        }
        bool stereo = params[1]->getInt();
        if (serv.settings.remove_rack_unit(params[0]->getString(), stereo)) {
            gx_engine::Parameter *p;
            p = &serv.settings.get_param()[pl->id_box_visible()];
            p->set_blocked(true);
            pl->set_box_visible(false);
            p->set_blocked(false);
            p = &serv.settings.get_param()[pl->id_on_off()];
            p->set_blocked(true);
            pl->set_on_off(false);
            p->set_blocked(false);
            serv.send_rack_changed(stereo, this);
        }
    }

    PROCEDURE(bank_reorder) {
        std::vector<Glib::ustring> neworder;
        for (JsonArray::iterator i = params.begin(); i != params.end(); ++i) {
            neworder.push_back((*i)->getString());
        }
        serv.settings.banks.reorder(neworder);
    }

    PROCEDURE(reorder_preset) {
        std::vector<Glib::ustring> neworder;
        for (JsonArray::iterator i = params.begin()+1; i != params.end(); ++i) {
            neworder.push_back((*i)->getString());
        }
        serv.settings.reorder_preset(*serv.settings.banks.get_file(params[0]->getString()), neworder);
    }

    PROCEDURE(erase_preset) {
        serv.settings.erase_preset(*serv.settings.banks.get_file(params[0]->getString()), params[1]->getString());
    }

    PROCEDURE(bank_set_flag) {
        serv.settings.banks.get_file(params[0]->getString())->set_flag(params[1]->getInt(), params[2]->getInt());
        serv.settings.signal_presetlist_changed()();
    }

    PROCEDURE(pf_append) {
        serv.settings.append(
            *serv.settings.banks.get_file(params[0]->getString()), params[1]->getString(),
            *serv.settings.banks.get_file(params[2]->getString()), params[3]->getString());
    }

    PROCEDURE(pf_insert_before) {
        serv.settings.insert_before(
            *serv.settings.banks.get_file(params[0]->getString()), params[1]->getString(),
            *serv.settings.banks.get_file(params[2]->getString()), params[3]->getString(),
            params[4]->getString());
    }

    PROCEDURE(pf_insert_after) {
        serv.settings.insert_after(
            *serv.settings.banks.get_file(params[0]->getString()), params[1]->getString(),
            *serv.settings.banks.get_file(params[2]->getString()), params[3]->getString(),
            params[4]->getString());
    }

    PROCEDURE(bank_save) {
        serv.settings.banks.save();
    }

    PROCEDURE(pf_save) {
        serv.settings.save(*serv.settings.banks.get_file(params[0]->getString()), params[1]->getString());
    }

    PROCEDURE(plugin_preset_list_sync_set) {
        gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
        send_notify_begin((*jw), "set");
        serv.settings.plugin_preset_list_sync_set(
            serv.jack.get_engine().pluginlist.find_plugin(params[0]->getString())->get_pdef(),
            params[1]->getInt(), params[2]->getString());
    broadcast_data bd = {jw,CmdConnection::f_parameter_change_notify,0};
    serv.broadcast_list.push(bd);
    }

    PROCEDURE(plugin_preset_list_set) {
        gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
        send_notify_begin((*jw), "set");
        serv.settings.plugin_preset_list_set(
            serv.jack.get_engine().pluginlist.find_plugin(params[0]->getString())->get_pdef(),
            params[1]->getInt(), params[2]->getString());
    broadcast_data bd = {jw,CmdConnection::f_parameter_change_notify,0};
    serv.broadcast_list.push(bd);
    }

    PROCEDURE(plugin_preset_list_save) {
        serv.settings.plugin_preset_list_save(
            serv.jack.get_engine().pluginlist.find_plugin(params[0]->getString())->get_pdef(),
            params[1]->getString());
    }

    PROCEDURE(plugin_preset_list_remove) {
        serv.settings.plugin_preset_list_remove(
            serv.jack.get_engine().pluginlist.find_plugin(params[0]->getString())->get_pdef(),
            params[1]->getString());
    }

    PROCEDURE(midi_set_config_mode) {
        midi_config_mode = params[0]->getInt();
        serv.jack.get_engine().controller_map.set_config_mode(midi_config_mode, params[1]->getInt());
    }

    PROCEDURE(request_midi_value_update) {
        serv.jack.get_engine().controller_map.request_midi_value_update();
    }

    PROCEDURE(midi_deleteParameter) {
        serv.jack.get_engine().controller_map.deleteParameter(
            serv.settings.get_param()[params[0]->getString()]);
    }

    PROCEDURE(midi_set_current_control) {
        serv.jack.get_engine().controller_map.set_current_control(params[0]->getInt());
    }

    PROCEDURE(midi_modifyCurrent) {
        serv.jack.get_engine().controller_map.modifyCurrent(
            serv.settings.get_param()[params[0]->getString()], params[1]->getFloat(),
            params[2]->getFloat(), params[3]->getInt(), params[4]->getInt());
    }

    PROCEDURE(set_midi_channel) {
        serv.jack.get_engine().controller_map.set_midi_channel(params[0]->getInt());
    }

    PROCEDURE(set_last_midi_control_value) {
        serv.jack.get_engine().controller_map.set_last_midi_control_value(params[0]->getInt(),params[1]->getInt());
    }

    PROCEDURE(set_midi_feedback) {
        serv.settings.get_options().system_midiout = params[0]->getInt();
    }

    PROCEDURE(set) {
        apply_parameter_set(params);
    }

    PROCEDURE(get_updates) {
        gx_engine::ParamMap& param = serv.settings.get_param();
        gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
        send_notify_begin((*jw), "set");
        for (JsonArray::iterator i = params.begin(); i != params.end(); ++i) {
            gx_engine::Parameter& p = param[(*i)->getString()];
            jw->write(p.id());
            if (p.isMaxlevel()) {
                serv.update_maxlevel(p.id());
                float& f = maxlevel[p.id()];
                jw->write(f);
                f = 0;
            } else if (p.isFloat()) {
                jw->write(p.getFloat().get_value());
            } else {
                auto o = dynamic_cast<gx_engine::OscParameter*>(&p);
                assert(o);
                o->get_value().writeJSON((*jw));
            }
        }
    broadcast_data bd = {jw,CmdConnection::f_parameter_change_notify,0};
    serv.broadcast_list.push(bd);
    }

    PROCEDURE(setpreset) {
        gx_system::PresetFile* pf = serv.settings.banks.get_file(params[0]->getString());
        serv.settings.load_preset(pf, params[1]->getString());
        serv.save_state();
    }

    PROCEDURE(create_default_scratch_preset) {
        serv.settings.create_default_scratch_preset();
    }

    PROCEDURE(sendcc) {
        serv.jack.send_midi_cc(params[0]->getInt(),params[1]->getInt(),params[2]->getInt(),params[3]->getInt());
    }

    PROCEDURE(setstate) {
        serv.jack.get_engine().set_state(string_to_engine_state(params[0]->getString()));
        serv.jack.get_engine().check_module_lists();
    }

    PROCEDURE(switch_tuner) {
        serv.jack.get_engine().tuner.used_for_display(params[0]->getInt());
        serv.jack.get_engine().check_module_lists();
    }

    PROCEDURE(tuner_switcher_activate) {
        serv.tuner_switcher.activate(params[0]->getInt());
    }

    PROCEDURE(tuner_switcher_deactivate) {
        serv.tuner_switcher.deactivate();
    }

    PROCEDURE(tuner_switcher_toggle) {
        serv.tuner_switcher.toggle(params[0]->getInt());
    }

    PROCEDURE(reload_impresp_list) {
        gx_system::JsonStringWriter jw;
        std::string path = params[0]->getString();
        gx_system::IRFileListing l(path);
        send_notify_begin(jw, "impresp_list");
        jw.write(path);
        for (std::vector<gx_system::FileName>::iterator i = l.get_listing().begin(); i != l.get_listing().end(); ++i) {
            jw.begin_array();
            jw.write(i->filename);
            jw.write(i->displayname);
            jw.end_array();
        }
        send_notify_end(jw);
    }

    PROCEDURE(set_jack_insert) {
        serv.jack.set_jack_insert(params[0]->getInt());
    }

    PROCEDURE(save_ladspalist) {
        gx_system::JsonSubParser jps = params[0]->getSubParser();
        ladspa::LadspaPluginList pluginlist;
        pluginlist.readJSON(jps);
        pluginlist.save(serv.settings.get_options());
    }

    PROCEDURE(shutdown) {
        connection->close();
        serv.quit_mainloop();
    }

    PROCEDURE(listen) {
        for (JsonArray::iterator i = params.begin(); i != params.end(); ++i) {
            CmdConnection::listen((*i)->getString());
        }
    }

    PROCEDURE(unlisten) {
        for (JsonArray::iterator i = params.begin(); i != params.end(); ++i) {
            CmdConnection::unlisten((*i)->getString());
        }
    }

    PROCEDURE(save_current) {
        if (!serv.settings.setting_is_preset()) {
            throw RpcError(-32001, "no current preset");
        }
        save_preset(serv.settings, serv.settings.get_current_bank(), serv.settings.get_current_name());
    }

    PROCEDURE(save_preset) {
        save_preset(serv.settings, params[0]->getString(), params[1]->getString());
    }

    PROCEDURE(tuner_used_for_display) {
        serv.jack.get_engine().tuner.used_for_display(params[0]->getInt());
    }

    PROCEDURE(tuner_used_by_midi) {
        serv.jack.get_engine().tuner.used_by_midi(params[0]->getInt());
    }

    PROCEDURE(set_oscilloscope_mul_buffer) {
        serv.jack.get_engine().oscilloscope.set_mul_buffer(
            params[0]->getInt(), serv.jack.get_jack_bs());
    }

    PROCEDURE(insert_param) {
        gx_engine::ParamMap& param = serv.settings.get_param();
    const Glib::ustring& id = params[0]->getString();
    const Glib::ustring& tb = params[1]->getString();
    if (!param.hasId(id)) {
        gx_engine::BoolParameter& sp = param.reg_par(
          id, tb, (bool*)0, false, false)->getBool();
        sp.setSavable(false);
        }
    }

    END_FUNCTION_SWITCH(cerr << "Method not found: " << mn->name << endl; assert(false));
}

void CmdConnection::write_error(gx_system::JsonWriter& jw, int code, const char *message) {
    jw.write_key("error");
    jw.begin_object();
    jw.write_kv("code", code);
    jw.write_kv("message", message);
    jw.end_object();
}

bool CmdConnection::request(gx_system::JsonStringParser& jp, gx_system::JsonStringWriter& jw, bool batch_start) {
    Glib::ustring method;
    JsonArray params;
    Glib::ustring id;
    bool has_id = false;
    bool id_is_number = false;
    jp.next(gx_system::JsonParser::begin_object);
    while (jp.peek() != gx_system::JsonParser::end_object) {
        jp.next(gx_system::JsonParser::value_key);
        if (jp.current_value() == "jsonrpc") {
            jp.next(gx_system::JsonParser::value_string);
            if (jp.current_value() != "2.0") {
                throw RpcError(-32600,"Invalid Request");
            }
        } else if (jp.current_value() == "method") {
            jp.next(gx_system::JsonParser::value_string);
            method = jp.current_value();
        } else if (jp.current_value() == "params") {
            if (jp.peek() == gx_system::JsonParser::begin_array) {
                jp.next(gx_system::JsonParser::begin_array);
                while (jp.peek() != gx_system::JsonParser::end_array) {
                    params.append(jp);
                }
                jp.next(gx_system::JsonParser::end_array);
            } else if (jp.peek() == gx_system::JsonParser::begin_object) {
                throw RpcError(-32000,"by-name parameters not implemented");
            } else {
                throw RpcError(-32600,"Invalid Request");
            }
        } else if (jp.current_value() == "id") {
            if (jp.peek() != gx_system::JsonParser::value_string &&
                jp.peek() != gx_system::JsonParser::value_number) {
                throw RpcError(-32600,"Invalid Request");
            }
            has_id = true;
            id_is_number = jp.peek() == gx_system::JsonParser::value_number;
            jp.next();
            id = jp.current_value();
        } else {
            throw RpcError(-32600,"Invalid Request");
        }
    }
    jp.next(gx_system::JsonParser::end_object);
    // Keep these explicit fallbacks until the checked-in gperf output is next
    // regenerated. They allow newer methods to be consumed by builds whose
    // host does not carry the gperf build dependency.
    static const methodnames fallback_methods[] = {
        { "set_scene", RPCM_set_scene },
        { "prepare_mnam_models", RPCM_prepare_mnam_models },
        { "prepare_nam_models", RPCM_prepare_nam_models },
        { "prepare_ir_configs", RPCM_prepare_ir_configs },
        { "jack_performance_status", RPCM_jack_performance_status },
        { "jack_deactivate", RPCM_jack_deactivate },
        { "jack_activate", RPCM_jack_activate },
        { "jack_status", RPCM_jack_status },
    };
    const methodnames *p = 0;
    for (unsigned int i = 0;
         i < sizeof(fallback_methods) / sizeof(fallback_methods[0]); ++i) {
        if (method == fallback_methods[i].name) {
            p = &fallback_methods[i];
            break;
        }
    }
    if (!p) {
        p = Perfect_Hash::in_word_set(method.c_str(), method.size());
    }
    if (!p) {
        throw RpcError(-32601, Glib::ustring::compose("Method not found -- '%1'", method));
    }
    try {
        if (!has_id) {
            notify(jw, p, params);
            return false;
        } else {
            if (batch_start) {
                jw.begin_array();
            }
            jw.begin_object();
            jw.write_kv("jsonrpc", "2.0");
            jw.write_key("id");
            if (id_is_number) {
                // Preserve the JSON-RPC id type. Houston uses monotonically
                // increasing numeric ids and must be able to match an
                // acknowledgement to the request that produced it.
                jw.write_lit(id.raw(), true);
            } else {
                jw.write(id.raw(), true);
            }
            jw.write_key("result");
            call(jw, p, params);
            jw.end_object();
            return true;
        }
    } catch(const RpcError& e) {
        throw RpcError(e.code, Glib::ustring(p->name) + ": " + e.message);
    }
}

void CmdConnection::error_response(gx_system::JsonWriter& jw, int code, const char *message) {
    jw.begin_object();
    jw.write_kv("jsonrpc", "2.0");
    jw.write_key("id");
    jw.write_null();
    write_error(jw, code, message);
    jw.end_object();
}

static bool sendbytes(int fd, const std::string& s, unsigned int *off) {
    unsigned int len = s.size() - *off;
    int n = write(fd, s.c_str() + *off, len);
    if (n <= 0) {
        return false;
    }
    len -= n;
    if (len > 0) {
        *off += n;
    } else {
        *off = 0;
    }
    return true;
}

bool CmdConnection::on_data_out(Glib::IOCondition cond) {
    int fd = connection->get_socket()->get_fd();
    while (outgoing.size() > 0) {
        if (!sendbytes(fd, outgoing.front(), &current_offset)) {
            return true;
        }
        if (current_offset == 0) {
            outgoing.pop_front();
        }
    }
    return false;
}

bool CmdConnection::on_data_in(Glib::IOCondition cond) {
    Glib::RefPtr<Gio::Socket> sock = connection->get_socket();
    char buf[1000];
    while (true) {
        int n;
        try {
            n = sock->receive(buf, sizeof(buf));
        } catch(Glib::Error& e) {
            if (e.code() == Gio::Error::WOULD_BLOCK) {
                return true;
            }
            serv.remove_connection(this);
            return false;
        }
        if (n <= 0) {
            serv.remove_connection(this);
            return false;
        }
        char *p = buf;
        while (n-- > 0) {
            jp.put(*p);
            if (*p == '\n') {
                process(jp);
                jp.reset();
            }
            p++;
        }
    }
}

void CmdConnection::send(gx_system::JsonStringWriter& jw) {
    std::string s = jw.get_string();
    if (outgoing.size() == 0) {
        assert(current_offset == 0);
        ssize_t len = s.size();
        ssize_t n = write(connection->get_socket()->get_fd(), s.c_str(), len);
        if (n == len) {
            return;
        }
        current_offset = max<ssize_t>(0, n);
    }
    outgoing.push_back(s);
    Glib::signal_io().connect(
        sigc::mem_fun(this, &CmdConnection::on_data_out),
        connection->get_socket()->get_fd(), Glib::IO_OUT);
}

void CmdConnection::process(gx_system::JsonStringParser& jp) {
    try {
        if (serv.settings.get_options().get_rpc_listen()) {
            std::string request = jp.get_string();
            trim_line_end(request);
            cerr << "[" << rpc_log_timestamp() << "] JSON-RPC IN " << request << endl;
        }
        gx_system::JsonStringWriter jw;
        bool resp = false;
        // jp.peek() doesn't work at start of stream
        if (jp.peek_first_char() == '[') {
            jp.next(gx_system::JsonParser::begin_array);
            while (jp.peek() != gx_system::JsonParser::end_array) {
                resp = request(jp, jw, !resp) || resp;
            }
            if (resp) {
                jw.end_array();
            }
            jp.next(gx_system::JsonParser::end_array);
        } else {
            resp = request(jp, jw, false);
        }
        if (!resp) {
            return;
        }
        jw.finish();
        send(jw);
    } catch (gx_system::JsonException& e) {
        gx_print_error(
            "JSON-RPC", Glib::ustring::compose("error: %1, request: '%2'",
                                               e.what(), jp.get_string()));
        gx_system::JsonStringWriter jw;
        error_response(jw, -32700, "Parse Error");
        jw.finish();
        send(jw);
    } catch (RpcError& e) {
        gx_system::JsonStringWriter jw;
        error_response(jw, e.code, e.message);
        jw.finish();
        send(jw);
    }
}


/****************************************************************
 ** class UiBuilderVirt implementation
 */

gx_system::JsonWriter *UiBuilderVirt::jw = 0;
const gx_system::CmdlineOptions *UiBuilderVirt::options = 0;

UiBuilderVirt::UiBuilderVirt(gx_system::JsonWriter *jw_, const gx_system::CmdlineOptions *options_, PluginDef *pd)
    : UiBuilder() {
    plugin = pd;
    jw = jw_;
    options = options_;
    openTabBox = openTabBox_;
    openVerticalBox = openVerticalBox_;
    openVerticalBox1 = openVerticalBox1_;
    openVerticalBox2 = openVerticalBox2_;
    openHorizontalBox = openHorizontalBox_;
    openHorizontalhideBox = openHorizontalhideBox_;
    openHorizontalTableBox = openHorizontalTableBox_;
    openFrameBox = openFrameBox_;
    openFlipLabelBox = openFlipLabelBox_;
    openpaintampBox = openpaintampBox_;
    closeBox = closeBox_;
    load_glade = load_glade_;
    load_glade_file = load_glade_file_;
    create_master_slider = create_master_slider_;
    create_feedback_slider = create_feedback_slider_;
    create_big_rackknob = create_big_rackknob_;
    create_mid_rackknob = create_mid_rackknob_;
    create_small_rackknob = create_small_rackknob_;
    create_small_rackknobr = create_small_rackknobr_;
    create_simple_meter = create_simple_meter_;
    create_simple_c_meter = create_simple_c_meter_;
    create_spin_value = create_spin_value_;
    create_switch = create_switch_;
    create_wheel = create_wheel_;
    create_switch_no_caption = create_switch_no_caption_;
    create_feedback_switch = create_feedback_switch_;
    create_selector = create_selector_;
    create_selector_no_caption = create_selector_no_caption_;
    create_port_display = create_port_display_;
    create_p_display = create_p_display_;
    create_simple_spin_value = create_simple_spin_value_;
    create_eq_rackslider_no_caption = create_eq_rackslider_no_caption_;
    create_fload_switch = create_fload_switch_;
    insertSpacer = insertSpacer_;
    set_next_flags = set_next_flags_;
}

UiBuilderVirt::~UiBuilderVirt() {
}

void UiBuilderVirt::openTabBox_(const char* label) {
    jw->begin_array();
    jw->write("openTabBox");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openVerticalBox_(const char* label) {
    jw->begin_array();
    jw->write("openVerticalBox");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openVerticalBox1_(const char* label) {
    jw->begin_array();
    jw->write("openVerticalBox1");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openVerticalBox2_(const char* label) {
    jw->begin_array();
    jw->write("openVerticalBox2");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openHorizontalhideBox_(const char* label) {
    jw->begin_array();
    jw->write("openHorizontalhideBox");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openHorizontalTableBox_(const char* label) {
    jw->begin_array();
    jw->write("openHorizontalTableBox");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openFrameBox_(const char* label) {
    jw->begin_array();
    jw->write("openFrameBox");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openFlipLabelBox_(const char* label) {
    jw->begin_array();
    jw->write("openFlipLabelBox");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openpaintampBox_(const char* label) {
    jw->begin_array();
    jw->write("openpaintampBox");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::openHorizontalBox_(const char* label) {
    jw->begin_array();
    jw->write("openHorizontalBox");
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::insertSpacer_() {
    jw->begin_array();
    jw->write("insertSpacer");
    jw->end_array();
}

void UiBuilderVirt::set_next_flags_(int flags) {
    jw->begin_array();
    jw->write("set_next_flags");
    jw->write(flags);
    jw->end_array();
}

void UiBuilderVirt::create_big_rackknob_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_big_rackknob");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_mid_rackknob_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_mid_rackknob");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_small_rackknob_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_small_rackknob");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_small_rackknobr_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_small_rackknobr");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_feedback_slider_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_feedback_slider");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_master_slider_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_master_slider");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_selector_no_caption_(const char *id) {
    jw->begin_array();
    jw->write("create_selector_no_caption");
    jw->write(id);
    jw->end_array();
}

void UiBuilderVirt::create_selector_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_selector");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_simple_meter_(const char *id) {
    jw->begin_array();
    jw->write("create_simple_meter");
    jw->write(id);
    jw->end_array();
}
void UiBuilderVirt::create_simple_c_meter_(const char *id, const char *idl, const char *label) {
    jw->begin_array();
    jw->write("create_simple_c_meter");
    jw->write(id);
    jw->write(idl);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_spin_value_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_spin_value");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_switch_no_caption_(const char *sw_type, const char * id) {
    jw->begin_array();
    jw->write("create_switch_no_caption");
    jw->write(sw_type);
    jw->write(id);
    jw->end_array();
}

void UiBuilderVirt::create_feedback_switch_(const char *sw_type, const char * id) {
    jw->begin_array();
    jw->write("create_feedback_switch");
    jw->write(sw_type);
    jw->write(id);
    jw->end_array();
}

void UiBuilderVirt::create_fload_switch_(const char *sw_type, const char * id, const char * idf) {
    jw->begin_array();
    jw->write("create_fload_switch");
    jw->write(sw_type);
    jw->write(id);
    jw->write(idf);
    jw->end_array();
}

void UiBuilderVirt::create_switch_(const char *sw_type, const char * id, const char *label) {
    jw->begin_array();
    jw->write("create_switch");
    jw->write(sw_type);
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_wheel_(const char * id, const char *label) {
    jw->begin_array();
    jw->write("create_wheel");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_port_display_(const char *id, const char *label) {
    jw->begin_array();
    jw->write("create_port_display");
    jw->write(id);
    jw->write(label);
    jw->end_array();
}

void UiBuilderVirt::create_p_display_(const char *id, const char *idl, const char *idh) {
    jw->begin_array();
    jw->write("create_p_display");
    jw->write(id);
    jw->write(idl);
    jw->write(idh);
    jw->end_array();
}

void UiBuilderVirt::create_simple_spin_value_(const char *id) {
    jw->begin_array();
    jw->write("create_simple_spin_value");
    jw->write(id);
    jw->end_array();
}

void UiBuilderVirt::create_eq_rackslider_no_caption_(const char *id) {
    jw->begin_array();
    jw->write("create_eq_rackslider_no_caption");
    jw->write(id);
    jw->end_array();
}

void UiBuilderVirt::closeBox_() {
    jw->begin_array();
    jw->write("closeBox");
    jw->end_array();
}

void UiBuilderVirt::load_glade_(const char *data) {
    jw->begin_array();
    jw->write("load_glade");
    jw->write(data);
    jw->end_array();
}

void UiBuilderVirt::load_glade_file_(const char *fname) {
    std::string path = options->get_builder_filepath(fname);
    std::string data(
        std::istreambuf_iterator<char>(std::ifstream(path.c_str()).rdbuf()),
        std::istreambuf_iterator<char>());
    jw->begin_array();
    jw->write("load_glade");
    jw->write(data);
    jw->end_array();
}


/****************************************************************
 ** class GxService
 */

GxService::GxService(gx_preset::GxSettings& settings_, gx_jack::GxJack& jack_,
                     TunerSwitcher& tunerswitcher_, sigc::slot<void> quit_mainloop_,
                     const Glib::ustring& host, int *port)
    : Gio::SocketService(),
      settings(settings_),
      jack(jack_),
      tuner_switcher(tunerswitcher_),
      quit_mainloop(quit_mainloop_),
      oldest_unsaved(0),
      last_change(0),
      save_conn(),
      connection_list(),
      broadcast_list(),
      jwc(0),
      preg_map(0),
      maxlevel() {
    if (*port == 0) {
        *port = add_any_inet_port();
    } else {
        add_inet_port(*port);
    }
    // Dedicated optional telemetry; never part of preset transactions.
    if (*port > 0 && *port <= 55535) jack.spectrum.start(*port + 10000);
    if (host.compare(0, 3, "BT:") == 0) {
        create_bluetooth_sockets(host.substr(3));
    }
    settings.signal_selection_changed().connect(
        sigc::mem_fun(*this, &GxService::preset_changed));
    jack.get_engine().signal_state_change().connect(
        sigc::mem_fun(*this, &GxService::on_engine_state_change));
    jack.get_engine().tuner.signal_freq_changed().connect(
        sigc::mem_fun(this, &GxService::on_tuner_freq_changed));
    tuner_switcher.signal_display().connect(
        sigc::mem_fun(this, &GxService::display));
    tuner_switcher.signal_set_state().connect(
        sigc::mem_fun(this, &GxService::set_display_state));
    tuner_switcher.signal_selection_done().connect(
        sigc::mem_fun(this, &GxService::on_selection_done));
    settings.signal_presetlist_changed().connect(
        sigc::mem_fun(this, &GxService::on_presetlist_changed));
    GxLogger::get_logger().signal_message().connect(
        sigc::mem_fun(this, &GxService::on_log_message));
    GxLogger::get_logger().unplug_queue();
    jack.get_engine().controller_map.signal_changed().connect(
        sigc::mem_fun(this, &GxService::on_midi_changed));
    jack.get_engine().controller_map.signal_midi_value_changed().connect(
        sigc::mem_fun(this, &GxService::on_midi_value_changed));
    settings.signal_rack_unit_order_changed().connect(
        sigc::mem_fun(this, &GxService::on_rack_unit_changed));
    gx_engine::ParamMap& pmap = settings.get_param();
    pmap.signal_insert_remove().connect(
        sigc::mem_fun(this, &GxService::on_param_insert_remove));
    for (gx_engine::ParamMap::iterator i = pmap.begin(); i != pmap.end(); ++i) {
        if (i->second->isMaxlevel()) {
            maxlevel[i->first] = i->second->getFloat().get_value();
        } else {
            connect_value_changed_signal(i->second);
        }
    }
    Glib::signal_idle().connect(
            sigc::mem_fun(this, &GxService::idle_broadcast_handler));
}

GxService::~GxService() {
    gx_system::JsonStringWriter jws;
    jws.send_notify_begin("server_shutdown");
    broadcast(jws, CmdConnection::f_misc_msg);
    for (std::list<CmdConnection*>::iterator i = connection_list.begin(); i != connection_list.end(); ++i) {
        delete *i;
    }
    while (!broadcast_list.empty()) {
        broadcast_data bd = broadcast_list.front();
        gx_system::JsonStringWriter *jw = bd.jw;
        delete jw;
        broadcast_list.pop();
    }
}

#if HAVE_BLUEZ
static Glib::RefPtr<Gio::Socket> create_one_bluetooth_socket(
    const Glib::ustring& device, int channel) {
    sockaddr_rc loc_addr = { 0 };
    int s = socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM);
    loc_addr.rc_family = AF_BLUETOOTH;
    // bind socket to the first available local bluetooth adapter
    bdaddr_t bdaddr = {{0, 0, 0, 0, 0, 0}}; //*BDADDR_ANY;
    loc_addr.rc_bdaddr = bdaddr;
    loc_addr.rc_channel = (uint8_t)channel;
    bind(s, (struct sockaddr *)&loc_addr, sizeof(loc_addr));
    listen(s, 1);
    return Gio::Socket::create_from_fd(s);
}

void GxService::create_bluetooth_sockets(const Glib::ustring& host) {
    int channels = 1;
    if (host.size() > 3) {
        channels = host[3] - '0';
        if (channels < 1) {
            channels = 1;
        } else if (channels > 9) {
            channels = 9;
        }
        }
    for (int i = 1; i <= channels; i++) {
        add_socket(create_one_bluetooth_socket(host, i));
    }
    gx_print_info(
        _("server"),
        Glib::ustring::compose(
            _("listening on bluetooth socket (%1 channel)"),
            channels));
}
#else // !HAVE_BLUEZ
void GxService::create_bluetooth_sockets(const Glib::ustring& host) {
    gx_print_fatal(
        _("server"),
        _("Bluetooth not available; rebuild Guitarix with Bluetooth support"));
}
#endif // HAVE_BLUEZ

void GxService::ladspaloader_write_changes(gx_system::JsonWriter& jw, std::vector<ChangedPlugin>& changed_plugins) {
    serialize_parameter_change(jw);
    // updated plugins
    jw.begin_array();
    for (std::vector<ChangedPlugin>::iterator i = changed_plugins.begin(); i != changed_plugins.end(); ++i) {
        jw.begin_array();
        jw.write(i->status);
        if (i->status == gx_engine::PluginChange::remove) {
            jw.write(i->id);
        } else {
            jack.get_engine().pluginlist.lookup_plugin(i->id)->writeJSON(jw);
        }
        jw.end_array();
    }
    jw.end_array();
}

//static
void GxService::add_changed_plugin(gx_engine::Plugin* pl, gx_engine::PluginChange::pc v, std::vector<ChangedPlugin>& vec) {
    if (pl) {
        vec.push_back(ChangedPlugin(pl->get_pdef()->id, v));
    }
}

void GxService::ladspaloader_update_plugins(gx_system::JsonWriter *jw, CmdConnection *cmd) {
    preg_map = new std::map<std::string,bool>;
    std::vector<ChangedPlugin> changed_plugins;
    sigc::connection conn = jack.get_engine().signal_plugin_changed().connect(
        sigc::bind(sigc::ptr_fun(add_changed_plugin), sigc::ref(changed_plugins)));
    gx_system::JsonStringWriter jwp; /* capture parameter changes and ignore them;
                                        they are already sent as part of changed parameter data */
    jwc = &jwp;
    jack.get_engine().ladspaloader_update_plugins();
    jwc = 0;
    conn.disconnect();
    if (jw) {
        jw->begin_array();
        ladspaloader_write_changes(*jw, changed_plugins);
        jw->end_array();
    }
    if (broadcast_listeners(CmdConnection::f_plugins_changed, cmd)) {
        gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
        jw->send_notify_begin("plugins_changed");
        ladspaloader_write_changes((*jw), changed_plugins);
    broadcast_data bd = {jw,CmdConnection::f_log_message,0};
    broadcast_list.push(bd);
    }
    delete preg_map;
    preg_map = 0;
}

void GxService::send_rack_changed(bool stereo, CmdConnection *cmd) {
    static bool rack_unit_change_blocked = false;
    if (rack_unit_change_blocked) {
        return;
    }
    if (cmd) {
        rack_unit_change_blocked = true;
        settings.signal_rack_unit_order_changed()(stereo);
        rack_unit_change_blocked = false;
    }
    if (!broadcast_listeners(CmdConnection::f_units_changed, cmd)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("rack_units_changed");
    std::vector<std::string>& ul = settings.get_rack_unit_order(stereo);
    jw->begin_array();
    jw->write(stereo);
    for (std::vector<std::string>::iterator i = ul.begin(); i != ul.end(); ++i) {
        jw->write(*i);
    }
    jw->end_array();
    broadcast_data bd = {jw,CmdConnection::f_log_message,0};
    broadcast_list.push(bd);
}

void GxService::on_rack_unit_changed(bool stereo) {
    send_rack_changed(stereo, 0);
}

void GxService::connect_value_changed_signal(gx_engine::Parameter *p) {
    if (p->isInt()) {
        p->getInt().signal_changed().connect(
            sigc::hide(
                sigc::bind(
                    sigc::mem_fun(this, &GxService::on_param_value_changed), p)));
    } else if (p->isBool()) {
        p->getBool().signal_changed().connect(
            sigc::hide(
                sigc::bind(
                    sigc::mem_fun(this, &GxService::on_param_value_changed), p)));
    } else if (p->isFloat()) {
        p->getFloat().signal_changed().connect(
            sigc::hide(
                sigc::bind(
                    sigc::mem_fun(this, &GxService::on_param_value_changed), p)));
    } else if (p->isString()) {
        p->getString().signal_changed().connect(
            sigc::hide(
                sigc::bind(
                    sigc::mem_fun(this, &GxService::on_param_value_changed), p)));
    } else if (dynamic_cast<gx_engine::JConvParameter*>(p) != 0) {
        dynamic_cast<gx_engine::JConvParameter*>(p)->signal_changed().connect(
            sigc::hide(
                sigc::bind(
                    sigc::mem_fun(this, &GxService::on_param_value_changed), p)));
    } else if (dynamic_cast<gx_engine::SeqParameter*>(p) != 0) {
        dynamic_cast<gx_engine::SeqParameter*>(p)->signal_changed().connect(
            sigc::hide(
                sigc::bind(
                    sigc::mem_fun(this, &GxService::on_param_value_changed), p)));
    }
}

void GxService::on_param_insert_remove(gx_engine::Parameter *p, bool inserted) {
    if (preg_map) {
        (*preg_map)[p->id()] = inserted;
    }
    if (inserted) {
        connect_value_changed_signal(p);
    }
}

void GxService::on_param_value_changed(gx_engine::Parameter *p) {
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    if (p->get_blocked()) {
        return;
    }
    jw->send_notify_begin("set");
    jw->write(p->id());
    if (p->isInt()) {
        jw->write(p->getInt().get_value());
    } else if (p->isBool()) {
        jw->write(p->getBool().get_value());
    } else if (p->isFloat()) {
        jw->write(p->getFloat().get_value());
    } else if (p->isString()) {
        jw->write(p->getString().get_value());
    } else if (dynamic_cast<gx_engine::JConvParameter*>(p) != 0) {
        dynamic_cast<gx_engine::JConvParameter*>(p)->get_value().writeJSON(*jw);
    } else if (dynamic_cast<gx_engine::SeqParameter*>(p) != 0) {
        dynamic_cast<gx_engine::SeqParameter*>(p)->get_value().writeJSON(*jw);
    } else {
        assert(false);
    }
    broadcast_data bd = {jw,CmdConnection::f_parameter_change_notify,0};
    broadcast_list.push(bd);
}

void GxService::on_midi_changed() {
    if (!broadcast_listeners(CmdConnection::f_midi_changed)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("midi_changed");
    jack.get_engine().controller_map.writeJSON(*jw);
    broadcast_data bd = {jw,CmdConnection::f_midi_changed,0};
    broadcast_list.push(bd);
}

void GxService::on_midi_value_changed(int ctl, int value) {
    if (!broadcast_listeners(CmdConnection::f_midi_value_changed)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("midi_value_changed");
    jw->begin_array();
    jw->write(ctl);
    jw->write(value);
    jw->end_array();
    broadcast_data bd = {jw,CmdConnection::f_midi_value_changed,0};
    broadcast_list.push(bd);
}

void GxService::on_log_message(const string& msg, GxLogger::MsgType tp, bool plugged) {
    if (plugged || !broadcast_listeners(CmdConnection::f_log_message)) {
        return;
    }
    const char *tpname;
    switch (tp) {
        case GxLogger::kInfo:    tpname = "info"; break;
        case GxLogger::kWarning: tpname = "warning"; break;
        case GxLogger::kError:   tpname = "error"; break;
        default: tpname = "unknown"; break;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("message");
    jw->write(tpname);
    jw->write(msg);
    broadcast_data bd = {jw,CmdConnection::f_log_message,0};
    broadcast_list.push(bd);
}

void GxService::on_selection_done(bool v) {
    if (!broadcast_listeners(CmdConnection::f_selection_done)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("show_tuner");
    jw->write(v);
    broadcast_data bd = {jw,CmdConnection::f_selection_done,0};
    broadcast_list.push(bd);
}

void GxService::on_presetlist_changed() {
    if (!broadcast_listeners(CmdConnection::f_presetlist_changed)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("presetlist_changed");
    broadcast_data bd = {jw,CmdConnection::f_presetlist_changed,0};
    broadcast_list.push(bd);
}

void GxService::on_engine_state_change(gx_engine::GxEngineState state) {
    if (!broadcast_listeners(CmdConnection::f_state_changed)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("state_changed");
    jw->write(engine_state_to_string(state));
    broadcast_data bd = {jw,CmdConnection::f_state_changed,0};
    broadcast_list.push(bd);
}

void GxService::preset_changed() {
    if (!broadcast_listeners(CmdConnection::f_preset_changed)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("preset_changed");
    if (settings.setting_is_preset()) {
        jw->write(settings.get_current_bank());
        jw->write(settings.get_current_name());
    } else {
        jw->write("");
        jw->write("");
    }
    broadcast_data bd = {jw,CmdConnection::f_preset_changed,0};
    broadcast_list.push(bd);
}

void GxService::on_tuner_freq_changed() {
    if (!broadcast_listeners(CmdConnection::f_freq_changed)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("tuner_changed");
    jw->write(jack.get_engine().tuner.get_freq());
    jw->write(jack.get_engine().tuner.get_note());
    broadcast_data bd = {jw,CmdConnection::f_freq_changed,0};
    broadcast_list.push(bd);
}

void GxService::display(const Glib::ustring& bank, const Glib::ustring& preset) {
    if (!broadcast_listeners(CmdConnection::f_display)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("display_bank_preset");
    jw->write(bank);
    jw->write(preset);
    broadcast_data bd = {jw,CmdConnection::f_display,0};
    broadcast_list.push(bd);
}

void GxService::set_display_state(TunerSwitcher::SwitcherState state) {
    if (!broadcast_listeners(CmdConnection::f_display_state)) {
        return;
    }
    gx_system::JsonStringWriter *jw = new gx_system::JsonStringWriter;
    jw->send_notify_begin("set_display_state");
    switch (state) {
        case TunerSwitcher::normal_mode: jw->write("normal_mode"); break;
        case TunerSwitcher::wait_start: jw->write("wait_start"); break;
        case TunerSwitcher::listening: jw->write("listening"); break;
        case TunerSwitcher::wait_stop: jw->write("wait_stop"); break;
        default: assert(false); break;
    }
    broadcast_data bd = {jw,CmdConnection::f_display_state,0};
    broadcast_list.push(bd);
}

void GxService::remove_connection(CmdConnection *p) {
    for (std::list<CmdConnection*>::iterator i = connection_list.begin(); i != connection_list.end(); ++i) {
        if (*i == p) {
            connection_list.erase(i);
            delete p;
            return;
        }
    }
    assert(false);
}

//FIXME: this belongs into GxSettings
void GxService::save_state() {
    if (!settings.get_options().get_opt_autosave()) {
        return;
    }
    static const int min_idle = 10;  // seconds; after this idle time save state
    static const int max_delay = 30; // seconds; maximum age of unsaved data
    time_t now = time(NULL);
    if (oldest_unsaved == 0) {
        oldest_unsaved = last_change = now;
        save_conn = Glib::signal_timeout().connect_seconds(sigc::bind_return(sigc::mem_fun(this, &GxService::save_state),false), min_idle);
        return;
    }
    if (now - oldest_unsaved >= max_delay || now - last_change >= min_idle) {
        settings.save_to_state();
        sync();
        oldest_unsaved = 0;
        save_conn.disconnect();
    } else {
        last_change = now;
        if (oldest_unsaved == 0) {
            oldest_unsaved = now;
        }
        save_conn.disconnect();
        save_conn = Glib::signal_timeout().connect_seconds(sigc::bind_return(sigc::mem_fun(this, &GxService::save_state),false), min_idle);
    }
}

bool GxService::on_incoming(const Glib::RefPtr<Gio::SocketConnection>& connection,
                            const Glib::RefPtr<Glib::Object>& source_object) {
    CmdConnection *cc = new CmdConnection(*this, connection);
    connection_list.push_back(cc);
    Glib::RefPtr<Gio::Socket> sock = connection->get_socket();
    sock->set_blocking(false);
    int flag = 1;
    if (setsockopt(sock->get_fd(), IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(int)))
        gx_print_error("GxMachineRemote","setsockopt(IPPROTO_TCP, TCP_NODELAY) failed");
    Glib::signal_io().connect(
        sigc::mem_fun(cc, &CmdConnection::on_data_in),
        sock->get_fd(), Glib::IO_IN);
    return true;
}

void GxService::serialize_parameter_change(gx_system::JsonWriter& jw) {
    jw.begin_array();
    for (std::map<std::string,bool>::iterator i = preg_map->begin(); i != preg_map->end(); ++i) {
        if (!i->second) {
            jw.write(i->first);
        }
    }
    jw.end_array();
    jw.begin_array();
    for (std::map<std::string,bool>::iterator i = preg_map->begin(); i != preg_map->end(); ++i) {
        if (i->second) {
            settings.get_param().writeJSON_one(jw, &settings.get_param()[i->first]);
        }
    }
    jw.end_array();
}

bool GxService::broadcast_listeners(CmdConnection::msg_type n, CmdConnection *sender) {
    for (std::list<CmdConnection*>::iterator p = connection_list.begin(); p != connection_list.end(); ++p) {
        if (*p != sender && (*p)->is_activated(n)) {
            return true;
        }
    }
    return false;
}

void GxService::broadcast(gx_system::JsonStringWriter& jw, CmdConnection::msg_type n, CmdConnection *sender) {
    jw.send_notify_end();
    jw.finish();
    for (std::list<CmdConnection*>::iterator p = connection_list.begin(); p != connection_list.end(); ++p) {
        if (*p != sender && (*p)->is_activated(n)) {
            (*p)->send(jw);
        }
    }
}

// collect all broadcast messages in a queue and send them one by one every 20ms
bool GxService::idle_broadcast_handler() {
    //for (unsigned int i = 0; i < broadcast_list.size(); ++i) {
    while (!broadcast_list.empty()) {
        broadcast_data bd = broadcast_list.front();
        gx_system::JsonStringWriter *jw = bd.jw;
        CmdConnection::msg_type n = bd.n;
        CmdConnection *sender = bd.sender;
        broadcast(*jw, n, sender);
        delete jw;
        broadcast_list.pop();
        usleep(2000);
    }
    usleep(2000);
    return true;
}

float GxService::update_maxlevel(const std::string& id, bool reset) {
    gx_engine::FloatParameter& p = settings.get_param()[id].getFloat();
    float v = p.get_value();
    p.set_zero();
    for (std::list<CmdConnection*>::iterator p = connection_list.begin(); p != connection_list.end(); ++p) {
        (*p)->update_maxlevel(id, v);
    }
    float& m = maxlevel[id];
    if (reset) {
        v = max(v, m);
        m = 0;
    } else {
        m = max(m, v);
    }
    return v;
}
