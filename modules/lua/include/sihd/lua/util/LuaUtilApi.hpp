#ifndef __SIHD_LUA_LUAUTILAPI_HPP__
#define __SIHD_LUA_LUAUTILAPI_HPP__

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

// clang-format off
// Vm.hpp pulls the lua headers, which luabridge requires included first
#include <sihd/lua/Vm.hpp>

#include <luabridge3/LuaBridge/Map.h>
#include <luabridge3/LuaBridge/UnorderedMap.h>
#include <luabridge3/LuaBridge/Vector.h>
// clang-format on

#include <sihd/util/Array.hpp>
#include <sihd/util/Configurable.hpp>
#include <sihd/util/Duration.hpp>
#include <sihd/util/IHandler.hpp>
#include <sihd/util/IReader.hpp>
#include <sihd/util/IWriter.hpp>
#include <sihd/util/Logger.hpp>
#include <sihd/util/Scheduler.hpp>
#include <sihd/util/ServiceController.hpp>
#include <sihd/util/SmartNodePtr.hpp>
#include <sihd/util/StepWorker.hpp>
#include <sihd/util/Task.hpp>
#include <sihd/util/Timestamp.hpp>
#include <sihd/util/Version.hpp>
#include <sihd/util/Waitable.hpp>
#include <sihd/util/Worker.hpp>
#include <sihd/util/endian.hpp>

namespace sihd::lua
{

// A raw Lua number is a nanosecond count, anything else is cast from the userdata
sihd::util::Duration to_duration(const luabridge::LuaRef & ref);
// invalid_argument for anything but a number or a Duration
sihd::util::Result<sihd::util::Duration> duration_of(const luabridge::LuaRef & ref);
sihd::util::Timestamp to_timestamp(const luabridge::LuaRef & ref);

template <typename T>
struct EnumWrapper
{
        static typename std::enable_if<std::is_enum<T>::value, void>::type push(lua_State *L, T value)
        {
            lua_pushnumber(L, static_cast<std::size_t>(value));
        }

        static typename std::enable_if<std::is_enum<T>::value, T>::type get(lua_State *L, int index)
        {
            return static_cast<T>(lua_tointeger(L, index));
        }
};

} // namespace sihd::lua

namespace luabridge
{

template <class C>
struct ContainerTraits<sihd::util::SmartNodePtr<C>>
{
        using Type = C;

        static sihd::util::SmartNodePtr<C> construct(C *obj) { return sihd::util::SmartNodePtr<C>(obj); }

        static C *get(sihd::util::SmartNodePtr<C> & obj) { return obj.get(); }
};

} // namespace luabridge

template <>
struct luabridge::Stack<sihd::util::Type>: luabridge::Enum<sihd::util::Type,
                                                           sihd::util::Type::TYPE_NONE,
                                                           sihd::util::Type::TYPE_BOOL,
                                                           sihd::util::Type::TYPE_CHAR,
                                                           sihd::util::Type::TYPE_BYTE,
                                                           sihd::util::Type::TYPE_UBYTE,
                                                           sihd::util::Type::TYPE_SHORT,
                                                           sihd::util::Type::TYPE_USHORT,
                                                           sihd::util::Type::TYPE_INT,
                                                           sihd::util::Type::TYPE_UINT,
                                                           sihd::util::Type::TYPE_LONG,
                                                           sihd::util::Type::TYPE_ULONG,
                                                           sihd::util::Type::TYPE_FLOAT,
                                                           sihd::util::Type::TYPE_DOUBLE,
                                                           sihd::util::Type::TYPE_OBJECT>
{
};

template <>
struct luabridge::Stack<sihd::util::ServiceController::State>
    : luabridge::Enum<sihd::util::ServiceController::State,
                      sihd::util::ServiceController::State::None,
                      sihd::util::ServiceController::State::Configuring,
                      sihd::util::ServiceController::State::Configured,
                      sihd::util::ServiceController::State::Initializing,
                      sihd::util::ServiceController::State::Starting,
                      sihd::util::ServiceController::State::Running,
                      sihd::util::ServiceController::State::Stopping,
                      sihd::util::ServiceController::State::Stopped,
                      sihd::util::ServiceController::State::Resetting,
                      sihd::util::ServiceController::State::StartFailure,
                      sihd::util::ServiceController::State::StopFailure,
                      sihd::util::ServiceController::State::Failure>
{
};

template <>
struct luabridge::Stack<sihd::util::LatenessPolicy>: luabridge::Enum<sihd::util::LatenessPolicy,
                                                                     sihd::util::LatenessPolicy::replay_missed,
                                                                     sihd::util::LatenessPolicy::push_back,
                                                                     sihd::util::LatenessPolicy::skip_missed>
{
};

template <>
struct luabridge::Stack<sihd::util::IdlePolicy>
    : luabridge::Enum<sihd::util::IdlePolicy, sihd::util::IdlePolicy::sleep, sihd::util::IdlePolicy::sleep_then_spin>
{
};

namespace sihd::lua
{

class LuaUtilApi
{
    public:
        static void load_all(Vm & vm);

        static void load_base(Vm & vm);
        static void load_tools(Vm & vm);
        static void load_threading(Vm & vm);

        /**
         * Inheritance APIs
         *  due to luabridge's single inheritance, interfaces probably won't be inherited
         *  here are methods available to add manually into luabridge classes
         */

        template <typename T>
        static sihd::util::Result<bool> configurable_set_conf(T *self, luabridge::LuaRef tbl)
        {
            static_assert(std::is_base_of<sihd::util::Configurable, T>::value);
            using sihd::util::Error;
            using sihd::util::ErrorCode;
            if (tbl.isTable() == false)
                return std::unexpected(Error(ErrorCode::invalid_argument, "set_conf argument must be a table"));
            for (const auto & pair : luabridge::pairs(tbl))
            {
                if (pair.first.isString() == false)
                    return std::unexpected(Error(ErrorCode::invalid_argument, "set_conf keys must be strings"));
                std::string key = std::string(pair.first);
                if (LuaUtilApi::_configurable_recursive_set(self, key, pair.second) == false)
                    return std::unexpected(Error(ErrorCode::invalid_argument, "set_conf refused the key '{}'", key));
            }
            return true;
        }

        template <typename T>
        static luabridge::LuaRef ireader_get_read_data(T *reader, lua_State *state)
        {
            static_assert(std::is_base_of<sihd::util::IReader, T>::value);
            sihd::util::ArrCharView view;
            if (reader->get_read_data(view))
            {
                sihd::util::ArrChar array = view;
                return luabridge::LuaRef(state, array);
            }
            return luabridge::LuaRef(state);
        }

        // the classes a node read from the tree can get back, each one after its base
        template <typename... T>
        static void declare_node_classes(lua_State *state)
        {
            (LuaUtilApi::_declare_node_class(state,
                                             luabridge::detail::getClassRegistryKey<T>(),
                                             &LuaUtilApi::_push_node_as<T>),
             ...);
        }

        // the node as the most derived class declared, nil for nullptr
        static luabridge::LuaRef node_ref(lua_State *state, sihd::util::Named *node);

        /**
         * sihd wrapped into lua
         */

        class LuaThreadRunner
        {
            public:
                LuaThreadRunner(luabridge::LuaRef lua_ref);
                virtual ~LuaThreadRunner();

                void new_lua_state(lua_State *state);
                void reset_lua_state();

                template <typename... T>
                void call_lua_method_noret(T... args)
                {
                    LuaGilGuard guard(this->_guard_state());
                    this->_exec_fun()(args...);
                }

                // the value the function returns, decoded under the GIL
                template <typename R, typename... T>
                luabridge::TypeResult<R> call_lua_method_return(T... args)
                {
                    LuaGilGuard guard(this->_guard_state());
                    return this->_exec_fun().template call<R>(args...);
                }

                template <typename R, typename... T>
                R call_lua_method(T... args)
                {
                    LuaGilGuard guard(this->_guard_state());
                    auto called = this->_exec_fun()(args...);
                    // luabridge's operator() reports any returned value as a table size error
                    const auto returned_values = luabridge::makeErrorCode(luabridge::ErrorCode::InvalidTableSizeInCast);
                    return R(static_cast<bool>(called) || called.error() == returned_values);
                }

            private:
                luabridge::LuaRef _exec_fun();
                lua_State *_guard_state();

                luabridge::LuaRef _fun;
                lua_State *_exec_state = nullptr;
        };

        class LuaCoroutine
        {
            public:
                LuaCoroutine() = default;

                void set_state(lua_State *parent);
                lua_State *parent() const;

                // false if no parent or on failure
                bool create();
                lua_State *state() const;
                void destroy();

            private:
                lua_State *_parent = nullptr;
                Vm _vm {nullptr};
        };

        // a script function a backend thread calls: its own coroutine, anchored as long as the callback lives
        class LuaCallback
        {
            public:
                LuaCallback(lua_State *state, luabridge::LuaRef function);

                LuaCallback(const LuaCallback &) = delete;
                LuaCallback & operator=(const LuaCallback &) = delete;

                // nothing when the function raised or returned something else
                template <typename R, typename... Args>
                std::optional<R> call(Args... args)
                {
                    auto returned = _runner.call_lua_method_return<R>(args...);
                    if (!returned)
                        return std::nullopt;
                    return std::move(*returned);
                }

                template <typename... Args>
                void notify(Args... args)
                {
                    _runner.call_lua_method_noret<Args...>(args...);
                }

            private:
                LuaThreadRunner _runner;
                LuaCoroutine _coroutine;
        };

        // a C++ observable may still notify it after its universe closed: it then calls nothing
        class LuaObserverSlot
        {
            public:
                LuaObserverSlot(lua_State *state, luabridge::LuaRef function);

                lua_State *universe() const { return _universe; }

                template <typename... Args>
                void notify(Args... args)
                {
                    // taken before the lua lock, retire() does the same
                    std::lock_guard calling(_mutex);
                    LuaGilGuard guard(_universe);
                    // a copy: the function may drop the slot it is called from
                    const std::shared_ptr<LuaCallback> callback = _callback;
                    if (callback != nullptr)
                        callback->notify<Args...>(args...);
                }

                // under the lua lock: waits for the call in flight and releases the function
                void retire();

            private:
                lua_State *_universe;
                std::recursive_mutex _mutex;
                std::shared_ptr<LuaCallback> _callback;
        };

        // calls a blocking C++ method without the lua lock: the threads it waits for may want it
        template <auto Method, typename T>
        static auto released(T *self, lua_State *state)
        {
            LuaGilRelease release(state);
            return (self->*Method)();
        }

        // the script functions observing an Observable<T>, until remove_all
        template <typename T>
        class LuaObservers
        {
            public:
                static sihd::util::Result<void> add(T *owner, luabridge::LuaRef function)
                {
                    if (!function.isFunction())
                        return std::unexpected(sihd::util::Error(sihd::util::ErrorCode::invalid_argument,
                                                                 "add_observer: expected a function"));
                    auto handler = std::make_shared<Handler>(function.state(), function);
                    Handler *added = handler.get();
                    lua_State *universe = added->slot.universe();
                    {
                        std::lock_guard lock(mutex());
                        handlers().emplace(owner, std::move(handler));
                    }
                    Vm::at_close(universe, &handlers(), &LuaObservers::retire);
                    LuaGilRelease release(function.state());
                    owner->add_observer(added);
                    return {};
                }

                static void remove_all(T *owner, lua_State *state)
                {
                    std::vector<std::shared_ptr<Handler>> removed;
                    {
                        std::lock_guard lock(mutex());
                        const auto [first, last] = handlers().equal_range(owner);
                        for (auto it = first; it != last; ++it)
                            removed.push_back(std::move(it->second));
                        handlers().erase(first, last);
                    }
                    LuaGilRelease release(state);
                    for (const auto & handler : removed)
                        owner->remove_observer(handler.get());
                }

            private:
                class Handler: public sihd::util::IHandler<T *>
                {
                    public:
                        Handler(lua_State *state, luabridge::LuaRef function): slot(state, function) {}

                        void handle(T *owner) override { slot.template notify<T *>(owner); }

                        LuaObserverSlot slot;
                };

                // the observable may already be destroyed: the handler stays, without its function
                static void retire(lua_State *universe)
                {
                    // held: another thread may remove its observers once the lua lock is released
                    std::vector<std::shared_ptr<Handler>> retired;
                    {
                        std::lock_guard lock(mutex());
                        for (const auto & [_, handler] : handlers())
                        {
                            if (handler->slot.universe() == universe)
                                retired.push_back(handler);
                        }
                    }
                    for (const auto & handler : retired)
                        handler->slot.retire();
                }

                static std::mutex & mutex()
                {
                    static std::mutex instance;
                    return instance;
                }

                // never destroyed: the universe holding the functions is closed by the end of the process
                static std::multimap<T *, std::shared_ptr<Handler>> & handlers()
                {
                    static auto & instance = *new std::multimap<T *, std::shared_ptr<Handler>>;
                    return instance;
                }
        };

        class LuaTask: public sihd::util::Task,
                       public LuaThreadRunner
        {
            public:
                LuaTask(luabridge::LuaRef lua_ref, const sihd::util::TaskOptions & options);
                ~LuaTask();

                virtual bool run() override;
        };

        class LuaRunnable: public sihd::util::IRunnable,
                           public LuaThreadRunner
        {
            public:
                LuaRunnable(luabridge::LuaRef lua_ref);
                ~LuaRunnable();

                virtual bool run() override;
        };

        template <typename... T>
        class LuaHandler: public sihd::util::IHandler<T...>,
                          public LuaThreadRunner
        {
            public:
                LuaHandler(luabridge::LuaRef lua_ref): LuaThreadRunner(lua_ref) {}
                ~LuaHandler() = default;

                void handle(T... args) { this->template call_lua_method<void, T...>(args...); }
        };

        class LuaScheduler: public sihd::util::Scheduler
        {
            public:
                LuaScheduler(const std::string & name, sihd::util::Node *parent = nullptr);
                ~LuaScheduler();

                void set_state(lua_State *state);
                void add_lua_task(LuaTask *task_ptr);

                virtual bool start() override;
                virtual bool stop() override;

            protected:

            private:
                LuaCoroutine _lua_coroutine;
        };

        class LuaWorker: public sihd::util::Worker
        {
            public:
                LuaWorker(luabridge::LuaRef ref);
                ~LuaWorker();

                void set_state(lua_State *state);
                bool start_worker(std::string_view name) override;
                bool stop_worker() override;

            private:
                LuaCoroutine _lua_coroutine;
                LuaRunnable _lua_runnable;
        };

        class LuaStepWorker: public sihd::util::StepWorker
        {
            public:
                LuaStepWorker(luabridge::LuaRef ref);
                ~LuaStepWorker();

                void set_state(lua_State *state);
                bool start_worker(std::string_view name) override;
                bool stop_worker() override;

            private:
                LuaCoroutine _lua_coroutine;
                LuaRunnable _lua_runnable;
        };

    private:
        LuaUtilApi() = delete;
        ~LuaUtilApi() = delete;

        static void _declare_node_class(lua_State *state, const void *class_key, lua_CFunction push_node);

        template <typename T>
        static int _push_node_as(lua_State *state)
        {
            T *node = dynamic_cast<T *>(static_cast<sihd::util::Named *>(lua_touserdata(state, 1)));
            return node != nullptr && luabridge::push(state, node) ? 1 : 0;
        }

        static bool
            _configurable_recursive_set(sihd::util::Configurable *obj, const std::string & key, luabridge::LuaRef ref);
};

} // namespace sihd::lua

#endif
