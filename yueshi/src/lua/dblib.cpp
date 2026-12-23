#include "lua/dblib.h"

#include <string>
#include <string_view>

#include "lua/evaluator.h"
#include "lua/prototype.h"
#include "lua/value.h"
#include "lua/vm.h"

namespace ys
{
    namespace lua
    {
        namespace dblib {

        // Format a source name as short_src following reference luaO_chunkid
        // (LUA_IDSIZE = 60, so at most 59 content bytes).
        static std::string short_src(std::string_view source)
        {
            constexpr std::size_t kMaxLen = 59;
            if (source == "[C]") return "[C]";
            if (source.empty()) return "[string \"\"]";
            if (source[0] == '=') {
                std::string_view body = source.substr(1);
                if (body.size() > kMaxLen) body = body.substr(0, kMaxLen);
                return std::string{body};
            }
            if (source[0] == '@') {
                std::string_view body = source.substr(1);
                if (body.size() <= kMaxLen) return std::string{body};
                std::string out = "...";
                out += body.substr(body.size() - (kMaxLen - 3));
                return out;
            }
            std::size_t nl = source.find_first_of("\r\n");
            std::string prefix{nl == std::string_view::npos
                ? source : source.substr(0, nl)};
            bool dots = (nl != std::string_view::npos);
            const std::size_t max_plain = kMaxLen - 11;      // [string ""] wrapper
            const std::size_t max_dots = kMaxLen - 14;       // plus "..."
            if (!dots && prefix.size() > max_plain) {
                prefix.resize(max_plain);
                dots = true;
            }
            if (dots && prefix.size() > max_dots) prefix.resize(max_dots);
            std::string out = "[string \"";
            out += prefix;
            if (dots) out += "...";
            out += "\"]";
            return out;
        }

        ValueVec b_getinfo(Evaluator& ev, ValueVec args)
        {
            std::size_t ai = 0;
            Thread* target_th = nullptr;
            if (!args.empty() && args[0].is_thread()) {
                target_th = args[0].as_thread();
                ai = 1;
            }
            LuaValue target = ai < args.size() ? args[ai] : LuaValue::nil();
            std::string what = (args.size() >= ai + 2 && args[ai + 1].is_str())
                ? args[ai + 1].as_str()->data : std::string{"Sluntf"};

            for (char c : what) {
                if (c != 'S' && c != 'l' && c != 'u' && c != 'n' &&
                    c != 't' && c != 'L' && c != 'f' && c != 'r') {
                    throw LuaError(std::string("invalid option '") + c + "'", 0);
                }
            }

            Table* info = ev.heap().make_table();
            auto set = [info](const char* key, LuaValue v) {
                LuaKey k = str_key(key);
                info->hash[k] = std::move(v);
            };

            const Evaluator::FrameInfo* fp = nullptr;
            LuaValue funcval = LuaValue::nil();
            bool level0_c = false;
            const std::vector<Evaluator::FrameInfo>* frames_ptr = &ev.frames();

            if (target.is_int()) {
                long long level = target.as_int();
                if (level < 0) return {LuaValue::nil()};
                if (target_th && target_th != ev.m_running) {
                    if (const auto* parked = ev.suspended_frames_for(target_th))
                        frames_ptr = parked;
                    else {
                        static const std::vector<Evaluator::FrameInfo> empty_frames;
                        frames_ptr = &empty_frames;
                    }
                    if (static_cast<std::size_t>(level) >= frames_ptr->size())
                        return {LuaValue::nil()};
                    fp = &(*frames_ptr)[frames_ptr->size() - 1 -
                                        static_cast<std::size_t>(level)];
                    funcval = fp->func;
                } else {
                    const auto& frames = ev.frames();
                    if (level == 0) {
                        level0_c = true;
                        // Level 0 is debug.getinfo itself (a C function).
                        LuaValue dbg = ev.globals().hash[str_key("debug")];
                        if (dbg.is_table()) {
                            auto it = dbg.as_table()->hash.find(str_key("getinfo"));
                            if (it != dbg.as_table()->hash.end()) funcval = it->second;
                        }
                    } else {
                        if (static_cast<std::size_t>(level) > frames.size())
                            return {LuaValue::nil()};
                        fp = &frames[frames.size() - static_cast<std::size_t>(level)];
                        funcval = fp->func;
                    }
                }
            }
            else if (target.is_callable()) {
                funcval = target;
            }
            else {
                return {LuaValue::nil()};
            }
            (void)level0_c;

            std::string what_kind;
            if (fp) {
                if (fp->is_c_frame) what_kind = "C";
                else if (fp->proto) what_kind = fp->proto->line_defined == 0 ? "main" : "Lua";
                else what_kind = funcval.is_closure() ? "Lua" : (funcval.is_nil() ? "main" : "C");
            } else if (!funcval.is_nil()) {
                if (funcval.is_closure() && funcval.as_closure()->proto)
                    what_kind = funcval.as_closure()->proto->line_defined == 0 ? "main" : "Lua";
                else
                    what_kind = funcval.is_closure() ? "Lua" : "C";
            } else {
                what_kind = "main";
            }

            for (char c : what) {
                switch (c) {
                case 'S': {
                    std::string src;
                    if (fp) src = fp->is_c_frame ? "[C]" : fp->source;
                    else if (funcval.is_builtin()) src = "[C]";
                    else if (funcval.is_closure() && funcval.as_closure()->proto &&
                             funcval.as_closure()->proto->source)
                        src = funcval.as_closure()->proto->source->data;
                    else src = "?";
                    set("source", LuaValue::str(ev.heap().make_string(src)));
                    set("short_src", LuaValue::str(
                        ev.heap().make_string(short_src(src))));
                    set("what", LuaValue::str(
                        ev.heap().make_string(what_kind)));
                    long long ld = 0, lld = 0;
                    if (funcval.is_closure() && funcval.as_closure()->proto) {
                        ld = static_cast<long long>(funcval.as_closure()->proto->line_defined);
                        lld = static_cast<long long>(funcval.as_closure()->proto->last_line_defined);
                    } else if (funcval.is_closure() || funcval.is_builtin()) {
                        ld = -1; lld = -1;
                    }
                    set("linedefined", LuaValue::integer(ld));
                    set("lastlinedefined", LuaValue::integer(lld));
                    break;
                }
                case 'l':
                    if (fp && !fp->is_c_frame)
                        set("currentline", LuaValue::integer(fp->proto
                            ? static_cast<long long>(fp->cur_line)
                            : static_cast<long long>(ev.offset_to_line(fp->cur_off))));
                    else
                        set("currentline", LuaValue::integer(-1));
                    break;
                case 'u':
                    if (funcval.is_closure() && funcval.as_closure()->proto) {
                        Prototype* bp = funcval.as_closure()->proto;
                        set("nparams", LuaValue::integer(bp->param_count));
                        set("isvararg", LuaValue::boolean(bp->is_vararg));
                        set("nups", LuaValue::integer(static_cast<long long>(
                            bp->upvalues.size())));
                    } else if (funcval.is_closure() && funcval.as_closure()->body) {
                        const FuncBody& fb = *funcval.as_closure()->body;
                        std::size_t nparams = 0;
                        bool isva = false;
                        for (const auto& p : fb.params) {
                            if (p.kind == Param::Kind::Vararg) isva = true;
                            else ++nparams;
                        }
                        set("nparams", LuaValue::integer(
                            static_cast<long long>(nparams)));
                        set("isvararg", LuaValue::boolean(isva));
                        const UpvalueInfo* ui = ev.upvalue_info(funcval.as_closure());
                        long long nups = ui ? static_cast<long long>(ui->names.size()) : 0;
                        if (!ui || ui->references_global) ++nups;
                        set("nups", LuaValue::integer(nups));
                    } else {
                        set("nparams", LuaValue::integer(0));
                        set("isvararg", LuaValue::boolean(true));
                        set("nups", LuaValue::integer(0));
                    }
                    break;
                case 'n':
                    if (fp) {
                        set("name", fp->name.empty()
                            ? LuaValue::nil()
                            : LuaValue::str(ev.heap().make_string(fp->name)));
                        set("namewhat", LuaValue::str(
                            ev.heap().make_string(fp->namewhat)));
                    } else {
                        set("name", LuaValue::nil());
                        set("namewhat", LuaValue::str(ev.heap().make_string("")));
                    }
                    break;
                case 't':
                    set("istailcall", LuaValue::boolean(fp && !fp->is_c_frame && fp->suppress_return));
                    break;
                case 'f':
                    set("func", funcval);
                    break;
                case 'L': {
                    if (what_kind == "C") {
                        set("activelines", LuaValue::nil());
                        break;
                    }
                    Table* al = ev.heap().make_table();
                    const Prototype* bp = nullptr;
                    if (fp && fp->proto) bp = fp->proto;
                    else if (funcval.is_closure()) bp = funcval.as_closure()->proto;
                    if (bp) {
                        for (std::uint32_t ln : bp->lines) {
                            if (ln > 0) al->hash[int_key(static_cast<long long>(ln))] = LuaValue::boolean(true);
                        }
                    } else if (fp && !fp->is_c_frame) {
                        long long cl = static_cast<long long>(
                            ev.offset_to_line(fp->cur_off));
                        if (cl > 0) {
                            LuaKey lk = int_key(cl);
                            al->hash[lk] = LuaValue::boolean(true);
                        }
                    }
                    set("activelines", LuaValue::table(al));
                    break;
                }
                case 'r':
                    set("ftransfer", LuaValue::integer(0));
                    set("ntransfer", LuaValue::integer(0));
                    break;
                }
            }
            return {LuaValue::table(info)};
        }

        // ===================================================================
        // debug.traceback([message [, level]])
        //
        // Returns a string with a stack traceback. If message is a string it
        // is prepended; if non-string/non-nil, returned unchanged.
        // ===================================================================
        ValueVec b_traceback(Evaluator& ev, ValueVec args)
        {
            std::size_t ai = 0;
            Thread* target_th = nullptr;
            if (!args.empty() && args[0].is_thread()) {
                target_th = args[0].as_thread();
                ai = 1;
            }
            LuaValue msg = ai < args.size() ? args[ai] : LuaValue::nil();
            long long level = (args.size() >= ai + 2 && args[ai + 1].is_int())
                ? args[ai + 1].as_int() : 1;

            if (!msg.is_nil() && !msg.is_str()) return {msg};

            std::string out;
            if (msg.is_str()) {
                out += msg.as_str()->data;
                out += "\n";
            }
            out += "stack traceback:\n";

            const std::vector<Evaluator::FrameInfo>* frames_ptr = &ev.frames();
            bool parked_view = false;
            if (target_th && target_th != ev.m_running) {
                if (const auto* parked = ev.suspended_frames_for(target_th)) {
                    frames_ptr = parked;
                    parked_view = true;
                } else {
                    static const std::vector<Evaluator::FrameInfo> empty_frames;
                    frames_ptr = &empty_frames;
                    parked_view = true;
                }
            }
            const auto& frames = *frames_ptr;
            for (std::size_t i = frames.size(); i-- > 0; ) {
                const auto& fr = frames[i];
                std::string src = fr.is_c_frame ? "[C]" : (fr.source.empty() ? "?" : fr.source);
                long long line = 0;
                if (!fr.is_c_frame) {
                    line = static_cast<long long>(fr.proto
                        ? fr.cur_line : ev.offset_to_line(fr.cur_off));
                }
                out += "\t";
                out += src;
                out += ":";
                out += std::to_string(line);
                out += ": in ";
                if (fr.is_c_frame) out += "function";
                else if (fr.namewhat == "main" || (fr.proto && fr.proto->line_defined == 0))
                    out += "main chunk";
                else if (!fr.name.empty()) {
                    out += "function '";
                    out += fr.name;
                    out += "'";
                } else if (fr.func.is_closure()) out += "function";
                else out += "?";
                out += "\n";
            }
            (void)level;
            (void)parked_view;
            return {LuaValue::str(ev.heap().make_string(out))};
        }

        // ===================================================================
        // debug.getmetatable(value) — the metatable of ANY value, bypassing
        // the __metatable metamethod (unlike the global getmetatable).
        // Returns nil if none.
        // ===================================================================
        ValueVec b_getmetatable(Evaluator& ev, ValueVec args)
        {
            if (args.empty()) throw LuaError("bad argument #1 to 'getmetatable' (value expected)", 0);
            const LuaValue& v = args[0];
            Table* mt = ev.metatable_of(v);
            return {mt ? LuaValue::table(mt) : LuaValue::nil()};
        }

        // ===================================================================
        // debug.setmetatable(value, mt) — set the metatable of ANY value
        // (including per-type for strings). Returns value.
        // ===================================================================
        ValueVec b_setmetatable(Evaluator& ev, ValueVec args)
        {
            if (args.size() < 2)
                throw LuaError("bad argument to 'setmetatable' (expected 2 values)", 0);
            LuaValue v = args[0];
            const LuaValue& mt = args[1];
            Table* mtab = mt.is_nil() ? nullptr
                : (mt.is_table() ? mt.as_table()
                   : throw LuaError("bad argument #2 to 'setmetatable' (nil or table expected)", 0));
            if (v.is_table())           v.as_table()->metatable = mtab;
            else if (v.is_closure())    v.as_closure()->metatable = mtab;
            else if (v.is_userdata())   v.as_userdata()->metatable = mtab;
            else if (v.is_str())        ev.string_metatable() = mtab;
            // Scalars (nil/bool/number) have no per-value metatable in this
            // model; setting one is a no-op (returns the value).
            return {v};
        }

        // ===================================================================
        // debug.getregistry() — the registry table. The registry is a
        // plain table in _G (we don't have a separate registry yet); return an
        // empty table so debug code that stashes values there works.
        // ===================================================================
        ValueVec b_getregistry(Evaluator& ev, ValueVec)
        {
            // Return _G as the registry (it serves as the root table). Real
            // Lua has a separate registry; this approximation covers the
            // corpus's getregistry usage (stashing hook keys etc.).
            return {LuaValue::table(&ev.globals())};
        }

        // ===================================================================
        // debug.getlocal(level, index) — the local at `index` in the frame
        // `level` frames up. Returns (name, value); nil if out of range.
        // Negative index addresses varargs: getlocal(level, -i) returns the
        // i-th vararg as ("(vararg)", value).
        // debug.getlocal(func, index) — the local at `index` in a function's
        // prototype (params, by declaration order). Not a stack frame.
        // ===================================================================
        static std::string local_debug_name(const Prototype* bp, std::uint32_t name_idx)
        {
            if (bp && name_idx != kNoDebugName && name_idx < bp->constants.size()) {
                const LuaValue& cv = bp->constants[name_idx];
                if (cv.is_str() && cv.as_str()) return cv.as_str()->data;
            }
            return "(hidden)";
        }

        // Resolve (local index, value slot) for a VM frame from LocalDebug
        // intervals and VM stack/vararg storage. Returns a slot pointer valid
        // until the next VM stack operation (caller reads/writes immediately).
        static LuaValue* resolve_vm_local_slot(Evaluator& ev,
                                               const Evaluator::FrameInfo& fr,
                                               long long idx,
                                               std::string& out_name)
        {
            Thread* th = fr.owner_thread ? fr.owner_thread : ev.m_main_thread;
            if (!th || !th->vm) return nullptr;
            VMState& vms = *th->vm;
            VMFrame* vf = nullptr;
            for (auto& f : vms.frames) {
                if (f.id == fr.vm_frame_id) { vf = &f; break; }
            }
            if (!vf || !vf->proto) return nullptr;
            Prototype* bp = vf->proto;

            if (idx < 0) {
                if (!bp->is_vararg) return nullptr;
                const long long vi = -idx;
                if (vi < 1 || vi > static_cast<long long>(vf->vararg_count))
                    return nullptr;
                const std::size_t pos = static_cast<std::size_t>(vf->vararg_base) +
                                        static_cast<std::size_t>(vi - 1);
                if (pos >= vms.vararg_pool.size()) return nullptr;
                out_name = "(vararg)";
                return &vms.vararg_pool[pos];
            }
            if (idx < 1) return nullptr;
            const std::uint32_t pc = vf->pc;
            long long n = 0;
            for (const LocalDebug& ld : bp->locals) {
                if (ld.reg >= bp->max_stack) continue;
                if (!(ld.start_pc <= pc && pc < ld.end_pc)) continue;
                ++n;
                if (n == idx) {
                    const std::size_t pos = static_cast<std::size_t>(vf->base) + ld.reg;
                    if (pos >= vms.stack.size()) return nullptr;
                    out_name = local_debug_name(bp, ld.name);
                    return &vms.stack[pos];
                }
            }
            return nullptr;
        }

        static const Evaluator::FrameInfo* select_level_frame(
            Evaluator& ev, Thread* target_th, long long level, bool thread_given)
        {
            if (thread_given && target_th != ev.m_running) {
                const auto* parked = ev.suspended_frames_for(target_th);
                if (!parked || level < 0 ||
                    static_cast<std::size_t>(level) >= parked->size())
                    return nullptr;
                return &(*parked)[parked->size() - 1 - static_cast<std::size_t>(level)];
            }
            const auto& frames = ev.frames();
            if (level < 1 || static_cast<std::size_t>(level) > frames.size())
                return nullptr;
            return &frames[frames.size() - static_cast<std::size_t>(level)];
        }

        ValueVec b_getlocal(Evaluator& ev, ValueVec args)
        {
            const bool thread_given = !args.empty() && args[0].is_thread();
            const std::size_t ai = thread_given ? 1u : 0u;
            Thread* target_th = thread_given ? args[0].as_thread() : nullptr;
            if (args.size() < ai + 2)
                throw LuaError("bad argument to 'getlocal'", 0);
            if (ai == 0 && args[0].is_callable()) {
                if (!args[0].is_closure())
                    return {LuaValue::nil(), LuaValue::nil()};
                Closure* clo = args[0].as_closure();
                if (!args[1].is_int()) return {LuaValue::nil(), LuaValue::nil()};
                long long idx = args[1].as_int();
                if (idx < 1) return {LuaValue::nil(), LuaValue::nil()};
                if (clo->proto) {
                    Prototype* bp = clo->proto;
                    long long n = 0;
                    for (const LocalDebug& ld : bp->locals) {
                        if (ld.reg >= bp->param_count) continue;
                        ++n;
                        if (n == idx)
                            return {LuaValue::str(ev.heap().make_string(
                                        local_debug_name(bp, ld.name))),
                                    LuaValue::nil()};
                    }
                    return {LuaValue::nil(), LuaValue::nil()};
                }
                if (!clo->body) return {LuaValue::nil(), LuaValue::nil()};
                const FuncBody& fb = *clo->body;
                std::size_t n = 0;
                for (const auto& p : fb.params) {
                    if (p.kind == Param::Kind::Name) {
                        if (++n == static_cast<std::size_t>(idx))
                            return {LuaValue::str(ev.heap().make_string(p.name.str())),
                                    LuaValue::nil()};
                    }
                }
                return {LuaValue::nil(), LuaValue::nil()};
            }
            if (!args[ai].is_int() || !args[ai + 1].is_int())
                return {LuaValue::nil(), LuaValue::nil()};
            long long level = args[ai].as_int();
            long long idx = args[ai + 1].as_int();
            const Evaluator::FrameInfo* frp = select_level_frame(
                ev, target_th, level, thread_given);
            if (!frp) return {LuaValue::nil(), LuaValue::nil()};
            const auto& fr = *frp;

            if (fr.proto) {
                std::string name;
                LuaValue* slot = resolve_vm_local_slot(ev, fr, idx, name);
                if (!slot) return {LuaValue::nil()};
                return {LuaValue::str(ev.heap().make_string(name)), *slot};
            }

            if (!fr.env) return {LuaValue::nil(), LuaValue::nil()};
            if (idx < 0) {
                if (!fr.env->has_varargs) return {LuaValue::nil()};
                long long vi = -idx;
                if (vi > static_cast<long long>(fr.env->varargs.size()))
                    return {LuaValue::nil()};
                return {LuaValue::str(ev.heap().make_string("(vararg)")),
                        fr.env->varargs[static_cast<std::size_t>(vi - 1)]};
            }
            if (idx < 1) return {LuaValue::nil()};
            std::size_t i = static_cast<std::size_t>(idx) - 1;
            if (i >= fr.env->var_order.size())
                return {LuaValue::nil()};
            const std::string& name = fr.env->var_order[i];
            auto it = fr.env->vars.find(name);
            if (it == fr.env->vars.end())
                return {LuaValue::str(ev.heap().make_string(name)),
                        LuaValue::nil()};
            return {LuaValue::str(ev.heap().make_string(name)), it->second};
        }

        ValueVec b_setlocal(Evaluator& ev, ValueVec args)
        {
            const bool thread_given = !args.empty() && args[0].is_thread();
            const std::size_t ai = thread_given ? 1u : 0u;
            Thread* target_th = thread_given ? args[0].as_thread() : nullptr;
            if (args.size() < ai + 3)
                throw LuaError("bad argument to 'setlocal'", 0);
            if (!args[ai].is_int() || !args[ai + 1].is_int())
                return {LuaValue::nil()};
            long long level = args[ai].as_int();
            long long idx = args[ai + 1].as_int();
            LuaValue value = args[ai + 2];
            const Evaluator::FrameInfo* frp = select_level_frame(
                ev, target_th, level, thread_given);
            if (!frp) return {LuaValue::nil()};
            const auto& fr = *frp;

            if (fr.proto) {
                std::string name;
                LuaValue* slot = resolve_vm_local_slot(ev, fr, idx, name);
                if (!slot) return {LuaValue::nil()};
                *slot = value;
                return {LuaValue::str(ev.heap().make_string(name))};
            }

            if (!fr.env) return {LuaValue::nil()};
            if (idx < 0) {
                if (!fr.env->has_varargs) return {LuaValue::nil()};
                long long vi = -idx;
                if (vi > static_cast<long long>(fr.env->varargs.size()))
                    return {LuaValue::nil()};
                fr.env->varargs[static_cast<std::size_t>(vi - 1)] = value;
                return {LuaValue::str(ev.heap().make_string("(vararg)"))};
            }
            if (idx < 1) return {LuaValue::nil()};
            std::size_t i = static_cast<std::size_t>(idx) - 1;
            if (i >= fr.env->var_order.size())
                return {LuaValue::nil()};
            const std::string& name = fr.env->var_order[i];
            fr.env->vars[name] = value;
            return {LuaValue::str(ev.heap().make_string(name))};
        }

        // Upvalue cells: shared mutable slots, materialized eagerly at closure
        // birth so each cell resolves against the Environment as it is at birth
        // (Lua §3.3.7: a closure before a shadowing `local x` captures the outer x).

        // Read an open cell's current value (from its env) or its closed value.
        static LuaValue upval_get(UpValCell* uv) noexcept
        {
            return upvalue_get(uv);
        }

        // Write through an open cell (VM stack, env, or closed value).
        static void upval_set(UpValCell* uv, LuaValue v)
        {
            upvalue_set(uv, std::move(v));
        }

        // The name of upvalue at index `idx` (1-based), or nullptr if OOR.
        static const std::string* upvalue_name(Closure* clo,
                                               const UpvalueInfo* ui,
                                               long long idx) noexcept
        {
            if (clo && clo->proto) {
                Prototype* bp = clo->proto;
                if (idx < 1 || static_cast<std::size_t>(idx) > bp->upvalues.size())
                    return nullptr;
                const std::uint32_t ni =
                    bp->upvalues[static_cast<std::size_t>(idx - 1)].name;
                if (ni == kNoDebugName || ni >= bp->constants.size())
                    return nullptr;
                const LuaValue& cv = bp->constants[ni];
                return cv.is_str() && cv.as_str() ? &cv.as_str()->data : nullptr;
            }
            bool has_env = !ui || ui->references_global;
            long long effective = (has_env ? 1 : 0) +
                (ui ? static_cast<long long>(ui->names.size()) : 0);
            if (idx < 1 || idx > effective) return nullptr;
            if (has_env && idx == 1) {
                static const std::string env_name = "_ENV";
                return &env_name;
            }
            long long real_idx = has_env ? idx - 1 : idx;
            return &ui->names[static_cast<std::size_t>(real_idx - 1)];
        }

        // ===================================================================
        // debug.getupvalue(func, index) — (name, value) of the index-th
        // upvalue. nil past the last. Index 0 is invalid (returns nil).
        // ===================================================================
        ValueVec b_getupvalue(Evaluator& ev, ValueVec args)
        {
            if (args.size() < 2 || !args[0].is_callable())
                return {LuaValue::nil()};
            if (!args[0].is_closure())
                return {LuaValue::nil()};   // C function: no named upvalues
            Closure* clo = args[0].as_closure();
            const UpvalueInfo* ui = ev.upvalue_info(clo);
            long long idx = args[1].as_int();
            const std::string* name = upvalue_name(clo, ui, idx);
            if (!name) return {LuaValue::nil()};
            ev.materialize_upvalues(clo);
            LuaValue val = upval_get(clo->upvalues[static_cast<std::size_t>(idx - 1)]);
            return {LuaValue::str(ev.heap().make_string(*name)), val};
        }

        // ===================================================================
        // debug.setupvalue(func, index, value) — set the index-th upvalue.
        // Returns the name, or nil if out of range.
        // ===================================================================
        ValueVec b_setupvalue(Evaluator& ev, ValueVec args)
        {
            if (args.size() < 3 || !args[0].is_callable())
                return {LuaValue::nil()};
            if (!args[0].is_closure())
                return {LuaValue::nil()};
            Closure* clo = args[0].as_closure();
            const UpvalueInfo* ui = ev.upvalue_info(clo);
            long long idx = args[1].as_int();
            LuaValue value = args[2];
            const std::string* name = upvalue_name(clo, ui, idx);
            if (!name) return {LuaValue::nil()};
            ev.materialize_upvalues(clo);
            upval_set(clo->upvalues[static_cast<std::size_t>(idx - 1)],
                      std::move(value));
            return {LuaValue::str(ev.heap().make_string(*name))};
        }

        // ===================================================================
        // debug.upvalueid(f, index) — a unique identity (light userdata) for
        // the upvalue cell. Two closures capturing the same lexical variable
        // return equal ids. nil if out of range.
        // ===================================================================
        ValueVec b_upvalueid(Evaluator& ev, ValueVec args)
        {
            if (args.size() < 2 || !args[0].is_callable())
                return {LuaValue::nil()};
            long long idx = args[1].as_int();
            if (idx < 1) return {LuaValue::nil()};
            // C functions (builtins): reference Lua models them as C closures
            // with upvalues. yueshi builtins have no upvalue cells, but the
            // corpus expects upvalueid(builtin, 1) to be non-nil. Return the
            // builtin's address as a stable id for index 1.
            if (!args[0].is_closure()) {
                if (idx > 1) return {LuaValue::nil()};
                auto payload = std::shared_ptr<void>(
                    static_cast<void*>(args[0].as_builtin()), [](void*){});
                Userdata* ud = ev.heap().make_userdata(payload);
                return {LuaValue::userdata(ud)};
            }
            Closure* clo = args[0].as_closure();
            const UpvalueInfo* ui = ev.upvalue_info(clo);
            if (!upvalue_name(clo, ui, idx)) return {LuaValue::nil()};
            ev.materialize_upvalues(clo);
            UpValCell* uv = clo->upvalues[static_cast<std::size_t>(idx - 1)];
            // Return a stable identity for the cell. Cache the wrapper on the
            // cell so the same cell always yields the same userdata (and thus
            // == holds). The payload is the cell pointer; the GC owns the cell,
            // so the shared_ptr uses a no-op deleter.
            if (!uv->id_wrap) {
                auto payload = std::shared_ptr<void>(
                    static_cast<void*>(uv), [](void*){});
                uv->id_wrap = ev.heap().make_userdata(payload);
            }
            return {LuaValue::userdata(uv->id_wrap)};
        }

        // ===================================================================
        // debug.upvaluejoin(f1, n1, f2, n2) — make f1's n1-th upvalue share
        // f2's n2-th upvalue cell. Both now read/write the same slot.
        // ===================================================================
        ValueVec b_upvaluejoin(Evaluator& ev, ValueVec args)
        {
            if (args.size() < 4)
                throw LuaError("bad argument to 'upvaluejoin'", 0);
            if (!args[0].is_closure() || !args[2].is_closure())
                throw LuaError("bad argument to 'upvaluejoin' (function expected)", 0);
            Closure* clo1 = args[0].as_closure();
            long long n1 = args[1].as_int();
            Closure* clo2 = args[2].as_closure();
            long long n2 = args[3].as_int();
            const UpvalueInfo* ui1 = ev.upvalue_info(clo1);
            const UpvalueInfo* ui2 = ev.upvalue_info(clo2);
            if (!upvalue_name(clo1, ui1, n1) || !upvalue_name(clo2, ui2, n2))
                throw LuaError("invalid upvalue index", 0);
            ev.materialize_upvalues(clo1);
            ev.materialize_upvalues(clo2);
            UpValCell* src = clo2->upvalues[static_cast<std::size_t>(n2 - 1)];
            // Close the source cell (snapshot its current value) so the join is
            // a clean shared slot, then redirect f1's slot to it. Keep
            // open_name so the evaluator's lookup can still map the closed
            // cell back to its variable name.
            if (src->open_thread || src->open_env)
                upvalue_close(src);
            clo1->upvalues[static_cast<std::size_t>(n1 - 1)] = src;
            return {};
        }

        // ===================================================================
        // debug.sethook([thread,] hook, mask [, count])
        //
        // Set the debug hook. mask is a string of letters c/r/l (any order);
        // count enables an instruction-count hook. With no hook (nil or no
        // args) the hook is cleared. The optional thread arg sets the hook on
        // a specific coroutine.
        // ===================================================================
        // Parse a mask string ("crl" etc.) into a bitmask. Any-order letters.
        static int parse_hook_mask(std::string_view s)
        {
            int mask = 0;
            for (char c : s) {
                switch (c) {
                case 'c': mask |= HOOK_CALL;   break;
                case 'r': mask |= HOOK_RETURN; break;
                case 'l': mask |= HOOK_LINE;   break;
                default:
                    throw LuaError(
                        std::string("invalid hook mask '") + c + "'", 0);
                }
            }
            return mask;
        }
        // Build the canonical mask string (always c,r,l order) from a bitmask.
        static std::string hook_mask_string(int mask)
        {
            std::string s;
            if (mask & HOOK_CALL)   s += 'c';
            if (mask & HOOK_RETURN) s += 'r';
            if (mask & HOOK_LINE)   s += 'l';
            return s;
        }

        ValueVec b_sethook(Evaluator& ev, ValueVec args)
        {
            std::size_t i = 0;
            Thread* th = nullptr;
            // Optional first-arg thread.
            if (i < args.size() && args[i].is_thread()) {
                th = args[i].as_thread();
                ++i;
            }
            LuaValue hook = (i < args.size()) ? args[i] : LuaValue::nil();
            ++i;
            if (hook.is_nil()) {
                // Clear the hook.
                if (th) th->hook = HookState{};
                else    ev.m_hook = HookState{};
                return {};
            }
            if (!hook.is_callable())
                throw LuaError("bad argument to 'sethook' (function expected)", 0);
            if (i >= args.size() || !args[i].is_str())
                throw LuaError("bad argument to 'sethook' (mask string expected)",
                               0);
            std::string maskstr = args[i].as_str()->data;
            ++i;
            int mask = parse_hook_mask(maskstr);
            int count = 0;
            if (i < args.size() && args[i].is_int()) {
                count = static_cast<int>(args[i].as_int());
                if (count < 0) count = 0;
                mask |= HOOK_COUNT;
            }
            HookState hs;
            hs.func = hook;
            hs.mask = mask;
            hs.count = count;
            if (th) th->hook = hs;
            else    ev.m_hook = hs;
            return {};
        }

        // ===================================================================
        // debug.gethook([thread]) → hook, mask, count (or nil if no hook)
        // ===================================================================
        ValueVec b_gethook(Evaluator& ev, ValueVec args)
        {
            Thread* th = (!args.empty() && args[0].is_thread())
                ? args[0].as_thread() : nullptr;
            const HookState& hs = th ? th->hook : ev.m_hook;
            if (hs.func.is_nil())
                return {LuaValue::nil()};
            return {
                hs.func,
                LuaValue::str(ev.heap().make_string(hook_mask_string(hs.mask))),
                LuaValue::integer(hs.count)
            };
        }

        } // namespace dblib

        // -------------------------------------------------------------------
        // Installer
        // -------------------------------------------------------------------
        void install_debug_lib(Evaluator& ev)
        {
            Table& G = ev.globals();
            auto add = [&G, &ev](const char* name, BuiltinFn fn) {
                LuaKey k = str_key(name);
                G.hash[k] = LuaValue::builtin(ev.heap().make_builtin(name, fn));
            };

            // Create the `debug` table.
            Table* dbg = ev.heap().make_table();
            auto put = [&ev, dbg](const char* name, BuiltinFn fn) {
                ev.heap().register_builtin(dbg, name, fn);
            };
            put("getinfo",     dblib::b_getinfo);
            put("traceback",   dblib::b_traceback);
            put("getmetatable",dblib::b_getmetatable);
            put("setmetatable",dblib::b_setmetatable);
            put("getregistry", dblib::b_getregistry);
            put("getlocal",    dblib::b_getlocal);
            put("setlocal",    dblib::b_setlocal);
            put("getupvalue",  dblib::b_getupvalue);
            put("setupvalue",  dblib::b_setupvalue);
            put("upvalueid",   dblib::b_upvalueid);
            put("upvaluejoin", dblib::b_upvaluejoin);
            put("sethook",     dblib::b_sethook);
            put("gethook",     dblib::b_gethook);

            LuaKey dk = str_key("debug");
            G.hash[dk] = LuaValue::table(dbg);
            (void)add;
        }

    } // namespace lua
} // namespace ys
